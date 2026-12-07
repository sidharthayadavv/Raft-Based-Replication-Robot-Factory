#!/usr/bin/env bash
# E5: network partitions.
# Under load, cut the leader (plus one follower on 5 servers) off from the
# majority, hold, heal; repeat. Checks each trial's status snapshots, counts
# old-leader step-downs, and runs the checker.
#
# Usage: scripts/e5.sh [3|5] [--full]
#   3|5      servers (default 5)
#   --full   10 trials, partition held 10 s, 5 s between trials
#            (default quick, about 50 s in all: 3 trials, held 3 s, 3 s between)
# Override: TRIALS=5 HOLD=8 GAP=5 CLIENTS=16 scripts/e5.sh 3
#
# PASS if, in every trial, the only leader during the partition is in the
# majority, the old leader stepped down (stepdown_no_quorum) each time, the
# client has 0 failures and the checker passes.
source "$(dirname "$0")/exp_lib.sh"
parse_args 5 "$@"
[ "$N" = 1 ] && die "E5 needs 3 or 5 servers"
set_conf "$N"

TRIALS="${TRIALS:-$(pick 3 10)}"
HOLD="${HOLD:-$(pick 3 10)}"
GAP="${GAP:-$(pick 3 5)}"
CLIENTS="${CLIENTS:-16}"
new_outdir "e5-$N"

# check_trial FILE: one summary line; exit 0 if the only leader during the
# partition is in the majority.
check_trial() {
	awk '
	/,partition,minority=/ { m = $0; sub(/.*minority=/, "", m); sub(/ .*/, "", m)
		k = split(m, a, ","); for (i = 1; i <= k; i++) minor[a[i]] = 1 }
	/^--- during/ { sec = "during"; next }
	/^--- after/  { sec = "after"; next }
	/,heal,/      { sec = ""; next }
	/^id=/ && sec != "" {
		id = $1; sub(/id=/, "", id); role = $2; sub(/role=/, "", role)
		ld = $4; sub(/leader=/, "", ld)
		if (role == "leader") { cnt[sec]++; who[sec] = id }
		if (sec == "after" && role != "down") { if (seen == "") seen = ld; else if (ld != seen) differ = 1 }
	}
	END {
		ok = (cnt["during"] == 1 && !(who["during"] in minor))
		printf "minority=%s  during: %d leader(s)", m, cnt["during"] + 0
		if (cnt["during"] == 1) printf " = %s (%s)", who["during"], ((who["during"] in minor) ? "MINORITY" : "majority")
		printf "  after healing: %d leader(s), %s  -> %s\n", cnt["after"] + 0,
			(differ ? "servers still disagree (election running)" : "all agree"), (ok ? "ok" : "VIOLATION")
		exit !ok
	}' "$1"
}

say "E5 ($(profile)): $N servers ($C), $TRIALS partitions of ${HOLD}s, $CLIENTS clients"
start_cluster "$C"
"$ROOT/ctl" --config "$C" status
start_client "$C" "$CLIENTS" $(( TRIALS * (HOLD + GAP + 4) + 8 )) 400000 "$X/client.csv" "$X/client.out"
sleep 3

TRIAL_RC=0
for t in $(seq 1 "$TRIALS"); do
	say "trial $t"
	"$HERE/partition.sh" "$C" "$HOLD" "$X/part$t.csv" > "$X/part$t.txt" 2>&1
	cat "$X/part$t.txt"
	check_trial "$X/part$t.txt" || TRIAL_RC=1
	sleep "$GAP"
done
echo "waiting for the client to finish"
wait_client "$X/client.out"

say "per-trial summary"
for t in $(seq 1 "$TRIALS"); do echo -n "trial $t: "; check_trial "$X/part$t.txt"; done

finish "$C" "$X/client.csv"

say "leader changes and step-downs (wall_us,mono_us,server,event,term,...)"
grep -h -E ',(stepdown_no_quorum|leader),' "$X"/servers/*/events.csv | sort -n
STEPDOWNS="$(cat "$X"/servers/*/events.csv | grep -c ',stepdown_no_quorum,')"
echo "stepdown_no_quorum events: $STEPDOWNS (expected at least $TRIALS)"
SD_RC=0
[ "$STEPDOWNS" -ge "$TRIALS" ] || SD_RC=1
verdict E5 "$TRIAL_RC" "$SD_RC" "$CLIENT_RC" "$CHECK_RC"
