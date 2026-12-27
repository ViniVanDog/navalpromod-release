#include "log.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace promod {

namespace {
LogLevel threshold = LogLevel::Info;
std::mutex lock;
std::string* copied = nullptr;

const char* name(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO";
        case LogLevel::Warning: return "WARNING";
        default: return "ERROR";
    }
}
}  // namespace

void set_log_level(LogLevel level) { threshold = level; }

void copy_log_to(std::string* text) {
    std::lock_guard<std::mutex> guard(lock);
    copied = text;
}

void log_line(LogLevel level, const std::string& source, const std::string& message) {
    if (level < threshold) return;
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const int millis = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &local);
    std::lock_guard<std::mutex> guard(lock);
    std::fprintf(stderr, "%s,%03d %s %s: %s\n", stamp, millis, name(level), source.c_str(), message.c_str());
    std::fflush(stderr);
    if (copied) *copied += message + "\n";
}

}  // namespace promod
