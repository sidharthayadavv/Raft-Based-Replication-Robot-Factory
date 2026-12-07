#include "ClientStub.h"

#include <algorithm>

#include "Net.h"

ClientStub::ClientStub() {}

ClientStub::~ClientStub() { NetClose(fd_); }

void ClientStub::Init(const std::vector<ServerAddr> &servers, int start_index,
		int timeout_ms, int give_up_ms) {
	servers_ = servers;
	cur_ = servers_.empty() ? 0 : static_cast<size_t>(start_index) % servers_.size();
	timeout_ms_ = timeout_ms;
	give_up_ms_ = give_up_ms;
}

void ClientStub::Next() {
	NetClose(fd_);
	cur_ = (cur_ + 1) % servers_.size();
}

int ClientStub::IndexOf(int id) const {
	for (size_t i = 0; i < servers_.size(); i++) {
		if (servers_[i].id == id) return static_cast<int>(i);
	}
	return -1;
}

bool ClientStub::Call(const ClientRequest &req, ClientReply *reply, int *attempts) {
	const std::string payload = req.Encode();
	const int64_t deadline = NowMonoUs() + static_cast<int64_t>(give_up_ms_) * 1000;
	int misses = 0;
	*attempts = 0;
	while (NowMonoUs() < deadline) {
		(*attempts)++;
		if (fd_ < 0) {
			const ServerAddr &s = servers_[cur_];
			fd_ = NetConnect(s.host, s.port, 300);
			if (fd_ < 0) {
				Next();
				SleepMs(std::min(5 * ++misses, 50));
				continue;
			}
			NetSetTimeout(fd_, timeout_ms_);
		}
		uint32_t type = 0;
		std::string resp;
		if (!NetSendFrame(fd_, MSG_CLIENT_REQUEST, payload) ||
				!NetRecvFrame(fd_, &type, &resp) ||
				type != MSG_CLIENT_REPLY || !reply->Decode(resp)) {
			Next();
			SleepMs(std::min(5 * ++misses, 50));
			continue;
		}
		if (reply->status == STATUS_OK || reply->status == STATUS_NOT_FOUND) {
			return true;
		}
		int hint = IndexOf(reply->leader_hint);
		if (reply->status == STATUS_NOT_LEADER && hint >= 0 && static_cast<size_t>(hint) != cur_) {
			NetClose(fd_);
			cur_ = static_cast<size_t>(hint);	// redirect: go straight there
			continue;
		}
		// No leader known yet (election in progress) or the leader could not
		// commit in time: back off a little and try the next server.
		Next();
		SleepMs(std::min(5 * ++misses, 50));
	}
	return false;
}
