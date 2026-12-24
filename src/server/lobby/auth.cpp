#include "auth.h"

#include "log.h"
#include "numbers.h"
#include "sys.h"
#include "unicode.h"

#include <cmath>
#include <cstring>
#include <ctime>
#include <thread>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace promod {

namespace {

const char* const kSource = "promod_server.auth";

bool key_valid(const std::string& key) {
    if (key.size() < 16 || key.size() > 64) return false;
    for (unsigned char c : key)
        if (!(std::isalnum(c) || c == '_' || c == '-')) return false;
    return true;
}

// Python's == against the int 1: 1, 1.0 and true.
// Python's body.get('protocol') == PROTOCOL: 3.0 matches, true does not.
bool equals_protocol(const json& value) {
    return value.is_number() && value.get<double>() == static_cast<double>(kProtocol);
}

double wall_clock() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Constant-time string comparison, as hmac.compare_digest.
bool same(const std::string& a, const std::string& b) {
    unsigned char diff = a.size() == b.size() ? 0 : 1;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

}  // namespace

std::string clean_name(const json& value) {
    if (!value.is_string()) throw JoinRefused("name", "choose a nickname", client_text("name_missing"));
    std::u32string kept;
    for (char32_t c : utf8_decode(nfc(value.get<std::string>())))
        if (!other_category(c)) kept += c;
    std::u32string name;  // ' '.join(text.split())
    bool space = false;
    for (char32_t c : kept) {
        if (is_space(c)) {
            space = !name.empty();
            continue;
        }
        if (space) name += U' ';
        space = false;
        name += c;
    }
    const std::string text = utf8_encode(name);
    if (name.empty() || name.size() > kNameLength || text.size() > 64)
        throw JoinRefused("name", "a nickname has 1 to " + std::to_string(kNameLength) + " characters",
                          client_text("name_length", {std::to_string(kNameLength)}));
    // ,:=\\ separate roster and command fields; * and ? are the battle
    // server's roster wildcards ("*" takes any captain): never in a name.
    if (starts_with(upper(text), "[BOT]") || text.find_first_of(kNameForbidden) != std::string::npos)
        throw JoinRefused("name", "that nickname is not allowed", client_text("name_not_allowed"));
    return text;
}

long long clean_flag(const json& value) {
    if (!value.is_number_integer()) throw JoinRefused("flag", "unknown flag", client_text("unknown_flag"));
    if (value.is_number_unsigned() && value.get<std::uint64_t>() > 99999) throw JoinRefused("flag", "unknown flag", client_text("unknown_flag"));
    const long long flag = value.get<long long>();
    if (flag < 0 || flag > 99999) throw JoinRefused("flag", "unknown flag", client_text("unknown_flag"));
    return flag;
}

bool steam_id_valid(const std::string& text) {
    if (text.size() < 17 || text.size() > 25 || text[0] < '1' || text[0] > '9') return false;
    for (char c : text)
        if (c < '0' || c > '9') return false;
    return true;
}

std::optional<std::string> parse_steam_ticket(const json& value) {
    if (!value.is_string()) return std::nullopt;
    const std::string text = value.get<std::string>();
    // An odd length is not a whole number of bytes (Python's bytes.fromhex refuses it).
    if (text.size() < 2 || text.size() > 8192 || text.size() % 2) return std::nullopt;
    std::string bytes;
    for (std::size_t i = 0; i < text.size(); i += 2) {
        int pair = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = text[i + static_cast<std::size_t>(k)];
            const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0) return std::nullopt;
            pair = pair * 16 + digit;
        }
        bytes += static_cast<char>(pair);
    }
    return bytes;
}

// -- bans -------------------------------------------------------------------

Bans::Bans(fs::path path) : path_(std::move(path)) {}

void Bans::load() {
    std::error_code error;
    const auto stamp = fs::last_write_time(path_, error);
    if (error) {
        stamp_.reset();
        entries_.clear();
        return;
    }
    if (stamp_ && *stamp_ == stamp) return;
    try {
        const ordered_json document = ordered_json::parse(read_file(path_));
        std::vector<ordered_json> entries;
        if (!document.is_object()) throw PromodError("not an object");
        const auto bans = document.find("bans");
        if (bans != document.end()) {
            if (!bans->is_array()) throw PromodError("bans is not a list");
            for (const auto& entry : *bans)
                if (entry.is_object()) entries.push_back(entry);
        }
        entries_ = entries;
    } catch (const std::exception& problem) {
        log_error("bans: cannot read " + path_.u8string() + " (" + problem.what() + "); keeping the previous list", kSource);
    }
    stamp_ = stamp;
}

std::optional<ordered_json> Bans::match(const std::string& steam_id, const std::string& ip, const std::string& key_hash,
                                        std::optional<double> now) {
    const double at = now ? *now : wall_clock();
    std::lock_guard<std::mutex> guard(lock_);
    load();
    for (const ordered_json& entry : entries_) {
        const auto until = entry.find("until");
        if (until != entry.end() && (until->is_number() || until->is_boolean())) {
            const double value = until->is_boolean() ? (until->get<bool>() ? 1 : 0) : until->get<double>();
            if (value <= at) continue;
        }
        const auto equals = [&](const char* key, const std::string& wanted) {
            const auto found = entry.find(key);
            return !wanted.empty() && found != entry.end() && found->is_string() && found->get<std::string>() == wanted;
        };
        if (equals("steamId", steam_id) || equals("ip", ip) || equals("key", key_hash)) return entry;
    }
    return std::nullopt;
}

void Bans::add(const ordered_json& entry) {
    std::lock_guard<std::mutex> guard(lock_);
    load();
    entries_.push_back(entry);
    save();
}

long long Bans::remove(const std::string& value) {
    std::lock_guard<std::mutex> guard(lock_);
    load();
    const std::size_t before = entries_.size();
    std::vector<ordered_json> kept;
    for (const ordered_json& entry : entries_) {
        bool hit = false;
        for (const char* key : {"steamId", "ip", "key"}) {
            const auto found = entry.find(key);
            hit = hit || (found != entry.end() && found->is_string() && found->get<std::string>() == value);
        }
        if (!hit) kept.push_back(entry);
    }
    entries_ = kept;
    save();
    return static_cast<long long>(before - entries_.size());
}

ordered_json Bans::entries() {
    std::lock_guard<std::mutex> guard(lock_);
    load();
    ordered_json out = ordered_json::array();
    for (const ordered_json& entry : entries_) out.push_back(entry);
    return out;
}

void Bans::save() {
    fs::create_directories(path_.parent_path());
    ordered_json document = {{"bans", ordered_json::array()}};
    for (const ordered_json& entry : entries_) document["bans"].push_back(entry);
    write_file_atomic(path_, document.dump(2, ' ', true) + "\n");
    stamp_ = fs::last_write_time(path_);
}

// -- gate ---------------------------------------------------------------------

Gate::Gate(std::string password_, bool verify_steam_, std::shared_ptr<SteamBridge> bridge_, std::shared_ptr<Bans> bans_,
           std::function<double()> now)
    : password(std::move(password_)), verify_steam(verify_steam_), bridge(std::move(bridge_)), bans(std::move(bans_)),
      now_(now ? now : monotonic) {
    if (verify_steam && !bridge) throw PromodError("verify_steam needs the steam bridge");
}

void Gate::check_password(const json& given) const {
    if (password.empty()) return;
    const std::string text = given.is_string() ? given.get<std::string>() : "";
    if (!same(sha256_hex(text), sha256_hex(password))) throw JoinRefused("password", "wrong server password", client_text("wrong_password"));
}

bool game_build_valid(const std::string& text) {
    if (text.size() != 64) return false;
    for (char c : text)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

void Gate::check_build(const json& given) const {
    if (!game_build_valid(game_build) || !given.is_string()) return;
    const std::string build = given.get<std::string>();
    if (game_build_valid(build) && build != game_build)
        throw JoinRefused("build",
                          "this server runs Naval Action build " + game_build.substr(0, 12) + ", your copy is " +
                              build.substr(0, 12) + "; both need the same game build",
                          client_text("other_build", {game_build.substr(0, 12), build.substr(0, 12)}));
}

Identity Gate::identify(const json& body, const std::string& ip) {
    if (network_only && !network_address(ip) && !in_networks(ip))
        throw JoinRefused("network", "this game takes players from its own network only", client_text("network_only"));
    if (!body.is_object()) throw JoinRefused("request", "expected an object");
    if (!equals_protocol(get(body, "protocol", json())))
        throw JoinRefused("protocol", "this server speaks Promod protocol " + std::to_string(kProtocol) + "; update your client",
                          client_text("other_protocol", {std::to_string(kProtocol)}));
    // A client from before 0.1.2 shows five seats and one of each ship.
    if (!standard_battles && get(body, "battleSizes", json()) != json(true))
        throw JoinRefused("protocol", "this server runs its own battle size; update Promod to join it", client_text("battle_size_update"));
    check_build(get(body, "gameBuild", json()));
    Identity identity;
    identity.name = clean_name(get(body, "name", json()));
    identity.flag = clean_flag(body.contains("flag") ? body.at("flag") : json(0));
    const json key = get(body, "key", json());
    if (!key.is_string() || !key_valid(key.get<std::string>())) throw JoinRefused("request", "missing client key");
    identity.key_hash = sha256_hex(key.get<std::string>()).substr(0, 32);
    const json steam = get_or(body, "steamId", json(""));
    if (!steam.is_string() || (!steam.get<std::string>().empty() && !steam_id_valid(steam.get<std::string>())))
        throw JoinRefused("request", "malformed Steam ID");
    identity.steam_id = steam.get<std::string>();
    if (const auto ban = bans->match(identity.steam_id, ip, identity.key_hash)) {
        const auto reason = ban->find("reason");
        std::string message = "banned from this server";
        ClientText text = client_text("banned");
        if (reason != ban->end() && truthy(json::parse(reason->dump()))) {
            const std::string why = python_str(json::parse(reason->dump()));
            message += ": " + why;
            text = client_text("banned_reason", {why});  // the host's own words
        }
        throw JoinRefused("banned", message, text);
    }
    check_password(get(body, "password", json()));
    if (verify_steam) {
        const auto ticket = parse_steam_ticket(get(body, "steamTicket", json()));
        if (identity.steam_id.empty() || !ticket) throw JoinRefused("steam", "this server needs Steam running", client_text("steam_needed"));
        if (steam_ticket_ip && !steam_ticket_from_ip(*ticket, ip)) {
            log_warning("Steam ticket for " + identity.steam_id + " was made on another internet connection than the join from " +
                            ip + "; refused",
                        kSource);
            throw JoinRefused("steam", "that Steam ticket was made on another internet connection; restart Steam and reconnect", client_text("steam_other_connection"));
        }
        validate(identity.steam_id, *ticket);
        identity.verified = true;
    }
    identity.account = identity.verified ? "steam:" + identity.steam_id : "key:" + identity.key_hash;
    return identity;
}

namespace {

std::uint64_t little_endian(const std::string& bytes, std::size_t at, std::size_t width) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i)
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[at + i])) << (8 * i);
    return value;
}

}  // namespace

std::string steam_ticket_key(const std::string& steam_id, const std::string& ticket) {
    // ISteamUser::GetAuthSessionTicket, little-endian:
    //   u32 20, u64 GC token, u64 SteamID, u32 time      (the GC section)
    //   u32 24, 24 bytes of session header
    //   u32 n: the ownership section, n bytes to the end:
    //     u32 m (the ownership ticket with this field, without the signature),
    //     u32 version, u64 SteamID, u32 AppID, ..., then a 128-byte signature
    // A ticket without the GC section is the ownership section alone.
    const auto refuse = [] {
        return JoinRefused("steam", "that is not a Steam session ticket; restart Steam and reconnect", client_text("steam_bad_ticket"));
    };
    if (!steam_id_valid(steam_id)) throw refuse();
    std::uint64_t claimed = 0;
    for (char c : steam_id) claimed = claimed * 10 + static_cast<std::uint64_t>(c - '0');
    const std::size_t size = ticket.size();
    std::size_t own = 0;
    std::string key;
    if (size >= 4 && little_endian(ticket, 0, 4) == 20) {
        if (size < 56 || little_endian(ticket, 24, 4) != 24) throw refuse();
        if (little_endian(ticket, 12, 8) != claimed) throw JoinRefused("steam", "that Steam ticket is not for this Steam ID", client_text("steam_wrong_id"));
        if (56 + little_endian(ticket, 52, 4) != size) throw refuse();  // nothing after the ownership section
        own = 56;
        static const char digits[] = "0123456789abcdef";
        key = "gc:";
        for (std::size_t i = 4; i < 12; ++i) {
            key += digits[static_cast<unsigned char>(ticket[i]) >> 4];
            key += digits[static_cast<unsigned char>(ticket[i]) & 15];
        }
        key += ":" + steam_id;
    }
    if (size < own + 20) throw refuse();
    const std::uint64_t length = little_endian(ticket, own, 4);
    if (length < 20 || (own + length != size && own + length + 128 != size)) throw refuse();
    if (little_endian(ticket, own + 8, 8) != claimed) throw JoinRefused("steam", "that Steam ticket is not for this Steam ID", client_text("steam_wrong_id"));
    return key.empty() ? "ticket:" + sha256_hex(ticket) : key;
}

std::uint32_t steam_ticket_ip(const std::string& ticket) {
    // Layouts as in steam_ticket_key: the session header's u32 fields are
    // 2 unknown, the external IP, a filler, a time and a count; the
    // ownership ticket's are its length, version, SteamID (8), AppID, then
    // the external and internal IPs.
    const std::size_t size = ticket.size();
    if (size >= 56 && little_endian(ticket, 0, 4) == 20 && little_endian(ticket, 24, 4) == 24)
        return static_cast<std::uint32_t>(little_endian(ticket, 36, 4));
    if (size >= 24 && little_endian(ticket, 0, 4) >= 24) return static_cast<std::uint32_t>(little_endian(ticket, 20, 4));
    return 0;
}

namespace {

// a.b.c.d (or ::ffff:a.b.c.d) as a << 24 | b << 16 | c << 8 | d.
std::optional<std::uint32_t> ipv4_of(std::string text) {
    const std::string mapped = "::ffff:";
    if (text.size() > mapped.size() && lower(text.substr(0, mapped.size())) == mapped) text = text.substr(mapped.size());
    std::uint32_t value = 0;
    int parts = 0;
    std::size_t at = 0;
    while (parts < 4) {
        std::size_t end = at;
        while (end < text.size() && end - at < 4 && text[end] >= '0' && text[end] <= '9') ++end;
        if (end == at || end - at > 3) return std::nullopt;
        const int part = std::stoi(text.substr(at, end - at));
        if (part > 255) return std::nullopt;
        value = value << 8 | static_cast<std::uint32_t>(part);
        ++parts;
        if (parts < 4) {
            if (end >= text.size() || text[end] != '.') return std::nullopt;
            at = end + 1;
        } else if (end != text.size()) {
            return std::nullopt;
        }
    }
    return value;
}

// The addresses Hamachi (25/8) and Radmin VPN (26/8) give their networks.
// On paper they are public, but nobody uses them on the open internet.
bool vpn_ipv4(std::uint32_t ip) { return (ip >> 24) == 25 || (ip >> 24) == 26; }

// Not reachable from the internet as itself: 0/8, 10/8, 100.64/10 (shared,
// carrier NAT, Tailscale), 127/8, 169.254/16, 172.16/12, 192.168/16, 224/3
// and the VPN ranges.
bool public_ipv4(std::uint32_t ip) {
    const auto in = [ip](std::uint32_t net, int bits) { return (ip >> (32 - bits)) == (net >> (32 - bits)); };
    return !(in(0x00000000, 8) || in(0x0A000000, 8) || in(0x64400000, 10) || in(0x7F000000, 8) || in(0xA9FE0000, 16) ||
             in(0xAC100000, 12) || in(0xC0A80000, 16) || in(0xE0000000, 3) || vpn_ipv4(ip));
}

std::uint32_t swapped(std::uint32_t ip) {
    return (ip >> 24) | ((ip >> 8) & 0xFF00) | ((ip << 8) & 0xFF0000) | (ip << 24);
}

}  // namespace

bool network_address(const std::string& ip) {
    if (const std::optional<std::uint32_t> v4 = ipv4_of(ip)) {
        const std::uint32_t a = *v4;
        const auto in = [a](std::uint32_t net, int bits) { return (a >> (32 - bits)) == (net >> (32 - bits)); };
        return in(0x7F000000, 8) || in(0x0A000000, 8) || in(0xAC100000, 12) || in(0xC0A80000, 16) || in(0x64400000, 10) ||
               in(0xA9FE0000, 16) || vpn_ipv4(a);
    }
    std::string text = ip;
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (text == "::1") return true;
    if (starts_with(text, "2620:9b::") && text.size() <= 18) return true;  // Hamachi, 2620:9b::/96
    return starts_with(text, "fc") || starts_with(text, "fd") || starts_with(text, "fe8") || starts_with(text, "fe9") ||
           starts_with(text, "fea") || starts_with(text, "feb");
}

Network parse_network(const std::string& text) {
    const std::size_t slash = text.find('/');
    const std::optional<std::uint32_t> ip = ipv4_of(text.substr(0, slash));
    const std::string size = slash == std::string::npos ? "32" : text.substr(slash + 1);
    const bool number = !size.empty() && size.size() <= 2 && size.find_first_not_of("0123456789") == std::string::npos;
    const int bits = number ? std::stoi(size) : 0;
    if (!ip || bits < 8 || bits > 32)
        throw PromodError("networks: '" + text + "' is not a network, such as 25.0.0.0/8 (8 to 32 after the slash)");
    return {*ip >> (32 - bits), bits};
}

bool Gate::in_networks(const std::string& ip) const {
    const std::optional<std::uint32_t> v4 = ipv4_of(ip);
    if (!v4) return false;
    for (const Network& network : networks)
        if (*v4 >> (32 - network.bits) == network.net) return true;
    return false;
}

bool steam_ticket_from_ip(const std::string& ticket, const std::string& ip) {
    const std::uint32_t made = steam_ticket_ip(ticket);
    const std::optional<std::uint32_t> from = ipv4_of(ip);
    if (made == 0 || !from || !public_ipv4(*from)) return true;
    return made == *from || made == swapped(*from);
}

void Gate::validate(const std::string& steam_id, const std::string& ticket) {
    const std::string key = steam_ticket_key(steam_id, ticket);
    double now = 0;
    {
        std::lock_guard<std::mutex> guard(lock_);
        now = now_();
        for (auto it = consumed_.begin(); it != consumed_.end();) it = it->second > now ? std::next(it) : consumed_.erase(it);
        if (consumed_.count(key) || checking_.count(key))
            throw JoinRefused("steam", "that Steam ticket was already used; reconnect", client_text("steam_ticket_used"));
        if (checking_.size() >= kSteamChecksWaiting) throw JoinRefused("unavailable", "Steam checks are busy; try again", client_text("steam_busy"));
        checking_.insert(key);
    }
    // The bridge takes 1-20 s with Valve: this gate's lock is not held
    // meanwhile, so other joins (and other Steam checks, up to
    // kSteamChecksWaiting) are not stalled behind it.
    struct Done {
        Gate& gate;
        const std::string& key;
        ~Done() {
            std::lock_guard<std::mutex> guard(gate.lock_);
            gate.checking_.erase(key);
        }
    } done{*this, key};
    bool valid = false;
    try {
        valid = bridge->validate(steam_id, ticket);
    } catch (const SteamAuthError& error) {
        log_error(std::string("steam bridge: ") + error.what(), kSource);
        // The server's problem, not the player's: not a failed join.
        throw JoinRefused("unavailable", "Steam check unavailable; try again", client_text("steam_unavailable"));
    }
    if (!valid) throw JoinRefused("steam", "Steam did not confirm this ticket", client_text("steam_not_confirmed"));
    std::lock_guard<std::mutex> guard(lock_);
    consumed_[key] = now + kTicketReplaySeconds;
}

// -- the Steam bridge -----------------------------------------------------------

#ifdef _WIN32

SteamNativeBridge::SteamNativeBridge(const std::vector<std::string>&, double startup_timeout, double validation_timeout)
    : startup_timeout_(startup_timeout), validation_timeout_(validation_timeout) {
    throw SteamAuthError("verify_steam needs the Linux Steam bridge; it is not available on Windows");
}
SteamNativeBridge::~SteamNativeBridge() = default;
bool SteamNativeBridge::validate(const std::string&, const std::string&) { return false; }
void SteamNativeBridge::close() {}
void SteamNativeBridge::start() {}
void SteamNativeBridge::stop() {}
std::string SteamNativeBridge::read_reply(double, const std::set<std::string>&) { return {}; }

#else

SteamNativeBridge::SteamNativeBridge(const std::vector<std::string>& command, double startup_timeout, double validation_timeout)
    : command_(command), startup_timeout_(startup_timeout), validation_timeout_(validation_timeout) {
    if (command.empty()) throw SteamAuthError("native Steam bridge command is empty");
    signal(SIGPIPE, SIG_IGN);
    // A bridge that cannot start when the server starts stops the server: the
    // host asked for verify_steam and must see why it does not work.
    start();
}

void SteamNativeBridge::start() {
    const std::vector<std::string>& command = command_;
    int in[2], out[2], err[2];
    // Close-on-exec from the start, all six ends: a battle server the round
    // loop starts meanwhile must not inherit the child's ends, or stop()
    // waits on a stderr that never closes. The child's dup2 onto 0, 1 and 2
    // clears the flag there.
#ifdef __linux__
    if (pipe2(in, O_CLOEXEC) || pipe2(out, O_CLOEXEC) || pipe2(err, O_CLOEXEC))
        throw SteamAuthError("could not start native Steam bridge: no pipes");
#else
    if (pipe(in) || pipe(out) || pipe(err)) throw SteamAuthError("could not start native Steam bridge: no pipes");
    for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1]}) fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
    // A lobby started with 0, 1 or 2 closed can get a child's end there; moved
    // up, so the dup2 onto 0, 1 and 2 always copies (and so clears the flag).
    for (int* fd : {&in[0], &out[1], &err[1]})
        if (*fd <= 2) {
            const int moved = fcntl(*fd, F_DUPFD_CLOEXEC, 3);
            if (moved >= 0) { ::close(*fd); *fd = moved; }
        }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in[0], 0);
    posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    posix_spawn_file_actions_adddup2(&actions, err[1], 2);
    // SteamAppId pinned rather than trusted from the shell.
    std::vector<std::string> environment;
    for (char** e = environ; *e; ++e)
        if (!starts_with(*e, "SteamAppId=")) environment.push_back(*e);
    environment.push_back("SteamAppId=" + std::to_string(kNavalActionAppId));
    std::vector<char*> envp, argv;
    for (std::string& e : environment) envp.push_back(&e[0]);
    envp.push_back(nullptr);
    for (const std::string& arg : command) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int error = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    ::close(in[0]);
    ::close(out[1]);
    ::close(err[1]);
    if (error) {
        ::close(in[1]);
        ::close(out[0]);
        ::close(err[0]);
        next_start_ = monotonic() + kRetryStartSeconds;
        throw SteamAuthError(std::string("could not start native Steam bridge: ") + std::strerror(error));
    }
    pid_ = pid, in_ = in[1], out_ = out[0], err_ = err[0];
    pending_.clear();
    // The bridge's diagnostics (why Valve refused a ticket) go to the log.
    stderr_reader_ = std::thread([fd = err_] {
        std::string line;
        char buffer[512];
        ssize_t got;
        while ((got = ::read(fd, buffer, sizeof buffer)) > 0)
            for (ssize_t i = 0; i < got; ++i) {
                if (buffer[i] == '\n') {
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                    if (!line.empty()) log_info("steam bridge: " + line.substr(0, 300), "promod_server.steam");
                    line.clear();
                } else {
                    line += buffer[i];
                }
            }
    });
    try {
        read_reply(startup_timeout_, {"READY"});
    } catch (const SteamAuthError& problem) {
        stop();
        next_start_ = monotonic() + kRetryStartSeconds;
        throw SteamAuthError(std::string("native Steam bridge did not become ready: ") + problem.what());
    }
}

SteamNativeBridge::~SteamNativeBridge() { close(); }

bool SteamNativeBridge::validate(const std::string& steam_id, const std::string& ticket) {
    if (!steam_id_valid(steam_id) || ticket.empty() || ticket.size() > 4096) return false;
    static const char digits[] = "0123456789abcdef";
    std::string message = "VALIDATE\t" + steam_id + "\t";
    for (unsigned char c : ticket) {
        message += digits[c >> 4];
        message += digits[c & 15];
    }
    message += "\n";
    std::string result;
    {
        std::unique_lock<std::timed_mutex> guard(lock_, std::defer_lock);
        if (!guard.try_lock_for(std::chrono::duration<double>(validation_timeout_)))
            throw SteamAuthError("native Steam bridge is busy with other joins");
        int status = 0;
        if (pid_ < 0 || ::waitpid(pid_, &status, WNOHANG) == pid_) {
            // Crashed or never came up: started again here, so one crash does
            // not refuse every Steam join until the host restarts the server.
            if (pid_ > 0) pid_ = -1;  // already reaped above
            stop();
            if (monotonic() < next_start_) throw SteamAuthError("native Steam bridge is down; it is started again shortly");
            log_info("native Steam bridge is not running; starting it again", "promod_server.steam");
            start();
        }
        try {
            for (std::size_t sent = 0; sent < message.size();) {
                const ssize_t n = ::write(in_, message.data() + sent, message.size() - sent);
                if (n <= 0) throw SteamAuthError("could not send a ticket to native Steam bridge");
                sent += static_cast<std::size_t>(n);
            }
            result = read_reply(validation_timeout_, {"OK", "REJECT"});
        } catch (const SteamAuthError&) {
            // No answer in time, or it died mid-answer: a late answer must
            // never be read as the next player's. This bridge goes; the next
            // join starts a fresh one.
            stop();
            throw;
        }
    }
    if (result == "OK") {
        // Safe to keep in logs: proof of Valve's positive callback, without the ID or the ticket.
        log_info("native Steam ticket validated by Valve", "promod_server.steam");
        return true;
    }
    return false;
}

std::string SteamNativeBridge::read_reply(double timeout, const std::set<std::string>& expected) {
    // libsteam_api prints to the same stdout, so anything else is skipped.
    const double deadline = monotonic() + timeout;
    while (true) {
        std::size_t newline;
        while ((newline = pending_.find('\n')) != std::string::npos) {
            std::string line = pending_.substr(0, newline);
            pending_.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (expected.count(line)) return line;
        }
        const double remaining = deadline - monotonic();
        if (remaining <= 0) throw SteamAuthError("native Steam bridge timed out");
        pollfd wait{out_, POLLIN, 0};
        const int ready = ::poll(&wait, 1, static_cast<int>(std::ceil(remaining * 1000)));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) throw SteamAuthError("native Steam bridge timed out");
        char buffer[4096];
        const ssize_t got = ::read(out_, buffer, sizeof buffer);
        if (got <= 0) throw SteamAuthError("native Steam bridge closed its response stream");
        pending_.append(buffer, static_cast<std::size_t>(got));
        if (pending_.size() > (1u << 20)) throw SteamAuthError("native Steam bridge sent an oversized line");
    }
}

void SteamNativeBridge::close() {
    std::lock_guard<std::timed_mutex> guard(lock_);
    stop();
}

void SteamNativeBridge::stop() {
    if (pid_ > 0) {
        int status = 0;
        if (::waitpid(pid_, &status, WNOHANG) == 0) {
            ::kill(pid_, SIGTERM);
            const double until = monotonic() + 3;
            while (::waitpid(pid_, &status, WNOHANG) == 0) {
                if (monotonic() > until) {
                    ::kill(pid_, SIGKILL);
                    ::waitpid(pid_, &status, 0);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        pid_ = -1;
    }
    for (int* fd : {&in_, &out_}) {
        if (*fd >= 0) ::close(*fd);
        *fd = -1;
    }
    if (stderr_reader_.joinable()) stderr_reader_.join();  // ends when the child's stderr closes
    if (err_ >= 0) ::close(err_);
    err_ = -1;
}

#endif

// -- rate limits ------------------------------------------------------------------

TokenBucket::TokenBucket(double rate_per_second, double burst, std::function<double()> now)
    : rate_(rate_per_second), burst_(burst), now_(now ? now : monotonic) {
    if (rate_ < 0) throw PromodError("rate must not be negative");
    if (burst_ < 0) throw PromodError("burst must not be negative");
    if (rate_ > 0 && burst_ < 1) throw PromodError("an enabled rate limit needs a positive burst");
}

double TokenBucket::delay(const std::string& key) {
    if (rate_ <= 0) return 0;
    const double now = now_();
    std::lock_guard<std::mutex> guard(lock_);
    if (now >= next_sweep_ || buckets_.size() > std::max(sweep_at_, kLimiterKeys)) sweep(now);
    auto found = buckets_.find(key);
    if (found == buckets_.end()) found = buckets_.emplace(key, Bucket{burst_, now}).first;
    Bucket& bucket = found->second;
    if (now < bucket.updated_at) {
        // Earlier callers reserved future slots: queue behind them.
        const double wait = bucket.updated_at - now + 1.0 / rate_;
        bucket.tokens = 0;
        bucket.updated_at += 1.0 / rate_;
        return wait;
    }
    const double elapsed = std::max(0.0, now - bucket.updated_at);
    bucket.tokens = std::min(burst_, bucket.tokens + elapsed * rate_);
    bucket.updated_at = now;
    if (bucket.tokens >= 1.0) {
        bucket.tokens -= 1.0;
        return 0;
    }
    const double wait = (1.0 - bucket.tokens) / rate_;
    bucket.tokens = 0;
    bucket.updated_at += wait;
    return wait;
}

void TokenBucket::sweep(double now) {
    for (auto it = buckets_.begin(); it != buckets_.end();) {
        const Bucket& bucket = it->second;
        const bool full = now >= bucket.updated_at + (burst_ - bucket.tokens) / rate_;
        it = full ? buckets_.erase(it) : std::next(it);
    }
    next_sweep_ = now + kLimiterSweepSeconds;
    sweep_at_ = next_sweep_size(buckets_.size());
    ++sweeps_;
}

std::size_t TokenBucket::size() {
    std::lock_guard<std::mutex> guard(lock_);
    return buckets_.size();
}

KeyedConcurrencyCap::KeyedConcurrencyCap(long long limit) : limit_(limit) {
    if (limit < 0) throw PromodError("limit must not be negative");
}

bool KeyedConcurrencyCap::try_acquire(const std::string& key) {
    if (limit_ <= 0) return true;
    std::lock_guard<std::mutex> guard(lock_);
    long long& active = active_[key];
    if (active >= limit_) return false;
    ++active;
    return true;
}

void KeyedConcurrencyCap::release(const std::string& key) {
    if (limit_ <= 0) return;
    std::lock_guard<std::mutex> guard(lock_);
    const auto found = active_.find(key);
    if (found == active_.end() || found->second <= 0) throw PromodError("no active slot for " + key);
    if (--found->second == 0) active_.erase(found);
}

SlidingWindow::SlidingWindow(long long limit, double window_seconds, std::function<double()> now)
    : limit_(limit), window_(window_seconds), now_(now ? now : monotonic) {
    if (limit < 0) throw PromodError("limit must not be negative");
    if (window_seconds <= 0) throw PromodError("window must be positive");
}

bool SlidingWindow::record(const std::string& key) {
    if (limit_ <= 0) return false;
    const double now = now_();
    std::lock_guard<std::mutex> guard(lock_);
    const double cutoff = now - window_;
    if (now >= next_sweep_ || events_.size() > std::max(sweep_at_, kLimiterKeys)) {
        for (auto it = events_.begin(); it != events_.end();)
            it = it->second.empty() || it->second.back() <= cutoff ? events_.erase(it) : std::next(it);
        next_sweep_ = now + kLimiterSweepSeconds;
        sweep_at_ = next_sweep_size(events_.size());
        ++sweeps_;
    }
    auto& events = events_[key];
    while (!events.empty() && events.front() <= cutoff) events.pop_front();
    events.push_back(now);
    return static_cast<long long>(events.size()) > limit_;
}

std::size_t SlidingWindow::size() {
    std::lock_guard<std::mutex> guard(lock_);
    return events_.size();
}

}  // namespace promod
