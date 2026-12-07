#ifndef __CLIENT_THREAD_H__
#define __CLIENT_THREAD_H__

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "ClientStub.h"
#include "ClientTimer.h"
#include "Common.h"

struct ClientConfig {
	std::vector<ServerAddr> servers;
	int num_orders = 1000;		// per client; -1 = unlimited (use duration)
	double duration_s = 0;		// 0 = no time limit
	int robot_type = 0;
	int base_id = 0;		// customer IDs are base_id + thread index
	int timeout_ms = 1000;		// per attempt
	int give_up_ms = 30000;		// per request
	double lookup_pct = 0;		// fraction of operations that are lookups
	double resend_pct = 0;		// fraction of orders deliberately sent twice (lost-reply test)
};

// One CSV line per operation (shared by all threads of a process):
// customer_id,kind,order_number,status,send_wall_us,latency_us,serial,attempts
class ClientLog {
public:
	bool Open(const std::string &path);
	void Record(int customer_id, const char *kind, int order_number, int status,
			int64_t send_wall_us, int64_t latency_us, int serial, int attempts);
	void Close();
private:
	std::mutex mu_;
	FILE *f_ = nullptr;
};

class ClientThreadClass {
	int customer_id;
	ClientStub stub;
	ClientTimer timer;
	std::vector<float> latencies_us;
	int failures = 0;
	int bad_replies = 0;

	void DoOne(const ClientRequest &req, const char *kind, ClientLog *log);
public:
	ClientThreadClass();
	void ThreadBody(const ClientConfig *cfg, int index, ClientLog *log, int64_t end_mono_us);

	ClientTimer GetTimer();
	const std::vector<float> &Latencies() const { return latencies_us; }
	int Failures() const { return failures; }
	int BadReplies() const { return bad_replies; }
};

#endif // end of #ifndef __CLIENT_THREAD_H__
