#ifndef __CLIENT_STUB_H__
#define __CLIENT_STUB_H__

#include <string>
#include <vector>

#include "Common.h"
#include "Messages.h"

// Cluster-aware RPC stub. Sends a request to the server it believes is the
// leader; follows "not leader, try X" redirects; on a timeout or broken
// connection tries the next server. Retries always resend the SAME request
// (same customer ID and order number), so the dedup table keeps them safe.
class ClientStub {
public:
	ClientStub();
	~ClientStub();
	void Init(const std::vector<ServerAddr> &servers, int start_index,
			int timeout_ms, int give_up_ms);
	// True on OK / NOT_FOUND. False if no server answered within give_up_ms.
	bool Call(const ClientRequest &req, ClientReply *reply, int *attempts);
private:
	void Next();
	int IndexOf(int id) const;

	std::vector<ServerAddr> servers_;
	size_t cur_ = 0;
	int fd_ = -1;
	int timeout_ms_ = 1000;
	int give_up_ms_ = 30000;
};

#endif // end of #ifndef __CLIENT_STUB_H__
