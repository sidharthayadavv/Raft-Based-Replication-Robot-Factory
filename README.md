# Raft Factory

**A fault-tolerant Robot Factory with Raft-based primary-backup replication**

![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)
![Dependencies](https://img.shields.io/badge/dependencies-stdlib%20%2B%20POSIX%20sockets-lightgrey.svg)
![Status](https://img.shields.io/badge/status-feature%20complete-green.svg)

| | |
|---|---|
| **Team** | Team 24: Tanishq Neela, Sidhartha Yadav Vadlakonda |
| **Language** | C++17, standard library and POSIX sockets only |
| **Platform** | Khoury Linux cluster |
| **Install and run on Khoury** | [KHOURY.md](KHOURY.md): compile from scratch and re-run every experiment with one command |

---

## Table of Contents

- [Overview](#overview)
- [Goals](#goals)
- [Design](#design)
  - [Assumptions](#assumptions)
  - [Architecture](#architecture)
  - [Modules](#modules)
  - [Order Flow](#order-flow)
  - [Key Protocol Rules](#key-protocol-rules)
- [Implementation Status](#implementation-status)
- [Quick Start (one machine)](#quick-start-one-machine)
- [Tools Reference](#tools-reference)
- [Evaluation Plan](#evaluation-plan)
- [Running on the Khoury Linux Cluster](#running-on-the-khoury-linux-cluster)
- [Timeline](#timeline)
- [Team Responsibilities](#team-responsibilities)

---

## Overview

The Robot Factory is a multithreaded C++ server. Clients send robot orders over TCP through RPC stubs, and a worker thread pool builds and records them.

The original single-server factory has no tolerance for crash-stop failures: a crash can lose orders, and clients must be manually pointed at another server afterward.

**Raft Factory** replicates the factory across **3 or 5 servers** using Raft:

- The elected **leader** acts as the **primary**. It accepts orders, replicates them to the **followers** (backups), and confirms an order only after a **majority** has stored it.
- If the leader crashes, the remaining servers **elect a new leader automatically**.
- Clients **retry without creating duplicate robots**.

We measure correctness under crashes and partitions, failover time, recovery time, and the performance cost of replication against the existing single-server factory.

---

## Goals

Each goal has a measurable target and an experiment that tests it (see [Evaluation Plan](#evaluation-plan)). Performance targets are initial estimates and may be tuned after the first cluster runs.

| ID | Goal | Target | Tested by |
|----|------|--------|-----------|
| G1 | No lost or duplicated orders | Every order confirmed to a client is applied exactly once, at the same log position, on every server, while a minority of servers crash or are partitioned | E1, E5 |
| G2 | At most one leader per term | No term ever has two leaders, across all runs | E1, E5 |
| G3 | Automatic failover | After the leader crashes, clients resume placing orders within **1 s** (median), on 3- and 5-server clusters | E2 |
| G4 | Fault tolerance | 3 servers keep serving with 1 crashed; 5 servers keep serving with 2 crashed | E1, E2 |
| G5 | Fast recovery | A restarted server catches up on **10,000** missed orders within **5 s** | E4 |
| G6 | Known cost of replication | Throughput and latency reported against the single-server factory for 1 to 256 clients; batching raises throughput **at least 5x** over one entry per round | E3 |
| G7 | Majority commit tolerates a slow backup | With one backup delayed by 50 ms, median order latency rises **under 10%**, while wait-for-all (classic primary-backup) mode rises by **at least 50 ms** | E6 |

---

## Design

### Assumptions

- **Failures:** Servers crash and may restart (crash-recovery). State needed for safety is saved to local disk before replying. No Byzantine behavior: servers and clients follow the protocol.
- **Network:** Messages can be lost, delayed, or reordered, and the network can partition. Partitions are injected in software: each server can be told to drop all traffic to and from chosen peers (`ctl block`).
- **Clocks:** Not synchronized. Timeouts use each machine's local monotonic clock; correctness never depends on time.
- **Membership:** The config file is an address book of every server that may ever join (up to 32, ids 0–31). The voting members start as all of them, or the set given with `--members`, and can change at runtime one server at a time (`ctl add` / `ctl remove`). Clients know every address in the config file.
- **Workload:** Robot orders and order-status lookups, as in the existing Robot Factory; 1 to 256 closed-loop clients on 1 to 3 client machines. Lookups also go through the log, so reads are always up to date.
- **Determinism:** Applying an order gives the same result on every server (no randomness or clock reads in the factory logic).

### Architecture

Every server runs the same modules; whichever server wins the election acts as leader. The diagram below shows a 3-server cluster.

```mermaid
flowchart LR
    Clients["Clients (CLI)<br/>1–256 load generators"]
    TC["Test controller<br/>kill -9, faults, checker"]

    subgraph S1["Server 1: leader (primary)"]
        RH["Request handler + worker pool<br/><i>existing Robot Factory code</i>"]
        RC["Raft core<br/>election, replication, commit"]
        FS["Factory state<br/>orders + dedup table"]
        LS["Log storage<br/>term, vote, log; fsync"]
        PR["Peer RPC + fault injector<br/>TCP, marshalling, drop / delay / cut"]
        ML["Metrics logger<br/>CSV event log from every module"]

        RH <--> RC
        RC --> FS
        RC <--> LS
        RC <--> PR
    end

    S2["Server 2: follower<br/>backup, same modules"]
    S3["Server 3: follower<br/>backup, same modules"]

    Clients <-->|"send orders, get replies"| RH
    TC --> PR
    PR -->|"AppendEntries, RequestVote"| S2
    PR -->|"AppendEntries, RequestVote"| S3
```

### Modules

| Module | Responsibility | New or reused |
|--------|----------------|---------------|
| **Client (CLI)** | Sends orders tagged with a client ID and sequence number; follows "not leader, try server X" redirects; retries the same request after a timeout. A load-generator mode runs N clients and logs each order's send and confirm times. | Extended |
| **Request handler + worker pool** | Accepts client connections. A worker submits each order to Raft and waits on a future that is fulfilled once the entry commits and is applied. Followers answer with a redirect. | Extended |
| **Raft core** | Roles (follower, candidate, leader) and terms; leader election with randomized timeouts; log replication with AppendEntries; commit index; heartbeats every 50 ms. | New |
| **Log storage** | Saves current term and vote, and appends log entries to a file with `fsync` before replying to any RPC. Rebuilds state from disk on restart. | New |
| **Factory state** | Applies committed orders in log order. Keeps a dedup table (client ID → last sequence number and reply) so a retried order is never built twice. | Extended |
| **Peer RPC + fault injector** | Server-to-server RPCs over TCP using the existing marshalling. Drops, delays, or blocks messages to chosen peers on an admin command. | Extended |
| **Metrics logger** | One CSV line per event: role change, term, append, commit, apply, client confirm. | New |
| **Test tools** | Scripts that launch, crash, and restart servers; an offline checker that verifies G1 and G2 from all servers' logs and the clients' confirm logs. | New |

### Order Flow

An order is confirmed only after a majority has stored it.

```mermaid
sequenceDiagram
    participant C as Client
    participant L as Leader
    participant F1 as Follower 1
    participant F2 as Follower 2

    C->>L: 1. order(client ID, seq)
    Note over L: 2. append to log, fsync
    L->>F1: 3. AppendEntries
    L->>F2: 3. AppendEntries
    F1-->>L: 4. ack (after fsync)
    Note over L: 5. majority → commit, apply
    L-->>C: 6. reply: robot built
```

> With 3 servers, the leader plus one follower is a majority, so a slow or crashed Follower 2 does not delay the reply.

### Key Protocol Rules

- **Election:** A follower that hears nothing for a random **150–300 ms** becomes a candidate, increments the term, and requests votes. A server votes once per term, and only for a candidate whose log is at least as up to date as its own.
- **Commit:** An entry is committed once a majority stores it. A leader only counts entries from its own term toward commit, as the Raft paper requires.
- **Batching:** The leader sends all pending entries in one AppendEntries and syncs them with one `fsync`, so one disk write covers many orders.
- **Baseline modes:** One flag runs the server unreplicated (the original factory); another switches commit to **wait-for-all**, which behaves like classic primary-backup. These are used for comparison in E3 and E6.

---

## Implementation Status

All planned features, plus runtime membership change, are implemented. Every experiment (E1–E6 and the membership test) passes on a 5-machine Khoury cluster; see [Results on the Khoury cluster](#results-on-the-khoury-cluster).

| Timeline step | Status | Where |
|---|---|---|
| 1. Design, refactor RPCs, run as several servers from one config | Done | `Messages.*`, `Net.*`, `Common.*`, `conf/`, `servers.conf` |
| 2. Leader election + heartbeats | Done | `ServerRaft.cpp` (`TimerLoop`, `PeerLoop`, `HandleRequestVote`) |
| 3. Log replication, commit, client redirect + retry | Done | `ServerRaft.cpp` (`HandleAppendEntries`, `AdvanceCommitLocked`), `ClientStub.cpp` |
| 4. Persistence, recovery, dedup table | Done | `ServerStorage.*`, `ServerFactory.*` |
| 5. Fault injector, scripts, checker | Done | `ctl`, `scripts/` |
| Batching, wait-for-all and unreplicated baseline modes | Done | `--max-batch`, `--commit all`, `--mode single` |
| Metrics logger | Done | `ServerMetrics.*` (`events.csv`, `applied.csv`), client `--log` |
| Membership change (single-server add/remove) | Done (Dec 3) | `ServerRaft.cpp` (`ChangeMembership`, `CatchUpLocked`, `RecomputeConfigLocked`), `ctl add/remove`, `scripts/membership.sh` |

### Code layout

| File | Module |
|---|---|
| `ServerMain.cpp` | Flags, startup, accept loop |
| `ServerThread.*` | Request handler + worker pool (engineer thread per connection, expert threads); dispatches client, peer and admin messages; fault-injector hooks |
| `ServerRaft.*` | Raft core: roles, terms, elections, AppendEntries, commit, apply, leader step-down without quorum, membership changes |
| `ServerStorage.*` | Term/vote (atomic rename) and checksummed fixed-size log records, `fsync` before acknowledging |
| `ServerFactory.*` | Deterministic factory state machine + dedup table |
| `ServerMetrics.*` | CSV event logs |
| `Client*.cpp` | Cluster-aware stub (redirects, retries), closed-loop load generator, per-operation log |
| `CtlMain.cpp` | `ctl` admin tool: status, leader, fault injection, catch-up timing |
| `Messages.*`, `Net.*`, `Common.*` | Wire format, framed TCP, config and flag parsing |
| `scripts/` | One command per experiment: `e1.sh`–`e6.sh`, `em.sh` (membership), `run_all.sh` (all of them), with shared helpers in `exp_lib.sh`. Building blocks: `rf.sh` (launch/kill/restart, local or SSH), `chaos.sh` (E1), `failover.sh` (E2), `recovery.sh` (E4), `partition.sh` (E5), `membership.sh`. Analysis: `checker.py`, `analyze.py`. Cluster setup: `setup_ssh.sh` |
| `KHOURY.md` | Install, compile and re-run the evaluation on the Khoury cluster |

### Implementation notes

- **Wire format:** every TCP message is a frame `[type u32][length u32][payload]`, big-endian. Clients, peers and `ctl` all connect to the same server port; the message type decides how it is handled.
- **Robot serial numbers:** a robot's `engineer_id` is now its serial number, the log index where the order was applied. It is the same on every replica, so a retried order gets the identical reply from any leader. (Thread IDs would differ between servers.)
- **No-op on election:** a new leader appends a no-op entry so it can commit entries left over from earlier terms.
- **Group commit:** the leader writes entries as they arrive and a sync thread `fsync`s whatever has accumulated; followers `fsync` each AppendEntries batch once before replying.
- **Lookups** go through the log (`ENTRY_LOOKUP`), so they always see every confirmed order.
- **Leader step-down:** a leader that has not heard from a majority for 600 ms steps down, so a partitioned leader stops accepting orders.
- **Membership change** (single-server changes, Ongaro's thesis §4):
  - A config is an `ENTRY_CONFIG` log entry holding the full member set as a bitmask, so the 28-byte log record format is unchanged. A server uses the newest config in its log as soon as it appends it, and goes back to the previous config if that entry is truncated.
  - The leader allows one change at a time, and only after an entry from its own term has committed. This is the fix for the known single-server-change bug.
  - A new server (`--join`) first catches up as a non-voting learner, in rounds, until a round takes less than `election-min`. Only then is the config entry that makes it a voter appended.
  - Only members count toward commit, votes and the step-down quorum. A leader that removes itself keeps leading without counting itself until the entry commits, then steps down (`stepdown_removed`).
  - A server ignores RequestVote while it has heard from a live leader within `election-min`, so a removed server cannot disrupt the cluster.
  - The initial member set is saved in `<data>/members` on first start and never changes on restart.
- **Known limitations:** no log compaction/snapshots (a restarted server replays its whole log); no PreVote, so a server rejoining after a partition with a higher term forces one extra election; one AppendEntries in flight per peer (no pipelining). A server removed while it was cut off from the leader never learns it was removed. It keeps campaigning, harmlessly, until it is stopped or added back.

### Results on the Khoury cluster

5 lab machines, one server per machine, default (about 1 minute) profile of each script. The final report has the full output and discussion.

| Experiment | Result | Goal |
|---|---|---|
| E1: random `kill -9` of up to 2 of 5 servers, 16 clients | 2 runs, 1,089,473 orders, 0 client failures, checker PASS | G1, G2, G4 met |
| E2: leader killed 5 times (3 servers) | median outage 234.6 ms (max 283.1 ms), 0 failures, checker PASS | G3 met (< 1 s) |
| E3: single vs Raft (3) vs Raft without batching, 1/16/64 clients | batching 7.1× at 16 clients, 14.2× at 64; Raft at 64 clients: 33.6k ops/s vs 97.2k unreplicated | G6 met (≥ 5×) |
| E4: follower misses 10,000 orders, restarts | caught up in at most 67.9 ms (mean 49.5 ms) | G5 met (< 5 s) |
| E5: leader + 1 follower partitioned from 5, 3 trials | only majority-side leaders, 3 step-downs, 0 failures, checker PASS | G1, G2 met |
| E6: one follower 50 ms slow | majority p50 −2.4%; wait-for-all p50 +100.5 ms | G7 met |
| Membership: 3→5→3 and remove the leader, under load | 4/4 changes in 8–24 ms, 0 failures, checker PASS | (extra) |

Re-run all of them with `scripts/run_all.sh` (see [KHOURY.md](KHOURY.md)).

The checker itself was validated with a planted bug: `--planted-bug skip-dedup` with clients resending 10% of orders makes it fail with 73 duplicate builds flagged.

---

## Quick Start (one machine)

```bash
make                                              # builds ./server ./client ./ctl

scripts/rf.sh conf/local3.conf start              # 3 servers on 127.0.0.1:50001-50003
./ctl --config conf/local3.conf status            # who is leader?

./client --config conf/local3.conf --clients 8 --orders 1000 --log /tmp/c.csv

scripts/rf.sh conf/local3.conf kill 1             # crash server 1 (kill -9)
scripts/rf.sh conf/local3.conf start-one 1        # restart it; it recovers from disk

python3 scripts/checker.py --data /tmp/raftfactory --clients /tmp/c.csv
scripts/rf.sh conf/local3.conf clean              # stop everything, delete state
```

The original commands still work and run the unreplicated factory: `./server <port> <# experts>` and `./client <ip> <port> <# customers> <# orders> <robot type>`.

---

## Tools Reference

**`./server`**: `--id N --config FILE` plus:

| Flag | Default | Meaning |
|---|---|---|
| `--mode raft\|single` | `raft` | `single` = unreplicated baseline (no log, no fsync) |
| `--commit majority\|all` | `majority` | `all` = wait-for-all (classic primary-backup) |
| `--max-batch N` | 1024 | entries per AppendEntries; `1` = batching off |
| `--data DIR` | `/tmp/raftfactory/<id>` | log, meta, `events.csv`, `applied.csv`, `pid`, `out.log` |
| `--fsync 0\|1` | 1 | sync before acknowledging |
| `--election-min/--election-max MS` | 150 / 300 | election timeout range |
| `--heartbeat MS` | 50 | |
| `--quorum-timeout MS` | 600 | leader steps down without a majority |
| `--client-wait MS` | 2000 | wait for commit before replying RETRY |
| `--experts N` | 4 | expert threads |
| `--members 1,2,3` | every server in FILE | initial voting members (read only when the data dir is new) |
| `--join` | off | start as a non-member and wait for `ctl add <id>` |
| `--planted-bug skip-dedup` | off | deliberately broken dedup, to test the checker |

**`./client`**: `--config FILE --clients N` and `--orders M` or `--duration S`; `--type 0|1`, `--log FILE`, `--base B` (first customer ID; **give each client process in a run a different base**), `--timeout MS` (per attempt, default 1000), `--lookup-pct P`, `--resend-pct P`. Prints the original stats line (mean, min, max latency in µs, throughput) plus p50/p99.

**`./ctl --config FILE`**: `status`, `leader`, `block <ids> --id N`, `unblock --id N`, `slow <ms> --id N`, `clear [--id N]`, `catchup --id N`, `add <id> [--timeout MS]`, `remove <id> [--timeout MS]` (sent to the leader; waits for the config entry to commit), `now`. `status` also shows `members=` and `config=` (the log index of the current config).

**`scripts/rf.sh CONF`**: `start`, `start-one ID`, `join ID`, `kill ID`, `restart ID`, `stop`, `clean`, `status`, `leader`. Extra server flags go in `RF_SERVER_ARGS`, e.g. `RF_SERVER_ARGS="--commit all" scripts/rf.sh servers.conf start`. `RF_MEMBERS=1,2,3 scripts/rf.sh conf/local5.conf start` starts only 1–3 as the cluster. Then `scripts/rf.sh conf/local5.conf join 4 && ./ctl --config conf/local5.conf add 4` adds server 4.

**Experiments:** the one-command scripts `scripts/e1.sh` … `e6.sh`, `em.sh` and `scripts/run_all.sh` do all of this for you (see [KHOURY.md](KHOURY.md)). The building blocks they use, for running a step by hand:

| Exp | Command (run a load generator with `--log` alongside) | Analysis |
|---|---|---|
| E1 | `scripts/chaos.sh servers.conf 1800 2 10 30 e1.csv` | `scripts/checker.py --data … --clients …` (collect each server's state dir first) |
| E2 | `scripts/failover.sh servers.conf 30 kills.csv` | `scripts/analyze.py failover --kills kills.csv client.csv` |
| E3 | client sweep over `--clients 1 4 16 64 256`, with `RF_SERVER_ARGS` `""`, `"--max-batch 1"`, `"--mode single"` | `scripts/analyze.py summary client.csv` |
| E4 | `scripts/recovery.sh servers.conf 10000` | prints catch-up ms |
| E5 | `scripts/partition.sh servers.conf 10 part.csv` | `events.csv` (`stepdown_no_quorum`, `leader`), checker |
| Membership | `scripts/membership.sh conf/local5.conf 20` (grow 3→5, remove the leader, shrink to 3, under load) | runs the checker itself |
| E6 | `ctl slow 50 --id <follower>`, majority vs `RF_SERVER_ARGS="--commit all"` | `scripts/analyze.py summary` |

---

## Evaluation Plan

Six experiments cover every key function, each with a pass condition tied to a goal. Each configuration runs **3 times**; we report the mean and the spread.

| ID | Function | Experiment | Metrics |
|----|----------|------------|---------|
| E1 | Safety under crashes | 5 servers, 64 clients, 30 minutes; every 10–30 s `kill -9` a random server (at most 2 down at once) and restart it later. Repeat on 3 servers with at most 1 down. | Orders confirmed vs. applied on each server; log order across servers; leaders per term |
| E2 | Failover | Kill the leader 30 times, on 3 and 5 servers, under steady load | Client-observed outage: last confirm before the crash to first confirm after |
| E3 | Performance | 1, 4, 16, 64, 256 clients against: single server, Raft on 3, Raft on 5; batching on and off | Throughput (orders/s); median and 99th percentile latency |
| E4 | Recovery | Stop one follower, send 10,000 orders, restart it | Time until its log matches the leader's commit index |
| E5 | Partitions | Under load, isolate the leader (plus one follower on 5 servers) from the majority for 10 s with `ctl block`, then heal; 10 trials | Commits on each side; election of a new leader; old leader stepping down |
| E6 | Slow backup | Add 50 ms delay to one follower; compare majority commit with wait-for-all mode | Median and 99th percentile latency |

**How we measure:** Every server and client writes event logs with timestamps from its local clock. Latencies are measured on the client alone, so clock differences between machines do not affect them. After each run, the checker merges all logs and tests the invariants.

---

## Running on the Khoury Linux Cluster

**Full step-by-step instructions are in [KHOURY.md](KHOURY.md).** In short, on one lab machine (the controller), from the project directory:

```bash
make clean && make                                   # compile (home dirs are shared: once is enough)
# put one lab machine per line in conf/local1.conf, conf/local3.conf, conf/local5.conf: <id> <ip> <port>
scripts/setup_ssh.sh conf/local1.conf conf/local3.conf conf/local5.conf   # password-less ssh, tested
export RF_DATA_ROOT=/tmp/raftfactory-$USER RESULTS_ROOT=/tmp/rf-results-$USER
scripts/run_all.sh                                   # every experiment, about 5 minutes; ends with ALL EXPERIMENTS: PASS
```

Each experiment script starts the servers on their machines over ssh, injects its faults, copies every server's state back to the controller, runs the checker, and prints a PASS/FAIL verdict. Server state lives in `$RF_DATA_ROOT/<id>/` on each machine's local disk, so `fsync` measures a real disk.

---

## Timeline

Leader election comes first because everything else depends on it. All features are done by **Nov 29**, leaving the final week for experiments and a buffer before the **Dec 8** presentation.

```mermaid
gantt
    title Raft Factory Timeline
    dateFormat  YYYY-MM-DD
    axisFormat  %b %d

    section Build
    Design, Raft study, refactor RPCs     :a1, 2026-11-12, 2026-11-15
    Leader election + heartbeats          :a2, 2026-11-16, 2026-11-21
    Stable leader on cluster              :milestone, m1, 2026-11-21, 0d
    Log replication, commit, redirect     :a3, 2026-11-19, 2026-11-26
    Persistence, recovery, dedup table    :a4, 2026-11-23, 2026-11-28
    Fault injector, scripts, checker      :a5, 2026-11-23, 2026-11-28
    Feature complete                      :milestone, m2, 2026-11-29, 0d

    section Evaluate
    Experiments E1 to E6                  :b1, 2026-11-30, 2026-12-04
    Graphs, report, slides                :b2, 2026-12-03, 2026-12-07
    Project presentation                  :milestone, m3, 2026-12-08, 0d
```

### Steps and Exit Criteria

1. **Design and refactor:** Study the Raft paper; define RPC message formats; let the existing factory run as several servers from one config file.
2. **Leader election:** One stable leader on 3 machines; killing it produces a new leader in a higher term.
3. **Log replication:** Orders replicate and commit on a majority; followers redirect clients; clients retry.
4. **Persistence and dedup:** A server killed and restarted keeps its term, vote, and log; retried orders are applied once.
5. **Fault injector, scripts, checker:** The controller can crash servers and inject faults; the checker flags a deliberately planted bug. *(Fault injection may be done mostly by hand at first, with scripting added where time allows.)*
6. **Experiments E1 to E6:** All run 3 times each on the cluster.
7. **Report and slides:** Results mapped back to goals G1 to G7.

---

## Team Responsibilities

The work divides into three ownership areas:

- **Election and replication**
- **Persistence, factory state, dedup, and client retry**
- **Fault injector, scripts, checker, and analysis**

Both team members run experiments together in the final week.
