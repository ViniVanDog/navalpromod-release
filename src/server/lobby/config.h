// server.cfg: promod_server/config.py. Relative paths are relative to the
// folder holding server.cfg (nostalgia_table: to the server folder).
#pragma once

#include "common.h"
#include "ruleset.h"

#include <map>
#include <memory>

namespace promod {

constexpr int kDefaultPort = 27960;

struct Config {
    std::string name = "Promod server";
    std::string bind = "0.0.0.0";
    int port = kDefaultPort;
    std::string public_ip;
    std::string password;
    int max_players = 16;
    int players_per_ip = 1;  // 0: no limit; Steam-verified players may always share
    int connections_per_ip = 16;  // open HTTP connections one address may hold; 0: no limit
    bool verify_steam = false;
    bool steam_ticket_ip = true;  // refuse a Steam ticket made on another internet connection than its join
    int tls_port = 0;             // the same lobby over TLS on this TCP port (tls.h); 0: none
    fs::path tls_cert, tls_key;   // [paths]; neither: <state>/tls.crt and tls.key, made when missing
    std::string ruleset = "public";        // rulesets/<id>/ruleset.json
    std::shared_ptr<const Ruleset> rules;  // the loaded ruleset; the fields below come from it
    bool auto_grow = false;  // ruleset format.autoGrow
    bool ready_up = false;
    // With the ruleset's ready-up: once both teams are full and at least half
    // of the seated captains are ready, the draft starts after this many
    // seconds even if some are not ([server] ready_up_timeout; 0: never).
    int ready_up_timeout = 120;
    std::string game_build;                // set at start from the game data (use_gamedata)
    int min_per_team = 5;
    double round_minutes = 15;
    double intermission = 12;
    double vote_seconds = 15;  // ruleset format.voteSeconds, for the set and again for the map; 0: no vote
    std::string motd;
    std::string region;
    fs::path gamedata = "gamedata";
    fs::path datapack = "gamedata.pak";
    fs::path arenas = "arenas";
    fs::path state = "state";
    std::optional<fs::path> rulesets;  // the host's own rulesets, searched before the shipped ones
#ifdef _WIN32
    fs::path listener = "native/bin/promod-battle.exe";
#else
    fs::path listener = "native/bin/promod-battle";
#endif
    fs::path steam_bridge = "steam_bridge/steam-auth-bridge";
    int steam_game_port = 0;
    std::string sailing_model = "nostalgia";
    fs::path nostalgia_table = "data/nostalgia_sailing.tsv";
    double heel_scale = 0.5;
    double sail_rate_scale = 1.25;
    std::optional<fs::path> nostalgia_database;
    std::optional<fs::path> nostalgia_ship_data;
    bool allow_preview = true;  // [server] allow_preview: arenas still marked preview (the whole current pack)
    // Whether a visitor (not drafted this round) may watch the battle
    // ([server] visitors_watch; off: only sunk captains watch their team).
    bool visitors_watch = false;
    // [server] network_only = on: joins only from this computer and its own
    // networks (a private address, never a public one). The game's LAN
    // server writes it, so a game without a password is not open to the
    // internet through a forwarded port or a public address.
    bool network_only = false;
    // [server] networks: more networks (25.0.0.0/8) that may join then.
    std::vector<std::string> networks;
    // [demos]: the server's own demo of each round (demos.h).
    bool demo_record = false;
    long long demo_most = 100, demo_megabytes = 2048;
    // [server] bots = fill: a drafted hull no captain claims sails with a bot
    // captain, and one seated captain starts a round (the ruleset's
    // minPerTeam does not apply); off: no bots.
    bool bots = false;
    // From the ruleset (battle.daylight, battle.spawn*, battle.bot*;
    // apply_ruleset). How those bots play: their skill (0..1), each bot's
    // skill give or take bot_skill_spread (0..0.5), at most
    // bot_max_on_player bots chasing one player (0: no cap), and whether they
    // use repair kits (off).
    // daylight: sweep (default) runs the clock back and forth between 9:00
    // and 16:00; hold keeps each round at one hour between them. Random
    // spawns: one layout a round mirrored across the wind for both teams;
    // the teams' centres spawn_distance_min..max metres apart; ships
    // spawn_gap_min..max hull lengths apart; heading up to spawn_angle
    // degrees off the enemy.
    bool daylight_hold = false;
    bool spawn_random = true;
    double spawn_distance_min = 400, spawn_distance_max = 800;
    double spawn_gap_min = 2, spawn_gap_max = 3;
    double spawn_angle = 45;
    double bot_skill = 0.7;
    double bot_skill_spread = 0.1;
    int bot_max_on_player = 0;
    bool bot_repairs = false;
    bool bot_match_aim = true;
    double bot_max_miss = 0.02;
    std::vector<std::string> maps;
    double flooding_scale = 0.2;
    double leak_repair_scale = 2.5;    // Survival's leak repair, under way
    double leak_repair_stopped = 3.0;  // and this much faster again when stopped
    double fire_chance_scale = 0.25;
    int repair_uses = 3;
    double cannon_flight_scale = 1.5;
    double cannon_dispersion_scale = 0.8;
    std::vector<std::string> masters;
    int admin_port = 0;
    std::string update_auto = "notify";  // [update] auto: off, notify (log, info, battle chat), on (install too)
    int update_delay_days = 3;           // [update] delay_days: on waits this long after a release

    int admin() const { return admin_port ? admin_port : port + 9; }
};

// configparser's INI: [section] -> lower-cased key -> value.
using Ini = std::map<std::string, std::map<std::string, std::string>>;
Ini parse_ini(const std::string& text);

Config load_config(const fs::path& path, const std::optional<fs::path>& ruleset_root = std::nullopt);
// The ruleset's values into the config fields the server reads.
void apply_ruleset(Config& config, const Ruleset& ruleset);
void validate(const Config& config);
bool literal_ipv4(const std::string& text);

}  // namespace promod
