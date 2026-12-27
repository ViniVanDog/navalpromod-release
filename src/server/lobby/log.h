// Log lines in Python's logging format: "2026-12-11 10:00:00,123 INFO promod_server: message".
#pragma once

#include <string>

namespace promod {

enum class LogLevel { Debug = 10, Info = 20, Warning = 30, Error = 40 };

void set_log_level(LogLevel level);
void copy_log_to(std::string* text);  // every line there too (tests); null: no more
void log_line(LogLevel level, const std::string& source, const std::string& message);
inline void log_debug(const std::string& m, const std::string& s = "promod_server") { log_line(LogLevel::Debug, s, m); }
inline void log_info(const std::string& m, const std::string& s = "promod_server") { log_line(LogLevel::Info, s, m); }
inline void log_warning(const std::string& m, const std::string& s = "promod_server") { log_line(LogLevel::Warning, s, m); }
inline void log_error(const std::string& m, const std::string& s = "promod_server") { log_line(LogLevel::Error, s, m); }

}  // namespace promod
