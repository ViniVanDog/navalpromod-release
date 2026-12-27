// Map catalogue checks, team balance and the career ledger:
// promod_server/model.py, plus rank_profile from progression.py.
#pragma once

#include "common.h"

#include <array>
#include <atomic>
#include <map>
#include <mutex>

struct sqlite3;
struct sqlite3_stmt;

namespace promod {

extern const char* const kCounters[7];  // rounds wins losses draws kills shipsLost hullDamage

std::vector<std::string> map_modes(const json& arena, const json& sets);
// Loads maps.json; checks every enabled arena; sets each arena's "modes".
json load_maps(const fs::path& path, bool allow_preview, const json* sets);
bool team_allowed(const std::array<int, 2>& counts, const json& team, long long size);  // size: seats a team
void validate_terrain(const json& maps, const json& manifest, double scale, const std::string& scene);
json rank_profile(const json& ranks, long long xp);

// state/promod.sqlite3: careers per server (XP, rank, stats), settled rounds
// and the map rotation. Loadouts are the players' own (profile.json).
// Identities that never earned anything are forgotten after this many days.
constexpr long long kIdentityDays = 180;
class Ledger {
public:
    explicit Ledger(const fs::path& path);
    ~Ledger();
    Ledger(const Ledger&) = delete;
    Ledger& operator=(const Ledger&) = delete;

    json stats(const std::string& key);
    // Every state poll asks for every row's career: kept here until the
    // ledger changes (identity() writes, settle()).
    json profile(const std::string& key, const json& ranks);
    // What profile() says of a name that never earned anything.
    static json blank(const std::string& key, const std::string& name, const json& ranks);
    long long identity(const std::string& key, const std::string& name);
    // Pays a round's XP and statistics once; false when already settled.
    bool settle(const std::string& battle, const std::map<std::string, long long>& awards,
                const json& stats = json::object());
    json rotation();
    void save_rotation(const json& state);
    // Each set's arenas over this server's life: the votes for it after a round,
    // and the votes cast in all when it was on offer.
    struct ArenaPast {
        long long votes = 0, ballots = 0;
    };
    std::map<std::pair<std::string, std::string>, ArenaPast> arena_history();  // (set, arena id)
    void add_history(const std::string& set, const std::string& arena, const ArenaPast& more);
    // Goes up whenever a career may read differently (identity() writes,
    // settle()): a state reply built from careers is kept until it moves.
    long long revision() const { return revision_; }

private:
    void exec(const std::string& sql);
    // A statement prepared once and kept (the hot reads); reset after each use.
    sqlite3_stmt* prepared(const char* sql);
    void forget();  // the kept careers, after a round is settled
    std::recursive_mutex lock_;
    sqlite3* db_ = nullptr;
    std::map<std::string, sqlite3_stmt*> statements_;
    std::map<std::string, std::pair<const json*, json>> profiles_;  // key -> (ranks, profile)
    std::atomic<long long> revision_{0};
};

}  // namespace promod
