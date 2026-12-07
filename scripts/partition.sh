#!/usr/bin/env bash
# E5: network partition. Puts the current leader (plus one follower on a
# 5-server cluster) in a minority, holds the partition, then heals it.
# Expected: the minority leader steps down (stepdown_no_quorum), the majority
# elects a new leader and keeps committing, the minority commits nothing, and
# after healing the old leader rejoins as a follower and catches up.
#
# Usage: scripts/partition.sh CONF [HOLD_S] [OUT.csv]
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
CONF="$1"; HOLD="${2:-10}"; OUT="${3:-partition.csv}"
CTL=("$ROOT/ctl" --config "$CONF")

ids=( $(grep -v '^[[:space:]]*#' "$CONF" | awk 'NF>=3 {print $1}') )
leader="$("${CTL[@]}" leader)" || { echo "no leader" >&2; exit 1; }

minority=("$leader")
majority=()
for id in "${ids[@]}"; do
	[[ "$id" == "$leader" ]] && continue
	if (( ${#ids[@]} >= 5 && ${#minority[@]} < 2 )); then minority+=("$id"); else majority+=("$id"); fi
done
join() { local IFS=,; echo "$*"; }

echo "wall_us,action,detail" > "$OUT"
echo "$("${CTL[@]}" now),partition,minority=$(join "${minority[@]}") majority=$(join "${majority[@]}")" | tee -a "$OUT"
for id in "${minority[@]}"; do "${CTL[@]}" block "$(join "${majority[@]}")" --id "$id" > /dev/null; done
for id in "${majority[@]}"; do "${CTL[@]}" block "$(join "${minority[@]}")" --id "$id" > /dev/null; done

sleep "$HOLD"
echo "--- during partition"
"${CTL[@]}" status | tee -a "$OUT.status"

"${CTL[@]}" clear
echo "$("${CTL[@]}" now),heal," | tee -a "$OUT"
sleep 2
echo "--- after healing"
"${CTL[@]}" status | tee -a "$OUT.status"
