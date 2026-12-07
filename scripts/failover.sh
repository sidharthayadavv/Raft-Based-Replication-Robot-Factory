#!/usr/bin/env bash
# E2: kill the leader TRIALS times under load; record each kill time.
# Run a load generator with --log in parallel, then:
#   python3 scripts/analyze.py failover --kills OUT.csv client_logs...
#
# Usage: scripts/failover.sh CONF TRIALS [OUT.csv] [DOWN_S] [UP_S]
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
CONF="$1"; TRIALS="$2"; OUT="${3:-kills.csv}"
DOWN_S="${4:-3}"; UP_S="${5:-3}"

echo "wall_us,id" > "$OUT"
for ((i = 1; i <= TRIALS; i++)); do
	leader="$("$ROOT/ctl" --config "$CONF" leader)" || { echo "no leader yet"; sleep 1; continue; }
	t="$("$ROOT/ctl" now)"
	"$HERE/rf.sh" "$CONF" kill "$leader"
	echo "$t,$leader" >> "$OUT"
	echo "trial $i: killed leader $leader"
	sleep "$DOWN_S"
	"$HERE/rf.sh" "$CONF" start-one "$leader"
	sleep "$UP_S"
done
