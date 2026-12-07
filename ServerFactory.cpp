#include "ServerFactory.h"

FactoryState::FactoryState(Metrics *metrics, bool skip_dedup)
	: metrics_(metrics), skip_dedup_(skip_dedup) {}

ApplyResult FactoryState::Apply(int64_t index, const LogEntry &e) {
	std::lock_guard<std::mutex> lk(mu_);
	return ApplyLocked(index, e);
}

ApplyResult FactoryState::ApplyNext(const LogEntry &e) {
	std::lock_guard<std::mutex> lk(mu_);
	return ApplyLocked(++next_serial_, e);
}

bool FactoryState::CachedOrder(int32_t customer_id, int32_t order_number, RobotInfo *out) {
	std::lock_guard<std::mutex> lk(mu_);
	if (skip_dedup_) return false;
	auto it = last_order_.find(customer_id);
	if (it == last_order_.end() || it->second < order_number) return false;
	auto o = orders_.find(Key(customer_id, order_number));
	if (o == orders_.end()) return false;
	*out = o->second;
	return true;
}

ApplyResult FactoryState::ApplyLocked(int64_t index, const LogEntry &e) {
	ApplyResult res;
	res.status = STATUS_OK;
	int64_t serial = -1;

	if (e.type == ENTRY_ORDER) {
		auto it = last_order_.find(e.customer_id);
		if (!skip_dedup_ && it != last_order_.end() && it->second >= e.order_number) {
			res.dup = true;
			auto o = orders_.find(Key(e.customer_id, e.order_number));
			if (o != orders_.end()) {
				res.robot = o->second;
			} else {
				res.status = STATUS_NOT_FOUND;
			}
		} else {
			// Build the robot. Its serial number is the log index, so every
			// replica produces the identical RobotInfo.
			RobotInfo robot;
			robot.SetInfo(e.customer_id, e.order_number, e.robot_type,
					static_cast<int>(index), e.robot_type == 1 ? 0 : -1);
			orders_[Key(e.customer_id, e.order_number)] = robot;
			if (it == last_order_.end() || it->second < e.order_number) {
				last_order_[e.customer_id] = e.order_number;
			}
			res.robot = robot;
		}
		serial = res.robot.GetEngineerId();
	} else if (e.type == ENTRY_LOOKUP) {
		auto o = orders_.find(Key(e.customer_id, e.order_number));
		if (o != orders_.end()) {
			res.robot = o->second;
		} else {
			res.status = STATUS_NOT_FOUND;
		}
	}

	if (metrics_) metrics_->Applied(index, e, serial, res.dup);
	return res;
}
