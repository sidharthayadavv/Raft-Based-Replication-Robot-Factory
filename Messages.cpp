#include <cstring>
#include <iostream>

#include <arpa/inet.h>
#include "Messages.h"

//------------------------------------------------------------------------------
// Writer / Reader
//------------------------------------------------------------------------------

void Writer::I32(int32_t v) {
	uint32_t n = htonl(static_cast<uint32_t>(v));
	buf_.append(reinterpret_cast<const char *>(&n), sizeof(n));
}

void Writer::I64(int64_t v) {
	uint64_t u = static_cast<uint64_t>(v);
	I32(static_cast<int32_t>(u >> 32));
	I32(static_cast<int32_t>(u & 0xffffffffu));
}

void Writer::Str(const std::string &s) {
	I32(static_cast<int32_t>(s.size()));
	buf_.append(s);
}

int32_t Reader::I32() {
	if (!ok_ || pos_ + 4 > n_) {
		ok_ = false;
		return 0;
	}
	uint32_t n;
	memcpy(&n, p_ + pos_, 4);
	pos_ += 4;
	return static_cast<int32_t>(ntohl(n));
}

int64_t Reader::I64() {
	uint64_t hi = static_cast<uint32_t>(I32());
	uint64_t lo = static_cast<uint32_t>(I32());
	return static_cast<int64_t>((hi << 32) | lo);
}

std::string Reader::Str() {
	int32_t len = I32();
	if (!ok_ || len < 0 || pos_ + static_cast<size_t>(len) > n_) {
		ok_ = false;
		return "";
	}
	std::string s(p_ + pos_, len);
	pos_ += len;
	return s;
}

//------------------------------------------------------------------------------
// RobotOrder / RobotInfo
//------------------------------------------------------------------------------

RobotOrder::RobotOrder() {
	customer_id = -1;
	order_number = -1;
	robot_type = -1;
}

void RobotOrder::SetOrder(int id, int number, int type) {
	customer_id = id;
	order_number = number;
	robot_type = type;
}

int RobotOrder::GetCustomerId() const { return customer_id; }
int RobotOrder::GetOrderNumber() const { return order_number; }
int RobotOrder::GetRobotType() const { return robot_type; }
bool RobotOrder::IsValid() const { return (customer_id != -1); }

void RobotOrder::Print() const {
	std::cout << "id " << customer_id << " ";
	std::cout << "num " << order_number << " ";
	std::cout << "type " << robot_type << std::endl;
}

RobotInfo::RobotInfo() {
	customer_id = -1;
	order_number = -1;
	robot_type = -1;
	engineer_id = -1;
	expert_id = -1;
}

void RobotInfo::SetInfo(int id, int number, int type, int engid, int expid) {
	customer_id = id;
	order_number = number;
	robot_type = type;
	engineer_id = engid;
	expert_id = expid;
}

void RobotInfo::CopyOrder(const RobotOrder &order) {
	customer_id = order.GetCustomerId();
	order_number = order.GetOrderNumber();
	robot_type = order.GetRobotType();
}
void RobotInfo::SetEngineerId(int id) { engineer_id = id; }
void RobotInfo::SetExpertId(int id) { expert_id = id; }

int RobotInfo::GetCustomerId() const { return customer_id; }
int RobotInfo::GetOrderNumber() const { return order_number; }
int RobotInfo::GetRobotType() const { return robot_type; }
int RobotInfo::GetEngineerId() const { return engineer_id; }
int RobotInfo::GetExpertId() const { return expert_id; }

void RobotInfo::Encode(Writer &w) const {
	w.I32(customer_id);
	w.I32(order_number);
	w.I32(robot_type);
	w.I32(engineer_id);
	w.I32(expert_id);
}

void RobotInfo::Decode(Reader &r) {
	customer_id = r.I32();
	order_number = r.I32();
	robot_type = r.I32();
	engineer_id = r.I32();
	expert_id = r.I32();
}

bool RobotInfo::IsValid() const { return (customer_id != -1); }

void RobotInfo::Print() const {
	std::cout << "id " << customer_id << " ";
	std::cout << "num " << order_number << " ";
	std::cout << "type " << robot_type << " ";
	std::cout << "engid " << engineer_id << " ";
	std::cout << "expid " << expert_id << std::endl;
}

//------------------------------------------------------------------------------
// LogEntry
//------------------------------------------------------------------------------

void LogEntry::Encode(Writer &w) const {
	w.I64(term);
	w.I32(type);
	w.I32(customer_id);
	w.I32(order_number);
	w.I32(robot_type);
}

void LogEntry::Decode(Reader &r) {
	term = r.I64();
	type = r.I32();
	customer_id = r.I32();
	order_number = r.I32();
	robot_type = r.I32();
}

bool LogEntry::SameAs(const LogEntry &o) const {
	return term == o.term && type == o.type && customer_id == o.customer_id &&
		order_number == o.order_number && robot_type == o.robot_type;
}

//------------------------------------------------------------------------------
// Client messages
//------------------------------------------------------------------------------

std::string ClientRequest::Encode() const {
	Writer w;
	w.I32(kind);
	w.I32(customer_id);
	w.I32(order_number);
	w.I32(robot_type);
	return w.Data();
}

bool ClientRequest::Decode(const std::string &s) {
	Reader r(s);
	kind = r.I32();
	customer_id = r.I32();
	order_number = r.I32();
	robot_type = r.I32();
	return r.Ok();
}

std::string ClientReply::Encode() const {
	Writer w;
	w.I32(status);
	w.I32(leader_hint);
	robot.Encode(w);
	return w.Data();
}

bool ClientReply::Decode(const std::string &s) {
	Reader r(s);
	status = r.I32();
	leader_hint = r.I32();
	robot.Decode(r);
	return r.Ok();
}

//------------------------------------------------------------------------------
// Raft RPCs
//------------------------------------------------------------------------------

std::string VoteArgs::Encode() const {
	Writer w;
	w.I64(term);
	w.I32(candidate_id);
	w.I64(last_log_index);
	w.I64(last_log_term);
	return w.Data();
}

bool VoteArgs::Decode(const std::string &s) {
	Reader r(s);
	term = r.I64();
	candidate_id = r.I32();
	last_log_index = r.I64();
	last_log_term = r.I64();
	return r.Ok();
}

std::string VoteReply::Encode() const {
	Writer w;
	w.I64(term);
	w.I32(granted);
	return w.Data();
}

bool VoteReply::Decode(const std::string &s) {
	Reader r(s);
	term = r.I64();
	granted = r.I32();
	return r.Ok();
}

std::string AppendArgs::Encode() const {
	Writer w;
	w.I64(term);
	w.I32(leader_id);
	w.I64(prev_log_index);
	w.I64(prev_log_term);
	w.I64(leader_commit);
	w.I32(static_cast<int32_t>(entries.size()));
	for (const auto &e : entries) {
		e.Encode(w);
	}
	return w.Data();
}

bool AppendArgs::Decode(const std::string &s) {
	Reader r(s);
	term = r.I64();
	leader_id = r.I32();
	prev_log_index = r.I64();
	prev_log_term = r.I64();
	leader_commit = r.I64();
	int32_t n = r.I32();
	if (!r.Ok() || n < 0 || n > 10000000) {
		return false;
	}
	entries.resize(n);
	for (int32_t i = 0; i < n; i++) {
		entries[i].Decode(r);
	}
	return r.Ok();
}

std::string AppendReply::Encode() const {
	Writer w;
	w.I64(term);
	w.I32(success);
	w.I64(match_index);
	w.I64(conflict_index);
	return w.Data();
}

bool AppendReply::Decode(const std::string &s) {
	Reader r(s);
	term = r.I64();
	success = r.I32();
	match_index = r.I64();
	conflict_index = r.I64();
	return r.Ok();
}
