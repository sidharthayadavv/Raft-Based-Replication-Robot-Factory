#include <algorithm>
#include <csignal>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#include "ClientThread.h"
#include "ClientTimer.h"
#include "Common.h"

static void Usage(const char *prog) {
	std::cout <<
		"usage: " << prog << " --config servers.conf [options]\n"
		"       " << prog << " <ip> <port> <# customers> <# orders> <robot type>   (legacy, one server)\n"
		"options:\n"
		"  --clients N         closed-loop clients (threads), default 1\n"
		"  --orders M          orders per client, default 1000 (ignored with --duration)\n"
		"  --duration S        run for S seconds instead of a fixed order count\n"
		"  --type 0|1          robot type (1 = special, goes through an expert)\n"
		"  --base B            first customer ID (must differ between client processes\n"
		"                      in one run; default derived from the clock)\n"
		"  --log FILE          per-operation CSV log (for checker.py / analyze.py)\n"
		"  --timeout MS        per-attempt timeout before trying another server (default 1000)\n"
		"  --give-up MS        per-request deadline (default 30000)\n"
		"  --lookup-pct P      fraction of operations that are order-status lookups\n"
		"  --resend-pct P      fraction of orders sent twice (simulates lost replies)\n";
}

int main(int argc, char *argv[]) {
	signal(SIGPIPE, SIG_IGN);
	Args args(argc, argv);
	if (args.Has("help") || argc < 2) {
		Usage(argv[0]);
		return argc < 2 ? 1 : 0;
	}

	ClientConfig cfg;
	int num_clients = 1;
	std::string log_path;
	const auto &pos = args.Positional();

	if (!args.Has("config") && pos.size() >= 5) {
		ServerAddr s;
		s.id = 0;
		s.host = pos[0];
		s.port = atoi(pos[1].c_str());
		cfg.servers.push_back(s);
		num_clients = atoi(pos[2].c_str());
		cfg.num_orders = atoi(pos[3].c_str());
		cfg.robot_type = atoi(pos[4].c_str());
		cfg.base_id = 0;
	} else {
		std::string err;
		if (!LoadServerConfig(args.Str("config", "servers.conf"), &cfg.servers, &err)) {
			std::cerr << "config error: " << err << std::endl;
			return 1;
		}
		num_clients = static_cast<int>(args.Int("clients", 1));
		cfg.duration_s = args.Dbl("duration", 0);
		cfg.num_orders = cfg.duration_s > 0 ? -1 : static_cast<int>(args.Int("orders", 1000));
		cfg.robot_type = static_cast<int>(args.Int("type", 0));
		cfg.base_id = static_cast<int>(args.Int("base", (time(nullptr) % 100000) * 1000));
		cfg.timeout_ms = static_cast<int>(args.Int("timeout", 1000));
		cfg.give_up_ms = static_cast<int>(args.Int("give-up", 30000));
		cfg.lookup_pct = args.Dbl("lookup-pct", 0);
		cfg.resend_pct = args.Dbl("resend-pct", 0);
		log_path = args.Str("log", "");
	}

	ClientLog log;
	ClientLog *logp = nullptr;
	if (!log_path.empty()) {
		if (!log.Open(log_path)) {
			std::cerr << "cannot open log " << log_path << std::endl;
			return 1;
		}
		logp = &log;
	}

	int64_t end_us = cfg.duration_s > 0
		? NowMonoUs() + static_cast<int64_t>(cfg.duration_s * 1e6) : 0;

	ClientTimer timer;
	std::vector<std::shared_ptr<ClientThreadClass>> client_vector;
	std::vector<std::thread> thread_vector;

	timer.Start();
	for (int i = 0; i < num_clients; i++) {
		auto client_cls = std::make_shared<ClientThreadClass>();
		thread_vector.emplace_back(&ClientThreadClass::ThreadBody, client_cls, &cfg, i, logp, end_us);
		client_vector.push_back(client_cls);
	}
	for (auto &th : thread_vector) {
		th.join();
	}
	timer.End();
	log.Close();

	std::vector<float> all;
	int failures = 0, bad = 0;
	for (auto &cls : client_vector) {
		timer.Merge(cls->GetTimer());
		all.insert(all.end(), cls->Latencies().begin(), cls->Latencies().end());
		failures += cls->Failures();
		bad += cls->BadReplies();
	}
	timer.PrintStats();

	std::sort(all.begin(), all.end());
	auto pct = [&](double p) -> double {
		if (all.empty()) return 0;
		size_t k = std::min(all.size() - 1, static_cast<size_t>(p * (all.size() - 1) + 0.5));
		return all[k];
	};
	std::cout << std::fixed << std::setprecision(1)
		<< "ops=" << all.size() << " failures=" << failures << " bad_replies=" << bad
		<< " p50_us=" << pct(0.50) << " p99_us=" << pct(0.99)
		<< " elapsed_s=" << std::setprecision(3) << timer.elapsed_time.count() / 1e6
		<< std::endl;
	return (failures == 0 && bad == 0) ? 0 : 2;
}
