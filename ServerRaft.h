#ifndef __SERVER_RAFT_H__
#define __SERVER_RAFT_H__

#include <condition_variable>
#include <cstdint>
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "Common.h"
#include "Messages.h"
#include "ServerFactory.h"
#include "ServerMetrics.h"
#include "ServerStorage.h"

enum Role { ROLE_FOLLOWER = 0, ROLE_CANDIDATE = 1, ROLE_LEADER = 2 };
const char *RoleName(Role r);

struct RaftOptions {
	int id = -1;
	std::vector<ServerAddr> servers;	// address book: every server that may ever be a member
	// Voting members before any config entry in the log. Only used the first
	// time a data dir is created; after that it is read back from <data>/members
	// so a restart cannot change it. Empty = joining server (waits to be added).
	std::set<int> initial_members;
	int catchup_rounds = 10;	// max replication rounds for a new server to catch up
	std::string data_dir;
	bool fsync = true;
	int election_min_ms = 150;
	int election_max_ms = 300;
	int heartbeat_ms = 50;
	int max_batch = 1024;		// entries per AppendEntries; 1 = batching off
	bool wait_for_all = false;	// commit only when every server stored it (classic primary-backup)
	int rpc_timeout_ms = 1000;
	int connect_timeout_ms = 100;
	int quorum_timeout_ms = 600;	// leader steps down if it cannot reach a majority this long
};

struct SubmitResult {
	bool accepted = false;
	int leader_hint = -1;
	std::future<ApplyResult> future;	// fulfilled once the entry commits and is applied
};

// Raft consensus: leader election, log replication, commit, and apply.
//
// Threads (all share mu_):
//   TimerLoop    election timeouts; leader step-down without a quorum
//   PeerLoop(i)  one per peer: RequestVote as candidate, AppendEntries as leader
//   SyncLoop     leader only: fsyncs its own log (group commit), then counts itself
//   ApplyLoop    applies committed entries to the FactoryState, wakes clients
//
// Membership changes (single-server changes, Ongaro's thesis §4):
//   - The config is a log entry (ENTRY_CONFIG). A server uses the newest config
//     in its log as soon as it appends it, committed or not; truncating that
//     entry reverts to the previous one.
//   - The leader allows one change at a time, and only after an entry from its
//     own term has committed (the fix for the single-server-change bug).
//   - A new server first catches up as a non-voting learner, in rounds, before
//     the config entry that makes it a voter is appended.
//   - A leader that removes itself keeps leading (without counting itself)
//     until the entry commits, then steps down.
//   - A server ignores RequestVote while it has heard from a live leader within
//     election_min_ms, so removed servers cannot disrupt the cluster.
// There is one PeerLoop per server in the address book; it only talks to a
// peer that is a member, the current learner, or being removed.
class Raft {
public:
	Raft(const RaftOptions &opts, FactoryState *fsm, Metrics *metrics);
	bool Start();

	// Leader: append the entry and return a future for its result.
	// Follower: returns accepted=false with the known leader as a hint.
	SubmitResult Submit(const LogEntry &entry);

	void HandleRequestVote(const VoteArgs &args, VoteReply *reply);
	void HandleAppendEntries(const AppendArgs &args, AppendReply *reply);

	// Leader only. Adds or removes one voting member (op = CONFIG_ADD/REMOVE)
	// and blocks until the config entry commits or timeout_ms passes.
	// Returns "ok ..." or "error ...".
	std::string ChangeMembership(int op, int server_id, int timeout_ms);

	int LeaderHint();
	std::string StatusString();

	// Fault injector (driven by admin commands from ctl).
	bool IsBlocked(int peer_id);
	void SetBlocked(const std::set<int> &peer_ids);
	int SlowMs();
	void SetSlowMs(int ms);

private:
	void TimerLoop();
	void PeerLoop(size_t i);
	void SyncLoop();
	void ApplyLoop();
	bool Rpc(const ServerAddr &peer, int &fd, uint32_t type, const std::string &req,
			uint32_t reply_type, std::string *resp);

	// All *Locked methods require mu_.
	int64_t LastIndex() const { return static_cast<int64_t>(log_.size()) - 1; }
	int64_t LastTerm() const { return log_.back().term; }
	int Majority() const { return static_cast<int>(members_.size()) / 2 + 1; }
	bool IsMemberLocked(int id) const { return members_.count(id) > 0; }
	bool ReplicateToLocked(size_t i) const;
	bool LoadBootstrap();
	void ApplyConfigEntryLocked(int64_t idx);
	void RecomputeConfigLocked();
	std::string CatchUpLocked(std::unique_lock<std::mutex> &lk, int id, int64_t term,
			int64_t deadline);
	int64_t AppendLocked(LogEntry e);
	void StartElectionLocked();
	void BecomeLeaderLocked();
	void BecomeFollowerLocked();
	void StepDownLocked(int64_t new_term);
	void AdvanceCommitLocked();
	void FailWaitersLocked();
	void ResetElectionDeadlineLocked();

	struct Waiter {
		int64_t term;
		std::promise<ApplyResult> promise;
	};

	RaftOptions opts_;
	FactoryState *fsm_;
	Metrics *metrics_;
	Storage storage_;
	std::vector<ServerAddr> peers_;		// address book minus this server
	std::map<int, size_t> peer_index_;	// server id -> index into peers_

	std::mutex mu_;
	std::condition_variable cv_peers_;
	std::condition_variable cv_apply_;
	std::condition_variable cv_sync_;
	std::condition_variable cv_change_;	// match/commit progress, for ChangeMembership

	// Membership.
	std::set<int> bootstrap_;		// members before the first config entry (persisted)
	std::set<int> members_;			// newest config in the log (voters)
	std::set<int> prev_members_;		// the config before that one
	int64_t config_index_ = 0;		// log index of members_ (0 = bootstrap)
	int learner_ = -1;			// server being caught up before it is added
	bool changing_ = false;			// a ChangeMembership call is running
	int64_t last_leader_contact_ = 0;	// last AppendEntries from a current leader

	// Persistent state (saved before replying to any RPC that changes it).
	int64_t term_ = 0;
	int32_t voted_for_ = -1;
	std::vector<LogEntry> log_;	// log_[0] is a sentinel with term 0

	// Volatile state.
	Role role_ = ROLE_FOLLOWER;
	int leader_id_ = -1;
	int64_t commit_ = 0;
	int64_t last_applied_ = 0;
	int64_t durable_ = 0;		// highest index fsynced on this server
	int64_t election_deadline_ = 0;
	int64_t leader_since_ = 0;
	std::set<int> votes_;
	std::map<int64_t, Waiter> waiters_;
	std::mt19937 rng_;

	// Leader state, one slot per peer.
	std::vector<int64_t> next_index_;
	std::vector<int64_t> match_index_;
	std::vector<int64_t> vote_sent_term_;
	std::vector<int64_t> retry_after_;
	std::vector<int64_t> last_sent_;
	std::vector<int64_t> last_ack_;

	// Fault injector state.
	std::mutex fault_mu_;
	std::set<int> blocked_;
	int slow_ms_ = 0;
};

#endif // #ifndef __SERVER_RAFT_H__
