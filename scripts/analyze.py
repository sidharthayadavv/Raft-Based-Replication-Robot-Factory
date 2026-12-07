#!/usr/bin/env python3
"""Performance analysis for Raft Factory client logs (written by ./client --log).

  analyze.py summary  LOG...                      throughput, latency percentiles
  analyze.py failover --kills kills.csv LOG...    client-observed outage per leader kill (E2)
  analyze.py timeline [--bucket-ms 100] LOG...    confirmed ops per time bucket (CSV, for plots)

Latency is measured on the client alone, so clock skew between machines does
not affect it. Failover outage uses wall-clock times from the clients and the
kill script; run them on machines with NTP (the Khoury lab machines have it).
"""
import argparse
import bisect
import statistics
import sys


def load(paths):
    ops = []
    for p in paths:
        with open(p) as f:
            for line in f:
                parts = line.strip().split(",")
                if len(parts) != 8 or parts[0] == "customer_id":
                    continue
                try:
                    status, send, lat = int(parts[3]), int(parts[4]), int(parts[5])
                except ValueError:
                    continue
                ops.append((send, send + lat, lat, status, parts[1]))
    return ops


def pct(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    k = min(len(sorted_vals) - 1, int(round(p * (len(sorted_vals) - 1))))
    return sorted_vals[k]


def summary(args):
    ops = load(args.logs)
    ok = [o for o in ops if o[3] in (0, 3)]
    if not ok:
        sys.exit("no successful operations")
    lat = sorted(o[2] for o in ok)
    span = (max(o[1] for o in ok) - min(o[0] for o in ok)) / 1e6
    print(f"ops={len(ok)} failures={len(ops) - len(ok)} duration_s={span:.3f} "
          f"throughput_ops_s={len(ok) / span:.1f}")
    print(f"latency_us mean={statistics.mean(lat):.1f} p50={pct(lat, .5):.1f} "
          f"p90={pct(lat, .9):.1f} p99={pct(lat, .99):.1f} max={lat[-1]:.1f}")


def failover(args):
    ops = load(args.logs)
    confirms = sorted(o[1] for o in ops if o[3] == 0)
    kills = []
    with open(args.kills) as f:
        for line in f:
            parts = line.strip().split(",")
            if parts and parts[0].isdigit():
                kills.append((int(parts[0]), parts[1] if len(parts) > 1 else "?"))
    # The kill timestamp is taken just before the kill command runs, so the
    # outage is the largest gap between consecutive confirms in a window that
    # starts slightly before the kill.
    w = int(args.window_ms * 1000)
    outages = []
    for t, who in kills:
        lo = bisect.bisect_left(confirms, t - 100000)
        hi = bisect.bisect_right(confirms, t + w)
        if lo == 0 or hi >= len(confirms) or hi - lo < 2:
            print(f"kill at {t} (leader {who}): not enough confirms around it, skipped")
            continue
        gap, at = max((confirms[k + 1] - confirms[k], confirms[k]) for k in range(lo, hi))
        out_ms = gap / 1000.0
        outages.append(out_ms)
        print(f"kill at {t} (leader {who}): outage {out_ms:.1f} ms "
              f"(starting {(at - t) / 1000.0:+.1f} ms after the kill command)")
    if outages:
        s = sorted(outages)
        print(f"trials={len(s)} median_ms={statistics.median(s):.1f} p90_ms={pct(s, .9):.1f} "
              f"max_ms={s[-1]:.1f}  G3 (median < 1000 ms): {'PASS' if statistics.median(s) < 1000 else 'FAIL'}")


def timeline(args):
    ops = load(args.logs)
    confirms = sorted(o[1] for o in ops if o[3] == 0)
    if not confirms:
        sys.exit("no confirmed operations")
    b = args.bucket_ms * 1000
    start = confirms[0]
    counts = {}
    for c in confirms:
        k = (c - start) // b
        counts[k] = counts.get(k, 0) + 1
    print("t_ms,ops,ops_per_s")
    for k in range(0, max(counts) + 1):
        n = counts.get(k, 0)
        print(f"{k * args.bucket_ms},{n},{n * 1000.0 / args.bucket_ms:.1f}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd")
    sub.required = True
    p = sub.add_parser("summary"); p.add_argument("logs", nargs="+"); p.set_defaults(fn=summary)
    p = sub.add_parser("failover"); p.add_argument("--kills", required=True)
    p.add_argument("--window-ms", type=float, default=3000, help="search window after each kill")
    p.add_argument("logs", nargs="+")
    p.set_defaults(fn=failover)
    p = sub.add_parser("timeline"); p.add_argument("--bucket-ms", type=int, default=100)
    p.add_argument("logs", nargs="+"); p.set_defaults(fn=timeline)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
