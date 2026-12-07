#!/usr/bin/env bash
# EM: membership change under load (wraps scripts/membership.sh).
# Starts servers 1,2,3 as the cluster, then join + add 4, join + add 5, removes
# the leader, removes one more follower, all while clients run. Then collects
# every server's state (works across machines) and runs the checker.
#
# Usage: scripts/em.sh [--full]
#   --full   30 s of load (default quick: 15 s). Needs the 5-server config.
# Override: LOAD=20 scripts/em.sh
#
# PASS if all four membership steps print "ok", the client has 0 failures and
# the checker passes.
source "$(dirname "$0")/exp_lib.sh"
parse_args 5 "$@"
[ "$N" = 5 ] || die "the membership test needs the 5-server config"
set_conf 5

LOAD="${LOAD:-$(pick 15 30)}"
export RF_DATA_ROOT="${RF_DATA_ROOT:-/tmp/raftfactory-members}"
mkdir -p "$RF_DATA_ROOT"	# the client log goes here on this machine
new_outdir "membership"
CUR_CONF="$C"

say "membership ($(profile)): $C, ${LOAD}s of load, state in $RF_DATA_ROOT"
# membership.sh runs its own checker on this machine's disk only; skip its
# output from there on and run the checker on the collected state instead.
"$HERE/membership.sh" "$C" "$LOAD" "$X/steps.csv" 2>&1 | tee "$X/membership.txt" |
	awk '/^--- checker/ { skip = 1 } !skip'

STEPS_OK="$(grep -c ',ok ' "$X/steps.csv")"
echo "membership steps ok: $STEPS_OK of 4"
STEPS_RC=0
[ "$STEPS_OK" = 4 ] || STEPS_RC=1
cp "$RF_DATA_ROOT/client.csv" "$RF_DATA_ROOT/client.out" "$X/" 2>/dev/null
CLIENT_RC=1
grep -q 'failures=0 bad_replies=0' "$X/client.out" 2>/dev/null && CLIENT_RC=0

finish "$C" "$X/client.csv"
verdict MEMBERSHIP "$STEPS_RC" "$CLIENT_RC" "$CHECK_RC"
