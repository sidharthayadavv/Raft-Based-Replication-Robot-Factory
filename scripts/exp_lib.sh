#!/usr/bin/env bash
# Shared helpers for scripts/e1.sh ... e6.sh and scripts/em.sh. Sourced, not run.
#
# Environment (all optional):
#   CONF1 CONF3 CONF5   config files for 1, 3, 5 servers
#                       (default conf/local1.conf, conf/local3.conf, conf/local5.conf)
#   RESULTS_ROOT        where each run's results go (default /tmp/rf-results)
#   RF_DATA_ROOT        server state root on every host (default /tmp/raftfactory)
#   KEEP=1              leave the servers' state dirs in place after a run

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
cd "$ROOT" || exit 1

CONF1="${CONF1:-conf/local1.conf}"
CONF3="${CONF3:-conf/local3.conf}"
CONF5="${CONF5:-conf/local5.conf}"
RESULTS_ROOT="${RESULTS_ROOT:-/tmp/rf-results}"
FULL="${FULL:-0}"
CLIENT_PID=""
CLIENT_RC=0
CHECK_RC=0
CUR_CONF=""
N=""
C=""
X=""

die() { echo "ERROR: $*" >&2; exit 1; }
say() { echo; echo "=== $*"; }

# Prints the comment block at the top of the calling script.
usage() {
	awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"
	exit 0
}

# parse_args DEFAULT_N "$@": a server count (1, 3 or 5) and/or --full.
parse_args() {
	N="$1"; shift
	local a
	for a in "$@"; do
		case "$a" in
			--full) FULL=1 ;;
			-h|--help) usage ;;
			1|3|5) N="$a" ;;
			*) die "unknown argument: $a (try $0 --help)" ;;
		esac
	done
	"$ROOT/ctl" now > /dev/null 2>&1 || die "./ctl does not run on this machine: run 'make clean && make'"
}

# pick LOCAL_VALUE FULL_VALUE
pick() { if [ "$FULL" = 1 ]; then echo "$2"; else echo "$1"; fi; }

profile() { if [ "$FULL" = 1 ]; then echo "full"; else echo "quick"; fi; }

server_ids() { awk '!/^[[:space:]]*#/ && NF >= 3 { print $1 }' "$1"; }

# set_conf N: sets C to the config file for N servers and checks it.
set_conf() {
	case "$1" in
		1) C="$CONF1" ;;
		3) C="$CONF3" ;;
		5) C="$CONF5" ;;
		*) die "no config for $1 servers" ;;
	esac
	[ -f "$C" ] || die "config $C not found"
	local n
	n="$(server_ids "$C" | wc -l | tr -d ' ')"
	[ "$n" = "$1" ] || die "$C lists $n servers, expected $1"
}

# new_outdir NAME: sets X to a fresh results dir.
new_outdir() {
	X="$RESULTS_ROOT/$1-$(date +%Y%m%d-%H%M%S)"
	mkdir -p "$X" || die "cannot create $X"
}

# collect CONF DEST: copy every server's state dir into DEST (cp for local, scp for remote).
collect() {
	local root="${RF_DATA_ROOT:-/tmp/raftfactory}" id host
	mkdir -p "$2"
	awk '!/^[[:space:]]*#/ && NF >= 3 { print $1, $2 }' "$1" | while read -r id host; do
		case "$host" in
			127.0.0.1|localhost|"$(hostname)") [ -d "$root/$id" ] && cp -r "$root/$id" "$2/" ;;
			*) scp -rq -o BatchMode=yes "$host:$root/$id" "$2/" < /dev/null ;;
		esac
	done
}

wait_leader() {
	local i
	for i in $(seq 1 100); do
		"$ROOT/ctl" --config "$1" leader > /dev/null 2>&1 && return 0
		sleep 0.1
	done
	return 1
}

leader_of() { "$ROOT/ctl" --config "$1" leader 2>/dev/null; }

# first_follower CONF LEADER
first_follower() {
	awk -v l="$2" '!/^[[:space:]]*#/ && NF >= 3 && $1 != l { print $1; exit }' "$1"
}

# start_cluster CONF [SERVER_ARGS]: fresh state, start every server, wait for a leader.
start_cluster() {
	CUR_CONF="$1"
	"$HERE/rf.sh" "$1" clean > /dev/null 2>&1
	RF_SERVER_ARGS="${2:-}" "$HERE/rf.sh" "$1" start
	wait_leader "$1" || die "no leader after 10 s (see ${RF_DATA_ROOT:-/tmp/raftfactory}/<id>/out.log)"
}

clean_cluster() {
	"$HERE/rf.sh" "$1" clean > /dev/null 2>&1
	CUR_CONF=""
}

# start_client CONF CLIENTS DURATION_S BASE LOG OUT  (runs in the background)
start_client() {
	"$ROOT/client" --config "$1" --clients "$2" --duration "$3" --base "$4" --log "$5" > "$6" 2>&1 &
	CLIENT_PID=$!
}

# wait_client OUT: waits for the background client, prints its summary line.
wait_client() {
	wait "$CLIENT_PID"
	CLIENT_RC=$?
	CLIENT_PID=""
	echo "client: $(tail -1 "$1")"
}

# kv KEY LINE: value of KEY=... in a space-separated line.
kv() { echo "$2" | tr ' ' '\n' | awk -F= -v k="$1" '$1 == k { print $2 }'; }

# finish CONF CLIENT_CSV...: stop servers, collect state into $X/servers, run the checker.
finish() {
	local c="$1"; shift
	say "stopping servers and collecting their state into $X/servers"
	"$HERE/rf.sh" "$c" stop > /dev/null 2>&1
	collect "$c" "$X/servers"
	say "checker"
	python3 "$HERE/checker.py" --data "$X/servers" --clients "$@" | tee "$X/checker.txt"
	CHECK_RC=${PIPESTATUS[0]}
	if [ "${KEEP:-0}" != 1 ]; then clean_cluster "$c"; fi
}

# verdict NAME RC...: PASS only if every RC is 0.
verdict() {
	local name="$1" ok=1 rc; shift
	for rc in "$@"; do [ "$rc" = 0 ] || ok=0; done
	echo
	if [ "$ok" = 1 ]; then echo "$name RESULT: PASS"; else echo "$name RESULT: FAIL"; fi
	echo "results: $X"
	echo "time: ${SECONDS} s"
	[ "$ok" = 1 ]
}

on_interrupt() {
	trap - INT TERM
	echo
	echo "interrupted: stopping client and servers"
	[ -n "$CLIENT_PID" ] && kill "$CLIENT_PID" 2>/dev/null
	[ -n "$CUR_CONF" ] && "$HERE/rf.sh" "$CUR_CONF" clean > /dev/null 2>&1
	exit 130
}
trap on_interrupt INT TERM
