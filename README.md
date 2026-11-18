# Raft Factory

**A fault-tolerant Robot Factory with Raft-based primary-backup replication**

![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)
![Dependencies](https://img.shields.io/badge/dependencies-stdlib%20%2B%20POSIX%20sockets-lightgrey.svg)
![Status](https://img.shields.io/badge/status-in%20progress-yellow.svg)

| | |
|---|---|
| **Team** | Team 24: Tanishq Neela, Sidhartha Yadav Vadlakonda |
| **Language** | C++17, standard library and POSIX sockets only |
| **Platform** | Khoury Linux cluster |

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
- **Network:** Messages can be lost, delayed, or reordered, and the network can partition. *(Testing approach for partitions: TBD.)*
- **Clocks:** Not synchronized. Timeouts use each machine's local monotonic clock; correctness never depends on time.
- **Membership:** Fixed set of 3 or 5 servers, listed in a config file or on the command line. Clients know every server's address.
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

## Evaluation Plan

Six experiments cover every key function, each with a pass condition tied to a goal. Each configuration runs **3 times**; we report the mean and the spread.

| ID | Function | Experiment | Metrics |
|----|----------|------------|---------|
| E1 | Safety under crashes | 5 servers, 64 clients, 30 minutes; every 10–30 s `kill -9` a random server (at most 2 down at once) and restart it later. Repeat on 3 servers with at most 1 down. | Orders confirmed vs. applied on each server; log order across servers; leaders per term |
| E2 | Failover | Kill the leader 30 times, on 3 and 5 servers, under steady load | Client-observed outage: last confirm before the crash to first confirm after |
| E3 | Performance | 1, 4, 16, 64, 256 clients against: single server, Raft on 3, Raft on 5; batching on and off | Throughput (orders/s); median and 99th percentile latency |
| E4 | Recovery | Stop one follower, send 10,000 orders, restart it | Time until its log matches the leader's commit index |
| E5 | Partitions | *TBD* | Commits on each side; election of a new leader; old leader stepping down |
| E6 | Slow backup | Add 50 ms delay to one follower; compare majority commit with wait-for-all mode | Median and 99th percentile latency |

**How we measure:** Every server and client writes event logs with timestamps from its local clock. Latencies are measured on the client alone, so clock differences between machines do not affect them. After each run, the checker merges all logs and tests the invariants.

---

## Running on the Khoury Linux Cluster

We use **4 to 6 lab machines**: 3 or 5 for servers (one server per machine, so all replication crosses the real network), and the rest for client load generators and the test controller.

1. **Build**

   ```bash
   make    # compiles with g++ -std=c++17 -O2 -pthread
   ```

   If home directories are shared across machines, one build serves every host; otherwise copy the binaries with `scp`.

2. **Configure:** `servers.conf` lists each server ID with its host and port (above 50000). SSH keys let scripts reach every host from `login.khoury.northeastern.edu` without passwords.

3. **Launch:** `launch.sh` starts each server with `nohup`. Raft state and logs go to `/tmp/raftfactory/<id>/` on the local disk, so `fsync` measures a real disk and state survives process crashes.

4. **Load:** Each client machine runs the load generator with N closed-loop clients, logging every order's send and confirm times.

5. **Faults:** Kill and restart servers on a schedule over SSH.

6. **Clean up:** Remove processes and temporary state afterward, since the lab machines are shared.

7. **Collect and check:** Gather latency and throughput metrics and run the checker to evaluate correctness and performance.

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
