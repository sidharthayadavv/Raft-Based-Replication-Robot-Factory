#include "Common.h"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>

#include <sys/stat.h>
#include <sys/types.h>

bool LoadServerConfig(const std::string &path, std::vector<ServerAddr> *out, std::string *err) {
	std::ifstream in(path);
	if (!in) {
		if (err) *err = "cannot open " + path;
		return false;
	}
	std::string line;
	int lineno = 0;
	while (std::getline(in, line)) {
		lineno++;
		size_t hash = line.find('#');
		if (hash != std::string::npos) {
			line = line.substr(0, hash);
		}
		std::istringstream ss(line);
		ServerAddr a;
		if (!(ss >> a.id)) {
			continue;	// blank line
		}
		if (!(ss >> a.host >> a.port)) {
			if (err) *err = path + ":" + std::to_string(lineno) + ": expected '<id> <host> <port>'";
			return false;
		}
		out->push_back(a);
	}
	if (out->empty()) {
		if (err) *err = path + ": no servers listed";
		return false;
	}
	return true;
}

const ServerAddr *FindServer(const std::vector<ServerAddr> &servers, int id) {
	for (const auto &s : servers) {
		if (s.id == id) return &s;
	}
	return nullptr;
}

int64_t NowMonoUs() {
	using namespace std::chrono;
	return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

int64_t NowWallUs() {
	using namespace std::chrono;
	return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

void SleepMs(int ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

bool MakeDirs(const std::string &path) {
	std::string cur;
	for (size_t i = 0; i < path.size(); i++) {
		cur += path[i];
		if (path[i] == '/' || i + 1 == path.size()) {
			if (cur == "/") continue;
			if (mkdir(cur.c_str(), 0755) < 0 && errno != EEXIST) {
				return false;
			}
		}
	}
	return true;
}

std::vector<std::string> Split(const std::string &s, char sep) {
	std::vector<std::string> out;
	std::string cur;
	for (char c : s) {
		if (c == sep) {
			if (!cur.empty()) out.push_back(cur);
			cur.clear();
		} else {
			cur += c;
		}
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}

Args::Args(int argc, char *argv[]) {
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a.size() > 2 && a[0] == '-' && a[1] == '-') {
			std::string key = a.substr(2);
			size_t eq = key.find('=');
			if (eq != std::string::npos) {
				kv_[key.substr(0, eq)] = key.substr(eq + 1);
			} else if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
				kv_[key] = argv[++i];
			} else {
				kv_[key] = "1";
			}
		} else {
			pos_.push_back(a);
		}
	}
}

bool Args::Has(const std::string &key) const { return kv_.count(key) > 0; }

std::string Args::Str(const std::string &key, const std::string &def) const {
	auto it = kv_.find(key);
	return it == kv_.end() ? def : it->second;
}

long long Args::Int(const std::string &key, long long def) const {
	auto it = kv_.find(key);
	return it == kv_.end() ? def : atoll(it->second.c_str());
}

double Args::Dbl(const std::string &key, double def) const {
	auto it = kv_.find(key);
	return it == kv_.end() ? def : atof(it->second.c_str());
}
