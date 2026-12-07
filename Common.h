#ifndef __COMMON_H__
#define __COMMON_H__

#include <cstdint>
#include <map>
#include <string>
#include <vector>

// One line of servers.conf:   <id> <host> <port>
struct ServerAddr {
	int id = -1;
	std::string host;
	int port = 0;
};

bool LoadServerConfig(const std::string &path, std::vector<ServerAddr> *out, std::string *err);
const ServerAddr *FindServer(const std::vector<ServerAddr> &servers, int id);

int64_t NowMonoUs();	// monotonic clock: timeouts and latencies
int64_t NowWallUs();	// wall clock: only for cross-machine log correlation
void SleepMs(int ms);

bool MakeDirs(const std::string &path);
std::vector<std::string> Split(const std::string &s, char sep);

// Minimal "--key value" / "--key=value" / "--flag" parser.
class Args {
public:
	Args(int argc, char *argv[]);
	bool Has(const std::string &key) const;
	std::string Str(const std::string &key, const std::string &def = "") const;
	long long Int(const std::string &key, long long def) const;
	double Dbl(const std::string &key, double def) const;
	const std::vector<std::string> &Positional() const { return pos_; }
private:
	std::map<std::string, std::string> kv_;
	std::vector<std::string> pos_;
};

#endif // #ifndef __COMMON_H__
