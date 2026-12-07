#include "Net.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static const uint32_t kMaxFrame = 64u << 20;

static void Tune(int fd) {
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
	setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

int NetConnect(const std::string &host, int port, int timeout_ms) {
	struct addrinfo hints;
	struct addrinfo *res = nullptr;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
		return -1;
	}
	int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
	if (fd < 0) {
		freeaddrinfo(res);
		return -1;
	}
	int flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	int rc = connect(fd, res->ai_addr, res->ai_addrlen);
	freeaddrinfo(res);
	if (rc < 0) {
		if (errno != EINPROGRESS) {
			close(fd);
			return -1;
		}
		struct pollfd p;
		p.fd = fd;
		p.events = POLLOUT;
		p.revents = 0;
		rc = poll(&p, 1, timeout_ms);
		if (rc <= 0) {
			close(fd);
			return -1;
		}
		int err = 0;
		socklen_t len = sizeof(err);
		getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
		if (err != 0) {
			close(fd);
			return -1;
		}
	}
	fcntl(fd, F_SETFL, flags);
	Tune(fd);
	return fd;
}

int NetListen(int port) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) {
		perror("ERROR: socket");
		return -1;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = htons(port);
	if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
		perror("ERROR: bind");
		close(fd);
		return -1;
	}
	if (listen(fd, 512) < 0) {
		perror("ERROR: listen");
		close(fd);
		return -1;
	}
	return fd;
}

int NetAccept(int listen_fd) {
	while (true) {
		int fd = accept(listen_fd, nullptr, nullptr);
		if (fd >= 0) {
			Tune(fd);
			return fd;
		}
		if (errno != EINTR) {
			return -1;
		}
	}
}

void NetSetTimeout(int fd, int timeout_ms) {
	struct timeval tv;
	tv.tv_sec = timeout_ms / 1000;
	tv.tv_usec = (timeout_ms % 1000) * 1000;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static bool SendAll(int fd, const char *p, size_t n) {
	while (n > 0) {
		ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
		if (r < 0 && errno == EINTR) {
			continue;
		}
		if (r <= 0) {
			return false;
		}
		p += r;
		n -= r;
	}
	return true;
}

static bool RecvAll(int fd, char *p, size_t n) {
	while (n > 0) {
		ssize_t r = recv(fd, p, n, 0);
		if (r < 0 && errno == EINTR) {
			continue;
		}
		if (r <= 0) {
			return false;
		}
		p += r;
		n -= r;
	}
	return true;
}

bool NetSendFrame(int fd, uint32_t type, const std::string &payload) {
	if (fd < 0) {
		return false;
	}
	std::string buf(8 + payload.size(), '\0');
	uint32_t t = htonl(type);
	uint32_t l = htonl(static_cast<uint32_t>(payload.size()));
	memcpy(&buf[0], &t, 4);
	memcpy(&buf[4], &l, 4);
	if (!payload.empty()) {
		memcpy(&buf[8], payload.data(), payload.size());
	}
	return SendAll(fd, buf.data(), buf.size());
}

bool NetRecvFrame(int fd, uint32_t *type, std::string *payload) {
	if (fd < 0) {
		return false;
	}
	char hdr[8];
	if (!RecvAll(fd, hdr, 8)) {
		return false;
	}
	uint32_t t, l;
	memcpy(&t, hdr, 4);
	memcpy(&l, hdr + 4, 4);
	*type = ntohl(t);
	uint32_t len = ntohl(l);
	if (len > kMaxFrame) {
		return false;
	}
	payload->assign(len, '\0');
	return len == 0 || RecvAll(fd, &(*payload)[0], len);
}

void NetClose(int &fd) {
	if (fd >= 0) {
		close(fd);
		fd = -1;
	}
}
