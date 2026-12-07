#include <chrono>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>

#include <unistd.h>

#include "Common.h"
#include "Net.h"
#include "ServerThread.h"

RobotFactory::RobotFactory(Raft *raft, FactoryState *fsm, const ServerOptions &opts)
	: raft_(raft), fsm_(fsm), opts_(opts) {}

void RobotFactory::EngineerThread(int fd, int id) {
	(void)id;
	uint32_t type;
	std::string payload;
	while (NetRecvFrame(fd, &type, &payload)) {
		uint32_t out_type = 0;
		std::string out;
		if (!Dispatch(type, payload, &out_type, &out)) {
			break;
		}
		if (!NetSendFrame(fd, out_type, out)) {
			break;
		}
	}
	close(fd);
}

// Returns false to drop the connection (bad message, or blocked by the fault injector).
bool RobotFactory::Dispatch(uint32_t type, const std::string &payload,
		uint32_t *out_type, std::string *out) {
	switch (type) {
	case MSG_CLIENT_REQUEST: {
		ClientRequest req;
		if (!req.Decode(payload)) return false;
		*out = HandleClient(req).Encode();
		*out_type = MSG_CLIENT_REPLY;
		return true;
	}
	case MSG_VOTE_REQUEST: {
		VoteArgs a;
		if (!raft_ || !a.Decode(payload) || raft_->IsBlocked(a.candidate_id)) return false;
		VoteReply r;
		raft_->HandleRequestVote(a, &r);
		*out = r.Encode();
		*out_type = MSG_VOTE_REPLY;
		return true;
	}
	case MSG_APPEND_REQUEST: {
		AppendArgs a;
		if (!raft_ || !a.Decode(payload) || raft_->IsBlocked(a.leader_id)) return false;
		int slow = raft_->SlowMs();
		if (slow > 0) SleepMs(slow);	// fault injector: this server is a slow backup
		AppendReply r;
		raft_->HandleAppendEntries(a, &r);
		*out = r.Encode();
		*out_type = MSG_APPEND_REPLY;
		return true;
	}
	case MSG_ADMIN_REQUEST:
		*out = HandleAdmin(payload);
		*out_type = MSG_ADMIN_REPLY;
		return true;
	default:
		return false;
	}
}

ClientReply RobotFactory::HandleClient(const ClientRequest &req) {
	ClientReply rep;
	rep.leader_hint = opts_.id;
	if (req.kind != REQ_ORDER && req.kind != REQ_LOOKUP) {
		rep.status = STATUS_NOT_FOUND;
		return rep;
	}
	LogEntry e;
	e.type = (req.kind == REQ_ORDER) ? ENTRY_ORDER : ENTRY_LOOKUP;
	e.customer_id = req.customer_id;
	e.order_number = req.order_number;
	e.robot_type = req.robot_type;

	ApplyResult res;
	RobotInfo cached;
	if (opts_.single) {
		res = fsm_->ApplyNext(e);
	} else if (req.kind == REQ_ORDER &&
			fsm_->CachedOrder(req.customer_id, req.order_number, &cached)) {
		// Retry of an order that is already committed and applied.
		res.status = STATUS_OK;
		res.robot = cached;
		res.dup = true;
	} else {
		SubmitResult s = raft_->Submit(e);
		if (!s.accepted) {
			rep.status = STATUS_NOT_LEADER;
			rep.leader_hint = s.leader_hint;
			return rep;
		}
		if (s.future.wait_for(std::chrono::milliseconds(opts_.client_wait_ms)) !=
				std::future_status::ready) {
			rep.status = STATUS_RETRY;
			rep.leader_hint = raft_->LeaderHint();
			return rep;
		}
		res = s.future.get();
		if (res.status == STATUS_RETRY) {
			rep.status = STATUS_RETRY;
			rep.leader_hint = raft_->LeaderHint();
			return rep;
		}
	}

	// Special robots still go through an expert, as in the original factory.
	if (res.status == STATUS_OK && req.kind == REQ_ORDER && !res.dup &&
			res.robot.GetRobotType() == 1) {
		ExpertWork(res.robot);
	}
	rep.status = res.status;
	rep.robot = res.robot;
	return rep;
}

void RobotFactory::ExpertWork(RobotInfo robot) {
	std::promise<RobotInfo> prom;
	std::future<RobotInfo> fut = prom.get_future();
	std::unique_ptr<ExpertRequest> req(new ExpertRequest);
	req->robot = robot;
	req->prom = std::move(prom);
	{
		std::lock_guard<std::mutex> lk(erq_lock);
		erq.push(std::move(req));
	}
	erq_cv.notify_one();
	fut.get();
}

void RobotFactory::ExpertThread(int id) {
	(void)id;
	std::unique_lock<std::mutex> ul(erq_lock, std::defer_lock);
	while (true) {
		ul.lock();
		erq_cv.wait(ul, [this] { return !erq.empty(); });
		auto req = std::move(erq.front());
		erq.pop();
		ul.unlock();

		std::this_thread::sleep_for(std::chrono::microseconds(100));
		req->prom.set_value(req->robot);
	}
}

// Admin commands (sent by ctl):
//   status | block <id,id,...> | unblock | slow <ms> | clear
//   add <id> [timeout_ms] | remove <id> [timeout_ms]   (leader only; blocks until committed)
std::string RobotFactory::HandleAdmin(const std::string &cmd) {
	std::vector<std::string> w = Split(cmd, ' ');
	if (w.empty()) return "error empty command";
	if (!raft_) {
		if (w[0] == "status") {
			return "id=" + std::to_string(opts_.id) + " role=single term=0 leader=" +
				std::to_string(opts_.id) + " last=0 commit=0 applied=0";
		}
		return "error not available in single mode";
	}
	if (w[0] == "status") {
		return raft_->StatusString();
	}
	if (w[0] == "block" && w.size() >= 2) {
		std::set<int> ids;
		for (const auto &s : Split(w[1], ',')) ids.insert(atoi(s.c_str()));
		raft_->SetBlocked(ids);
		return "ok " + raft_->StatusString();
	}
	if (w[0] == "unblock") {
		raft_->SetBlocked(std::set<int>());
		return "ok " + raft_->StatusString();
	}
	if (w[0] == "slow" && w.size() >= 2) {
		raft_->SetSlowMs(atoi(w[1].c_str()));
		return "ok " + raft_->StatusString();
	}
	if ((w[0] == "add" || w[0] == "remove") && w.size() >= 2) {
		int timeout_ms = w.size() >= 3 ? atoi(w[2].c_str()) : 20000;
		return raft_->ChangeMembership(w[0] == "add" ? CONFIG_ADD : CONFIG_REMOVE,
				atoi(w[1].c_str()), timeout_ms);
	}
	if (w[0] == "clear") {
		raft_->SetBlocked(std::set<int>());
		raft_->SetSlowMs(0);
		return "ok " + raft_->StatusString();
	}
	return "error unknown command: " + cmd;
}
