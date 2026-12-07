# Raft Factory: Run and Test Guide

This guide shows how to build the replicated Robot Factory, run a cluster on one machine, send it load, inject faults, change membership, and check that nothing went wrong. All example output below comes from real runs on a laptop (macOS, localhost). Your numbers will differ.

Contents:

1. [Prerequisites](#1-prerequisites)
2. [Build](#2-build)
3. [Start a 3-server cluster](#3-start-a-3-server-cluster)
4. [Send load with the client](#4-send-load-with-the-client)
5. [Check correctness](#5-check-correctness)
6. [Fault tests](#6-fault-tests)
7. [Membership change](#7-membership-change)
8. [Stop and clean up](#8-stop-and-clean-up)
9. [Running on the Khoury cluster](#9-running-on-the-khoury-cluster)
10. [Troubleshooting](#10-troubleshooting)

---

## 1. Prerequisites

- A C++17 compiler (`g++` or `clang++`) and `make`
- `python3` (for `scripts/checker.py` and `scripts/analyze.py`; standard library only)
- `bash`
- For the cluster only: password-less `ssh` between the lab machines

All commands below are run from the project root.

## 2. Build

```bash
make            # builds ./server ./client ./ctl
make debug      # same, with -g -O0 (for gdb/lldb)
make clean      # remove binaries and object files
```

## 3. Start a 3-server cluster

`conf/local3.conf` describes three servers on `127.0.0.1`, ports 50001–50003:

```
# id host port
1 127.0.0.1 50001
2 127.0.0.1 50002
3 127.0.0.1 50003
```

Start them and look at the cluster:

```bash
scripts/rf.sh conf/local3.conf start
./ctl --config conf/local3.conf status
./ctl --config conf/local3.conf leader
```

Example `status` output:

```
id=1 role=follower term=1 leader=2 last=1 commit=1 applied=1 members=1,2,3 config=0 slow_ms=0 blocked=-
id=2 role=leader   term=1 leader=2 last=1 commit=1 applied=1 members=1,2,3 config=0 slow_ms=0 blocked=-
id=3 role=follower term=1 leader=2 last=1 commit=1 applied=1 members=1,2,3 config=0 slow_ms=0 blocked=-
```

What the fields mean:

| Field | Meaning |
|---|---|
| `role` | `leader`, `follower`, `candidate`, or `down` (not reachable) |
| `term` | current Raft term |
| `leader` | who this server thinks is leader (`-1` = unknown) |
| `last` / `commit` / `applied` | last log index, commit index, last applied index |
| `members` | current voting members |
| `config` | log index of the current config entry (`0` = the initial config) |
| `slow_ms`, `blocked` | injected faults (see §6) |

`last=1` right after startup is the leader's no-op entry.

Each server keeps its state in `/tmp/raftfactory/<id>/`:

| File | Contents |
|---|---|
| `log`, `meta` | Raft log and term/vote |
| `members` | initial voting members |
| `events.csv` | elections, commits, config changes |
| `applied.csv` | every applied entry (used by the checker) |
| `out.log` | stdout/stderr |
| `pid` | process id |

To run a single server by hand instead of using `rf.sh`:

```bash
./server --id 1 --config conf/local3.conf          # see ./server --help for all flags
```

## 4. Send load with the client

```bash
# 4 closed-loop clients, 2000 orders each, with a per-operation log for the checker
./client --config conf/local3.conf --clients 4 --orders 2000 --log /tmp/raftfactory/c1.csv
```

Example output:

```
141.624	59.375	20585.334	27540.816
ops=8000 failures=0 bad_replies=0 p50_us=133.0 p99_us=242.0 elapsed_s=0.290
```

The first line is the original factory's stats line: mean, min and max latency (µs), then throughput (ops/s). The second line adds counts and p50/p99. Anything other than `failures=0 bad_replies=0` needs a look.

Useful variations:

```bash
./client --config conf/local3.conf --clients 8 --duration 20 --log /tmp/c.csv   # run 20 s instead of a fixed count
./client --config conf/local3.conf --clients 4 --orders 1000 --type 1           # special robots (go through an expert)
./client --config conf/local3.conf --clients 4 --orders 1000 --lookup-pct 0.2   # 20% order-status lookups
./client --config conf/local3.conf --clients 4 --orders 1000 --resend-pct 0.1   # resend 10% of orders (tests dedup)
```

If you run more than one client process in the same run, give each one a different `--base` (first customer ID). Otherwise their orders collide.

## 5. Check correctness

Stop the servers so their logs are flushed, then run the checker over every server's state dir and the client logs:

```bash
scripts/rf.sh conf/local3.conf stop
python3 scripts/checker.py --data /tmp/raftfactory --clients /tmp/raftfactory/c1.csv
```

Example output:

```
servers: 3  process runs: 3  log entries: 8001  orders in log: 8000  distinct robots: 8000
client operations: 8000  confirmed orders checked: 8000  terms with a leader: 1
  PASS  apply-order
  PASS  log-matching
  PASS  exactly-once
  PASS  confirmed-applied
  PASS  lookup
  PASS  one-leader-per-term
RESULT: PASS
```

What each check verifies:

| Check | Meaning |
|---|---|
| `apply-order` | every server applied indexes 1, 2, 3, … with no gaps |
| `log-matching` | no two servers applied different entries at the same index |
| `exactly-once` | no order was built twice (dedup works) |
| `confirmed-applied` | every order a client saw confirmed is in the log |
| `lookup` | lookups returned the right robot |
| `one-leader-per-term` | never two leaders in the same term |

**Checking the checker.** A planted bug should make it fail:

```bash
scripts/rf.sh conf/local3.conf clean
RF_SERVER_ARGS="--planted-bug skip-dedup" scripts/rf.sh conf/local3.conf start
./client --config conf/local3.conf --clients 4 --orders 2000 --resend-pct 0.1 --log /tmp/raftfactory/bug.csv
scripts/rf.sh conf/local3.conf stop
python3 scripts/checker.py --data /tmp/raftfactory --clients /tmp/raftfactory/bug.csv   # expect FAIL exactly-once
```

Latency and throughput summary for any client log:

```bash
python3 scripts/analyze.py summary /tmp/raftfactory/c1.csv
```

## 6. Fault tests

Start each test from a clean cluster (`scripts/rf.sh CONF clean`, then `start`). Run a client with `--duration` and `--log` in a second terminal (or with `&`) so there is load during the fault. Finish with the checker from §5.

### 6.1 Crash and restart a server by hand

```bash
L=$(./ctl --config conf/local3.conf leader)
scripts/rf.sh conf/local3.conf kill $L          # kill -9 the leader
sleep 1; ./ctl --config conf/local3.conf status   # a new leader in a higher term
scripts/rf.sh conf/local3.conf start-one $L     # restart; it rejoins as a follower and catches up
```

### 6.2 Leader failover (experiment E2)

```bash
scripts/rf.sh conf/local3.conf clean; scripts/rf.sh conf/local3.conf start
./client --config conf/local3.conf --clients 4 --duration 22 --log /tmp/raftfactory/c.csv &
scripts/failover.sh conf/local3.conf 3 /tmp/kills.csv 3 3      # 3 trials: kill leader, wait 3 s, restart, wait 3 s
wait
scripts/rf.sh conf/local3.conf stop
python3 scripts/checker.py --data /tmp/raftfactory --clients /tmp/raftfactory/c.csv
python3 scripts/analyze.py failover --kills /tmp/kills.csv /tmp/raftfactory/c.csv
```

Example `analyze.py failover` output:

```
kill at 1796329835211155 (leader 1): outage 248.0 ms (starting +18.1 ms after the kill command)
kill at 1796329841260108 (leader 2): outage 307.2 ms (starting +18.9 ms after the kill command)
trials=2 median_ms=277.6 p90_ms=307.2 max_ms=307.2  G3 (median < 1000 ms): PASS
```

If a kill happens before the client has been running long enough, `analyze.py` skips it ("not enough confirms around it").

### 6.3 Random crashes (E1)

```bash
# 5 servers, 120 s, at most 2 down at once, a crash every 10–30 s
scripts/rf.sh conf/local5.conf clean; scripts/rf.sh conf/local5.conf start
./client --config conf/local5.conf --clients 16 --duration 130 --log /tmp/raftfactory/c.csv &
scripts/chaos.sh conf/local5.conf 120 2 10 30 /tmp/chaos.csv
wait; scripts/rf.sh conf/local5.conf stop
python3 scripts/checker.py --data /tmp/raftfactory --clients /tmp/raftfactory/c.csv
```

### 6.4 Network partition (E5)

```bash
scripts/partition.sh conf/local5.conf 10 /tmp/part.csv
```

This cuts the leader (plus one follower, on 5 servers) off from the rest, holds for 10 s, then heals. It prints `status` during and after.

What to expect:

- The minority leader steps down (`stepdown_no_quorum` in its `events.csv`).
- The majority elects a new leader and keeps committing.
- After healing, the old leader rejoins as a follower.

You can also inject partitions by hand:

```bash
./ctl --config conf/local3.conf block 2,3 --id 1   # server 1 drops traffic to/from 2 and 3
./ctl --config conf/local3.conf block 1 --id 2
./ctl --config conf/local3.conf block 1 --id 3
./ctl --config conf/local3.conf clear              # heal everything
```

### 6.5 Follower catch-up (E4)

```bash
scripts/recovery.sh conf/local3.conf 10000     # stop a follower, send 10k orders, restart it; prints catch-up ms
```

### 6.6 Slow backup (E6)

```bash
./ctl --config conf/local3.conf slow 50 --id 3       # server 3 delays every AppendEntries reply 50 ms
./client --config conf/local3.conf --clients 4 --duration 10 --log /tmp/slow_majority.csv
# compare with wait-for-all (restart the cluster with RF_SERVER_ARGS="--commit all")
./ctl --config conf/local3.conf clear
```

With majority commit, p50 should barely change. With `--commit all`, every commit waits for the slow server.

### 6.7 Baselines (E3)

```bash
RF_SERVER_ARGS="--max-batch 1" scripts/rf.sh conf/local3.conf start   # batching off
RF_SERVER_ARGS="--mode single"  scripts/rf.sh conf/local3.conf start   # unreplicated original factory
```

## 7. Membership change

Servers can be added and removed one at a time while the cluster is running. The config file works as an **address book**: it lists every server that may ever join. Use `conf/local5.conf` (servers 1–5), start only 1–3 as the cluster, and keep 4 and 5 as spares.

### 7.1 Walkthrough

**Step 1: start servers 1, 2, 3 as the initial members.**

```bash
scripts/rf.sh conf/local5.conf clean
RF_MEMBERS=1,2,3 scripts/rf.sh conf/local5.conf start
./ctl --config conf/local5.conf status
```

```
id=1 role=follower term=1 leader=2 last=1 commit=1 applied=1 members=1,2,3 config=0 slow_ms=0 blocked=-
id=2 role=leader term=1 leader=2 last=1 commit=1 applied=1 members=1,2,3 config=0 slow_ms=0 blocked=-
id=3 role=follower term=1 leader=2 last=1 commit=1 applied=1 members=1,2,3 config=0 slow_ms=0 blocked=-
id=4 role=down
id=5 role=down
```

**Step 2: put some data in the log.**

```bash
./client --config conf/local5.conf --clients 4 --orders 2000 --log /tmp/raftfactory/c1.csv
```

**Step 3: add servers 4 and 5.**

`join` starts a server as a non-member. It receives the log but never votes or campaigns. `ctl add` catches it up, then appends the config entry that makes it a voter.

```bash
scripts/rf.sh conf/local5.conf join 4
./ctl --config conf/local5.conf add 4
scripts/rf.sh conf/local5.conf join 5
./ctl --config conf/local5.conf add 5
```

```
ok added 4 index=8002 members=1,2,3,4
ok added 5 index=8003 members=1,2,3,4,5
```

Invalid requests are refused:

```bash
./ctl --config conf/local5.conf add 4
```

```
error server 4 is already a member
```

**Step 4: remove the leader.**

```bash
L=$(./ctl --config conf/local5.conf leader)      # 2 in this run
./ctl --config conf/local5.conf remove $L
sleep 0.5; ./ctl --config conf/local5.conf status
```

```
ok removed 2 index=8004 members=1,3,4,5
id=1 role=follower term=2 leader=4 ... members=1,3,4,5 config=8004
id=2 role=follower term=2 leader=4 ... members=1,3,4,5 config=8004
id=3 role=follower term=2 leader=4 ... members=1,3,4,5 config=8004
id=4 role=leader   term=2 leader=4 ... members=1,3,4,5 config=8004
id=5 role=follower term=2 leader=4 ... members=1,3,4,5 config=8004
```

The old leader committed its own removal, stepped down, and server 4 won the next election. Server 2 is still running but is no longer a member. It won't campaign, so you can stop it whenever you like (`scripts/rf.sh conf/local5.conf kill 2`).

**Step 5: see what happened in the old leader's event log.**

```bash
grep -E "config|catchup|stepdown_removed" /tmp/raftfactory/2/events.csv
```

```
...,2,config,0,index=0 members=1,2,3
...,2,catchup_start,1,server=4
...,2,catchup_round,1,server=4 round=1 index=8001 us=4266
...,2,config,1,index=8002 members=1,2,3,4
...,2,catchup_start,1,server=5
...,2,catchup_round,1,server=5 round=1 index=8002 us=3715
...,2,config,1,index=8003 members=1,2,3,4,5
...,2,config,1,index=8004 members=1,3,4,5
...,2,stepdown_removed,1,
```

Server 4 caught up 8001 entries in one round (4.3 ms) before it was allowed to vote.

**Step 6: verify.**

```bash
scripts/rf.sh conf/local5.conf stop
python3 scripts/checker.py --data /tmp/raftfactory --clients /tmp/raftfactory/c1.csv   # RESULT: PASS
```

### 7.2 Automated test under load

`scripts/membership.sh` does all of the above while clients run:

1. Start servers 1–3, add 4, add 5.
2. Remove the leader.
3. Remove one more follower.
4. Run the checker.

```bash
scripts/membership.sh conf/local5.conf 15 /tmp/membership.csv
```

Example output (trimmed):

```
1796329721686841,add 4,33ms,ok added 4 index=74848 members=1,2,3,4
1796329721724848,add 5,27ms,ok added 5 index=75416 members=1,2,3,4,5
1796329722768730,remove leader 1,5ms,ok removed 1 index=97448 members=2,3,4,5
new leader: 4
1796329722995677,remove follower 2,8ms,ok removed 2 index=97764 members=3,4,5
...
ops=435498 failures=0 bad_replies=0 p50_us=129.0 p99_us=231.0 elapsed_s=15.000
...
RESULT: PASS
```

It keeps its state in `/tmp/raftfactory-members` (override with `RF_DATA_ROOT`), so other runs aren't affected. The exit code is 0 only if every step printed `ok` and the checker passed.

### 7.3 Edge cases worth trying

Each case starts from a fresh cluster with members 1–4 and server 5 not running:

```bash
scripts/rf.sh conf/local5.conf clean
RF_MEMBERS=1,2,3 scripts/rf.sh conf/local5.conf start; sleep 1
scripts/rf.sh conf/local5.conf join 4; ./ctl --config conf/local5.conf add 4
```

For the third case, run `scripts/rf.sh conf/local5.conf join 5` and `./ctl --config conf/local5.conf add 5` first.

**Add a server that isn't running.** The catch-up times out and nothing is changed:

```bash
./ctl --config conf/local5.conf add 5 --timeout 1500
# error timeout: server 5 did not catch up (is it running, started with --join?)
```

**Partition the leader during a change.** The config entry can't commit, and it is thrown away after healing:

```bash
scripts/rf.sh conf/local5.conf join 5                         # 5 runs, so catch-up succeeds
L=$(./ctl --config conf/local5.conf leader)
OTHERS=$(for i in 1 2 3 4; do [ $i != $L ] && printf "$i,"; done); OTHERS=${OTHERS%,}
./ctl --config conf/local5.conf block $OTHERS --id $L        # leader can reach only 5
for i in ${OTHERS//,/ }; do ./ctl --config conf/local5.conf block $L --id $i; done
./ctl --config conf/local5.conf add 5 --timeout 500
# error timeout: config entry 3 not committed yet (it may still commit)
./ctl --config conf/local5.conf clear; sleep 1.5
./ctl --config conf/local5.conf status   # the old leader's config= goes back to the committed one
```

**Remove a server while it's cut off.** It never sees its removal and keeps campaigning, but the members ignore it while they have a live leader. The leader's term doesn't change:

```bash
for i in 1 2 3 4; do ./ctl --config conf/local5.conf block 5 --id $i; done
./ctl --config conf/local5.conf block 1,2,3,4 --id 5
./ctl --config conf/local5.conf remove 5
./ctl --config conf/local5.conf clear; sleep 2
./ctl --config conf/local5.conf status   # 5 is a candidate with a high term; the leader is unchanged
```

**Crash and restart during or after a change.** Each server rebuilds its config from its own log. A joined server remembers it joined from `<data>/members`, so restart it with `start-one` or `join`; both work.

### 7.4 Rules to remember

- **One change at a time.** A second `add` or `remove` while the first is still committing returns `error busy`.
- **Wait right after an election.** A new leader refuses changes until its first entry commits (`error retry`). `ctl` retries this case for you.
- **The initial members are fixed when a data dir is first created.** To start over with different `--members` or `RF_MEMBERS`, run `scripts/rf.sh CONF clean` first.
- **Ids must be 0–31.** Every server you add must be listed in the config file.
- **Without `RF_MEMBERS`, every server in the config file is a member**, as before. The existing experiments (`chaos.sh`, `partition.sh`, …) assume that. Don't mix them with a reduced membership.

## 8. Stop and clean up

```bash
scripts/rf.sh conf/local3.conf stop     # SIGTERM every server (flushes logs; state kept)
scripts/rf.sh conf/local3.conf clean    # stop, then delete every server's state dir
```

`stop` and `clean` only act on servers listed in the config file you pass. If you used `conf/local5.conf` for membership tests, clean with that file.

## 9. Running on the Khoury cluster

See **[KHOURY.md](KHOURY.md)** for complete step-by-step instructions. In short:

1. Copy the project to your Khoury home directory (shared by all lab machines) and run `make clean && make` on a lab machine.
2. Put one lab machine per line in `conf/local1.conf`, `conf/local3.conf` and `conf/local5.conf` (`<id> <ip> <port>`, port above 50000).
3. Set up and test password-less ssh: `scripts/setup_ssh.sh conf/local1.conf conf/local3.conf conf/local5.conf`.
4. Use per-user directories in the shared `/tmp`: `export RF_DATA_ROOT=/tmp/raftfactory-$USER RESULTS_ROOT=/tmp/rf-results-$USER`.
5. Run every experiment: `scripts/run_all.sh`, or one at a time with `scripts/e1.sh` … `scripts/e6.sh`, `scripts/em.sh`.

The by-hand commands in this guide work the same way on the cluster: use the edited config files, and replace `/tmp/raftfactory` with `$RF_DATA_ROOT`.

## 10. Troubleshooting

| Symptom | Fix |
|---|---|
| `./ctl: no such file or directory` | Run `make`. |
| `cannot listen on port` | A server from an earlier run is still up. Run `scripts/rf.sh CONF clean` with the same config file you started with, or `pkill -f './server --id'`. |
| `ctl leader` exits 1 | No leader yet. Wait a second. Make sure a majority of members is running. |
| Server exits right away | Read `/tmp/raftfactory/<id>/out.log`. |
| Checker warns that some log indexes were not logged | Servers flush `applied.csv` every ~100 ms, so `kill -9` can lose the last few rows. Finish runs with `stop` before checking. |
| `ctl add` says `did not catch up` | Start the server first with `scripts/rf.sh CONF join <id>`. |
| `ctl add` / `remove` says `error busy` | The previous change hasn't committed. Check that a majority of members is up. |
| Membership is wrong after changing `RF_MEMBERS` | Old state dirs keep their old initial members. Run `scripts/rf.sh CONF clean`. |
| Stale state from a previous experiment | `scripts/rf.sh CONF clean`, or `rm -rf /tmp/raftfactory*`. |
