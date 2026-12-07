#include "ServerMetrics.h"

#include <csignal>
#include <thread>

#include <unistd.h>

#include "Common.h"

static volatile sig_atomic_t g_terminate = 0;

static void OnTerm(int) { g_terminate = 1; }

static FILE *OpenCsv(const std::string &path, const char *header) {
	FILE *f = fopen(path.c_str(), "a");
	if (!f) return nullptr;
	setvbuf(f, nullptr, _IOFBF, 1 << 20);
	if (ftell(f) == 0) {
		fprintf(f, "%s\n", header);
	}
	return f;
}

bool Metrics::Open(const std::string &dir, int server_id) {
	id_ = server_id;
	if (!MakeDirs(dir)) return false;
	events_ = OpenCsv(dir + "/events.csv", "wall_us,mono_us,server,event,term,detail");
	applied_ = OpenCsv(dir + "/applied.csv",
			"index,term,type,customer_id,order_number,robot_type,serial,dup");
	if (!events_ || !applied_) return false;
	fprintf(applied_, "\n# start %lld\n", static_cast<long long>(NowWallUs()));
	signal(SIGTERM, OnTerm);
	signal(SIGINT, OnTerm);
	std::thread(&Metrics::FlushLoop, this).detach();
	return true;
}

void Metrics::Event(const std::string &name, int64_t term, const std::string &detail) {
	std::lock_guard<std::mutex> lk(mu_);
	if (!events_) return;
	fprintf(events_, "%lld,%lld,%d,%s,%lld,%s\n",
		static_cast<long long>(NowWallUs()), static_cast<long long>(NowMonoUs()),
		id_, name.c_str(), static_cast<long long>(term), detail.c_str());
}

void Metrics::Applied(int64_t index, const LogEntry &e, int64_t serial, bool dup) {
	std::lock_guard<std::mutex> lk(mu_);
	if (!applied_) return;
	fprintf(applied_, "%lld,%lld,%d,%d,%d,%d,%lld,%d\n",
		static_cast<long long>(index), static_cast<long long>(e.term), e.type,
		e.customer_id, e.order_number, e.robot_type,
		static_cast<long long>(serial), dup ? 1 : 0);
}

void Metrics::Flush() {
	std::lock_guard<std::mutex> lk(mu_);
	if (events_) fflush(events_);
	if (applied_) fflush(applied_);
}

void Metrics::FlushLoop() {
	while (true) {
		for (int i = 0; i < 10 && !g_terminate; i++) {
			SleepMs(10);
		}
		Flush();
		if (g_terminate) {
			Event("shutdown", -1);
			Flush();
			_exit(0);
		}
	}
}
