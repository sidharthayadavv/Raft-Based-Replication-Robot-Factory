#ifndef __SERVER_METRICS_H__
#define __SERVER_METRICS_H__

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#include "Messages.h"

// CSV event logs written to the server's data dir:
//   events.csv   wall_us,mono_us,server,event,term,detail
//                (start, term, candidate, leader, follower, stepdown_no_quorum, commit)
//   applied.csv  index,term,type,customer_id,order_number,robot_type,serial,dup
//                one line per applied entry; "# start" marks each process start.
// Buffered and flushed every 100 ms. SIGTERM flushes and exits cleanly;
// kill -9 may lose the last 100 ms, which the checker tolerates.
class Metrics {
public:
	bool Open(const std::string &dir, int server_id);
	void Event(const std::string &name, int64_t term, const std::string &detail = "");
	void Applied(int64_t index, const LogEntry &e, int64_t serial, bool dup);
	void Flush();
private:
	void FlushLoop();
	std::mutex mu_;
	FILE *events_ = nullptr;
	FILE *applied_ = nullptr;
	int id_ = -1;
};

#endif // #ifndef __SERVER_METRICS_H__
