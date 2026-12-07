// ctl: admin tool for a Raft Factory cluster (status, leader lookup, fault
// injection, catch-up timing). Talks to servers with MSG_ADMIN_REQUEST frames.

#include <csignal>
#include <iostream>
#include <map>
#include <sstream>

#include "Common.h"
#include "Messages.h"
#include "Net.h"

static void Usage(const char *prog) {
	std::cout <<
		"usage: " << prog << " --config FILE <command>\n"
		"  status                      status line of every server\n"
		"  leader                      print the current leader's id (exit 1 if none)\n"
		"  block <ids> --id N          server N drops all traffic to/from peers <ids> (e.g. 1,3)\n"
		"  unblock --id N\n"
		"  slow <ms> --id N            server N delays every AppendEntries reply by <ms>\n"
		"  clear [--id N]              remove all injected faults (all servers if no --id)\n"
		"  catchup --id N [--timeout MS]\n"
		"                              wait until N's log reaches the leader's commit index;\n"
		"                              prints elapsed milliseconds\n"
		"  add <id> [--timeout MS]     make server <id> a voting member (start it with\n"
		"                              --join first); waits for the config to commit\n"
		"  remove <id> [--timeout MS]  remove server <id> from the voting members\n"
		"  now                         print wall-clock microseconds (for scripts)\n";
}

static bool Admin(const ServerAddr &s, const std::string &cmd, std::string *out,
		int timeout_ms = 1000) {
	int fd = NetConnect(s.host, s.port, 300);
	if (fd < 0) return false;
	NetSetTimeout(fd, timeout_ms);
	uint32_t t = 0;
	bool ok = NetSendFrame(fd, MSG_ADMIN_REQUEST, cmd) && NetRecvFrame(fd, &t, out) &&
		t == MSG_ADMIN_REPLY;
	NetClose(fd);
	return ok;
}

static std::map<std::string, std::string> ParseKV(const std::string &s) {
	std::map<std::string, std::string> kv;
	std::istringstream ss(s);
	std::string tok;
	while (ss >> tok) {
		size_t eq = tok.find('=');
		if (eq != std::string::npos) kv[tok.substr(0, eq)] = tok.substr(eq + 1);
	}
	return kv;
}

// Highest-term server that reports role=leader; -1 if none answer as leader.
static int FindLeader(const std::vector<ServerAddr> &servers, long long *commit) {
	int leader = -1;
	long long best_term = -1;
	for (const auto &s : servers) {
		std::string out;
		if (!Admin(s, "status", &out)) continue;
		auto kv = ParseKV(out);
		if (kv["role"] == "leader" || kv["role"] == "single") {
			long long term = atoll(kv["term"].c_str());
			if (term > best_term) {
				best_term = term;
				leader = s.id;
				if (commit) *commit = atoll(kv["commit"].c_str());
			}
		}
	}
	return leader;
}

int main(int argc, char *argv[]) {
	signal(SIGPIPE, SIG_IGN);
	Args args(argc, argv);
	const auto &pos = args.Positional();
	if (pos.empty() || args.Has("help")) {
		Usage(argv[0]);
		return 1;
	}
	const std::string cmd = pos[0];
	if (cmd == "now") {
		std::cout << NowWallUs() << std::endl;
		return 0;
	}

	std::vector<ServerAddr> servers;
	std::string err;
	if (!LoadServerConfig(args.Str("config", "servers.conf"), &servers, &err)) {
		std::cerr << "config error: " << err << std::endl;
		return 1;
	}
	int id = static_cast<int>(args.Int("id", -1));
	const ServerAddr *target = FindServer(servers, id);

	if (cmd == "status") {
		for (const auto &s : servers) {
			std::string out;
			if (Admin(s, "status", &out)) {
				std::cout << out << std::endl;
			} else {
				std::cout << "id=" << s.id << " role=down" << std::endl;
			}
		}
		return 0;
	}
	if (cmd == "leader") {
		int l = FindLeader(servers, nullptr);
		if (l < 0) return 1;
		std::cout << l << std::endl;
		return 0;
	}
	if (cmd == "clear" && !target) {
		int rc = 0;
		for (const auto &s : servers) {
			std::string out;
			if (!Admin(s, "clear", &out)) rc = 1;
		}
		return rc;
	}
	if ((cmd == "add" || cmd == "remove") && pos.size() >= 2) {
		// Send to the leader; if leadership moves (or the new leader has not
		// committed its no-op yet), find the leader again and retry.
		int timeout = static_cast<int>(args.Int("timeout", 20000));
		int64_t deadline = NowMonoUs() + static_cast<int64_t>(timeout) * 1000;
		std::string out = "error no leader";
		while (NowMonoUs() < deadline) {
			const ServerAddr *l = FindServer(servers, FindLeader(servers, nullptr));
			int left = static_cast<int>((deadline - NowMonoUs()) / 1000);
			if (l && left > 0) {
				std::string line = cmd + " " + pos[1] + " " + std::to_string(left);
				if (!Admin(*l, line, &out, left + 1000)) {
					out = "error leader " + std::to_string(l->id) + " unreachable";
				} else if (out.rfind("error not_leader", 0) != 0 &&
						out.rfind("error retry", 0) != 0) {
					break;	// ok, or an error retrying will not fix
				}
			}
			SleepMs(100);
		}
		std::cout << out << std::endl;
		return out.rfind("ok", 0) == 0 ? 0 : 1;
	}
	if (cmd == "catchup") {
		if (!target) {
			std::cerr << "catchup needs --id" << std::endl;
			return 1;
		}
		int64_t start = NowMonoUs();
		int64_t deadline = start + args.Int("timeout", 30000) * 1000;
		long long target_commit = -1;
		while (NowMonoUs() < deadline) {
			if (target_commit < 0) {
				FindLeader(servers, &target_commit);
			}
			std::string out;
			if (target_commit >= 0 && Admin(*target, "status", &out)) {
				auto kv = ParseKV(out);
				if (atoll(kv["last"].c_str()) >= target_commit &&
						atoll(kv["commit"].c_str()) >= target_commit) {
					std::cout << (NowMonoUs() - start) / 1000.0 << std::endl;
					return 0;
				}
			}
			SleepMs(5);
		}
		std::cerr << "catchup timed out" << std::endl;
		return 1;
	}

	if (!target) {
		std::cerr << cmd << " needs --id <server id>" << std::endl;
		return 1;
	}
	std::string line = cmd;
	for (size_t i = 1; i < pos.size(); i++) line += " " + pos[i];
	std::string out;
	if (!Admin(*target, line, &out)) {
		std::cerr << "server " << id << " unreachable" << std::endl;
		return 1;
	}
	std::cout << out << std::endl;
	return out.rfind("error", 0) == 0 ? 1 : 0;
}
