#!/usr/bin/env bash
# E1: crash random servers (kill -9) and restart them while clients run.
#
# Usage: scripts/chaos.sh CONF DURATION_S MAX_DOWN [MIN_GAP_S MAX_GAP_S] [OUT.csv]
#   e.g. scripts/chaos.sh servers.conf 1800 2 10 30 results/e1_chaos.csv   (5 servers)
#        scripts/chaos.sh servers.conf 1800 1 10 30 results/e1_chaos.csv   (3 servers)
# Never has more than MAX_DOWN servers down at once. Restarts everything at the end.
# Writes one line per action: wall_us,action,id
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
CONF="$1"; DURATION="$2"; MAX_DOWN="$3"
MIN_GAP="${4:-10}"; MAX_GAP="${5:-30}"
OUT="${6:-chaos.csv}"

ids=( $(grep -v '^[[:space:]]*#' "$CONF" | awk 'NF>=3 {print $1}') )
down=()
echo "wall_us,action,id" > "$OUT"

now_us() { "$ROOT/ctl" now; }
contains() { local x="$1"; shift; for y in "$@"; do [[ "$x" == "$y" ]] && return 0; done; return 1; }

end=$((SECONDS + DURATION))
while (( SECONDS < end )); do
	sleep $(( MIN_GAP + RANDOM % (MAX_GAP - MIN_GAP + 1) ))
	(( SECONDS >= end )) && break
	ndown=${#down[@]}
	if (( ndown >= MAX_DOWN )) || { (( ndown > 0 )) && (( RANDOM % 2 == 0 )); }; then
		k=$(( RANDOM % ndown )); id="${down[$k]}"
		"$HERE/rf.sh" "$CONF" start-one "$id"
		echo "$(now_us),restart,$id" | tee -a "$OUT"
		down=( "${down[@]:0:$k}" "${down[@]:$((k+1))}" )
	else
		up=(); for id in "${ids[@]}"; do contains "$id" "${down[@]+"${down[@]}"}" || up+=("$id"); done
		id="${up[$(( RANDOM % ${#up[@]} ))]}"
		echo "$(now_us),kill,$id" | tee -a "$OUT"
		"$HERE/rf.sh" "$CONF" kill "$id"
		down+=("$id")
	fi
done
for id in "${down[@]+"${down[@]}"}"; do
	"$HERE/rf.sh" "$CONF" start-one "$id"
	echo "$(now_us),restart,$id" | tee -a "$OUT"
done
