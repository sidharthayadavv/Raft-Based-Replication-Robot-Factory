#!/usr/bin/env bash
# E6: slow backup (G7).
# For majority commit and for wait-for-all (--commit all): measure latency,
# then delay one follower's AppendEntries replies by SLOW_MS and measure again.
#
# Usage: scripts/e6.sh [3|5] [--full]
#   3|5      servers (default 3)
#   --full   30 s per run (default quick: 5 s)
# Override: D=20 SLOW_MS=50 CLIENTS=16 scripts/e6.sh
#
# PASS if majority-commit p50 rises under 10% and wait-for-all p50 rises by at
# least SLOW_MS.
source "$(dirname "$0")/exp_lib.sh"
parse_args 3 "$@"
[ "$N" = 1 ] && die "E6 needs 3 or 5 servers"
set_conf "$N"

D="${D:-$(pick 5 30)}"
SLOW_MS="${SLOW_MS:-50}"
CLIENTS="${CLIENTS:-16}"
new_outdir "e6-$N"
S="$X/summary.csv"
echo "mode,phase,ops,failures,p50_us,p99_us" > "$S"
FAIL_RC=0

run_load() {	# run_load MODE PHASE BASE
	local line
	line="$("$ROOT/client" --config "$C" --clients "$CLIENTS" --duration "$D" --base "$3" \
		--log "$X/$1-$2.csv" | tail -1)"
	echo "$1 $2: $line"
	[ "$(kv failures "$line")" = 0 ] || FAIL_RC=1
	echo "$1,$2,$(kv ops "$line"),$(kv failures "$line"),$(kv p50_us "$line"),$(kv p99_us "$line")" >> "$S"
}

say "E6 ($(profile)): $N servers ($C), ${D}s per run, follower delayed ${SLOW_MS} ms, $CLIENTS clients"
for mode in majority all; do
	say "commit=$mode"
	start_cluster "$C" "--commit $mode" > /dev/null
	L="$(leader_of "$C")"
	F="$(first_follower "$C" "$L")"
	echo "leader=$L, slow follower=$F"
	run_load "$mode" base 500000
	"$ROOT/ctl" --config "$C" slow "$SLOW_MS" --id "$F"
	run_load "$mode" slow 600000
	"$ROOT/ctl" --config "$C" clear
	clean_cluster "$C"
done

say "result"
awk -F, -v slow="$SLOW_MS" 'NR > 1 { p[$1 "," $2] = $5 }
	END {
		mb = p["majority,base"]; ms = p["majority,slow"]; ab = p["all,base"]; as = p["all,slow"]
		okm = (ms <= mb * 1.10); oka = (as - ab >= slow * 1000)
		printf "majority:      p50 %.0f -> %.0f us (%+.1f%%)   G7 (< +10%%): %s\n", mb, ms, (mb > 0 ? (ms - mb) * 100 / mb : 0), (okm ? "PASS" : "FAIL")
		printf "wait-for-all:  p50 %.0f -> %.0f us (%+.1f ms)  G7 (>= +%d ms): %s\n", ab, as, (as - ab) / 1000, slow, (oka ? "PASS" : "FAIL")
		exit !(okm && oka)
	}' "$S"
G7_RC=$?
echo "summary: $S"
verdict E6 "$G7_RC" "$FAIL_RC"
