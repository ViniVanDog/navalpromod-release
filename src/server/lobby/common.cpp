#include "common.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <climits>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace promod {

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw PromodError("cannot read " + path.string());
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

json read_json(const fs::path& path) {
    try {
        return json::parse(read_file(path));
    } catch (const json::exception& error) {
        throw PromodError(path.string() + ": " + error.what());
    }
}

// std::filesystem::rename refuses an existing target in the Windows build
// (mingw-w64), and MoveFileEx can fail for a moment while the battle server
// has the file open, so it is retried briefly.
void replace_file(const fs::path& temporary, const fs::path& path) {
#ifdef _WIN32
    DWORD why = 0;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
        why = GetLastError();
        Sleep(2);
    }
    const std::string reason = std::system_category().message(static_cast<int>(why));
    std::error_code ignored;
    fs::remove(temporary, ignored);
    throw PromodError("cannot replace " + path.string() + ": " + reason);
#else
    std::error_code error;
    fs::rename(temporary, path, error);
    if (error) throw PromodError("cannot replace " + path.string() + ": " + error.message());
#endif
}

void write_file_atomic(const fs::path& path, const std::string& data) {
    fs::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) throw PromodError("cannot write " + temporary.string());
        out << data;
        if (!out) throw PromodError("cannot write " + temporary.string());
    }
    replace_file(temporary, path);
}

void write_file_private(const fs::path& path, const std::string& data) {
#ifdef _WIN32
    write_file_atomic(path, data);
#else
    const fs::path temporary = path.u8string() + ".tmp";
    fs::remove(temporary);
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw PromodError("cannot write " + temporary.u8string());
    const bool written = ::write(fd, data.data(), data.size()) == static_cast<ssize_t>(data.size());
    ::close(fd);
    if (!written) throw PromodError("cannot write " + temporary.u8string());
    fs::rename(temporary, path);
#endif
}

std::string trim(const std::string& text) {
    std::size_t start = 0, end = text.size();
    while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(start, end - start);
}

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool starts_with(const std::string& text, const std::string& prefix) {
    return text.compare(0, prefix.size(), prefix) == 0;
}

std::vector<std::string> split_list(const std::string& text) {
    std::vector<std::string> items;
    std::string current;
    for (char c : text) {
        if (c == ',' || std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty()) items.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) items.push_back(current);
    return items;
}

long long parse_int(const std::string& text, const std::string& key) {
    const std::string value = trim(text);
    std::size_t start = (!value.empty() && (value[0] == '+' || value[0] == '-')) ? 1 : 0;
    bool ok = value.size() > start;
    for (std::size_t i = start; i < value.size() && ok; ++i) ok = std::isdigit(static_cast<unsigned char>(value[i]));
    if (!ok) throw PromodError("invalid literal for int() with base 10: '" + text + "' (" + key + ")");
    errno = 0;
    const long long number = std::strtoll(value.c_str(), nullptr, 10);
    if (errno == ERANGE) throw PromodError(key + ": number out of range");
    return number;
}

double parse_double(const std::string& text, const std::string& key) {
    const std::string value = trim(text);
    char* end = nullptr;
    errno = 0;
    const double number = value.empty() ? 0 : std::strtod(value.c_str(), &end);
    if (value.empty() || end != value.c_str() + value.size() || std::isnan(number) ||
        lower(value).find("0x") != std::string::npos)
        throw PromodError("could not convert string to float: '" + text + "' (" + key + ")");
    return number;
}

std::size_t utf8_length(const std::string& text) {
    std::size_t count = 0;
    for (unsigned char c : text) count += (c & 0xC0) != 0x80;
    return count;
}

std::string utf8_prefix(const std::string& text, std::size_t n) {
    std::size_t count = 0, i = 0;
    for (; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
            if (count == n) break;
            ++count;
        }
    }
    return text.substr(0, i);
}

long long py_int(const json& value) {
    if (value.is_boolean()) return value.get<bool>() ? 1 : 0;
    if (value.is_number_integer()) return value.get<long long>();
    if (value.is_number_unsigned()) return static_cast<long long>(value.get<std::uint64_t>());
    if (value.is_number_float()) {
        const double number = value.get<double>();
        if (!std::isfinite(number)) throw PromodError("cannot convert float NaN or infinity to integer");
        return static_cast<long long>(std::trunc(number));
    }
    if (value.is_string()) return parse_int(value.get<std::string>(), "int()");
    throw PromodError("int() argument must be a string or a number, not '" + std::string(value.type_name()) + "'");
}

double py_float(const json& value) {
    if (value.is_boolean()) return value.get<bool>() ? 1.0 : 0.0;
    if (value.is_number()) return value.get<double>();
    if (value.is_string()) {
        const std::string text = trim(value.get<std::string>());
        const std::string lowered = lower(text);
        if (lowered == "inf" || lowered == "+inf" || lowered == "infinity" || lowered == "+infinity")
            return HUGE_VAL;
        if (lowered == "-inf" || lowered == "-infinity") return -HUGE_VAL;
        if (lowered == "nan" || lowered == "+nan" || lowered == "-nan") return std::nan("");
        return parse_double(text, "float()");
    }
    throw PromodError("float() argument must be a string or a number, not '" + std::string(value.type_name()) + "'");
}

bool truthy(const json& value) {
    if (value.is_null()) return false;
    if (value.is_boolean()) return value.get<bool>();
    if (value.is_number_float()) return value.get<double>() != 0;
    if (value.is_number()) return value.get<long long>() != 0;
    // json::empty() is false for every string, so a string is measured itself.
    if (value.is_string()) return !value.get_ref<const std::string&>().empty();
    if (value.is_array() || value.is_object()) return !value.empty();
    return true;
}

const json& get(const json& object, std::string_view key, const json& fallback) {
    if (!object.is_object()) return fallback;
    const auto found = object.find(key);
    return found == object.end() ? fallback : *found;
}

const json& get_or(const json& object, std::string_view key, const json& fallback) {
    const json& value = get(object, key, fallback);
    return truthy(value) ? value : fallback;
}

bool exact_file(const fs::path& path) {
    std::error_code error;
    if (!fs::is_regular_file(path, error)) return false;
#ifdef _WIN32
    static std::mutex lock;
    static std::map<std::string, std::set<std::string>> listings;  // folder -> names
    const std::string folder = path.parent_path().u8string();
    std::lock_guard<std::mutex> guard(lock);
    auto found = listings.find(folder);
    if (found == listings.end()) {
        std::set<std::string> names;
        for (const auto& entry : fs::directory_iterator(path.parent_path(), error)) names.insert(entry.path().filename().u8string());
        found = listings.emplace(folder, std::move(names)).first;
    }
    return found->second.count(path.filename().u8string()) != 0;
#else
    return true;
#endif
}

json get(const json& object, std::string_view key, json&& fallback) {
    const json& found = get(object, key, static_cast<const json&>(fallback));
    // Two returns, not a ?: (whose common type is a const json, a copy).
    if (&found == &fallback) return std::move(fallback);
    return found;
}

json get_or(const json& object, std::string_view key, json&& fallback) {
    const json& found = get_or(object, key, static_cast<const json&>(fallback));
    // Two returns, not a ?: (whose common type is a const json, a copy).
    if (&found == &fallback) return std::move(fallback);
    return found;
}

static fs::path& game_path() {
    static fs::path path = [] {
        if (const char* forced = std::getenv("PROMOD_GAMEDATA"); forced && *forced) return fs::path(forced);
        return server_root() / "gamedata";
    }();
    return path;
}

void set_game_dir(const fs::path& path) {
    if (!path.empty()) game_path() = fs::weakly_canonical(path);
}

fs::path game_dir() { return game_path(); }

fs::path game(const std::string& name) { return game_path() / fs::u8path(name); }

static fs::path executable_dir() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH * 4];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return fs::path(std::wstring(buffer, length)).parent_path();
#else
    char buffer[PATH_MAX];
    const ssize_t length = readlink("/proc/self/exe", buffer, sizeof buffer);
    return length > 0 ? fs::path(std::string(buffer, static_cast<std::size_t>(length))).parent_path()
                      : fs::current_path();
#endif
}

fs::path server_root() {
    static const fs::path root = [] {
        if (const char* forced = std::getenv("PROMOD_SERVER_ROOT")) return fs::path(forced);
        for (fs::path dir = executable_dir(); !dir.empty(); dir = dir.parent_path()) {
            if (fs::exists(dir / "data" / "draft_rules.json")) return dir;
            if (dir == dir.parent_path()) break;
        }
        return fs::current_path();
    }();
    return root;
}

fs::path data_dir() { return server_root() / "data"; }

}  // namespace promod
