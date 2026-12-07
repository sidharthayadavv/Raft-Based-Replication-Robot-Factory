#!/usr/bin/env bash
# Membership change under load. Starts 1,2,3 as the cluster, then:
#   join + add 4, join + add 5        (grow 3 -> 5)
#   remove the current leader          (leader removes itself, steps down)
#   remove one more follower           (back to 3 members)
# while closed-loop clients run the whole time, then runs checker.py.
# Expected: every ctl step prints "ok", a new leader takes over after the
# leader removes itself, and the checker passes (no lost or duplicated order).
#
# Usage: scripts/membership.sh CONF [LOAD_S] [OUT.csv]
#   CONF lists at least 5 servers (e.g. conf/local5.conf). State goes to
#   $RF_DATA_ROOT (default /tmp/raftfactory-members) so other runs are untouched.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
CONF="$1"; LOAD="${2:-20}"; OUT="${3:-membership.csv}"
export RF_DATA_ROOT="${RF_DATA_ROOT:-/tmp/raftfactory-members}"
CTL=("$ROOT/ctl" --config "$CONF")
rf() { "$HERE/rf.sh" "$CONF" "$@"; }
fail=0

step() {	# step <label> <command...>: run, log time + result
	local label="$1"; shift
	local t0 res
	t0="$("${CTL[@]}" now)"
	res="$("$@" 2>&1)" || fail=1
	echo "$t0,$label,$(( ($("${CTL[@]}" now) - t0) / 1000 ))ms,$res" | tee -a "$OUT"
}

wait_leader() {
	for _ in $(seq 1 100); do
		"${CTL[@]}" leader 2>/dev/null && return 0
		sleep 0.1
	done
	echo "no leader" >&2; return 1
}

rf clean > /dev/null 2>&1
RF_MEMBERS=1,2,3 rf start
wait_leader > /dev/null || exit 1
echo "wall_us,step,elapsed,result" > "$OUT"

"$ROOT/client" --config "$CONF" --clients 4 --duration "$LOAD" \
	--log "$RF_DATA_ROOT/client.csv" > "$RF_DATA_ROOT/client.out" 2>&1 &
client_pid=$!
sleep 2

rf join 4; rf join 5
sleep 0.5
step "add 4" "${CTL[@]}" add 4
step "add 5" "${CTL[@]}" add 5
sleep 1

leader="$(wait_leader)"
step "remove leader $leader" "${CTL[@]}" remove "$leader"
new_leader="$(wait_leader)"
echo "new leader: $new_leader"

victim=""
for id in 1 2 3 4 5; do
	[[ "$id" != "$leader" && "$id" != "$new_leader" ]] && { victim="$id"; break; }
done
step "remove follower $victim" "${CTL[@]}" remove "$victim"

echo "--- status"
"${CTL[@]}" status
wait "$client_pid"
cat "$RF_DATA_ROOT/client.out"
rf stop > /dev/null
rf kill "$leader" > /dev/null 2>&1; rf kill "$victim" > /dev/null 2>&1

echo "--- checker"
python3 "$HERE/checker.py" --data "$RF_DATA_ROOT" --clients "$RF_DATA_ROOT/client.csv" || fail=1
exit $fail
