// Files exchanged with the battle server: the roster the lobby writes
// (game/battle_roster.py, the player rows Promod uses) and the result it
// reads (game/battle_results.py), with the round scoreboard (results.py) and
// career awards (progression.py).
#pragma once

#include "common.h"

#include <array>
#include <map>

namespace promod {

constexpr double kXpPerKillDamage = 0.02;
constexpr double kAssistHpShare = 0.01;

struct ResultShip {
    std::string name;
    bool bot = false;
    int team = 0;
    std::string preset, status;  // alive, sunk or struck
    double damage_dealt = 0, damage_taken = 0;
    long long kills = 0;
    double crew = 0, crew_start = 0;
    std::map<std::string, double> health;
    std::array<long long, 3> repairs_left{};
    double hull_hp = 0;
    long long killed_by = -1;
    std::map<long long, double> damage_from, crew_from;  // by attacker index
    std::optional<std::array<long long, 4>> ammo_left;
    std::string fleet_owner;
    // Aim accuracy (the result's aim line): FIREs measured, and the median
    // gap from the server's ideal shot as a share of the range.
    long long aim_shots = 0;
    double aim_gap = 0;
    bool lost() const { return status == "sunk" || status == "struck"; }
};

struct BattleResult {
    bool over = false;
    long long win_team = -1;
    double seconds = 0;
    std::vector<ResultShip> ships;
    std::vector<std::string> timed_out;
    std::map<std::string, double> zone_held;  // casefolded name -> seconds
};

std::optional<BattleResult> parse_result(const std::string& text);
fs::path result_path(const fs::path& roster);
std::optional<BattleResult> read_result(const fs::path& roster);
// (Reals, XP) for the ship at index.
std::pair<long long, long long> rewards(const BattleResult& result, std::size_t index);
json round_summary(const std::optional<BattleResult>& result, const std::string& generation, std::optional<int> team,
                   const std::map<std::string, std::string>& ship_names = {});

extern const char* const kCareerCounters[7];
// identities: result ship name -> career key. Returns (awards, stats).
std::pair<std::map<std::string, long long>, json> career_awards(const BattleResult& result,
                                                                const std::map<std::string, std::string>& identities);

struct RosterEntry {
    int team = 0;
    long long nation = 0;
    std::string preset, name;
    std::vector<long long> modules;  // upgrades, books, officer perks
    long long skin = 0, flag = 0;
    std::vector<std::pair<std::string, std::string>> cannons;  // deck group, gun design ('' empty)
    bool bot = false;  // a bot captain's row ("bot"), else a player's

    void validate() const;
    std::string line() const;
};

// How the battle's bots play (the ruleset's battle.botSkill, botSkillSpread,
// botMaxOnPlayer, botRepairs): the roster's "#bots", "#botspread",
// "#botcap" and "#botrepairs" lines (native BotTuning).
struct BotSettings {
    double skill = 0.7;         // 0..1
    double spread = 0.1;        // each bot's skill, give or take this (0..0.5)
    long long max_on_player = 0;  // ceiling on the fair share of bots chasing one player; 0: none
    bool repairs = false;       // bots use repair kits under the players' rules
    bool match_aim = true;      // a bot aims as well as the player it fights
    double max_miss = 0.02;     // no bot aims worse than this (1 sigma, share of range); 0: none
};

// Random spawns (the ruleset's battle.spawn*): the roster's "#spawn" line (native
// SpawnLimits). Distances in metres, gaps in hull lengths, angle in degrees.
struct SpawnSettings {
    double distance_min = 400, distance_max = 800;
    double gap_min = 2, gap_max = 3;
    double angle = 45;
};

struct RosterHead {
    std::optional<std::pair<json, json>> terrain_centre;  // world x, z (as in the catalogue)
    std::optional<std::string> generation, campaign;
    std::string luck;  // the round's shot luck ("#luck", native/common/shot_luck.h); "": the battle server's own chance
    std::map<long long, long long> cosmetic_ranks;  // slot -> 0..11
    std::map<long long, std::string> addresses;     // slot -> IP
    // Each captain's join token (seat_token), required by the battle
    // server: a seat is the captain's own, not anyone's from its address.
    std::map<long long, std::string> tokens;        // slot -> token
    // Every IP the lobby has admitted (players and spectators). The battle
    // server accepts connections only from these addresses.
    std::vector<std::string> allow;
    // The ruleset's item values for this round's set: item id -> effect
    // ("*" every one) -> factor; the battle server scales those effects.
    std::map<long long, std::map<std::string, double>> item_scales;
    std::optional<BotSettings> bots;  // written when the round has bots
    bool daylight_hold = false;       // battle.daylight hold: "#daylight hold"
    std::optional<SpawnSettings> spawn;  // battle.spawnRandom
};
std::string roster_text(const std::vector<RosterEntry>& entries, const RosterHead& head);
// The join token of a seat: from the round's own secret (never sent to a
// client), its generation and the slot; the lobby gives it to that seat's
// captain alone, who joins the battle with it.
std::string seat_token(const std::string& round_key, const std::string& generation, long long slot);
// True when a result's ships are this roster's, one per entry in order, with
// its names and teams.
bool result_matches_roster(const BattleResult& result, const std::vector<RosterEntry>& entries);
void write_roster(const fs::path& path, const std::vector<RosterEntry>& entries, const RosterHead& head);


}  // namespace promod
