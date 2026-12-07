#!/usr/bin/env bash
# E1: safety under random crashes (G1, G2, G4).
# Starts a fresh cluster, runs closed-loop clients, kill -9s random servers
# (never more than a minority down at once) and restarts them, then runs the
# checker over every server's log and the client log.
#
# Usage: scripts/e1.sh [3|5] [--full]
#   3|5      servers (default 5; max down = 2 on 5 servers, 1 on 3)
#   --full   1800 s of crashes, 64 clients, a fault every 10-30 s
#            (default quick, about 55 s in all: 25 s of crashes, 16 clients,
#            a fault every 4-8 s)
# Override any value: DUR=600 CLIENTS=32 GAP_MIN=5 GAP_MAX=20 scripts/e1.sh 5
#
# PASS if the client has 0 failures and the checker passes.
source "$(dirname "$0")/exp_lib.sh"
parse_args 5 "$@"
[ "$N" = 1 ] && die "E1 needs 3 or 5 servers"
set_conf "$N"

DUR="${DUR:-$(pick 25 1800)}"
CLIENTS="${CLIENTS:-$(pick 16 64)}"
GAP_MIN="${GAP_MIN:-$(pick 4 10)}"
GAP_MAX="${GAP_MAX:-$(pick 8 30)}"
MAX_DOWN=$(( (N - 1) / 2 ))
new_outdir "e1-$N"

say "E1 ($(profile)): $N servers ($C), ${DUR}s of crashes, max $MAX_DOWN down, $CLIENTS clients, fault every ${GAP_MIN}-${GAP_MAX}s"
start_cluster "$C"
"$ROOT/ctl" --config "$C" status
start_client "$C" "$CLIENTS" $(( DUR + $(pick 8 30) )) 100000 "$X/client.csv" "$X/client.out"
sleep "$(pick 3 5)"

say "crashing servers (wall_us,action,id)"
"$HERE/chaos.sh" "$C" "$DUR" "$MAX_DOWN" "$GAP_MIN" "$GAP_MAX" "$X/chaos.csv"
echo "all servers restarted; waiting for the client to finish"
wait_client "$X/client.out"

finish "$C" "$X/client.csv"
verdict E1 "$CLIENT_RC" "$CHECK_RC"
