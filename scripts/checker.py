#!/usr/bin/env python3
"""Offline safety checker for Raft Factory (goals G1 and G2).

Reads every server's applied.csv / events.csv and the clients' --log files,
then verifies:

  1. Apply order:     each server process applied indexes 1, 2, 3, ... with no gaps.
  2. Log matching:    every server applied the same entry at the same index
                      (across servers and across restarts).
  3. Exactly once:    replaying the agreed log, each order is built once; every
                      later copy is marked dup and returns the original robot.
  4. Confirmed = applied: every order a client saw confirmed is in the log at
                      the serial (log index) it was told, as the first copy.
                      Lookups of confirmed orders return the same robot.
  5. Election safety: at most one leader per term (G2).

Usage:
  scripts/checker.py --data /tmp/raftfactory [--clients results/c*.csv]
  scripts/checker.py --servers dir1 dir2 dir3 --clients c1.csv c2.csv
Exit code 0 = PASS, 1 = violations found.
"""
import argparse
import collections
import glob
import os
import sys

MAX_REPORT = 20
ENTRY_ORDER, ENTRY_LOOKUP = 1, 2
STATUS_OK, STATUS_NOT_FOUND = 0, 3


class Report:
    def __init__(self):
        self.violations = collections.defaultdict(list)
        self.warnings = []

    def fail(self, check, msg):
        self.violations[check].append(msg)

    def warn(self, msg):
        self.warnings.append(msg)


def load_applied(path):
    """Returns a list of segments (one per process start), each a list of rows."""
    segments, seg = [], None
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("index"):
                continue
            if line.startswith("#"):
                seg = []
                segments.append(seg)
                continue
            parts = line.split(",")
            if len(parts) != 8:
                continue  # torn final line after kill -9
            try:
                row = tuple(int(x) for x in parts)
            except ValueError:
                continue
            if seg is None:
                seg = []
                segments.append(seg)
            seg.append(row)
    return segments


def load_events(path):
    events = []
    if not os.path.exists(path):
        return events
    with open(path) as f:
        for line in f:
            parts = line.rstrip("\n").split(",", 5)
            if len(parts) < 5 or parts[0] == "wall_us":
                continue
            try:
                events.append((int(parts[0]), int(parts[2]), parts[3], int(parts[4])))
            except ValueError:
                continue
    return events


def load_client_logs(paths):
    rows = []
    for p in paths:
        with open(p) as f:
            for line in f:
                parts = line.strip().split(",")
                if len(parts) != 8 or parts[0] == "customer_id":
                    continue
                try:
                    rows.append({
                        "customer": int(parts[0]), "kind": parts[1], "order": int(parts[2]),
                        "status": int(parts[3]), "send_us": int(parts[4]),
                        "latency_us": int(parts[5]), "serial": int(parts[6]),
                    })
                except ValueError:
                    continue
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data", help="root dir holding one state dir per server")
    ap.add_argument("--servers", nargs="*", default=[], help="explicit server state dirs")
    ap.add_argument("--clients", nargs="*", default=[], help="client --log CSV files")
    args = ap.parse_args()

    dirs = list(args.servers)
    if args.data:
        dirs += sorted(d for d in glob.glob(os.path.join(args.data, "*"))
                       if os.path.exists(os.path.join(d, "applied.csv")))
    if not dirs:
        sys.exit("no server state dirs found (use --data or --servers)")

    rep = Report()
    canonical = {}   # index -> row (index,term,type,cust,order,rtype,serial,dup)
    where = {}       # index -> server dir that first reported it
    leaders = collections.defaultdict(set)
    n_segments = 0

    for d in dirs:
        name = os.path.basename(os.path.normpath(d))
        segments = load_applied(os.path.join(d, "applied.csv"))
        n_segments += len(segments)
        for si, seg in enumerate(segments):
            expect = 1
            for row in seg:
                idx = row[0]
                if idx != expect:
                    rep.fail("apply-order", f"server {name} run {si}: applied index {idx}, expected {expect}")
                expect = idx + 1
                prev = canonical.get(idx)
                if prev is None:
                    canonical[idx] = row
                    where[idx] = name
                elif prev != row:
                    rep.fail("log-matching",
                             f"index {idx}: server {where[idx]} applied {prev[1:]}, server {name} applied {row[1:]}")
        for wall, server, event, term in load_events(os.path.join(d, "events.csv")):
            if event == "leader":
                leaders[term].add(server)

    # Replay the agreed log with the dedup rules and compare.
    first = {}                       # (cust, order) -> index where the robot was built
    last_order = {}
    n_orders = 0
    max_index = max(canonical) if canonical else 0
    missing = [i for i in range(1, max_index + 1) if i not in canonical]
    if missing:
        rep.warn(f"{len(missing)} log indexes not logged by any server (e.g. {missing[:5]}); "
                 "replay skips them")
    for idx in sorted(canonical):
        _, term, typ, cust, order, rtype, serial, dup = canonical[idx]
        if typ != ENTRY_ORDER:
            continue
        n_orders += 1
        key = (cust, order)
        if cust not in last_order or order > last_order[cust]:
            if dup != 0 or serial != idx:
                rep.fail("exactly-once", f"index {idx}: first copy of order {key} logged dup={dup} serial={serial}")
            if key in first:
                rep.fail("exactly-once", f"order {key} built twice: at {first[key]} and {idx}")
            first[key] = idx
            last_order[cust] = order
        else:
            if dup != 1:
                rep.fail("exactly-once",
                         f"order {key} built again at index {idx} (first built at {first.get(key)})")
            elif key in first and serial != first[key]:
                rep.fail("exactly-once",
                         f"index {idx}: duplicate of {key} returned serial {serial}, expected {first[key]}")

    # Client confirmations.
    clients = load_client_logs(args.clients)
    n_confirmed = 0
    confirmed_keys = set()
    for r in sorted(clients, key=lambda r: r["send_us"]):
        key = (r["customer"], r["order"])
        if r["kind"] in ("order", "resend") and r["status"] == STATUS_OK:
            n_confirmed += 1
            confirmed_keys.add(key)
            s = r["serial"]
            row = canonical.get(s)
            if row is None:
                rep.fail("confirmed-applied", f"order {key} confirmed with serial {s}, but no server applied index {s}")
            elif row[2] != ENTRY_ORDER or (row[3], row[4]) != key:
                rep.fail("confirmed-applied", f"order {key} confirmed with serial {s}, but index {s} holds {row[2:6]}")
            elif first.get(key) != s:
                rep.fail("confirmed-applied", f"order {key} confirmed with serial {s}, but it was built at {first.get(key)}")
        elif r["kind"] == "lookup":
            if r["status"] == STATUS_OK and key in first and r["serial"] != first[key]:
                rep.fail("lookup", f"lookup of {key} returned serial {r['serial']}, built at {first[key]}")
            if r["status"] == STATUS_NOT_FOUND and key in confirmed_keys:
                rep.fail("lookup", f"lookup of confirmed order {key} returned NOT_FOUND")

    for term, who in sorted(leaders.items()):
        if len(who) > 1:
            rep.fail("one-leader-per-term", f"term {term} had leaders {sorted(who)}")

    # Summary.
    print(f"servers: {len(dirs)}  process runs: {n_segments}  log entries: {len(canonical)}  "
          f"orders in log: {n_orders}  distinct robots: {len(first)}")
    print(f"client operations: {len(clients)}  confirmed orders checked: {n_confirmed}  "
          f"terms with a leader: {len(leaders)}")
    for w in rep.warnings:
        print("WARN:", w)
    checks = ["apply-order", "log-matching", "exactly-once", "confirmed-applied", "lookup", "one-leader-per-term"]
    for c in checks:
        v = rep.violations.get(c, [])
        print(f"  {'PASS' if not v else 'FAIL'}  {c}" + (f"  ({len(v)} violations)" if v else ""))
        for m in v[:MAX_REPORT]:
            print("        ", m)
        if len(v) > MAX_REPORT:
            print(f"         ... {len(v) - MAX_REPORT} more")
    ok = not rep.violations
    print("RESULT:", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
