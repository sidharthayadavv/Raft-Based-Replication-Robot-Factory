#!/usr/bin/env bash
# E4: follower recovery (G5).
# Each trial: kill -9 a follower, send ORDERS orders, restart it, and time how
# long until its log reaches the leader's commit index.
#
# Usage: scripts/e4.sh [3|5] [--full]
#   3|5      servers (default 3)
#   --full   5 trials (default quick: 3); 10,000 orders either way
# Override: TRIALS=5 ORDERS=20000 scripts/e4.sh 5
#
# PASS if every catch-up takes under 5000 ms.
source "$(dirname "$0")/exp_lib.sh"
parse_args 3 "$@"
[ "$N" = 1 ] && die "E4 needs 3 or 5 servers"
set_conf "$N"

TRIALS="${TRIALS:-$(pick 3 5)}"
ORDERS="${ORDERS:-10000}"
new_outdir "e4-$N"

say "E4 ($(profile)): $N servers ($C), $TRIALS trials, $ORDERS missed orders each"
start_cluster "$C"
"$ROOT/ctl" --config "$C" status
RC=0
echo "trial,follower,catchup_ms" > "$X/recovery.csv"
for t in $(seq 1 "$TRIALS"); do
	say "trial $t"
	out="$("$HERE/recovery.sh" "$C" "$ORDERS" 2>&1)"
	echo "$out"
	ms="$(echo "$out" | awk '/caught up in/ { print $(NF - 1) }')"
	fid="$(echo "$out" | awk '/caught up in/ { print $2 }')"
	if [ -z "$ms" ]; then
		RC=1
	else
		echo "$t,$fid,$ms" >> "$X/recovery.csv"
		awk -v m="$ms" 'BEGIN { exit !(m < 5000) }' || RC=1
	fi
	sleep 2
done
clean_cluster "$C"

say "summary"
awk -F, 'NR > 1 { n++; s += $3; if ($3 > mx) mx = $3 }
	END { if (n) printf "trials=%d mean_ms=%.1f max_ms=%.1f  G5 (< 5000 ms): %s\n", n, s / n, mx, (mx < 5000 ? "PASS" : "FAIL") }' "$X/recovery.csv"
verdict E4 "$RC"
