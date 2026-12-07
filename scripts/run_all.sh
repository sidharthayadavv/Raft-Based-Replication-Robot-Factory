#!/usr/bin/env bash
# Re-runs the whole evaluation in the report, one experiment after another,
# on the servers listed in conf/local1.conf, conf/local3.conf, conf/local5.conf
# (one server per machine on the Khoury cluster), and prints a summary.
#
# Usage: scripts/run_all.sh [--full] [EXPERIMENT...]
#   (nothing)      run e4 e6 em e2 e5 e1 e3, about 5 minutes in all
#   --full         the plan's full lengths instead (E1 alone takes 30 min)
#   EXPERIMENT...  only these, e.g.  scripts/run_all.sh e1 e2
#
# Each experiment's full output is saved to $RESULTS_ROOT/run_all-<time>/<name>.log
# and its own results directory (servers' state, client logs, checker output)
# is under $RESULTS_ROOT as usual. Exit code 0 only if every experiment passed.
#
# Before the first run on a cluster: make, put the hosts in the configs, then
# scripts/setup_ssh.sh conf/local1.conf conf/local3.conf conf/local5.conf
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
cd "$ROOT" || exit 1

FULL=""
LIST=""
for a in "$@"; do
	case "$a" in
		--full) FULL="--full" ;;
		-h|--help) awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0 ;;
		e1|e2|e3|e4|e5|e6|em) LIST="$LIST $a" ;;
		*) echo "unknown argument: $a (try $0 --help)" >&2; exit 1 ;;
	esac
done
[ -n "$LIST" ] || LIST="e4 e6 em e2 e5 e1 e3"	# shortest first

"$ROOT/ctl" now > /dev/null 2>&1 || { echo "ERROR: ./ctl does not run here: run 'make clean && make'" >&2; exit 1; }
RESULTS_ROOT="${RESULTS_ROOT:-/tmp/rf-results}"
export RESULTS_ROOT
OUT="$RESULTS_ROOT/run_all-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT" || exit 1

STOPPED=0
trap 'STOPPED=1' INT TERM
SUMMARY=""
ALL_OK=1
for e in $LIST; do
	echo
	echo "################ $e ################"
	"$HERE/$e.sh" $FULL 2>&1 | tee "$OUT/$e.log"
	rc=${PIPESTATUS[0]}
	verdict="$(grep -E '^[A-Z0-9]+ RESULT: (PASS|FAIL)$' "$OUT/$e.log" | tail -1 | awk '{ print $NF }')"
	[ -n "$verdict" ] || verdict="FAIL (no verdict, exit $rc)"
	[ "$rc" = 0 ] || ALL_OK=0
	t="$(grep -E '^time: ' "$OUT/$e.log" | tail -1 | awk '{ print $2 }')"
	res="$(grep -E '^results: ' "$OUT/$e.log" | tail -1 | awk '{ print $2 }')"
	SUMMARY="$SUMMARY$(printf '%-4s %-6s %6s s   %s' "$e" "$verdict" "${t:--}" "$res")
"
	if [ "$STOPPED" = 1 ]; then echo "interrupted: not starting the remaining experiments"; ALL_OK=0; break; fi
done

echo
echo "################ summary ################"
printf '%s' "$SUMMARY" | tee "$OUT/summary.txt"
echo "logs: $OUT"
if [ "$ALL_OK" = 1 ]; then echo "ALL EXPERIMENTS: PASS"; exit 0; fi
echo "ALL EXPERIMENTS: FAIL (see the logs above)"
exit 1
