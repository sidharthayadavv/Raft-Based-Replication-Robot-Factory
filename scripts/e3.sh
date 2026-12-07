#!/usr/bin/env bash
# E3: performance (G6). Throughput and latency for 1..256 clients against:
#   single   unreplicated factory (1 server, --mode single)
#   raft3    Raft on 3 servers          raft3nb  same, batching off (--max-batch 1)
#   raft5    Raft on 5 servers          raft5nb  same, batching off
# Each system gets a fresh cluster; each client count on it uses its own
# customer IDs, so no order from an earlier point counts as a duplicate.
#
# Usage: scripts/e3.sh [--full]
#   --full   every system, clients 1 4 16 64 256, 30 s per point
#            (default quick, about 60 s in all: single raft3 raft3nb,
#            clients 1 16 64, 3 s per point)
# Override: D=10 CLIENT_COUNTS="1 16 64" SYSTEMS="single raft3 raft3nb" scripts/e3.sh
#
# Writes summary.csv. PASS if every point has 0 failures. Also reports the
# batching gain (raft ops/s / no-batching ops/s); G6 targets at least 5x.
source "$(dirname "$0")/exp_lib.sh"
parse_args 3 "$@"

D="${D:-$(pick 3 30)}"
CLIENT_COUNTS="${CLIENT_COUNTS:-$(pick "1 16 64" "1 4 16 64 256")}"
SYSTEMS="${SYSTEMS:-$(pick "single raft3 raft3nb" "single raft3 raft5 raft3nb raft5nb")}"
new_outdir "e3"
S="$X/summary.csv"
echo "system,clients,ops,failures,ops_per_s,p50_us,p99_us" > "$S"
FAIL_RC=0

say "E3 ($(profile)): ${D}s per point, clients: $CLIENT_COUNTS, systems: $SYSTEMS"
printf "%-8s %7s %10s %12s %10s %10s\n" system clients failures ops_per_s p50_us p99_us
for sys in $SYSTEMS; do
	case "$sys" in
		single)  set_conf 1; args="--mode single" ;;
		raft3)   set_conf 3; args="" ;;
		raft5)   set_conf 5; args="" ;;
		raft3nb) set_conf 3; args="--max-batch 1" ;;
		raft5nb) set_conf 5; args="--max-batch 1" ;;
		*) die "unknown system $sys" ;;
	esac
	start_cluster "$C" "$args" > /dev/null
	base=300000
	for n in $CLIENT_COUNTS; do
		line="$("$ROOT/client" --config "$C" --clients "$n" --duration "$D" --base "$base" \
			--log "$X/$sys-$n.csv" | tail -1)"
		base=$(( base + 1000 ))
		ops="$(kv ops "$line")"; fails="$(kv failures "$line")"
		el="$(kv elapsed_s "$line")"; p50="$(kv p50_us "$line")"; p99="$(kv p99_us "$line")"
		tput="$(awk -v o="$ops" -v e="$el" 'BEGIN { printf "%.1f", (e > 0 ? o / e : 0) }')"
		[ "$fails" = 0 ] || FAIL_RC=1
		printf "%-8s %7s %10s %12s %10s %10s\n" "$sys" "$n" "$fails" "$tput" "$p50" "$p99"
		echo "$sys,$n,$ops,$fails,$tput,$p50,$p99" >> "$S"
	done
	clean_cluster "$C"
done

say "batching gain (ops/s with batching / without)"
awk -F, 'NR > 1 { t[$1 "," $2] = $5; n[$2] = 1 }
	END {
		for (c in n) {
			for (k = 3; k <= 5; k += 2) {
				a = t["raft" k "," c]; b = t["raft" k "nb," c]
				if (a != "" && b != "" && b > 0)
					printf "raft%d clients=%s: %.1fx%s\n", k, c, a / b, (a / b >= 5 ? "  (G6 target met)" : "  (G6 target 5x not met)")
			}
		}
	}' "$S" | sort -t= -k2,2n
echo "summary: $S"
verdict E3 "$FAIL_RC"
