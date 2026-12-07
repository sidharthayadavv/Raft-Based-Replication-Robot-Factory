#include "ClientThread.h"
#include "Messages.h"

#include <iostream>
#include <random>

bool ClientLog::Open(const std::string &path) {
	f_ = fopen(path.c_str(), "w");
	if (!f_) return false;
	setvbuf(f_, nullptr, _IOFBF, 1 << 20);
	fprintf(f_, "customer_id,kind,order_number,status,send_wall_us,latency_us,serial,attempts\n");
	return true;
}

void ClientLog::Record(int customer_id, const char *kind, int order_number, int status,
		int64_t send_wall_us, int64_t latency_us, int serial, int attempts) {
	std::lock_guard<std::mutex> lk(mu_);
	if (!f_) return;
	fprintf(f_, "%d,%s,%d,%d,%lld,%lld,%d,%d\n", customer_id, kind, order_number, status,
		static_cast<long long>(send_wall_us), static_cast<long long>(latency_us),
		serial, attempts);
}

void ClientLog::Close() {
	std::lock_guard<std::mutex> lk(mu_);
	if (f_) fclose(f_);
	f_ = nullptr;
}

ClientThreadClass::ClientThreadClass() {}

void ClientThreadClass::DoOne(const ClientRequest &req, const char *kind, ClientLog *log) {
	ClientReply reply;
	int attempts = 0;
	int64_t send_wall = NowWallUs();
	timer.Start();
	bool ok = stub.Call(req, &reply, &attempts);
	timer.End();
	int64_t latency = static_cast<int64_t>(timer.elapsed_time.count());

	int status = ok ? reply.status : -1;
	if (!ok) {
		failures++;
	} else {
		timer.Merge1();
		latencies_us.push_back(static_cast<float>(latency));
		if (reply.status == STATUS_OK &&
				(reply.robot.GetCustomerId() != req.customer_id ||
				 reply.robot.GetOrderNumber() != req.order_number)) {
			bad_replies++;
			std::cout << "Bad reply for customer " << req.customer_id
				<< " order " << req.order_number << std::endl;
		}
	}
	if (log) {
		log->Record(req.customer_id, kind, req.order_number, status, send_wall, latency,
				ok ? reply.robot.GetEngineerId() : -1, attempts);
	}
}

void ClientThreadClass::ThreadBody(const ClientConfig *cfg, int index, ClientLog *log,
		int64_t end_mono_us) {
	customer_id = cfg->base_id + index;
	stub.Init(cfg->servers, index, cfg->timeout_ms, cfg->give_up_ms);
	std::mt19937 rng(static_cast<unsigned>(customer_id) * 7919u + 1u);
	std::uniform_real_distribution<double> coin(0.0, 1.0);

	int order_number = 0;
	while (true) {
		if (cfg->num_orders >= 0 && order_number >= cfg->num_orders) break;
		if (end_mono_us > 0 && NowMonoUs() >= end_mono_us) break;

		ClientRequest req;
		req.customer_id = customer_id;
		if (order_number > 0 && cfg->lookup_pct > 0 && coin(rng) < cfg->lookup_pct) {
			req.kind = REQ_LOOKUP;
			req.order_number = order_number - 1;
			DoOne(req, "lookup", log);
			continue;
		}
		req.kind = REQ_ORDER;
		req.order_number = order_number;
		req.robot_type = cfg->robot_type;
		DoOne(req, "order", log);
		if (cfg->resend_pct > 0 && coin(rng) < cfg->resend_pct) {
			DoOne(req, "resend", log);	// as if the first reply were lost
		}
		order_number++;
	}
}

ClientTimer ClientThreadClass::GetTimer() {
	return timer;
}
