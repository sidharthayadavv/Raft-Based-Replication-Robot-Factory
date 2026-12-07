#include "ServerRaft.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <thread>

#include <cstdio>
#include <fstream>

#include <unistd.h>

#include "Net.h"

static std::string JoinIds(const std::set<int> &ids) {
	std::string s;
	for (int id : ids) s += (s.empty() ? "" : ",") + std::to_string(id);
	return s.empty() ? "-" : s;
}

static int32_t IdsToMask(const std::set<int> &ids) {
	uint32_t m = 0;
	for (int id : ids) m |= 1u << id;
	return static_cast<int32_t>(m);
}

static std::set<int> MaskToIds(int32_t mask) {
	std::set<int> ids;
	uint32_t m = static_cast<uint32_t>(mask);
	for (int k = 0; k <= kMaxServerId; k++) {
		if (m & (1u << k)) ids.insert(k);
	}
	return ids;
}

const char *RoleName(Role r) {
	switch (r) {
	case ROLE_FOLLOWER: return "follower";
	case ROLE_CANDIDATE: return "candidate";
	case ROLE_LEADER: return "leader";
	}
	return "?";
}

Raft::Raft(const RaftOptions &opts, FactoryState *fsm, Metrics *metrics)
	: opts_(opts), fsm_(fsm), metrics_(metrics),
	  rng_(std::random_device{}() ^ static_cast<unsigned>(opts.id * 7919)) {
	for (const auto &s : opts_.servers) {
		if (s.id != opts_.id) {
			peer_index_[s.id] = peers_.size();
			peers_.push_back(s);
		}
	}
	size_t p = peers_.size();
	next_index_.assign(p, 1);
	match_index_.assign(p, 0);
	vote_sent_term_.assign(p, -1);
	retry_after_.assign(p, 0);
	last_sent_.assign(p, 0);
	last_ack_.assign(p, 0);
}

bool Raft::Start() {
	StorageState st;
	if (!storage_.Open(opts_.data_dir, opts_.fsync, &st)) {
		return false;
	}
	if (!LoadBootstrap()) {
		return false;
	}
	std::lock_guard<std::mutex> lk(mu_);
	term_ = st.term;
	voted_for_ = st.voted_for;
	log_.assign(1, LogEntry());
	log_.insert(log_.end(), st.entries.begin(), st.entries.end());
	durable_ = LastIndex();
	RecomputeConfigLocked();
	ResetElectionDeadlineLocked();
	metrics_->Event("start", term_, "last_index=" + std::to_string(LastIndex()) +
		" members=" + JoinIds(members_));

	std::thread(&Raft::TimerLoop, this).detach();
	std::thread(&Raft::SyncLoop, this).detach();
	std::thread(&Raft::ApplyLoop, this).detach();
	for (size_t i = 0; i < peers_.size(); i++) {
		std::thread(&Raft::PeerLoop, this, i).detach();
	}
	return true;
}

//------------------------------------------------------------------------------
// Client entry point
//------------------------------------------------------------------------------

SubmitResult Raft::Submit(const LogEntry &entry) {
	std::lock_guard<std::mutex> lk(mu_);
	SubmitResult r;
	if (role_ != ROLE_LEADER) {
		r.leader_hint = leader_id_;
		return r;
	}
	LogEntry e = entry;
	e.term = term_;
	int64_t idx = AppendLocked(e);
	Waiter w;
	w.term = term_;
	r.future = w.promise.get_future();
	waiters_.emplace(idx, std::move(w));
	r.accepted = true;
	r.leader_hint = opts_.id;
	cv_sync_.notify_one();
	cv_peers_.notify_all();
	return r;
}

int64_t Raft::AppendLocked(LogEntry e) {
	log_.push_back(e);
	int64_t idx = LastIndex();
	storage_.Write(idx, &log_[idx], 1);	// fsynced later by SyncLoop (group commit)
	if (e.type == ENTRY_CONFIG) {
		ApplyConfigEntryLocked(idx);
	}
	return idx;
}

//------------------------------------------------------------------------------
// Membership
//------------------------------------------------------------------------------

// The bootstrap member set lives in <data>/members ("members=1,2,3", or
// "members=" for a joining server). It is written once, on the first start, so
// every later restart sees the same initial config whatever flags it is given.
bool Raft::LoadBootstrap() {
	const std::string path = opts_.data_dir + "/members";
	std::ifstream in(path);
	std::string line;
	if (in && std::getline(in, line) && line.rfind("members=", 0) == 0) {
		bootstrap_.clear();
		for (const auto &s : Split(line.substr(8), ',')) bootstrap_.insert(atoi(s.c_str()));
		return true;
	}
	bootstrap_ = opts_.initial_members;
	const std::string tmp = path + ".tmp";
	FILE *f = fopen(tmp.c_str(), "w");
	if (!f) {
		perror(tmp.c_str());
		return false;
	}
	std::string ids = JoinIds(bootstrap_);
	fprintf(f, "members=%s\n", ids == "-" ? "" : ids.c_str());
	bool ok = fflush(f) == 0 && (!opts_.fsync || fsync(fileno(f)) == 0);
	ok = (fclose(f) == 0) && ok;
	if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
		perror(path.c_str());
		return false;
	}
	return true;
}

// log_[idx] was just appended and is a config entry: it takes effect now.
void Raft::ApplyConfigEntryLocked(int64_t idx) {
	prev_members_ = members_;
	members_ = MaskToIds(log_[idx].customer_id);
	config_index_ = idx;
	if (learner_ >= 0 && members_.count(learner_)) learner_ = -1;
	metrics_->Event("config", term_, "index=" + std::to_string(idx) +
		" members=" + JoinIds(members_));
	cv_peers_.notify_all();
}

// Rebuild the config from the log (on start, and after a truncation that
// removed the newest config entry).
void Raft::RecomputeConfigLocked() {
	int64_t last = 0, prev = 0;
	for (int64_t k = LastIndex(); k >= 1 && prev == 0; k--) {
		if (log_[k].type != ENTRY_CONFIG) continue;
		if (last == 0) last = k; else prev = k;
	}
	members_ = last ? MaskToIds(log_[last].customer_id) : bootstrap_;
	prev_members_ = prev ? MaskToIds(log_[prev].customer_id) : bootstrap_;
	config_index_ = last;
	metrics_->Event("config", term_, "index=" + std::to_string(last) +
		" members=" + JoinIds(members_));
	cv_peers_.notify_all();
}

// The leader talks to members, to the learner, and to a server whose removal
// has not committed yet (so that server sees the entry and stops campaigning).
bool Raft::ReplicateToLocked(size_t i) const {
	int id = peers_[i].id;
	return members_.count(id) || learner_ == id ||
		(config_index_ > commit_ && prev_members_.count(id));
}

// Replicates to the learner in rounds (thesis §4.2.1): each round waits until
// it has every entry the leader had when the round began. Once a round is
// shorter than an election timeout, the learner is close enough to vote
// without stalling commits.
std::string Raft::CatchUpLocked(std::unique_lock<std::mutex> &lk, int id, int64_t term,
		int64_t deadline) {
	const size_t i = peer_index_.at(id);
	learner_ = id;
	next_index_[i] = LastIndex() + 1;
	match_index_[i] = 0;
	last_sent_[i] = 0;
	retry_after_[i] = 0;
	last_ack_[i] = NowMonoUs();
	cv_peers_.notify_all();
	metrics_->Event("catchup_start", term_, "server=" + std::to_string(id));

	const int64_t round_limit = static_cast<int64_t>(opts_.election_min_ms) * 1000;
	for (int round = 1; round <= opts_.catchup_rounds; round++) {
		const int64_t target = LastIndex();
		const int64_t start = NowMonoUs();
		while (match_index_[i] < target) {
			if (role_ != ROLE_LEADER || term_ != term) {
				return "error lost leadership while catching up server " + std::to_string(id);
			}
			if (NowMonoUs() >= deadline) {
				return "error timeout: server " + std::to_string(id) +
					" did not catch up (is it running, started with --join?)";
			}
			cv_change_.wait_for(lk, std::chrono::milliseconds(5));
		}
		int64_t took = NowMonoUs() - start;
		metrics_->Event("catchup_round", term_, "server=" + std::to_string(id) +
			" round=" + std::to_string(round) + " index=" + std::to_string(target) +
			" us=" + std::to_string(took));
		if (took < round_limit) {
			return "";
		}
	}
	return "error server " + std::to_string(id) + " is too slow to catch up";
}

std::string Raft::ChangeMembership(int op, int id, int timeout_ms) {
	std::unique_lock<std::mutex> lk(mu_);
	const int64_t deadline = NowMonoUs() + static_cast<int64_t>(timeout_ms) * 1000;
	const std::string sid = std::to_string(id);
	if (role_ != ROLE_LEADER) {
		return "error not_leader leader=" + std::to_string(leader_id_);
	}
	if (changing_) {
		return "error busy: another membership change is in progress";
	}
	if (config_index_ > commit_) {
		return "error busy: config entry " + std::to_string(config_index_) +
			" is not committed yet";
	}
	// Single-server changes are only safe once this leader has committed an
	// entry of its own term (its no-op); otherwise two leaders of different
	// terms could each commit a change against different old configs.
	if (log_[commit_].term != term_) {
		return "error retry: leader has not committed an entry in its term yet";
	}
	std::set<int> next = members_;
	if (op == CONFIG_ADD) {
		if (members_.count(id)) return "error server " + sid + " is already a member";
		if (!peer_index_.count(id)) return "error server " + sid + " is not in the config file";
		if (id < 0 || id > kMaxServerId) return "error server ids must be 0.." +
			std::to_string(kMaxServerId);
		next.insert(id);
	} else if (op == CONFIG_REMOVE) {
		if (!members_.count(id)) return "error server " + sid + " is not a member";
		if (members_.size() == 1) return "error cannot remove the last member";
		next.erase(id);
	} else {
		return "error bad membership op";
	}

	changing_ = true;
	const int64_t term = term_;
	std::string err;
	if (op == CONFIG_ADD) {
		err = CatchUpLocked(lk, id, term, deadline);
	}
	if (err.empty() && (role_ != ROLE_LEADER || term_ != term)) {
		err = "error lost leadership";
	}
	int64_t idx = -1;
	if (err.empty()) {
		LogEntry e;
		e.term = term_;
		e.type = ENTRY_CONFIG;
		e.customer_id = IdsToMask(next);
		e.order_number = op;
		e.robot_type = id;
		idx = AppendLocked(e);	// members_ = next from here on
		cv_sync_.notify_one();
		cv_peers_.notify_all();
		while (true) {
			if (LastIndex() < idx || log_[idx].term != term) {
				err = "error config entry " + std::to_string(idx) +
					" was overwritten by a new leader";
				break;
			}
			if (commit_ >= idx) break;
			if (NowMonoUs() >= deadline) {
				err = "error timeout: config entry " + std::to_string(idx) +
					" not committed yet (it may still commit)";
				break;
			}
			cv_change_.wait_for(lk, std::chrono::milliseconds(5));
		}
	}
	if (learner_ == id) learner_ = -1;
	changing_ = false;
	if (!err.empty()) {
		metrics_->Event("config_change_failed", term_, err);
		return err;
	}
	return "ok " + std::string(op == CONFIG_ADD ? "added " : "removed ") + sid +
		" index=" + std::to_string(idx) + " members=" + JoinIds(next);
}

//------------------------------------------------------------------------------
// RPC handlers (follower side)
//------------------------------------------------------------------------------

void Raft::HandleRequestVote(const VoteArgs &a, VoteReply *reply) {
	std::lock_guard<std::mutex> lk(mu_);
	// While a leader is alive, ignore RequestVote entirely (do not even adopt
	// its term). Otherwise a removed server, which no longer gets heartbeats,
	// would keep forcing elections with ever higher terms (thesis §4.2.3).
	bool leader_alive = role_ == ROLE_LEADER ||
		(leader_id_ >= 0 && NowMonoUs() - last_leader_contact_ <
			static_cast<int64_t>(opts_.election_min_ms) * 1000);
	if (a.term > term_ && leader_alive) {
		reply->granted = 0;
		reply->term = term_;
		return;
	}
	if (a.term > term_) {
		StepDownLocked(a.term);
	}
	bool up_to_date = a.last_log_term > LastTerm() ||
		(a.last_log_term == LastTerm() && a.last_log_index >= LastIndex());
	reply->granted = 0;
	if (a.term == term_ && (voted_for_ == -1 || voted_for_ == a.candidate_id) && up_to_date) {
		if (voted_for_ != a.candidate_id) {
			voted_for_ = a.candidate_id;
			storage_.SaveMeta(term_, voted_for_);
		}
		reply->granted = 1;
		ResetElectionDeadlineLocked();
	}
	reply->term = term_;
}

void Raft::HandleAppendEntries(const AppendArgs &a, AppendReply *reply) {
	std::lock_guard<std::mutex> lk(mu_);
	reply->success = 0;
	reply->match_index = 0;
	reply->conflict_index = 0;
	if (a.term < term_) {
		reply->term = term_;
		return;
	}
	if (a.term > term_ || role_ != ROLE_FOLLOWER) {
		StepDownLocked(a.term);
	}
	reply->term = term_;
	if (leader_id_ != a.leader_id) {
		leader_id_ = a.leader_id;
	}
	last_leader_contact_ = NowMonoUs();
	ResetElectionDeadlineLocked();

	// Consistency check on the entry just before the new ones.
	if (a.prev_log_index > LastIndex()) {
		reply->conflict_index = LastIndex() + 1;
		return;
	}
	if (log_[a.prev_log_index].term != a.prev_log_term) {
		int64_t ct = log_[a.prev_log_index].term;
		int64_t k = a.prev_log_index;
		while (k > 1 && log_[k - 1].term == ct) k--;
		reply->conflict_index = std::max<int64_t>(k, 1);
		return;
	}

	// Append, deleting any conflicting suffix. Never truncate on a stale or
	// duplicate AppendEntries whose entries we already have.
	int64_t idx = a.prev_log_index + 1;
	int64_t first_new = -1;
	for (const auto &e : a.entries) {
		if (idx <= LastIndex()) {
			if (log_[idx].term != e.term) {
				log_.resize(idx);
				storage_.Truncate(idx - 1);
				if (durable_ > idx - 1) durable_ = idx - 1;
				if (config_index_ >= idx) {
					RecomputeConfigLocked();	// the newest config entry was dropped
				}
				log_.push_back(e);
				if (e.type == ENTRY_CONFIG) ApplyConfigEntryLocked(idx);
				if (first_new < 0) first_new = idx;
			}
		} else {
			log_.push_back(e);
			if (e.type == ENTRY_CONFIG) ApplyConfigEntryLocked(idx);
			if (first_new < 0) first_new = idx;
		}
		idx++;
	}
	if (first_new >= 0) {
		storage_.Write(first_new, &log_[first_new], LastIndex() - first_new + 1);
	}
	if (first_new >= 0 || durable_ < LastIndex()) {
		storage_.Sync();	// durable before we acknowledge
		durable_ = LastIndex();
	}

	int64_t match = a.prev_log_index + static_cast<int64_t>(a.entries.size());
	if (a.leader_commit > commit_) {
		int64_t c = std::min(a.leader_commit, match);
		if (c > commit_) {
			commit_ = c;
			cv_apply_.notify_one();
		}
	}
	reply->success = 1;
	reply->match_index = match;
}

//------------------------------------------------------------------------------
// Role transitions
//------------------------------------------------------------------------------

void Raft::ResetElectionDeadlineLocked() {
	std::uniform_int_distribution<int> d(opts_.election_min_ms, opts_.election_max_ms);
	election_deadline_ = NowMonoUs() + static_cast<int64_t>(d(rng_)) * 1000;
}

void Raft::StartElectionLocked() {
	term_++;
	voted_for_ = opts_.id;
	storage_.SaveMeta(term_, voted_for_);
	role_ = ROLE_CANDIDATE;
	leader_id_ = -1;
	votes_.clear();
	votes_.insert(opts_.id);
	metrics_->Event("candidate", term_);
	ResetElectionDeadlineLocked();
	if (static_cast<int>(votes_.size()) >= Majority()) {
		BecomeLeaderLocked();
	}
	cv_peers_.notify_all();
}

void Raft::BecomeLeaderLocked() {
	role_ = ROLE_LEADER;
	leader_id_ = opts_.id;
	int64_t now = NowMonoUs();
	leader_since_ = now;
	for (size_t i = 0; i < peers_.size(); i++) {
		next_index_[i] = LastIndex() + 1;
		match_index_[i] = 0;
		last_sent_[i] = 0;		// heartbeat right away
		last_ack_[i] = now;
		retry_after_[i] = 0;
	}
	metrics_->Event("leader", term_, "last_index=" + std::to_string(LastIndex()));
	// A no-op in the new term lets the leader commit entries from earlier
	// terms (a leader only counts its own term's entries toward commit).
	LogEntry noop;
	noop.term = term_;
	noop.type = ENTRY_NOOP;
	AppendLocked(noop);
	cv_sync_.notify_one();
	cv_peers_.notify_all();
}

void Raft::BecomeFollowerLocked() {
	role_ = ROLE_FOLLOWER;
	metrics_->Event("follower", term_);
	FailWaitersLocked();
	ResetElectionDeadlineLocked();
	cv_peers_.notify_all();
}

void Raft::StepDownLocked(int64_t new_term) {
	if (new_term > term_) {
		term_ = new_term;
		voted_for_ = -1;
		leader_id_ = -1;
		storage_.SaveMeta(term_, voted_for_);
		metrics_->Event("term", term_);
	}
	if (role_ != ROLE_FOLLOWER) {
		BecomeFollowerLocked();
	}
}

// Clients waiting on this (ex-)leader get RETRY. Their entries may still
// commit under the next leader; the dedup table makes the retry safe.
void Raft::FailWaitersLocked() {
	for (auto &kv : waiters_) {
		ApplyResult r;
		r.status = STATUS_RETRY;
		kv.second.promise.set_value(r);
	}
	waiters_.clear();
}

void Raft::AdvanceCommitLocked() {
	if (role_ != ROLE_LEADER) return;
	// Only voting members of the newest config count. A leader that is
	// removing itself does not count its own log.
	std::vector<int64_t> m;
	for (int id : members_) {
		if (id == opts_.id) {
			m.push_back(durable_);
		} else {
			auto it = peer_index_.find(id);
			m.push_back(it == peer_index_.end() ? 0 : match_index_[it->second]);
		}
	}
	if (m.empty()) return;
	std::sort(m.begin(), m.end(), std::greater<int64_t>());
	size_t need = opts_.wait_for_all ? m.size() : static_cast<size_t>(Majority());
	int64_t n = m[need - 1];
	if (n > commit_ && log_[n].term == term_) {
		commit_ = n;
		metrics_->Event("commit", term_, std::to_string(n));
		cv_apply_.notify_one();
		cv_change_.notify_all();
		if (!IsMemberLocked(opts_.id) && commit_ >= config_index_) {
			// Our own removal has committed: hand over to the remaining members.
			metrics_->Event("stepdown_removed", term_);
			leader_id_ = -1;
			BecomeFollowerLocked();
		}
	}
}

//------------------------------------------------------------------------------
// Background threads
//------------------------------------------------------------------------------

void Raft::TimerLoop() {
	while (true) {
		SleepMs(5);
		std::lock_guard<std::mutex> lk(mu_);
		int64_t now = NowMonoUs();
		if (role_ == ROLE_LEADER) {
			int64_t qt = static_cast<int64_t>(opts_.quorum_timeout_ms) * 1000;
			if (members_.size() > 1 && qt > 0 && now - leader_since_ > qt) {
				int alive = IsMemberLocked(opts_.id) ? 1 : 0;
				for (size_t i = 0; i < peers_.size(); i++) {
					if (IsMemberLocked(peers_[i].id) && now - last_ack_[i] < qt) alive++;
				}
				if (alive < Majority()) {
					metrics_->Event("stepdown_no_quorum", term_);
					leader_id_ = -1;
					BecomeFollowerLocked();
				}
			}
			continue;
		}
		if (!IsMemberLocked(opts_.id)) {
			// Not a voter (joining, or removed): never campaign, just follow.
			ResetElectionDeadlineLocked();
			continue;
		}
		if (now >= election_deadline_) {
			StartElectionLocked();
		}
	}
}

void Raft::SyncLoop() {
	std::unique_lock<std::mutex> lk(mu_);
	while (true) {
		cv_sync_.wait(lk, [this] { return role_ == ROLE_LEADER && LastIndex() > durable_; });
		int64_t target = LastIndex();
		int64_t term = term_;
		lk.unlock();
		storage_.Sync();	// one fsync covers every entry appended so far
		lk.lock();
		if (role_ == ROLE_LEADER && term_ == term) {
			durable_ = std::max(durable_, std::min(target, LastIndex()));
			AdvanceCommitLocked();
		}
	}
}

void Raft::ApplyLoop() {
	std::unique_lock<std::mutex> lk(mu_);
	while (true) {
		cv_apply_.wait(lk, [this] { return last_applied_ < commit_; });
		int64_t from = last_applied_ + 1;
		int64_t to = commit_;
		std::vector<LogEntry> batch(log_.begin() + from, log_.begin() + to + 1);
		std::vector<std::pair<int64_t, Waiter>> ws;
		auto it = waiters_.lower_bound(from);
		while (it != waiters_.end() && it->first <= to) {
			ws.emplace_back(it->first, std::move(it->second));
			it = waiters_.erase(it);
		}
		lk.unlock();

		std::vector<ApplyResult> results(batch.size());
		for (size_t k = 0; k < batch.size(); k++) {
			results[k] = fsm_->Apply(from + static_cast<int64_t>(k), batch[k]);
		}
		for (auto &w : ws) {
			size_t k = static_cast<size_t>(w.first - from);
			if (batch[k].term == w.second.term) {
				w.second.promise.set_value(results[k]);
			} else {
				ApplyResult r;
				r.status = STATUS_RETRY;
				w.second.promise.set_value(r);
			}
		}

		lk.lock();
		last_applied_ = to;
	}
}

bool Raft::Rpc(const ServerAddr &peer, int &fd, uint32_t type, const std::string &req,
		uint32_t reply_type, std::string *resp) {
	if (IsBlocked(peer.id)) {
		NetClose(fd);
		return false;
	}
	if (fd < 0) {
		fd = NetConnect(peer.host, peer.port, opts_.connect_timeout_ms);
		if (fd < 0) return false;
		NetSetTimeout(fd, opts_.rpc_timeout_ms);
	}
	uint32_t t = 0;
	if (!NetSendFrame(fd, type, req) || !NetRecvFrame(fd, &t, resp) || t != reply_type) {
		NetClose(fd);
		return false;
	}
	return true;
}

void Raft::PeerLoop(size_t i) {
	const ServerAddr peer = peers_[i];
	const int64_t hb = static_cast<int64_t>(opts_.heartbeat_ms) * 1000;
	int fd = -1;
	std::unique_lock<std::mutex> lk(mu_);
	while (true) {
		int64_t now = NowMonoUs();
		bool vote = role_ == ROLE_CANDIDATE && IsMemberLocked(peer.id) &&
			vote_sent_term_[i] != term_;
		bool append = role_ == ROLE_LEADER && ReplicateToLocked(i) &&
			(LastIndex() >= next_index_[i] || now - last_sent_[i] >= hb);
		if (now < retry_after_[i] || (!vote && !append)) {
			cv_peers_.wait_for(lk, std::chrono::milliseconds(5));
			continue;
		}

		if (vote) {
			VoteArgs a;
			a.term = term_;
			a.candidate_id = opts_.id;
			a.last_log_index = LastIndex();
			a.last_log_term = LastTerm();
			vote_sent_term_[i] = term_;
			lk.unlock();
			std::string resp;
			VoteReply r;
			bool ok = Rpc(peer, fd, MSG_VOTE_REQUEST, a.Encode(), MSG_VOTE_REPLY, &resp) &&
				r.Decode(resp);
			lk.lock();
			if (!ok) {
				if (vote_sent_term_[i] == a.term) vote_sent_term_[i] = -1;
				retry_after_[i] = NowMonoUs() + hb;
				continue;
			}
			if (r.term > term_) {
				StepDownLocked(r.term);
				continue;
			}
			if (role_ == ROLE_CANDIDATE && term_ == a.term && r.granted &&
					IsMemberLocked(peer.id)) {
				votes_.insert(peer.id);
				if (static_cast<int>(votes_.size()) >= Majority()) {
					BecomeLeaderLocked();
				}
			}
			continue;
		}

		// Leader: AppendEntries with up to max_batch entries (or a heartbeat).
		AppendArgs a;
		a.term = term_;
		a.leader_id = opts_.id;
		a.prev_log_index = next_index_[i] - 1;
		a.prev_log_term = log_[a.prev_log_index].term;
		a.leader_commit = commit_;
		int64_t last = std::min(LastIndex(), a.prev_log_index + opts_.max_batch);
		a.entries.assign(log_.begin() + a.prev_log_index + 1, log_.begin() + last + 1);
		last_sent_[i] = now;
		lk.unlock();
		std::string resp;
		AppendReply r;
		bool ok = Rpc(peer, fd, MSG_APPEND_REQUEST, a.Encode(), MSG_APPEND_REPLY, &resp) &&
			r.Decode(resp);
		lk.lock();
		if (!ok) {
			retry_after_[i] = NowMonoUs() + hb;
			continue;
		}
		last_ack_[i] = NowMonoUs();
		if (r.term > term_) {
			StepDownLocked(r.term);
			continue;
		}
		if (role_ != ROLE_LEADER || term_ != a.term) {
			continue;
		}
		if (r.success) {
			int64_t m = a.prev_log_index + static_cast<int64_t>(a.entries.size());
			if (m > match_index_[i]) match_index_[i] = m;
			next_index_[i] = match_index_[i] + 1;
			AdvanceCommitLocked();
			cv_change_.notify_all();	// learner catch-up progress
		} else {
			int64_t ni = std::min(r.conflict_index, LastIndex() + 1);
			if (ni >= next_index_[i]) ni = next_index_[i] - 1;
			next_index_[i] = std::max<int64_t>(ni, 1);
		}
	}
}

//------------------------------------------------------------------------------
// Status and fault injection
//------------------------------------------------------------------------------

int Raft::LeaderHint() {
	std::lock_guard<std::mutex> lk(mu_);
	return leader_id_;
}

std::string Raft::StatusString() {
	std::ostringstream ss;
	{
		std::lock_guard<std::mutex> lk(mu_);
		ss << "id=" << opts_.id << " role=" << RoleName(role_) << " term=" << term_
		   << " leader=" << leader_id_ << " last=" << LastIndex() << " commit=" << commit_
		   << " applied=" << last_applied_ << " members=" << JoinIds(members_)
		   << " config=" << config_index_;
		if (learner_ >= 0) ss << " learner=" << learner_;
	}
	std::lock_guard<std::mutex> fk(fault_mu_);
	ss << " slow_ms=" << slow_ms_ << " blocked=";
	if (blocked_.empty()) ss << "-";
	bool first = true;
	for (int b : blocked_) {
		ss << (first ? "" : ",") << b;
		first = false;
	}
	return ss.str();
}

bool Raft::IsBlocked(int peer_id) {
	std::lock_guard<std::mutex> lk(fault_mu_);
	return blocked_.count(peer_id) > 0;
}

void Raft::SetBlocked(const std::set<int> &peer_ids) {
	std::lock_guard<std::mutex> lk(fault_mu_);
	blocked_ = peer_ids;
}

int Raft::SlowMs() {
	std::lock_guard<std::mutex> lk(fault_mu_);
	return slow_ms_;
}

void Raft::SetSlowMs(int ms) {
	std::lock_guard<std::mutex> lk(fault_mu_);
	slow_ms_ = ms;
}
