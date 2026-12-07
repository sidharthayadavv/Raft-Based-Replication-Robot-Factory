#ifndef __MESSAGES_H__
#define __MESSAGES_H__

#include <cstdint>
#include <string>
#include <vector>

//------------------------------------------------------------------------------
// Wire format. Every TCP message is one frame:
//     [type: u32][payload length: u32][payload]
// All integers are big-endian (network byte order).
//------------------------------------------------------------------------------

enum MessageType : uint32_t {
	MSG_CLIENT_REQUEST = 1,
	MSG_CLIENT_REPLY = 2,
	MSG_VOTE_REQUEST = 10,
	MSG_VOTE_REPLY = 11,
	MSG_APPEND_REQUEST = 12,
	MSG_APPEND_REPLY = 13,
	MSG_ADMIN_REQUEST = 20,
	MSG_ADMIN_REPLY = 21,
};

enum RequestKind : int32_t {
	REQ_ORDER = 1,		// build a robot
	REQ_LOOKUP = 2,		// order-status lookup (goes through the log too)
};

enum ReplyStatus : int32_t {
	STATUS_OK = 0,
	STATUS_NOT_LEADER = 1,	// try leader_hint instead
	STATUS_RETRY = 2,	// leader could not commit in time; retry
	STATUS_NOT_FOUND = 3,	// lookup of an unknown order
};

enum EntryType : int32_t {
	ENTRY_NOOP = 0,		// appended by every new leader
	ENTRY_ORDER = 1,
	ENTRY_LOOKUP = 2,
	ENTRY_CONFIG = 3,	// membership change (see ServerRaft.h)
};

// An ENTRY_CONFIG entry reuses LogEntry's fixed fields so the 28-byte on-disk
// record does not change:
//   customer_id   bitmask of the voting members AFTER the change (bit k = server k)
//   order_number  CONFIG_ADD or CONFIG_REMOVE
//   robot_type    the server added or removed
// Carrying the whole member set (not just the delta) lets a server that joins
// mid-life learn the full configuration from the log alone.
enum ConfigOp : int32_t {
	CONFIG_ADD = 1,
	CONFIG_REMOVE = 2,
};
const int kMaxServerId = 31;	// member sets are 32-bit masks

class Writer {
public:
	void I32(int32_t v);
	void I64(int64_t v);
	void Str(const std::string &s);
	const std::string &Data() const { return buf_; }
private:
	std::string buf_;
};

class Reader {
public:
	Reader(const char *p, size_t n) : p_(p), n_(n) {}
	explicit Reader(const std::string &s) : p_(s.data()), n_(s.size()) {}
	int32_t I32();
	int64_t I64();
	std::string Str();
	bool Ok() const { return ok_; }
private:
	const char *p_;
	size_t n_;
	size_t pos_ = 0;
	bool ok_ = true;
};

class RobotOrder {
private:
	int customer_id;
	int order_number;
	int robot_type;

public:
	RobotOrder();
	void SetOrder(int cid, int order_num, int type);
	int GetCustomerId() const;
	int GetOrderNumber() const;
	int GetRobotType() const;
	bool IsValid() const;
	void Print() const;
};

// engineer_id holds the robot's serial number: the log index at which the
// order was applied. It is identical on every replica, so a retried order
// gets byte-for-byte the same reply from any leader.
class RobotInfo {
private:
	int customer_id;
	int order_number;
	int robot_type;
	int engineer_id;
	int expert_id;

public:
	RobotInfo();
	void SetInfo(int cid, int order_num, int type, int engid, int expid);
	void CopyOrder(const RobotOrder &order);
	void SetEngineerId(int id);
	void SetExpertId(int id);

	int GetCustomerId() const;
	int GetOrderNumber() const;
	int GetRobotType() const;
	int GetEngineerId() const;
	int GetExpertId() const;

	void Encode(Writer &w) const;
	void Decode(Reader &r);

	bool IsValid() const;
	void Print() const;
};

// One Raft log entry. For ENTRY_LOOKUP, customer_id/order_number name the
// order being looked up.
struct LogEntry {
	int64_t term = 0;
	int32_t type = ENTRY_NOOP;
	int32_t customer_id = -1;
	int32_t order_number = -1;
	int32_t robot_type = -1;

	void Encode(Writer &w) const;
	void Decode(Reader &r);
	bool SameAs(const LogEntry &o) const;
};

struct ClientRequest {
	int32_t kind = REQ_ORDER;
	int32_t customer_id = -1;	// client ID
	int32_t order_number = -1;	// per-client sequence number
	int32_t robot_type = -1;

	std::string Encode() const;
	bool Decode(const std::string &s);
};

struct ClientReply {
	int32_t status = STATUS_RETRY;
	int32_t leader_hint = -1;
	RobotInfo robot;

	std::string Encode() const;
	bool Decode(const std::string &s);
};

struct VoteArgs {
	int64_t term = 0;
	int32_t candidate_id = -1;
	int64_t last_log_index = 0;
	int64_t last_log_term = 0;

	std::string Encode() const;
	bool Decode(const std::string &s);
};

struct VoteReply {
	int64_t term = 0;
	int32_t granted = 0;

	std::string Encode() const;
	bool Decode(const std::string &s);
};

struct AppendArgs {
	int64_t term = 0;
	int32_t leader_id = -1;
	int64_t prev_log_index = 0;
	int64_t prev_log_term = 0;
	int64_t leader_commit = 0;
	std::vector<LogEntry> entries;

	std::string Encode() const;
	bool Decode(const std::string &s);
};

struct AppendReply {
	int64_t term = 0;
	int32_t success = 0;
	int64_t match_index = 0;
	int64_t conflict_index = 0;	// where the leader should back up to

	std::string Encode() const;
	bool Decode(const std::string &s);
};

#endif // #ifndef __MESSAGES_H__
