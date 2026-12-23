// Promod releases a master announces. A master's register and heartbeat
// replies carry "latest": {version, protocol, published}; the master read it
// from the project's signed release.json. Here it is only a notice (log,
// /promod/info updateAvailable, battle chat, admin version): nothing is
// trusted from it. With [update] auto = on, tools/update.sh fetches the
// release itself, checks its signature with openssl and unpacks it; the
// server then exits with kUpdatedExit so its service starts it again.
#pragma once

#include "common.h"

#include <mutex>

namespace promod {

struct Config;
class Promod;

constexpr int kUpdatedExit = 75;

bool version_valid(const std::string& text);  // "1.2.3", each part 0-999999
bool newer_version(const std::string& candidate, const std::string& current);
// "YYYY-MM-DDTHH:MM:SSZ" as Unix seconds, or nothing.
std::optional<double> iso_seconds(const std::string& text);
// The battle chat line for an outdated server.
std::string update_notice(const std::string& latest);

class Updates {
public:
    Updates(const Config& config, Promod& promod);
    // A master's "latest" (anything else is ignored).
    void heard(const json& latest, const std::string& master);
    std::string available() const;  // a newer version than this server's, or ""
    json status() const;            // for promod-server admin version
    // With auto = on, the release is old enough and the server idle: run
    // tools/update.sh. True when the files were replaced.
    bool maybe_install(double now);
    bool idle();

    std::function<std::vector<std::string>(const std::string& master, const std::string& version)> script;

private:
    const Config& config_;
    Promod& promod_;
    mutable std::mutex lock_;
    std::string latest_, published_, master_;
    double retry_after_ = 0;
};

}  // namespace promod
