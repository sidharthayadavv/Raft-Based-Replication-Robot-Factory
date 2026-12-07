#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <thread>

#include <unistd.h>

#include "Common.h"
#include "Net.h"
#include "ServerFactory.h"
#include "ServerMetrics.h"
#include "ServerRaft.h"
#include "ServerThread.h"

static void Usage(const char *prog) {
	std::cout <<
		"usage:\n"
		"  " << prog << " --id N --config servers.conf [options]\n"
		"  " << prog << " <port> <# experts>          (legacy: unreplicated factory)\n"
		"options:\n"
		"  --mode raft|single        replicated (default) or unreplicated baseline\n"
		"  --members 1,2,3           initial voting members (default: every server in the\n"
		"                            config file). Only read when the data dir is new.\n"
		"  --join                    start as a non-member; wait for `ctl add <id>`\n"
		"  --data DIR                state dir (default /tmp/raftfactory/<id>)\n"
		"  --commit majority|all     all = wait-for-all (classic primary-backup)\n"
		"  --max-batch N             entries per AppendEntries (default 1024; 1 = no batching)\n"
		"  --fsync 0|1               fsync log before acking (default 1)\n"
		"  --experts N               expert threads (default 4)\n"
		"  --election-min MS         election timeout range (default 150..300)\n"
		"  --election-max MS\n"
		"  --heartbeat MS            (default 50)\n"
		"  --client-wait MS          wait for commit before replying RETRY (default 2000)\n"
		"  --quorum-timeout MS       leader steps down without a majority (default 600)\n"
		"  --planted-bug skip-dedup  deliberately disable dedup (to test the checker)\n";
}

int main(int argc, char *argv[]) {
	signal(SIGPIPE, SIG_IGN);
	Args args(argc, argv);
	if (args.Has("help") || argc < 2) {
		Usage(argv[0]);
		return argc < 2 ? 1 : 0;
	}

	int id = 0;
	int port = 0;
	int experts = static_cast<int>(args.Int("experts", 4));
	bool single = false;
	std::vector<ServerAddr> servers;

	if (!args.Has("id") && !args.Positional().empty()) {
		// Legacy invocation: ./server <port> <# experts>
		port = atoi(args.Positional()[0].c_str());
		if (args.Positional().size() > 1) experts = atoi(args.Positional()[1].c_str());
		single = true;
	} else {
		id = static_cast<int>(args.Int("id", -1));
		std::string err;
		if (!LoadServerConfig(args.Str("config", "servers.conf"), &servers, &err)) {
			std::cerr << "config error: " << err << std::endl;
			return 1;
		}
		const ServerAddr *self = FindServer(servers, id);
		if (!self) {
			std::cerr << "server id " << id << " not in config" << std::endl;
			return 1;
		}
		port = static_cast<int>(args.Int("port", self->port));
		single = args.Str("mode", "raft") == "single";
	}

	// Initial membership (used only when this server's data dir is new).
	std::set<int> members;
	if (!single && !args.Has("join")) {
		if (args.Has("members")) {
			for (const auto &s : Split(args.Str("members"), ',')) {
				int m = atoi(s.c_str());
				if (!FindServer(servers, m)) {
					std::cerr << "--members: server " << m << " not in config" << std::endl;
					return 1;
				}
				members.insert(m);
			}
		} else {
			for (const auto &s : servers) members.insert(s.id);
		}
		for (int m : members) {
			if (m < 0 || m > kMaxServerId) {
				std::cerr << "server ids must be 0.." << kMaxServerId << std::endl;
				return 1;
			}
		}
	}

	std::string data = args.Str("data", "/tmp/raftfactory/" + std::to_string(id));
	if (!MakeDirs(data)) {
		std::cerr << "cannot create " << data << std::endl;
		return 1;
	}
	{
		std::ofstream pid(data + "/pid");
		pid << getpid() << std::endl;
	}

	Metrics metrics;
	if (!metrics.Open(data, id)) {
		std::cerr << "cannot open metrics in " << data << std::endl;
		return 1;
	}
	std::string bug = args.Str("planted-bug", "");
	if (!bug.empty() && bug != "skip-dedup") {
		std::cerr << "unknown --planted-bug " << bug << std::endl;
		return 1;
	}
	FactoryState fsm(&metrics, bug == "skip-dedup");

	int lfd = NetListen(port);
	if (lfd < 0) {
		std::cerr << "cannot listen on port " << port << std::endl;
		return 1;
	}

	std::unique_ptr<Raft> raft;
	if (!single) {
		RaftOptions ro;
		ro.id = id;
		ro.servers = servers;
		ro.initial_members = members;
		ro.data_dir = data;
		ro.fsync = args.Int("fsync", 1) != 0;
		ro.election_min_ms = static_cast<int>(args.Int("election-min", 150));
		ro.election_max_ms = static_cast<int>(args.Int("election-max", 300));
		ro.heartbeat_ms = static_cast<int>(args.Int("heartbeat", 50));
		ro.max_batch = std::max(1, static_cast<int>(args.Int("max-batch", 1024)));
		ro.wait_for_all = args.Str("commit", "majority") == "all";
		ro.quorum_timeout_ms = static_cast<int>(args.Int("quorum-timeout", 600));
		raft.reset(new Raft(ro, &fsm, &metrics));
		if (!raft->Start()) {
			std::cerr << "raft failed to start" << std::endl;
			return 1;
		}
	}

	ServerOptions so;
	so.id = id;
	so.single = single;
	so.client_wait_ms = static_cast<int>(args.Int("client-wait", 2000));
	RobotFactory factory(raft.get(), &fsm, so);

	int thread_id = 0;
	for (int i = 0; i < experts; i++) {
		std::thread(&RobotFactory::ExpertThread, &factory, thread_id++).detach();
	}

	std::cout << "server id=" << id << " port=" << port
		<< " mode=" << (single ? "single" : "raft")
		<< " cluster=" << (single ? 1 : servers.size())
		<< " data=" << data << std::endl;

	while (true) {
		int fd = NetAccept(lfd);
		if (fd < 0) {
			SleepMs(10);
			continue;
		}
		std::thread(&RobotFactory::EngineerThread, &factory, fd, thread_id++).detach();
	}
	return 0;
}
