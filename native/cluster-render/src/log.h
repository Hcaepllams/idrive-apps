/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
/* Logging to stderr (the journal under systemd), and optionally to a file
 * that outlives the journal's few minutes on the unit (log_to_file). */
#ifndef CLD_LOG_H
#define CLD_LOG_H

#include <stdint.h>
#include <sys/types.h>
#include <atomic>
#include <string>
#include <vector>

namespace cld {

extern int log_verbose;
/* Errors logged so far (tests check it). */
extern std::atomic<int> log_errors;
/* The name each line carries in the journal. */
extern const char *log_name;

/* Monotonic milliseconds. */
int64_t now_ms();

void log(char level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* The last lines logged, kept for the control socket's owner (from any
 * thread). Appends lines after sequence number *seq to out and advances
 * *seq; a *seq of 0 gets the whole backlog. */
void log_lines_since(uint64_t *seq, std::vector<std::string> *out);

/* From now on every line is also appended to path as
 * "YYYY-MM-DD HH:MM:SS.mmm L text" (UTC wall clock, L the level letter),
 * the file opened for each line and closed again. A line that would take
 * the file past max_bytes first renames it to path.1, replacing that, and
 * starts a new one: at most about twice max_bytes on disk. The first line
 * has name, version (when not empty) and the pid; returns whether it was
 * written. A line the file system refuses because it is read-only or full
 * is dropped without a word, and the next line tries again. Any other
 * failure is one warning to stderr and file logging stops; nothing else
 * changes. An empty path, or a second call, ends the previous file.
 *
 * The file is on flash on the unit: it takes at most kLogFileBytesPerS
 * bytes a second, with kLogFileBurst bytes in reserve. Lines past that go
 * to stderr only (as do lines past a full queue), and once kLogFileResume
 * bytes of budget have come back one line says how many were left out. */
static const size_t kLogFileBytesPerS = 512;
static const size_t kLogFileBurst = 64 * 1024;
static const size_t kLogFileResume = 4 * 1024;
bool log_to_file(const std::string &path, size_t max_bytes, const char *name, const char *version);

/* Waits until every line queued for the log file has been written. */
void log_flush_file();

/* The calls the log file goes through; host tests swap them to fail as a
 * read-only or full file system does. */
struct LogFileCalls {
    int (*open_file)(const char *path, int flags, mode_t mode);
    ssize_t (*write_file)(int fd, const void *buf, size_t n);
    int (*rename_file)(const char *from, const char *to);
};
extern LogFileCalls log_file_calls;
/* The clock the log file's byte budget runs on (monotonic ms); host tests
 * swap it. */
extern int64_t (*log_file_clock)();

/* log_file_kb in bytes: 16 to 16384 KB, otherwise (with a warning) 512 KB,
 * so a log setting never stops a service. */
size_t log_file_cap(long kb);

/* A line that can repeat every frame, logged at most once every gap_ms:
 * due() says whether it goes now, and *skipped how many did not since. */
struct LogEvery {
    int64_t last_ms = -1;
    uint64_t skipped = 0;
    bool due(int64_t now_ms, int64_t gap_ms, uint64_t *skipped_since)
    {
        if (last_ms >= 0 && now_ms - last_ms < gap_ms) {
            skipped++;
            return false;
        }
        last_ms = now_ms;
        *skipped_since = skipped;
        skipped = 0;
        return true;
    }
};

/* "YYYY-MM-DD HH:MM:SS.mmm", UTC, for milliseconds since the epoch. */
std::string utc_time(int64_t unix_ms);

}  // namespace cld

#define log_error(...) ::cld::log('E', __VA_ARGS__)
#define log_warn(...)  ::cld::log('W', __VA_ARGS__)
#define log_info(...)  ::cld::log('I', __VA_ARGS__)
#define log_debug(...) do { if (::cld::log_verbose) ::cld::log('D', __VA_ARGS__); } while (0)

#endif
