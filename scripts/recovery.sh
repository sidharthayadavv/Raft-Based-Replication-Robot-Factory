#!/usr/bin/env bash
# E4: stop one follower, send N orders, restart it, and time how long until its
# log reaches the leader's commit index. Prints milliseconds.
#
# Usage: scripts/recovery.sh CONF [N_ORDERS] [FOLLOWER_ID]
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
CONF="$1"; N="${2:-10000}"; FID="${3:-}"
CTL=("$ROOT/ctl" --config "$CONF")

leader="$("${CTL[@]}" leader)" || { echo "no leader" >&2; exit 1; }
if [[ -z "$FID" ]]; then
	FID="$(grep -v '^[[:space:]]*#' "$CONF" | awk -v l="$leader" 'NF>=3 && $1!=l {print $1; exit}')"
fi
[[ "$FID" == "$leader" ]] && { echo "follower $FID is the leader; pick another" >&2; exit 1; }

"$HERE/rf.sh" "$CONF" kill "$FID"
echo "stopped follower $FID; sending $N orders"
CLIENTS=16
"$ROOT/client" --config "$CONF" --clients "$CLIENTS" --orders $(( (N + CLIENTS - 1) / CLIENTS )) \
	--base "$(( 800000 + RANDOM * 16 ))" > /dev/null
"$HERE/rf.sh" "$CONF" start-one "$FID"
ms="$("${CTL[@]}" catchup --id "$FID" --timeout 60000)" || exit 1
echo "follower $FID caught up in $ms ms"
