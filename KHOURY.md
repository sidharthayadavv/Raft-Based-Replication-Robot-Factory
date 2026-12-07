# Raft Factory on the Khoury Linux cluster

Step-by-step instructions to install, compile and run Raft Factory from scratch on the Khoury Linux lab machines. They also re-run every experiment in the final report on a real multi-machine cluster: one server per machine, started and crashed over ssh.

Everything below was tested on linux-075, -076, -080, -081 and -082. Those machines have `g++`, `make`, `bash` and Python 3.6. No other software or root access is needed.

Contents:

1. [What you need](#1-what-you-need)
2. [Copy the project](#2-copy-the-project)
3. [Log in to the controller machine](#3-log-in-to-the-controller-machine)
4. [Compile](#4-compile)
5. [Choose the server machines](#5-choose-the-server-machines)
6. [Set up password-less ssh](#6-set-up-password-less-ssh)
7. [Use your own state directories](#7-use-your-own-state-directories)
8. [Check ports and disk space](#8-check-ports-and-disk-space)
9. [Smoke test](#9-smoke-test)
10. [Re-run the whole evaluation](#10-re-run-the-whole-evaluation)
11. [Run one experiment at a time](#11-run-one-experiment-at-a-time)
12. [Look at results again](#12-look-at-results-again)
13. [Clean up](#13-clean-up)
14. [Troubleshooting](#14-troubleshooting)

---

## 1. What you need

- A Khoury account.
- **5 lab machines** (we used linux-075, linux-076, linux-080, linux-081, linux-082). One server runs on each.
  - The 3-server experiments use the first three machines in the config.
  - One of the five is also the **controller**: you log in there and run every command below. We used linux-082.
- About 5 minutes for the whole evaluation in the default profile.

Your Khoury home directory is the same on every lab machine. So you copy and compile the project once, and every machine sees the same files at the same path.

## 2. Copy the project

From your own computer, copy the project folder to your Khoury home directory. The target folder must not exist yet.

```bash
scp -r <project-folder> <user>@login.khoury.northeastern.edu:~/raft
```

## 3. Log in to the controller machine

```bash
ssh <user>@login.khoury.northeastern.edu
ssh linux-082
cd ~/raft
```

Use `tmux` so a dropped connection doesn't stop a run:

```bash
tmux new -s rf
```

- To detach and leave it running: press Ctrl-b, then d.
- To reattach later: log in to the **same** machine and run `tmux attach -t rf`.

## 4. Compile

```bash
make clean && make
./ctl now
```

**Expected:** `make` prints compiler lines and no `error`, then `./ctl now` prints a long number (the current time in microseconds).

- This builds `./server`, `./client` and `./ctl`.
- Always run `make clean` first if the folder was copied from another computer: binaries built on macOS do not run on Linux.
- If a script says `Permission denied`, run `chmod +x scripts/*.sh`.

## 5. Choose the server machines

Find the IP address of each machine. Hostnames also work in the configs.

```bash
for h in linux-075 linux-076 linux-080 linux-081 linux-082; do getent hosts $h.khoury.northeastern.edu; done
```

Edit the three config files. Each line is `<id> <host> <port>`:
- ids start at 1;
- the port must be above 50000;
- with one server per machine, every server can use the same port.

`conf/local5.conf` lists all five machines:

```
# id host port
1 <ip of linux-075> 50001
2 <ip of linux-076> 50001
3 <ip of linux-080> 50001
4 <ip of linux-081> 50001
5 <ip of linux-082> 50001
```

`conf/local3.conf` has the first three of those lines.

`conf/local1.conf` has one line: the single-server baseline used in E3. For example:

```
1 <ip of linux-082> 50001
```

The scripts reach every machine listed in these files over ssh, so they must be machines you can log in to.

## 6. Set up password-less ssh

The scripts start, crash and restart servers on the other machines with `ssh -o BatchMode=yes`, which never asks for a password. Set this up once:

```bash
scripts/setup_ssh.sh conf/local1.conf conf/local3.conf conf/local5.conf
```

What it does, and nothing else:
- creates a key used only by this project, `~/.ssh/id_raftfactory`, with no passphrase;
- appends that key to `~/.ssh/authorized_keys`, keeping existing entries and making a backup first;
- adds a marked block to `~/.ssh/config` telling ssh to use that key for these hosts;
- sets the permissions sshd requires.

It then tests every host once.

**Expected:**

```
ok    <ip> (this machine): logged in as linux-082.khoury.northeastern.edu, project found, binaries run
ok    <ip>: logged in as linux-075.khoury.northeastern.edu, project found, binaries run
...
SSH SETUP: PASS (5 of 5 hosts). scripts/rf.sh and scripts/e*.sh can now reach every server.
```

**If the first host fails,** the script stops after that one attempt, because repeated failed logins can be blocked automatically. Fix the reason it prints, then try again.

Other modes:
- `scripts/setup_ssh.sh --check` re-tests without changing anything.
- `scripts/setup_ssh.sh --remove` undoes the setup.
- Re-run the setup (without `--check`) if you change the hosts in the configs.

## 7. Use your own state directories

Each server keeps its state in `/tmp` on its own machine. `/tmp` is shared by all users, so use directories with your username in them:

```bash
echo 'export RF_DATA_ROOT=/tmp/raftfactory-$USER' >> ~/.bashrc
echo 'export RESULTS_ROOT=/tmp/rf-results-$USER' >> ~/.bashrc
source ~/.bashrc
echo $RF_DATA_ROOT $RESULTS_ROOT
```

**Expected:**

```
/tmp/raftfactory-<user> /tmp/rf-results-<user>
```

## 8. Check ports and disk space

```bash
for h in $(awk '!/^#/ && NF>=3 {print $2}' conf/local5.conf); do
  echo "== $h"
  ssh -o BatchMode=yes $h "ss -ltn | grep -q ':50001 ' && echo IN USE || echo free"
  ssh -o BatchMode=yes $h "df -h /tmp | tail -1"
done
```

**Expected:** `free` for every machine, and some GB available in `/tmp`.

If a port is `IN USE`, someone else is using it: pick another port above 50000 in all three config files.

## 9. Smoke test

Start the 5-server cluster, look at it, then remove it:

```bash
scripts/rf.sh conf/local5.conf start
./ctl --config conf/local5.conf status
scripts/rf.sh conf/local5.conf clean
```

**Expected:** five lines, exactly one `role=leader`, and none `role=down`:

```
id=1 role=leader term=1 leader=1 last=1 commit=1 applied=1 members=1,2,3,4,5 config=0 slow_ms=0 blocked=-
id=2 role=follower term=1 leader=1 last=1 commit=1 applied=1 members=1,2,3,4,5 config=0 slow_ms=0 blocked=-
...
```

## 10. Re-run the whole evaluation

One command runs every experiment in the report, one after another:

```bash
scripts/run_all.sh
```

For each experiment, it:
1. starts a fresh cluster on the machines in the configs;
2. runs the load and injects the faults (`kill -9` over ssh, partitions, slow follower, membership changes);
3. stops the servers and copies every server's state back to the controller;
4. runs the checker and prints a verdict.

It ends with a summary:

```
################ summary ################
e4   PASS       14 s   /tmp/rf-results-<user>/e4-3-<date>-<time>
e6   PASS       29 s   /tmp/rf-results-<user>/e6-3-<date>-<time>
em   PASS       28 s   /tmp/rf-results-<user>/membership-<date>-<time>
e2   PASS       49 s   /tmp/rf-results-<user>/e2-3-<date>-<time>
e5   PASS       61 s   /tmp/rf-results-<user>/e5-5-<date>-<time>
e1   PASS       58 s   /tmp/rf-results-<user>/e1-5-<date>-<time>
e3   PASS       39 s   /tmp/rf-results-<user>/e3-<date>-<time>
logs: /tmp/rf-results-<user>/run_all-<date>-<time>
ALL EXPERIMENTS: PASS
```

Variants:
- Only some experiments: `scripts/run_all.sh e1 e2`
- The plan's full lengths: `scripts/run_all.sh --full`. This takes over an hour, and E1 alone runs 30 minutes. Check free space in `/tmp` first.

## 11. Run one experiment at a time

Each script prints its progress, a verdict line and the time it took.

| Command | What it does | Lines to look for |
|---|---|---|
| `scripts/e1.sh` | 5 servers, 25 s of random `kill -9`s and restarts (at most 2 down), 16 clients | `client: ... failures=0 bad_replies=0`, six `PASS` checker lines, `E1 RESULT: PASS` |
| `scripts/e2.sh` | 3 servers, the leader killed 5 times | `trials=5 median_ms=... G3 (median < 1000 ms): PASS`, `E2 RESULT: PASS` |
| `scripts/e3.sh` | throughput and latency: single server, Raft on 3, Raft on 3 without batching; 1/16/64 clients | a table with 0 failures, `raft3 clients=64: ...x`, `E3 RESULT: PASS` |
| `scripts/e4.sh` | 3 servers: a follower misses 10,000 orders, then catches up (3 trials) | `trials=3 mean_ms=... max_ms=... G5 (< 5000 ms): PASS`, `E4 RESULT: PASS` |
| `scripts/e5.sh` | 5 servers: leader + 1 follower cut off from the majority, 3 trials | three trial lines ending in `ok`, `stepdown_no_quorum events: 3`, `E5 RESULT: PASS` |
| `scripts/e6.sh` | 3 servers: one follower 50 ms slow, majority commit vs wait-for-all | `majority: ... G7 (< +10%): PASS`, `wait-for-all: ... G7 (>= +50 ms): PASS`, `E6 RESULT: PASS` |
| `scripts/em.sh` | membership: grow 3→5, remove the leader, shrink to 3, under load | `membership steps ok: 4 of 4`, `MEMBERSHIP RESULT: PASS` |

Options:
- `scripts/e1.sh 3` or `scripts/e2.sh 5` sets the number of servers.
- `--full` runs the plan's full length.
- Individual values can be overridden, e.g. `D=10 scripts/e3.sh` (run `scripts/e3.sh --help` for the list).

## 12. Look at results again

Every run keeps its own directory, `$RESULTS_ROOT/<experiment>-<date>-<time>/`. It holds:
- the client log;
- the fault schedule;
- every server's state (`servers/<id>/`, including `events.csv` and `applied.csv`);
- the checker output.

To re-check without re-running:

```bash
X=$RESULTS_ROOT/e2-3-<date>-<time>
python3 scripts/checker.py --data $X/servers --clients $X/client.csv
python3 scripts/analyze.py failover --kills $X/kills.csv $X/client.csv
python3 scripts/analyze.py summary $X/client.csv
```

## 13. Clean up

The machines are shared, and `/tmp` is local to each machine. Copy what you want to keep to your home directory, then clean up:

```bash
cp -r $RESULTS_ROOT ~/raft-results
scripts/rf.sh conf/local5.conf clean      # only needed if a run was interrupted
rm -rf $RESULTS_ROOT
exit                                       # leaves tmux
```

## 14. Troubleshooting

| Symptom | Fix |
|---|---|
| `Permission denied` running a script | `chmod +x scripts/*.sh` |
| `Exec format error`, or `./ctl does not run here` | Binaries from another OS: `make clean && make` |
| ssh `Permission denied (publickey)` | Step 6. Also check `chmod 700 ~/.ssh` and `chmod 600 ~/.ssh/authorized_keys`. |
| `mkdir: cannot create directory '/tmp/raftfactory/1': Permission denied` | Another user owns that directory: step 7 |
| A server shows `role=down` | Read its log: `ssh <ip> tail $RF_DATA_ROOT/<id>/out.log`. `cannot listen on port` means the port is taken (step 8). |
| A run was interrupted (Ctrl-C, dropped connection) | `scripts/rf.sh conf/local5.conf clean` |
| `no leader after 10 s` | A majority of the servers didn't start: check `out.log` on each machine as above. |

For more on each program, flag and fault-injection command, see [GUIDE.md](GUIDE.md). For the design and the results, see [README.md](README.md) and the final report.
