#ifndef __SERVERTHREAD_H__
#define __SERVERTHREAD_H__

#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

#include "Messages.h"
#include "ServerFactory.h"
#include "ServerRaft.h"

struct ExpertRequest {
	RobotInfo robot;
	std::promise<RobotInfo> prom;
};

struct ServerOptions {
	int id = 0;
	bool single = false;		// unreplicated baseline (the original factory)
	int client_wait_ms = 2000;	// how long a worker waits for commit before replying RETRY
};

// Request handler + worker pool. One engineer thread per TCP connection (as in
// the original factory). The first frame on a connection decides what it is:
// a client, a peer server (Raft RPCs), or ctl (admin commands).
class RobotFactory {
private:
	Raft *raft_;			// nullptr in single mode
	FactoryState *fsm_;
	ServerOptions opts_;

	std::queue<std::unique_ptr<ExpertRequest>> erq;
	std::mutex erq_lock;
	std::condition_variable erq_cv;

	bool Dispatch(uint32_t type, const std::string &payload, uint32_t *out_type, std::string *out);
	ClientReply HandleClient(const ClientRequest &req);
	std::string HandleAdmin(const std::string &cmd);
	void ExpertWork(RobotInfo robot);
public:
	RobotFactory(Raft *raft, FactoryState *fsm, const ServerOptions &opts);
	void EngineerThread(int fd, int id);
	void ExpertThread(int id);
};

#endif // end of #ifndef __SERVERTHREAD_H__
