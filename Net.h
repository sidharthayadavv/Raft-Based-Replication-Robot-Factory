#ifndef __NET_H__
#define __NET_H__

#include <cstdint>
#include <string>

// Thin POSIX TCP helpers shared by server, client and ctl.
// All functions return -1 / false on failure and never throw.

// Connects with a timeout. Resolves hostnames (Khoury machine names work).
int NetConnect(const std::string &host, int port, int timeout_ms);
int NetListen(int port);
int NetAccept(int listen_fd);
// Send/receive timeout for a connected socket; 0 = block forever.
void NetSetTimeout(int fd, int timeout_ms);
bool NetSendFrame(int fd, uint32_t type, const std::string &payload);
bool NetRecvFrame(int fd, uint32_t *type, std::string *payload);
void NetClose(int &fd);

#endif // #ifndef __NET_H__
