#include "ServerStorage.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Common.h"

static const size_t kBody = 24;			// encoded LogEntry
static const size_t kRecord = kBody + 4;	// + checksum

static uint32_t Fnv1a(const char *p, size_t n) {
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i++) {
		h ^= static_cast<uint8_t>(p[i]);
		h *= 16777619u;
	}
	return h;
}

static void Die(const char *what) {
	perror(what);
	fflush(stderr);
	_exit(1);
}

Storage::~Storage() {
	if (log_fd_ >= 0) close(log_fd_);
}

bool Storage::Open(const std::string &dir, bool do_fsync, StorageState *out) {
	dir_ = dir;
	fsync_ = do_fsync;
	if (!MakeDirs(dir_)) {
		perror("ERROR: cannot create data dir");
		return false;
	}

	std::ifstream meta(dir_ + "/meta");
	if (meta) {
		meta >> out->term >> out->voted_for;
	}

	log_fd_ = open((dir_ + "/log").c_str(), O_RDWR | O_CREAT, 0644);
	if (log_fd_ < 0) {
		perror("ERROR: cannot open log");
		return false;
	}
	struct stat st;
	if (fstat(log_fd_, &st) < 0) {
		perror("ERROR: fstat log");
		return false;
	}
	std::string data(static_cast<size_t>(st.st_size), '\0');
	size_t got = 0;
	while (got < data.size()) {
		ssize_t r = pread(log_fd_, &data[got], data.size() - got, got);
		if (r <= 0) {
			perror("ERROR: read log");
			return false;
		}
		got += r;
	}

	size_t off = 0;
	while (off + kRecord <= data.size()) {
		uint32_t stored;
		memcpy(&stored, data.data() + off + kBody, 4);
		if (ntohl(stored) != Fnv1a(data.data() + off, kBody)) {
			break;
		}
		Reader r(data.data() + off, kBody);
		LogEntry e;
		e.Decode(r);
		out->entries.push_back(e);
		off += kRecord;
	}
	if (off != data.size()) {
		fprintf(stderr, "storage: dropping %zu bytes of torn log tail\n", data.size() - off);
		if (ftruncate(log_fd_, off) < 0) Die("ERROR: ftruncate");
		Sync();
	}
	return true;
}

void Storage::SaveMeta(int64_t term, int32_t voted_for) {
	std::string tmp = dir_ + "/meta.tmp";
	std::string body = std::to_string(term) + " " + std::to_string(voted_for) + "\n";
	int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) Die("ERROR: open meta.tmp");
	if (write(fd, body.data(), body.size()) != static_cast<ssize_t>(body.size())) Die("ERROR: write meta");
	if (fsync_ && fsync(fd) < 0) Die("ERROR: fsync meta");
	close(fd);
	if (rename(tmp.c_str(), (dir_ + "/meta").c_str()) < 0) Die("ERROR: rename meta");
	if (fsync_) {
		int dfd = open(dir_.c_str(), O_RDONLY);
		if (dfd >= 0) {
			fsync(dfd);
			close(dfd);
		}
	}
}

void Storage::Write(int64_t first_index, const LogEntry *entries, size_t n) {
	if (n == 0) return;
	std::string buf(n * kRecord, '\0');
	for (size_t i = 0; i < n; i++) {
		Writer w;
		entries[i].Encode(w);
		char *rec = &buf[i * kRecord];
		memcpy(rec, w.Data().data(), kBody);
		uint32_t c = htonl(Fnv1a(rec, kBody));
		memcpy(rec + kBody, &c, 4);
	}
	off_t off = static_cast<off_t>((first_index - 1) * static_cast<int64_t>(kRecord));
	size_t done = 0;
	while (done < buf.size()) {
		ssize_t r = pwrite(log_fd_, buf.data() + done, buf.size() - done, off + done);
		if (r <= 0) Die("ERROR: pwrite log");
		done += r;
	}
}

void Storage::Truncate(int64_t last_index) {
	if (ftruncate(log_fd_, static_cast<off_t>(last_index * static_cast<int64_t>(kRecord))) < 0) {
		Die("ERROR: ftruncate log");
	}
}

void Storage::Sync() {
	if (fsync_ && fsync(log_fd_) < 0) Die("ERROR: fsync log");
}
