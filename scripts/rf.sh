#!/usr/bin/env bash
# Cluster control for Raft Factory. Works on one machine (hosts 127.0.0.1 /
# localhost) and on the Khoury cluster (other hosts are reached over SSH; the
# project directory must be at the same path on every host, e.g. a shared home).
#
# Usage: scripts/rf.sh CONF COMMAND [ID]
#   start            start every server in CONF
#   start-one ID     start one server
#   join ID          start one server as a non-member (then: ctl add ID)
#   kill ID          kill -9 one server (crash)
#   restart ID       kill -9 then start
#   stop             SIGTERM every server (flushes logs)
#   clean            stop, then delete every server's state dir
#   status           ./ctl status
#   leader           ./ctl leader
#
# Environment:
#   RF_DATA_ROOT     state root, default /tmp/raftfactory  (dir per server: $RF_DATA_ROOT/<id>)
#   RF_SERVER_ARGS   extra server flags, e.g. "--commit all" or "--max-batch 1" or "--mode single"
#   RF_MEMBERS       e.g. "1,2,3": `start` starts only these servers, as the initial members
#                    (the rest of CONF is then an address book for `join` + `ctl add`)
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CONF_IN="${1:?usage: rf.sh CONF COMMAND [ID]}"
CMD="${2:?usage: rf.sh CONF COMMAND [ID]}"
ARG="${3:-}"
CONF="$(cd "$(dirname "$CONF_IN")" && pwd)/$(basename "$CONF_IN")"
DATA_ROOT="${RF_DATA_ROOT:-/tmp/raftfactory}"
SERVER_ARGS="${RF_SERVER_ARGS:-}"
MEMBERS="${RF_MEMBERS:-}"

ids()     { grep -v '^[[:space:]]*#' "$CONF" | awk 'NF>=3 {print $1}'; }
host_of() { grep -v '^[[:space:]]*#' "$CONF" | awk -v id="$1" 'NF>=3 && $1==id {print $2}'; }

is_local() {
	[[ "$1" == "127.0.0.1" || "$1" == "localhost" || "$1" == "$(hostname)" || "$1" == "$(hostname -f 2>/dev/null)" ]]
}

run_on() {
	local host="$1"; shift
	if is_local "$host"; then
		bash -c "$*"
	else
		ssh -o BatchMode=yes -o StrictHostKeyChecking=no -o ConnectTimeout=5 "$host" "$*"
	fi
}

# Kill by pid file, but only if that pid really is our server (pids get reused).
signal_cmd() {
	local id="$1" sig="$2"
	echo "f=$DATA_ROOT/$id/pid; if [ -f \$f ]; then p=\$(cat \$f); \
if ps -p \$p -o args= 2>/dev/null | grep -q -- '--id $id '; then kill -$sig \$p; fi; fi; true"
}

start_one() {
	local id="$1" extra="${2:-}" host
	host="$(host_of "$id")"
	[[ -z "$host" ]] && { echo "no server $id in $CONF" >&2; return 1; }
	# The ( ... & ) double fork detaches the server from this shell, so a later
	# kill -9 is not reported as a job-control message.
	run_on "$host" "mkdir -p $DATA_ROOT/$id && cd '$ROOT' && \
( nohup ./server --id $id --config '$CONF' --data $DATA_ROOT/$id $SERVER_ARGS $extra \
>> $DATA_ROOT/$id/out.log 2>&1 < /dev/null & )"
}

kill_one() {
	local id="$1"
	run_on "$(host_of "$id")" "$(signal_cmd "$id" 9)"
}

stop_one() {
	local id="$1"
	run_on "$(host_of "$id")" "$(signal_cmd "$id" TERM)"
}

case "$CMD" in
	start)
		if [[ -n "$MEMBERS" ]]; then
			for id in ${MEMBERS//,/ }; do start_one "$id" "--members $MEMBERS"; done
		else
			for id in $(ids); do start_one "$id"; done
		fi
		sleep 0.3 ;;
	start-one)
		start_one "${ARG:?ID required}" ;;
	join)
		start_one "${ARG:?ID required}" "--join" ;;
	kill)
		kill_one "${ARG:?ID required}" ;;
	restart)
		kill_one "${ARG:?ID required}"; sleep 0.2; start_one "$ARG" ;;
	stop)
		for id in $(ids); do stop_one "$id"; done
		sleep 0.5 ;;
	clean)
		for id in $(ids); do stop_one "$id"; done
		sleep 0.5
		for id in $(ids); do
			kill_one "$id"
			run_on "$(host_of "$id")" "rm -rf $DATA_ROOT/$id"
		done ;;
	status)
		"$ROOT/ctl" --config "$CONF" status ;;
	leader)
		"$ROOT/ctl" --config "$CONF" leader ;;
	*)
		echo "unknown command: $CMD" >&2; exit 1 ;;
esac
