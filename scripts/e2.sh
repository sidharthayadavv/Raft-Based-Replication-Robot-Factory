#!/usr/bin/env bash
# E2: leader failover (G3).
# Under steady load, kill -9 the leader, wait, restart it, wait; repeat. Reports
# the client-observed outage per kill and runs the checker.
#
# Usage: scripts/e2.sh [3|5] [--full]
#   3|5      servers (default 3)
#   --full   30 trials, leader down 3 s and up 3 s each
#            (default quick, about 50 s in all: 5 trials, down 2 s, up 2 s)
# Override: TRIALS=10 DOWN_S=3 UP_S=3 CLIENTS=16 scripts/e2.sh 5
#
# PASS if the median outage is under 1000 ms, the client has 0 failures and
# the checker passes. Run this on the same machine as the client (it is).
source "$(dirname "$0")/exp_lib.sh"
parse_args 3 "$@"
[ "$N" = 1 ] && die "E2 needs 3 or 5 servers"
set_conf "$N"

TRIALS="${TRIALS:-$(pick 5 30)}"
DOWN_S="${DOWN_S:-$(pick 2 3)}"
UP_S="${UP_S:-$(pick 2 3)}"
CLIENTS="${CLIENTS:-16}"
new_outdir "e2-$N"

say "E2 ($(profile)): $N servers ($C), $TRIALS leader kills (down ${DOWN_S}s, up ${UP_S}s), $CLIENTS clients"
start_cluster "$C"
"$ROOT/ctl" --config "$C" status
start_client "$C" "$CLIENTS" $(( TRIALS * (DOWN_S + UP_S + 1) + $(pick 6 20) )) 200000 "$X/client.csv" "$X/client.out"
sleep "$(pick 3 5)"

say "killing the leader"
"$HERE/failover.sh" "$C" "$TRIALS" "$X/kills.csv" "$DOWN_S" "$UP_S"
echo "waiting for the client to finish"
wait_client "$X/client.out"

say "outage per kill"
python3 "$HERE/analyze.py" failover --kills "$X/kills.csv" "$X/client.csv" | tee "$X/failover.txt"
G3_RC=1
grep -q "G3 (median < 1000 ms): PASS" "$X/failover.txt" && G3_RC=0

finish "$C" "$X/client.csv"
verdict E2 "$G3_RC" "$CLIENT_RC" "$CHECK_RC"
