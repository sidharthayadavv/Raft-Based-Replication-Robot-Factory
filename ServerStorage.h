#ifndef __SERVER_STORAGE_H__
#define __SERVER_STORAGE_H__

#include <cstdint>
#include <string>
#include <vector>

#include "Messages.h"

// What survives a crash.
struct StorageState {
	int64_t term = 0;
	int32_t voted_for = -1;
	std::vector<LogEntry> entries;	// entries[0] is log index 1
};

// Durable Raft state in <dir>/:
//   meta  "term voted_for", replaced atomically (write tmp, fsync, rename)
//   log   fixed-size 28-byte records, record i = log index i+1, each with a
//         checksum so a torn tail write is detected and dropped on restart.
// Any I/O failure kills the process (crash-stop is our failure model).
class Storage {
public:
	~Storage();
	bool Open(const std::string &dir, bool do_fsync, StorageState *out);
	void SaveMeta(int64_t term, int32_t voted_for);
	// Writes entries at log indexes [first_index, first_index + n). Not durable until Sync().
	void Write(int64_t first_index, const LogEntry *entries, size_t n);
	// Drops every entry after last_index.
	void Truncate(int64_t last_index);
	void Sync();
private:
	std::string dir_;
	int log_fd_ = -1;
	bool fsync_ = true;
};

#endif // #ifndef __SERVER_STORAGE_H__
