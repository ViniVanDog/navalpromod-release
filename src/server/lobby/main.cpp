// promod-server: the Promod 5v5 server.
//   promod-server [run] [-c server.cfg] [-v]
//   promod-server admin players|kick|ban|unban|bans|version ...
// It serves the HTTP lobby on TCP <port> and starts the battle server
// (promod-battle) on UDP <port>.
#include "auth.h"
#include "config.h"
#include "datapack.h"
#include "economy.h"
#include "log.h"
#include "model.h"
#include "numbers.h"
#include "service.h"
#include "upgrades.h"
#include "tls.h"
#include "web.h"

#include <atomic>
#include <cmath>
#include <csignal>
#include <ctime>
#include <fstream>
#include <iostream>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <cerrno>
#include <signal.h>
#endif

namespace promod {

namespace {

const char* const kGamedata[] = {"Database/DesignModel/Presets", "extracted/economy/item_templates.json",
                                 "extracted/economy/nostalgia_items.tsv", "extracted/items/modules.txt",
                                 "extracted/ships", "extracted/combat"};

std::vector<std::string> missing_gamedata() {
    std::vector<std::string> missing;
    for (const char* name : kGamedata)
        if (!fs::exists(game(name))) missing.push_back(name);
    return missing;
}

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) out += (out.empty() ? "" : ", ") + name;
    return out;
}

// A complete [paths] gamedata folder wins; otherwise the release's pack is
// decoded into state/gamedata/ (once per pack).
// Returns the game build the data came from ("" if unknown).
std::string use_gamedata(const Config& config) {
    set_game_dir(config.gamedata);
    if (missing_gamedata().empty()) {
        try {
            return trim(read_file(config.gamedata / "BUILD"));
        } catch (const PromodError&) {
            return "";
        }
    }
    if (fs::is_regular_file(config.datapack)) {
        set_game_dir(datapack::ensure(config.datapack, config.state / "gamedata"));
        const auto missing = missing_gamedata();
        if (!missing.empty()) throw PromodError(config.datapack.u8string() + " lacks " + joined(missing));
        const json build = get(datapack::read_header(config.datapack).value, "gameBuild", json(""));
        return build.is_string() ? build.get<std::string>() : python_str(build);
    }
    throw PromodError("game data missing: no " + config.datapack.u8string() + " and " + config.gamedata.u8string() +
                      " lacks " + joined(missing_gamedata()) +
                      "; use a release archive (it holds gamedata.pak) or run tools/prepare.py against your "
                      "Naval Action install");
}

// tools/arena_terrain.py output: maps.json, server/ height map, client/ zip.
struct ArenaPack {
    explicit ArenaPack(const fs::path& root_)
        : root(root_), catalogue(root_ / "maps.json"), heightmap(root_ / "server" / "height_terrain_navigation.png"),
          client(root_ / "client" / "promod-arenas.zip") {
        manifest = json::parse(read_file(root / "server" / "manifest.json"));
        for (const fs::path& path : {catalogue, heightmap, client})
            if (!fs::is_regular_file(path) && !(path == heightmap && manifest.contains("land")))
                throw PromodError("arena pack " + root.u8string() + ": " + path.filename().u8string() + " missing");
    }

    // The battle server's world units per height-map pixel.
    double units_per_pixel(const json& maps) const {
        std::set<double> scales;
        std::set<std::string> scenes;
        for (const json& arena : maps) {
            scales.insert(arena.at("battleProfile").at("worldScale").get<double>());
            scenes.insert(arena.at("battleProfile").at("scene").get<std::string>());
        }
        if (scales.size() != 1 || scenes.size() != 1)
            throw PromodError("every arena in a pack must share one world scale and scene");
        validate_terrain(maps, manifest, *scales.begin(), *scenes.begin());
        return py_float(manifest.at("legacyContract").at("worldUnitsPerPixel")) * *scales.begin();
    }

    static double py_float(const json& value) {
        if (value.is_string()) return parse_double_text(value.get<std::string>());
        return value.get<double>();
    }

    static double parse_double_text(const std::string& text) {
        char* end = nullptr;
        const double parsed = std::strtod(text.c_str(), &end);
        if (text.empty() || *end) throw PromodError("could not convert string to float: " + text);
        return parsed;
    }

    fs::path root, catalogue, heightmap, client;
    json manifest;
};

bool isclose_one(double value) { return std::fabs(value - 1.0) <= 1e-9 * std::max(std::fabs(value), 1.0); }

std::vector<std::string> listener_command(const Config& config, const fs::path& heightmap, double units) {
    if (!fs::is_regular_file(config.listener))
        throw PromodError("battle listener " + config.listener.u8string() + " not built; run native/build.sh");
    std::vector<std::string> command = {config.listener.u8string(), "--bind", config.bind,
                                        "--database", game("Database").u8string(),
                                        "--ship-data", game("extracted/ships").u8string(),
                                        "--combat-data", game("extracted/combat").u8string(),
                                        "--item-catalog", game("extracted/items/modules.txt").u8string(),
                                        "--heightmap", heightmap.u8string(), "--units-per-pixel", float_repr(units),
                                        "--sailing-model", config.sailing_model};
    if (config.sailing_model == "nostalgia") {
        if (config.nostalgia_database && config.nostalgia_ship_data) {
            command.insert(command.end(), {"--nostalgia-database", config.nostalgia_database->u8string(),
                                           "--nostalgia-ship-data", config.nostalgia_ship_data->u8string()});
        } else if (fs::is_regular_file(config.nostalgia_table)) {
            command.insert(command.end(), {"--nostalgia-table", config.nostalgia_table.u8string()});
        } else {
            throw PromodError("NOSTALGIA sailing table " + config.nostalgia_table.u8string() + " missing");
        }
        command.insert(command.end(), {"--nostalgia-heel-scale", float_repr(config.heel_scale),
                                       "--nostalgia-sail-rate-scale", float_repr(config.sail_rate_scale)});
    }
    const std::pair<const char*, double> scales[] = {{"--flooding-scale", config.flooding_scale},
                                                     {"--leak-repair-scale", config.leak_repair_scale},
                                                     {"--leak-repair-stopped", config.leak_repair_stopped},
                                                     {"--cannon-flight-scale", config.cannon_flight_scale},
                                                     {"--cannon-dispersion-scale", config.cannon_dispersion_scale},
                                                     {"--fire-chance-scale", config.fire_chance_scale}};
    for (const auto& [flag, value] : scales)
        if (!isclose_one(value)) command.insert(command.end(), {flag, float_repr(value)});
    if (config.repair_uses) command.insert(command.end(), {"--repair-uses", std::to_string(config.repair_uses)});
    return command;
}

// First start of an unpacked release: server.cfg from server.cfg.example.
void first_config(const fs::path& path) {
    const fs::path example = path.parent_path() / "server.cfg.example";
    if (!fs::exists(path) && fs::is_regular_file(example)) {
        write_file_atomic(path, read_file(example));
        log_info("wrote " + path.u8string() + " from " + example.filename().u8string() +
                 ": edit name, password and the rest there, then restart");
    }
}

std::atomic<bool> stopping{false};

void on_signal(int) { stopping = true; }

#ifdef _WIN32
BOOL WINAPI on_console(DWORD) {
    stopping = true;
    return TRUE;
}
#endif

// The program that started this server (--parent: the game's Offline / LAN
// page). The server stops when that program ends, however it ends.
class Parent {
public:
    explicit Parent(long pid) : pid_(pid) {
#ifdef _WIN32
        if (pid_) handle_ = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid_));
        if (pid_ && !handle_) {
            // No such process: it ended before this server started. Any other
            // failure (access denied: an elevated parent) leaves it unwatched,
            // as alive, instead of stopping the server at once.
            const DWORD error = GetLastError();
            ended_ = error == ERROR_INVALID_PARAMETER;
            if (!ended_)
                log_warning("cannot watch the program that started this server (process " + std::to_string(pid_) +
                            ", error " + std::to_string(error) + "): this server keeps running when it ends");
        }
#endif
    }
    ~Parent() {
#ifdef _WIN32
        if (handle_) CloseHandle(handle_);
#endif
    }
    Parent(const Parent&) = delete;
    Parent& operator=(const Parent&) = delete;
    bool gone() const {
        if (!pid_) return false;
#ifdef _WIN32
        if (!handle_) return ended_;
        return WaitForSingleObject(handle_, 0) != WAIT_TIMEOUT;
#else
        return ::kill(static_cast<pid_t>(pid_), 0) != 0 && errno == ESRCH;
#endif
    }

private:
    long pid_;
#ifdef _WIN32
    HANDLE handle_ = nullptr;
    bool ended_ = false;  // OpenProcess found no such process
#endif
};

int run(const fs::path& config_path, long parent_pid, bool check) {
    const Parent parent(parent_pid);
    Config config = load_config(config_path);
    config.game_build = use_gamedata(config);
    if (config.rules) set_ruleset_dir(config.rules->folder);
    const ArenaPack pack(config.arenas);
    Land land(pack.manifest, config.arenas / "server", (check ? config.state / "check" : config.state) / "land");
    const std::shared_ptr<const Economy> economy = Economy::load();
    PromodOptions options;
    options.catalogue = pack.catalogue;
    options.arena_ready = [&land](const std::string& arena) { return land.ready(arena); };
    options.directory = check ? config.state / "check" : config.state;  // no careers of its own to touch
    options.host = config.public_ip.empty() ? "127.0.0.1" : config.public_ip;
    options.port = config.port;
    options.hulls = load_hulls(*economy);
    options.intermission = config.intermission;
    options.vote_seconds = config.vote_seconds;
    options.round_minutes = config.round_minutes;
    options.allow_preview = config.allow_preview;
    options.visitors_watch = config.visitors_watch;
    DemoSettings demo;
    demo.record = config.demo_record && !check;
    demo.most = config.demo_most;
    demo.megabytes = config.demo_megabytes;
    demo.game_build = config.game_build;
    demo.server = config.name;
    if (config.rules)
        demo.rules = {{"id", config.rules->id}, {"label", config.rules->label}, {"hash", config.rules->hash}, {"values", config.rules->values}};
    demo.arena = pack.client;
    demo.arena_sha = sha256_hex(read_file(pack.client));
    if (!check) demo.key = DemoKey::open(config.state / "demo.key");
    if (demo.key) log_info("demos are signed with the key " + demo.key->fingerprint() + " (docs/hosts/Demos as evidence.md)");
    options.demos = std::make_shared<Demos>(std::move(demo), config.state);
    options.bots = config.bots;
    options.daylight_hold = config.daylight_hold;
    if (config.spawn_random) {
        options.spawn_settings = SpawnSettings{config.spawn_distance_min, config.spawn_distance_max, config.spawn_gap_min,
                                      config.spawn_gap_max, config.spawn_angle};
    }
    options.bot_settings.skill = config.bot_skill;
    options.bot_settings.spread = config.bot_skill_spread;
    options.bot_settings.max_on_player = config.bot_max_on_player;
    options.bot_settings.repairs = config.bot_repairs;
    options.bot_settings.match_aim = config.bot_match_aim;
    options.bot_settings.max_miss = config.bot_max_miss;
    options.only_maps = config.maps;
    options.min_per_team = config.min_per_team;
    options.sailing_model = config.sailing_model;
    options.auto_grow = config.auto_grow;
    options.max_players = config.max_players;
    options.ready_up = config.ready_up;
    options.ready_up_timeout = config.ready_up_timeout;
    options.economy = economy;
    if (config.rules) {
        // The ruleset's values over the rule files (the items never change).
        options.rules = draft_with_values(load_rules(), *config.rules);
        options.class_rules = class_rules_with_values(read_json(rule_file("class_rules.json")), *config.rules);
        for (const auto& [set, spec] : options.rules->at("sets").items()) {
            ItemScales scales = item_scales(*config.rules, set);
            if (!scales.empty()) options.item_scales[set] = std::move(scales);
        }
    }
    Promod promod(options);
    promod.command = listener_command(config, land.file(), pack.units_per_pixel(promod.maps));
    if (options.demos->recording()) {
        promod.command.insert(promod.command.end(), {"--demo-order", fs::absolute(options.demos->order()).u8string()});
        log_info("recording every round in " + (config.state / "demos").u8string() + " ([demos] record)");
    }
    std::shared_ptr<SteamBridge> bridge;
    if (config.verify_steam) {
        const int game_port = config.steam_game_port ? config.steam_game_port : config.port + 100;
        bridge = std::make_shared<SteamNativeBridge>(std::vector<std::string>{
            config.steam_bridge.u8string(), "--game-port", std::to_string(game_port), "--query-port",
            std::to_string(game_port + 1)});
    }
    Gate gate(config.password, config.verify_steam, bridge, std::make_shared<Bans>(config.state / "bans.json"));
    gate.game_build = game_build_valid(config.game_build) ? config.game_build : "";
    gate.steam_ticket_ip = config.steam_ticket_ip;
    gate.network_only = config.network_only;
    for (const std::string& network : config.networks) gate.networks.push_back(parse_network(network));
    gate.standard_battles = promod.standard_battles();
    long long largest = 0;
    for (const std::string& name : promod.modes) largest = std::max(largest, promod.team_size(name));
    if (!promod.bots && config.max_players < 2 * promod.most_captains_needed())
        throw PromodError("[server] max_players " + std::to_string(config.max_players) + " can never fill two teams of " +
                          std::to_string(promod.most_captains_needed()) + " (format.minPerTeam)");
    if (check) {
        std::cout << "CHECK " << promod.outcome().dump() << std::endl;
        return 0;
    }
    if (config.max_players < 2 * largest)
        log_warning("[server] max_players " + std::to_string(config.max_players) + " is less than the " + std::to_string(2 * largest) +
                    " captains of this ruleset's largest battle");
    App app(config, promod, gate, pack.client);
    app.land = &land;
    app.admin_token = admin_token(config.state);
    // Before the HTTP servers start: their threads read app.updates (/info),
    // and it must outlive them (destroyed after them, in reverse order).
    Updates updates(config, promod);
    app.updates = &updates;
    HttpServer server(config.bind, config.port, [&app](const Request& request) { return app.handle(request); }, true,
                      "HTTP", config.connections_per_ip);
    std::unique_ptr<HttpServer> secure;
    std::string tls_note;
    if (config.tls_port) {
        const auto files = tls_files(config.state, config.tls_cert, config.tls_key);
        secure = std::make_unique<HttpServer>(config.bind, config.tls_port,
                                              [&app](const Request& request) { return app.handle(request); }, true,
                                              "HTTPS", config.connections_per_ip, files);
        tls_note = ", HTTPS TCP " + config.bind + ":" + std::to_string(config.tls_port) + " (key pin " +
                   tls_pin(files.first) + ")";
    }
    HttpServer admin("127.0.0.1", config.admin(), [&app](const Request& request) { return admin_route(app, request); },
                     false, "admin");
    std::unique_ptr<Heartbeat> heartbeat;
    if (!config.masters.empty()) heartbeat = std::make_unique<Heartbeat>(config, app);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console, TRUE);
#endif
    promod.start();
    if (heartbeat) heartbeat->start();
    log_info(config.name + ": HTTP TCP " + config.bind + ":" + std::to_string(config.port) + ", battle UDP " +
             std::to_string(config.port) + tls_note + ", admin 127.0.0.1:" + std::to_string(config.admin()) + ", ruleset " +
             config.ruleset + (config.rules && config.rules->modified ? " (modified)" : "") + ", " + config.sailing_model + " sailing" + (config.verify_steam ? ", Steam verified" : ""));
    int exit_code = 0;
    for (int tick = 0; !stopping; ++tick) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (parent.gone()) {
            log_info("the program that started this server has ended");
            break;
        }
        if (tick % 150 == 149 && updates.maybe_install(static_cast<double>(std::time(nullptr)))) {  // every 30 s
            log_info("updated to Promod " + updates.available() + ": starting again (exit " +
                     std::to_string(kUpdatedExit) + "; run by hand, start the server again)");
            exit_code = kUpdatedExit;
            break;
        }
    }
    log_info("stopping");
    if (heartbeat) heartbeat->stop();
    server.stop();
    admin.stop();
    promod.close();
    if (auto native = std::dynamic_pointer_cast<SteamNativeBridge>(bridge)) native->close();
    return exit_code;
}

int usage(std::ostream& out, int code) {
    out << "usage: promod-server [-h] [-c CONFIG] [-v] [--parent PID] [--check] [run]\n"
           "       promod-server admin [-c CONFIG] [--hours HOURS] {players,kick,ban,unban,bans,version} [who] [reason]\n"
           "       promod-server loadout-pool [--write FILE | --check FILE]\n\n"
           "Run a Promod 5v5 server.\n\n"
           "  -c, --config CONFIG  server.cfg (default: server.cfg)\n"
           "  -v, --verbose        debug logging\n"
           "  --parent PID         stop when that process ends\n"
           "  --check              say what the settings come to, or what is wrong with them, and stop\n";
    return code;
}

// promod-server loadout-pool [--write FILE | --check FILE]: the official
// Promod set for the client's Loadouts tab (loadout_pool), printed, written,
// or compared with FILE (exit 1 when FILE is out of date).
int loadout_pool_main(const std::vector<std::string>& args) {
    try {
        const std::string text = loadout_pool(Economy::load()).dump(2) + "\n";
        if (args.empty()) {
            std::cout << text;
            return 0;
        }
        if (args.size() == 2 && args[0] == "--write") {
            write_file_atomic(fs::u8path(args[1]), text);
            return 0;
        }
        if (args.size() == 2 && args[0] == "--check") {
            std::ifstream in(fs::u8path(args[1]), std::ios::binary);
            const std::string had((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (had == text) return 0;
            std::cerr << args[1] << " is out of date with the rules: run promod-server loadout-pool --write " << args[1]
                      << "\n";
            return 1;
        }
        std::cerr << "usage: promod-server loadout-pool [--write FILE | --check FILE]\n";
        return 2;
    } catch (const std::exception& error) {
        log_error(error.what());
        return 1;
    }
}

int main_utf8(const std::vector<std::string>& args) {
    if (!args.empty() && args[0] == "admin") return admin_main({args.begin() + 1, args.end()});
    if (!args.empty() && args[0] == "loadout-pool") return loadout_pool_main({args.begin() + 1, args.end()});
    fs::path config_path = "server.cfg";
    bool verbose = false;
    long parent = 0;
    bool check = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "-h" || arg == "--help") return usage(std::cout, 0);
        if (arg == "-v" || arg == "--verbose") {
            verbose = true;
        } else if (arg == "--check") {
            check = true;
        } else if ((arg == "-c" || arg == "--config") && i + 1 < args.size()) {
            config_path = fs::u8path(args[++i]);
        } else if (arg == "--parent" && i + 1 < args.size()) {
            const std::string& pid = args[++i];
            parent = pid.size() <= 10 && pid.find_first_not_of("0123456789") == std::string::npos ? std::atol(pid.c_str()) : 0;
            if (parent <= 0) {
                std::cerr << "promod-server: --parent wants a process id, not " << pid << "\n";
                return 2;
            }
        } else if (starts_with(arg, "--config=")) {
            config_path = fs::u8path(arg.substr(9));
        } else if (arg != "run") {
            std::cerr << "promod-server: unexpected argument: " << arg << "\n";
            return usage(std::cerr, 2);
        }
    }
    set_log_level(verbose ? LogLevel::Debug : LogLevel::Info);
    try {
        first_config(config_path);
        return run(config_path, parent, check);
    } catch (const std::exception& error) {
        log_error(error.what());
        return 1;
    }
}

}  // namespace

}  // namespace promod

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    // The command line as UTF-8, whatever the console's code page.
    int count = 0;
    wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 1; wide && i < count; ++i) args.push_back(std::filesystem::path(wide[i]).u8string());
    if (wide) LocalFree(wide);
    SetConsoleOutputCP(CP_UTF8);
    (void)argc, (void)argv;
#else
    args.assign(argv + 1, argv + argc);
#endif
    return promod::main_utf8(args);
}
