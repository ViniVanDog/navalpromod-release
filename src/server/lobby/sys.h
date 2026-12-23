// Operating-system pieces the lobby needs, for Linux and Windows: secure
// random tokens (Python's secrets), SHA-256 (hashlib), a monotonic clock and
// the battle server process (subprocess.Popen).
#pragma once

#include "common.h"

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace promod {

std::string random_bytes(std::size_t count);
std::string token_hex(std::size_t count);      // secrets.token_hex
std::string token_urlsafe(std::size_t count);  // secrets.token_urlsafe
std::string sha256_hex(const std::string& data);
double monotonic();  // seconds, like time.monotonic()

// threading.Event: set once, waited on with a timeout.
class StopEvent {
public:
    void set();
    bool is_set() const;
    // True when set, at once or within seconds.
    bool wait(double seconds) const;

private:
    mutable std::mutex mutex_;
    mutable std::condition_variable changed_;
    bool set_ = false;
};

// A log a child appends to across restarts (battle.log) is kept below
// this: rotate_log moves one over `limit` bytes to <log>.1 (replacing an
// older .1). held_open: a running child appends to it, so it is copied to
// .1 and emptied in place (a line written in between is lost); else it is
// renamed, before it is opened again. Best effort: a log that cannot be
// moved (on Windows, a closed one still open elsewhere) is left to grow,
// and the older .1 is kept.
constexpr std::uintmax_t kLogKeepBytes = 50ull * 1024 * 1024;
void rotate_log(const fs::path& log, std::uintmax_t limit = kLogKeepBytes, bool held_open = false);

// A child process with stdout and stderr appended to a log file.
class Process {
public:
    // own_group: the child leads a process group of its own (POSIX), and
    // terminate()/kill() signal the whole group, its children included.
    Process(const std::vector<std::string>& command, const fs::path& log, bool own_group = false);
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // The exit code once it has ended, else nothing.
    std::optional<int> poll();
    void terminate();  // SIGTERM; TerminateProcess on Windows
    void kill();       // SIGKILL; TerminateProcess on Windows
    // The exit code, or nothing if it is still running after seconds.
    std::optional<int> wait(double seconds);

private:
    std::optional<int> code_;
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int pid_ = -1;
    bool group_ = false;
#endif
};

}  // namespace promod
