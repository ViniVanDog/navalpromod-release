#include "update.h"

#include "config.h"
#include "log.h"
#include "service.h"
#include "sys.h"
#include "web.h"

#include <array>
#include <cstdio>

namespace promod {

namespace {

const char* const kSource = "promod_server.update";
constexpr double kRetrySeconds = 6 * 3600;
constexpr double kScriptSeconds = 900;

std::optional<std::array<long, 3>> parse_version(const std::string& text) {
    std::array<long, 3> parts{};
    std::size_t start = 0;
    for (int i = 0; i < 3; ++i) {
        const std::size_t end = i < 2 ? text.find('.', start) : text.size();
        if (end == std::string::npos || end == start || end - start > 6) return std::nullopt;
        long value = 0;
        for (std::size_t j = start; j < end; ++j) {
            if (text[j] < '0' || text[j] > '9') return std::nullopt;
            value = value * 10 + (text[j] - '0');
        }
        parts[i] = value;
        start = end + 1;
    }
    return parts;
}

}  // namespace

bool version_valid(const std::string& text) { return parse_version(text).has_value(); }

bool newer_version(const std::string& candidate, const std::string& current) {
    const auto a = parse_version(candidate), b = parse_version(current);
    return a && b && *a > *b;
}

std::optional<double> iso_seconds(const std::string& text) {
    int year, month, day, hour, minute, second;
    char tail = 0;
    if (text.size() != 20 || std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%c", &year, &month, &day, &hour, &minute,
                                         &second, &tail) != 7 || tail != 'Z')
        return std::nullopt;
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return std::nullopt;
    // Days from 1970-01-01 (civil calendar, no time zone library).
    const int y = year - (month <= 2);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = static_cast<long long>(era) * 146097 + doe - 719468;
    return static_cast<double>(days * 86400 + hour * 3600 + minute * 60 + second);
}

std::string update_notice(const std::string& latest) {
    return std::string("This server runs Promod ") + kVersion + "; " + latest + " is out. Host: please update.";
}

Updates::Updates(const Config& config, Promod& promod) : config_(config), promod_(promod) {
    script = [this](const std::string& master, const std::string& version) {
        // The script checks against the signed manifest itself: newer than
        // this server, and published delay_days ago (the master's own
        // "published" only decides when to ask).
        return std::vector<std::string>{"bash", (server_root() / "tools" / "update.sh").u8string(), "--master", master,
                                        "--version", version, "--root", server_root().parent_path().u8string(),
                                        "--current", kVersion, "--delay-days", std::to_string(config_.update_delay_days)};
    };
}

void Updates::heard(const json& latest, const std::string& master) {
    if (config_.update_auto == "off" || !latest.is_object()) return;
    const json version = get(latest, "version", json());
    if (!version.is_string() || !newer_version(version.get<std::string>(), kVersion)) return;
    const json published = get(latest, "published", json());
    std::string text;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (latest_ == version.get<std::string>()) return;
        latest_ = version.get<std::string>();
        published_ = published.is_string() && iso_seconds(published.get<std::string>()) ? published.get<std::string>() : "";
        master_ = master;
        text = latest_;
    }
    log_info("Promod " + text + " is out; this server runs " + kVersion + " (see Updating in the hosting guide)", kSource);
    std::lock_guard<std::recursive_mutex> guard(promod_.lock);
    promod_.notice = update_notice(text);
}

std::string Updates::available() const {
    std::lock_guard<std::mutex> guard(lock_);
    return latest_;
}

json Updates::status() const {
    std::lock_guard<std::mutex> guard(lock_);
    return json{{"version", kVersion},
                {"latest", latest_.empty() ? json(nullptr) : json(latest_)},
                {"published", published_.empty() ? json(nullptr) : json(published_)},
                {"auto", config_.update_auto},
                {"delayDays", config_.update_delay_days}};
}

bool Updates::idle() {
    std::lock_guard<std::recursive_mutex> guard(promod_.lock);
    return promod_.sessions.empty() || (promod_.phase == "waiting" && promod_.present().empty());
}

bool Updates::maybe_install(double now) {
    std::string version, master, published;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (config_.update_auto != "on" || latest_.empty() || now < retry_after_) return false;
        version = latest_;
        master = master_;
        published = published_;
    }
    const auto when = iso_seconds(published);
    if (!when || now < *when + config_.update_delay_days * 86400.0) return false;
    if (!idle()) return false;
    log_info("updating to Promod " + version + " from " + master + " (log: " + (config_.state / "update.log").u8string() + ")",
             kSource);
    std::optional<int> code;
    try {
        // Its own process group: on a timeout curl and tar go with bash.
        Process process(script(master, version), config_.state / "update.log", true);
        code = process.wait(kScriptSeconds);
        if (!code) {
            process.kill();
            process.wait(5);
        }
    } catch (const std::exception& error) {
        log_warning(std::string("update could not start: ") + error.what(), kSource);
    }
    if (code && *code == 0) return true;
    log_warning("update to " + version + " failed (see update.log); trying again in 6 hours", kSource);
    std::lock_guard<std::mutex> guard(lock_);
    retry_after_ = now + kRetrySeconds;
    return false;
}

}  // namespace promod
