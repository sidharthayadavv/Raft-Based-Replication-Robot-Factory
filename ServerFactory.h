#ifndef __SERVER_FACTORY_H__
#define __SERVER_FACTORY_H__

#include <cstdint>
#include <mutex>
#include <unordered_map>

#include "Messages.h"
#include "ServerMetrics.h"

struct ApplyResult {
	int32_t status = STATUS_RETRY;
	RobotInfo robot;
	bool dup = false;	// order was already applied; reply came from the dedup table
};

// The replicated state machine: every committed log entry is applied here in
// log order, on every server. It is deterministic (no clocks, no randomness,
// no thread IDs), so all replicas end in the same state.
//
// Dedup table: customer (client) ID -> highest order number applied. A retried
// order is never built twice; the retry gets the original robot back.
class FactoryState {
public:
	FactoryState(Metrics *metrics, bool skip_dedup);
	// Raft mode: apply the entry committed at `index`.
	ApplyResult Apply(int64_t index, const LogEntry &e);
	// Unreplicated mode: assign the next serial and apply immediately.
	ApplyResult ApplyNext(const LogEntry &e);
	// True if this order was already applied (and so committed).
	bool CachedOrder(int32_t customer_id, int32_t order_number, RobotInfo *out);
private:
	ApplyResult ApplyLocked(int64_t index, const LogEntry &e);
	static int64_t Key(int32_t c, int32_t o) {
		return (static_cast<int64_t>(c) << 32) | static_cast<uint32_t>(o);
	}

	std::mutex mu_;
	Metrics *metrics_;
	bool skip_dedup_;	// --planted-bug skip-dedup: deliberately broken, for testing the checker
	std::unordered_map<int32_t, int32_t> last_order_;
	std::unordered_map<int64_t, RobotInfo> orders_;
	int64_t next_serial_ = 0;
};

#endif // #ifndef __SERVER_FACTORY_H__
