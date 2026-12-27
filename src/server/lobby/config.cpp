#include "config.h"

#include "auth.h"

#include <cctype>
#include <cstdlib>

namespace promod {

namespace {

// An inline comment starts at ';' or '#' after whitespace (configparser's
// inline_comment_prefixes); a line starting with one is a comment.
std::string strip_inline_comment(const std::string& value) {
    for (std::size_t i = 1; i < value.size(); ++i) {
        if ((value[i] == ';' || value[i] == '#') && std::isspace(static_cast<unsigned char>(value[i - 1])))
            return value.substr(0, i);
    }
    return value;
}

bool to_bool(const std::string& value, const std::string& key) {
    const std::string lowered = lower(trim(value));
    if (lowered == "1" || lowered == "on" || lowered == "yes" || lowered == "true") return true;
    if (lowered == "0" || lowered == "off" || lowered == "no" || lowered == "false" || lowered.empty()) return false;
    throw PromodError(key + ": expected on or off, not '" + value + "'");
}

fs::path expand_user(const std::string& value) {
    if (!value.empty() && value[0] == '~' && (value.size() == 1 || value[1] == '/' || value[1] == '\\')) {
#ifdef _WIN32
        const char* home = std::getenv("USERPROFILE");
#else
        const char* home = std::getenv("HOME");
#endif
        if (home) return fs::path(home) / fs::u8path(value.size() > 2 ? value.substr(2) : "");
    }
    return fs::u8path(value);
}

struct Section {
    const std::map<std::string, std::string>* values = nullptr;
    bool has(const std::string& key) const { return values && values->count(key); }
    std::string get(const std::string& key, const std::string& fallback) const {
        if (!values) return fallback;
        const auto found = values->find(key);
        return found == values->end() ? fallback : found->second;
    }
};

// Settings that moved from server.cfg into the ruleset (config.py MOVED).
const std::map<std::pair<std::string, std::string>, std::string> kMoved = {
    {{"server", "min_per_team"}, "format.minPerTeam"}, {{"server", "round_minutes"}, "format.roundMinutes"},
    {{"server", "intermission"}, "format.intermission"}, {{"sailing", "model"}, "sailing.model"},
    {{"sailing", "heel_scale"}, "sailing.heelScale"}, {{"sailing", "sail_rate_scale"}, "sailing.sailRateScale"},
    {{"sailing", "nostalgia_table"}, "nothing: Promod's NOSTALGIA sailing table is the same on every server; "
                                     "sailing.heelScale and sailing.sailRateScale"},
    {{"battle", "flooding_scale"}, "battle.floodingScale"}, {{"battle", "cannon_flight_scale"}, "battle.cannonFlightScale"},
    {{"battle", "cannon_dispersion_scale"}, "battle.cannonDispersionScale"},
    {{"battle", "fire_chance_scale"}, "battle.fireChanceScale"}, {{"battle", "repair_uses"}, "battle.repairUses"},
    {{"server", "daylight"}, "battle.daylight"}, {{"server", "spawn_random"}, "battle.spawnRandom"},
    {{"server", "spawn_distance_min"}, "battle.spawnDistanceMin"},
    {{"server", "spawn_distance_max"}, "battle.spawnDistanceMax"},
    {{"server", "spawn_gap_min"}, "battle.spawnGapMin"}, {{"server", "spawn_gap_max"}, "battle.spawnGapMax"},
    {{"server", "spawn_angle"}, "battle.spawnAngle"}, {{"server", "bot_skill"}, "battle.botSkill"},
    {{"server", "bot_skill_spread"}, "battle.botSkillSpread"}, {{"server", "bot_max_on_player"}, "battle.botMaxOnPlayer"},
    {{"server", "bot_repairs"}, "battle.botRepairs"}};

void refuse_moved(const Ini& ini, const std::string& ruleset_id) {
    for (const char* section : {"server", "sailing", "battle"}) {
        const auto found = ini.find(section);
        if (found == ini.end()) continue;
        const std::string name = section;
        for (const auto& [key, value] : found->second) {
            const auto moved = kMoved.find({name, key});
            if (moved != kMoved.end())
                throw PromodError("[" + name + "] " + key + " moved to the ruleset: " + moved->second + " in rulesets/" +
                                  ruleset_id + "/ruleset.json (see docs/hosts/Hosting a server.md)");
            if (name == "sailing" && (key == "nostalgia_database" || key == "nostalgia_ship_data"))
                throw PromodError("[sailing] " + key + " moved to [paths]");
            if (name != "server")
                throw PromodError("[" + name + "] " + key + ": unknown; [" + name + "] settings live in the ruleset now");
        }
    }
}

}  // namespace

void apply_ruleset(Config& config, const Ruleset& ruleset) {
    const json& v = ruleset.values;
    config.rules = std::make_shared<const Ruleset>(ruleset);
    config.ruleset = ruleset.id;
    config.min_per_team = static_cast<int>(v.at("format.minPerTeam").get<long long>());
    config.ready_up = v.at("format.readyUp").get<bool>();
    config.round_minutes = v.at("format.roundMinutes").get<double>();
    config.intermission = v.at("format.intermission").get<double>();
    config.sailing_model = v.at("sailing.model").get<std::string>();
    config.heel_scale = v.at("sailing.heelScale").get<double>();
    config.sail_rate_scale = v.at("sailing.sailRateScale").get<double>();
    config.flooding_scale = v.at("battle.floodingScale").get<double>();
    config.cannon_flight_scale = v.at("battle.cannonFlightScale").get<double>();
    config.cannon_dispersion_scale = v.at("battle.cannonDispersionScale").get<double>();
    config.fire_chance_scale = v.at("battle.fireChanceScale").get<double>();
    config.repair_uses = static_cast<int>(v.at("battle.repairUses").get<long long>());
    config.nostalgia_table = ruleset.files.at("nostalgia_sailing.tsv");
    // Optional in a ruleset: left out, the defaults in config.h.
    const auto optional = [&](const char* key, const json& fallback) { return v.contains(key) ? v.at(key) : fallback; };
    config.vote_seconds = optional("format.voteSeconds", 15).get<double>();
    config.auto_grow = optional("format.autoGrow", false).get<bool>();
    config.daylight_hold = optional("battle.daylight", "sweep").get<std::string>() == "hold";
    config.spawn_random = optional("battle.spawnRandom", true).get<bool>();
    config.spawn_distance_min = optional("battle.spawnDistanceMin", 400).get<double>();
    config.spawn_distance_max = optional("battle.spawnDistanceMax", std::max(800.0, config.spawn_distance_min)).get<double>();
    config.spawn_gap_min = optional("battle.spawnGapMin", 2).get<double>();
    config.spawn_gap_max = optional("battle.spawnGapMax", std::max(3.0, config.spawn_gap_min)).get<double>();
    config.spawn_angle = optional("battle.spawnAngle", 45).get<double>();
    config.leak_repair_scale = optional("battle.leakRepairScale", 2.5).get<double>();
    config.leak_repair_stopped = optional("battle.leakRepairStopped", 3.0).get<double>();
    config.bot_skill = optional("battle.botSkill", 0.7).get<double>();
    config.bot_skill_spread = optional("battle.botSkillSpread", 0.1).get<double>();
    config.bot_max_on_player = static_cast<int>(optional("battle.botMaxOnPlayer", 0).get<long long>());
    config.bot_repairs = optional("battle.botRepairs", false).get<bool>();
    config.bot_match_aim = optional("battle.botMatchAim", true).get<bool>();
    config.bot_max_miss = optional("battle.botMaxMiss", 0.02).get<double>();
    if (config.spawn_distance_min > config.spawn_distance_max || config.spawn_gap_min > config.spawn_gap_max)
        throw PromodError("ruleset " + ruleset.id + ": spawn minimums must not be above their maximums");
}

Ini parse_ini(const std::string& text) {
    Ini ini;
    std::string section, key;
    bool in_section = false;
    std::size_t start = 0;
    int number = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? text.size() + 1 : end + 1;
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (number == 1 && starts_with(line, "\xEF\xBB\xBF")) line = line.substr(3);
        const std::string stripped = trim(line);
        if (stripped.empty() || stripped[0] == ';' || stripped[0] == '#') {
            continue;
        }
        if (!key.empty() && std::isspace(static_cast<unsigned char>(line[0]))) {
            std::string& value = ini[section][key];
            value += "\n" + trim(strip_inline_comment(stripped));
            continue;
        }
        if (stripped.front() == '[' && stripped.find(']') != std::string::npos) {
            section = stripped.substr(1, stripped.find(']') - 1);
            in_section = true;
            ini[section];
            key.clear();
            continue;
        }
        const std::size_t delimiter = stripped.find_first_of("=:");
        if (!in_section) throw PromodError("File contains no section headers (line " + std::to_string(number) + ")");
        if (delimiter == std::string::npos || delimiter == 0)
            throw PromodError("cannot parse line " + std::to_string(number) + ": " + stripped);
        key = lower(trim(stripped.substr(0, delimiter)));
        ini[section][key] = trim(strip_inline_comment(stripped.substr(delimiter + 1)));
    }
    return ini;
}

bool literal_ipv4(const std::string& text) {
    int parts = 0;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = text.find('.', start);
        const std::string part = text.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty() || part.size() > 3 || (part.size() > 1 && part[0] == '0')) return false;
        for (char c : part)
            if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        if (std::atoi(part.c_str()) > 255) return false;
        ++parts;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return parts == 4;
}

Config load_config(const fs::path& path, const std::optional<fs::path>& ruleset_root) {
    std::string text;
    try {
        text = read_file(path);
    } catch (const PromodError&) {
        throw PromodError("cannot read " + path.string());
    }
    const Ini ini = parse_ini(text);
    const auto section = [&](const char* name) {
        const auto found = ini.find(name);
        return Section{found == ini.end() ? nullptr : &found->second};
    };
    const Section server = section("server"), paths = section("paths"), master = section("master"),
                  update = section("update"), demos = section("demos");
    const fs::path base = fs::absolute(path).parent_path();
    Config config;
    try {
        const std::string name = utf8_prefix(trim(server.get("name", config.name)), 48);
        if (!name.empty()) config.name = name;
        config.bind = server.get("bind", config.bind);
        config.port = static_cast<int>(parse_int(server.get("port", std::to_string(config.port)), "port"));
        config.public_ip = trim(server.get("public_ip", ""));
        config.password = server.get("password", "");
        config.max_players = static_cast<int>(parse_int(server.get("max_players", std::to_string(config.max_players)), "max_players"));
        config.players_per_ip = static_cast<int>(parse_int(server.get("players_per_ip", std::to_string(config.players_per_ip)), "players_per_ip"));
        config.connections_per_ip = static_cast<int>(parse_int(server.get("connections_per_ip", std::to_string(config.connections_per_ip)), "connections_per_ip"));
        config.ready_up_timeout = static_cast<int>(parse_int(server.get("ready_up_timeout", std::to_string(config.ready_up_timeout)), "ready_up_timeout"));
        config.verify_steam = to_bool(server.get("verify_steam", "off"), "verify_steam");
        config.steam_ticket_ip = to_bool(server.get("steam_ticket_ip", "on"), "steam_ticket_ip");
        config.tls_port = static_cast<int>(parse_int(server.get("tls_port", "0"), "tls_port"));
        {
            const std::string bots = trim(server.get("bots", "off"));
            if (bots != "off" && bots != "fill") throw PromodError("bots must be off or fill, not \"" + bots + "\"");
            config.bots = bots == "fill";
        }
        config.ruleset = trim(server.get("ruleset", config.ruleset));
        refuse_moved(ini, config.ruleset);
        config.motd = utf8_prefix(trim(server.get("motd", "")), 200);
        config.region = utf8_prefix(trim(server.get("region", "")), 16);
        config.admin_port = static_cast<int>(parse_int(server.get("admin_port", "0"), "admin_port"));
        config.steam_game_port = static_cast<int>(parse_int(server.get("steam_game_port", "0"), "steam_game_port"));
        if (paths.has("gamedata")) config.gamedata = expand_user(paths.get("gamedata", ""));
        if (paths.has("datapack")) config.datapack = expand_user(paths.get("datapack", ""));
        if (paths.has("arenas")) config.arenas = expand_user(paths.get("arenas", ""));
        if (paths.has("state")) config.state = expand_user(paths.get("state", ""));
        if (paths.has("listener")) config.listener = expand_user(paths.get("listener", ""));
        if (paths.has("steam_bridge")) config.steam_bridge = expand_user(paths.get("steam_bridge", ""));
        if (!trim(paths.get("tls_cert", "")).empty()) config.tls_cert = expand_user(trim(paths.get("tls_cert", "")));
        if (!trim(paths.get("tls_key", "")).empty()) config.tls_key = expand_user(trim(paths.get("tls_key", "")));
        if (!trim(paths.get("rulesets", "")).empty()) config.rulesets = expand_user(trim(paths.get("rulesets", "")));
        if (!trim(paths.get("nostalgia_database", "")).empty())
            config.nostalgia_database = expand_user(trim(paths.get("nostalgia_database", "")));
        if (!trim(paths.get("nostalgia_ship_data", "")).empty())
            config.nostalgia_ship_data = expand_user(trim(paths.get("nostalgia_ship_data", "")));
        config.allow_preview = to_bool(server.get("allow_preview", "on"), "allow_preview");
        config.visitors_watch = to_bool(server.get("visitors_watch", "off"), "visitors_watch");
        config.network_only = to_bool(server.get("network_only", "off"), "network_only");
        config.networks = split_list(server.get("networks", ""));
        config.maps = split_list(server.get("maps", ""));
        config.demo_record = to_bool(demos.get("record", "off"), "record");
        config.demo_most = parse_int(demos.get("most", std::to_string(config.demo_most)), "most");
        config.demo_megabytes = parse_int(demos.get("megabytes", std::to_string(config.demo_megabytes)), "megabytes");
        config.masters = split_list(master.get("urls", ""));
        config.update_auto = trim(update.get("auto", config.update_auto));
        config.update_delay_days =
            static_cast<int>(parse_int(update.get("delay_days", std::to_string(config.update_delay_days)), "delay_days"));
    } catch (const PromodError& error) {
        throw PromodError(path.string() + ": " + error.what());
    }
    const auto resolve = [&](fs::path& value, const fs::path& root) {
        if (!value.is_absolute()) value = fs::weakly_canonical(root / value);
    };
    for (fs::path* value : {&config.gamedata, &config.datapack, &config.arenas, &config.state, &config.listener,
                            &config.steam_bridge})
        resolve(*value, base);
    if (!config.tls_cert.empty()) resolve(config.tls_cert, base);
    if (!config.tls_key.empty()) resolve(config.tls_key, base);
    if (config.rulesets) resolve(*config.rulesets, base);
    if (config.nostalgia_database) resolve(*config.nostalgia_database, base);
    if (config.nostalgia_ship_data) resolve(*config.nostalgia_ship_data, base);
    try {
        apply_ruleset(config, load_ruleset(config.ruleset, ruleset_root ? *ruleset_root : promod::ruleset_root(), std::nullopt, config.rulesets));
    } catch (const PromodError& error) {
        throw PromodError(path.string() + ": " + error.what());
    }
    validate(config);
    return config;
}

void validate(const Config& config) {
    for (const std::string& network : config.networks) parse_network(network);
    if (config.port < 1 || config.port > 65535 || config.admin_port < 0 || config.admin_port > 65535)
        throw PromodError("port must be 1-65535");
    if (!config.public_ip.empty() && !literal_ipv4(config.public_ip))
        throw PromodError("public_ip must be a literal IPv4 address (the game client needs one)");
    if (config.min_per_team < 1 || config.min_per_team > 25) throw PromodError("min_per_team must be 1-25");
    if (config.max_players < 2 || config.max_players > 64) throw PromodError("max_players must be 2-64");
    if (config.players_per_ip < 0 || config.players_per_ip > 64) throw PromodError("players_per_ip must be 0-64 (0: no limit)");
    if (config.ready_up_timeout < 0 || config.ready_up_timeout > 3600)
        throw PromodError("ready_up_timeout must be 0-3600 seconds (0: wait for everyone)");
    if (config.connections_per_ip < 0 || config.connections_per_ip > 256)
        throw PromodError("connections_per_ip must be 0-256 (0: no limit)");
    if (config.tls_port < 0 || config.tls_port > 65535 || (config.tls_port && (config.tls_port == config.port ||
                                                                               config.tls_port == config.admin())))
        throw PromodError("tls_port must be 0 (none) or a TCP port other than port and admin_port");
    if (config.sailing_model != "nostalgia" && config.sailing_model != "legacy")
        throw PromodError("sailing model must be 'nostalgia' or 'legacy'");
    if (!(config.round_minutes >= 1 && config.round_minutes <= 60) ||
        !(config.intermission >= 3 && config.intermission <= 300))
        throw PromodError("round_minutes 1-60, intermission 3-300 s");
    const std::pair<const char*, double> scales[] = {
        {"flooding_scale", config.flooding_scale}, {"cannon_flight_scale", config.cannon_flight_scale},
        {"cannon_dispersion_scale", config.cannon_dispersion_scale}, {"fire_chance_scale", config.fire_chance_scale}};
    for (const auto& [key, value] : scales)
        if (!(value >= 0 && value <= 10)) throw PromodError(std::string(key) + " must be 0-10");
    if (config.repair_uses < 0 || config.repair_uses > 100) throw PromodError("repair_uses must be 0-100");
    if (config.demo_most < 0 || config.demo_most > 100000 || config.demo_megabytes < 0 || config.demo_megabytes > 10000000)
        throw PromodError("[demos] most must be 0-100000 and megabytes 0-10000000 (0: no limit)");
    for (const std::string& url : config.masters)
        if (!starts_with(url, "http://") && !starts_with(url, "https://"))
            throw PromodError("master urls must start with http:// or https://");
    if (config.update_auto != "off" && config.update_auto != "notify" && config.update_auto != "on")
        throw PromodError("[update] auto must be off, notify or on");
#ifdef _WIN32
    if (config.update_auto == "on")
        throw PromodError("[update] auto = on needs Linux; on Windows use notify and update by hand");
#endif
    if (config.update_delay_days < 0 || config.update_delay_days > 60) throw PromodError("[update] delay_days must be 0-60");
}

}  // namespace promod
