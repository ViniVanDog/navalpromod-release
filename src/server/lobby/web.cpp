#include "web.h"

#include "battle.h"
#include "log.h"
#include "numbers.h"
#include "sys.h"
#include "unicode.h"

#include <httplib.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <winhttp.h>  // https:// masters on Windows
#endif

namespace promod {

namespace {

const char* const kWebSource = "promod_server.web";
const char* const kMasterSource = "promod_server.master_client";

double wall_clock() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

Reply json_reply(int status, const ordered_json& value) {
    Reply reply;
    reply.status = status;
    reply.body = compact(value);
    return reply;
}

// errorId/errorArgs: the client's text for it (ClientText), when it has one.
ordered_json failure(const std::string& code, const std::string& error, const ClientText& text = {}) {
    ordered_json out{{"ok", false}, {"code", code}, {"error", error}};
    if (!text.id.empty()) {
        out["errorId"] = text.id;
        if (!text.args.empty()) out["errorArgs"] = text.args;
    }
    return out;
}

json plain(const ordered_json& value) { return json(value); }  // the same values, keys sorted

// web.py's _body(): a Content-Length of digits up to 64 KB, then JSON ('' is {}).
// Python's json also reads NaN/Infinity and UTF-16/32 bodies; this parser
// refuses them as "not JSON". No client sends either.
template <class Json = ordered_json>
Json body_of(const Request& request) {
    const auto& length = request.content_length;
    if (!length || length->empty() ||
        !std::all_of(length->begin(), length->end(), [](unsigned char c) { return std::isdigit(c); }) ||
        length->size() > 7 || std::stoul(*length) > kMaxBody)
        throw PromodError("a JSON body up to 64 KB is required");
    if (request.body.empty()) return Json::object();
    if (json_too_deep(request.body)) throw PromodError("the body is nested too deeply");
    try {
        return Json::parse(request.body);
    } catch (const typename Json::parse_error&) {
        throw PromodError("the body is not JSON");
    }
}

struct Release {
    KeyedConcurrencyCap& cap;
    const std::string& key;
    ~Release() { cap.release(key); }
};

}  // namespace

bool json_too_deep(const std::string& text, int limit) {
    int depth = 0;
    bool in_string = false, escaped = false;
    for (const char c : text) {
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
        } else if (c == '"') {
            in_string = true;
        } else if (c == '[' || c == '{') {
            if (++depth > limit) return true;
        } else if (c == ']' || c == '}') {
            --depth;
        }
    }
    return false;
}

std::string compact(const ordered_json& value) {
    return value.dump(-1, ' ', true, ordered_json::error_handler_t::replace);
}

std::string reply_body(const json& value) { return value.dump(-1, ' ', true); }

// -- the application ----------------------------------------------------------

App::App(const Config& config_, Promod& promod_, Gate& gate_, const fs::path& arena_pack, std::function<double()> now)
    : config(config_), promod(promod_), gate(gate_), pack(std::make_shared<const std::string>(read_file(arena_pack))),
      pack_sha(sha256_hex(*pack)),
      started(wall_clock()), now_(now ? now : monotonic), requests_(20, 60, now_), joins_(0.5, 5, now_),
      contents_(1, 3, now_),
      failed_joins_(10, 300, now_), busy_(8) {}

ordered_json App::info() {
    std::lock_guard<std::recursive_mutex> guard(promod.lock);
    const auto [online, seated] = promod.counts();
    const json& arena = promod.arena();
    const json& set = promod.rules.at("sets").at(promod.mode);
    ordered_json info{{"protocol", kProtocol},
                        {"version", kVersion},
                        {"name", config.name},
                        {"motd", config.motd},
                        {"region", config.region},
                        {"port", config.port},
                        {"players", online},
                        {"maxPlayers", config.max_players},
                        {"seated", seated},
                        {"password", !config.password.empty()},
                        {"verifiedSteam", config.verify_steam},
                        {"minPerTeam", promod.captains_needed()},
                        {"teamSize", promod.team_size()},
                        {"roundMinutes", config.round_minutes},
                        {"readyUp", config.ready_up},
                        {"ruleset", ruleset_info()},
                        {"gameBuild", config.game_build},
                        {"sailingModel", config.sailing_model},
                        {"phase", promod.phase},
                        {"map", arena.at("name")},
                        {"mapId", arena.at("id")},
                        {"mode", promod.mode},
                        {"modeLabel", set.is_object() && set.contains("label") ? set.at("label") : json(promod.mode)},
                        {"arenaPack", pack_sha},
                        {"arenaPackBytes", pack->size()}};
    if (config.tls_port) info["tlsPort"] = config.tls_port;
    if (promod.demos && !promod.demos->fingerprint().empty()) info["demoKey"] = promod.demos->fingerprint();
    if (updates && !updates->available().empty()) info["updateAvailable"] = updates->available();
    return info;
}

json App::ruleset_info() const {
    if (!config.rules)
        return json{{"id", config.ruleset}, {"label", config.ruleset}, {"hash", ""}, {"modified", true},
                    {"changed", json::array()}};
    return config.rules->info();
}

std::string App::battle_host(const std::string& host_header, const std::string& local_ip) const {
    // The literal IPv4 the client should send UDP to.
    if (!config.public_ip.empty()) return config.public_ip;
    std::string host = host_header.substr(0, std::min(host_header.rfind(':'), host_header.size()));
    const auto first = host.find_first_not_of("[]");
    const auto last = host.find_last_not_of("[]");
    host = first == std::string::npos ? "" : host.substr(first, last - first + 1);
    return literal_ipv4(host) ? host : local_ip;
}

bool loopback(const std::string& ip) {
    return starts_with(ip, "127.") || starts_with(ip, "::ffff:127.") || ip == "::1";
}

// At most `limit` players per IP address (server.cfg players_per_ip; 0: no
// limit), so one machine cannot fill the server with made-up client keys.
// Beyond it, only when the newcomer and everyone already on that address are
// Steam verified, so distinct Steam accounts. Loopback is exempt for local
// tests. web.py shared_address.
void shared_address(const std::string& ip, bool verified, const std::map<std::string, Player>& sessions, int limit,
                    const std::string& except_account) {
    if (limit <= 0 || loopback(ip)) return;
    long long here = 0;
    bool all_steam = true;
    const std::string key = address_key(ip);  // an IPv6 /64 is one address
    for (const auto& [token, player] : sessions)
        if ((except_account.empty() || player.account != except_account) && address_key(player.address) == key) {
            ++here;
            all_steam = all_steam && starts_with(player.account, "steam:");
        }
    if (verified && all_steam) return;
    if (here >= limit)
        throw JoinRefused("address",
                          "this server takes " + std::to_string(limit) +
                              " player(s) from one address; "
                              "more may share it only with verified Steam accounts",
                          client_text("address_limit", {std::to_string(limit)}));
}

std::string limit_key(const Request& request) {
    const std::string key = address_key(request.ip);
    if (!loopback(request.ip) || request.session.empty()) return key;
    return key + " session " + request.session.substr(0, 64);  // a lobby token is 32 characters
}

bool mostly_loopback(const std::map<std::string, Player>& sessions) {
    std::size_t here = 0;
    for (const auto& [token, player] : sessions) here += loopback(player.address) ? 1 : 0;
    return sessions.size() >= 3 && here * 2 > sessions.size();
}

ordered_json App::join(const ordered_json& body, const std::string& ip, const std::string& host_header,
                       const std::string& local_ip) {
    const double now = now_();
    const std::string where = address_key(ip);  // an IPv6 /64 counts as one address
    {
        std::lock_guard<std::mutex> guard(locked_lock_);
        const auto found = locked_out_.find(where);
        if (found != locked_out_.end() && found->second > now)
            throw JoinRefused("slow", "too many failed joins; wait a few minutes", client_text("too_many_failed_joins"));
    }
    Identity identity;
    try {
        identity = gate.identify(plain(body), ip);
    } catch (const JoinRefused& refused) {
        if ((refused.code == "password" || refused.code == "steam" || refused.code == "banned") &&
            failed_joins_.record(where)) {
            std::lock_guard<std::mutex> guard(locked_lock_);
            for (auto it = locked_out_.begin(); it != locked_out_.end();)
                it = it->second > now ? std::next(it) : locked_out_.erase(it);
            locked_out_[where] = now + 300;
        }
        throw;
    }
    // The saved loadouts (up to 64 KB of them) are read before the lock.
    const auto profile = body.find("profile");
    Loadout loadout = loadout_profile(profile == body.end() ? ordered_json() : *profile);
    std::lock_guard<std::recursive_mutex> guard(promod.lock);
    // A reconnect replaces the account's own session (Promod::connect), so
    // that one does not count; everyone else does, whatever address the
    // reconnect comes from: a join from another address under a known
    // account takes no free seat and no per-address allowance.
    long long others = 0;
    for (const auto& [token, player] : promod.sessions) others += player.account != identity.account;
    if (others >= config.max_players) throw JoinRefused("full", "the server is full", client_text("server_full"));
    shared_address(ip, identity.verified, promod.sessions, config.players_per_ip, identity.account);
    auto [token, player] = promod.connect(identity.account, identity.name, identity.flag, ip, std::nullopt, std::move(loadout));
    player->battle_host = battle_host(host_header, local_ip);
    if (mostly_loopback(promod.sessions) && now - loopback_warned_ > 600) {
        loopback_warned_ = now;
        log_warning("most players connect from loopback: if the lobby is behind a local tunnel or proxy, "
                    "players_per_ip and join lockouts see one address for everyone (see docs/hosts)",
                    kWebSource);
    }
    log_info("join " + identity.account + " as " + py_repr(player->name) + " from " + ip + " (" +
                 (identity.verified ? "Steam verified" : "client key") + ")",
             kWebSource);
    ordered_json joined{{"ok", true},
                        {"token", token},
                        {"name", player->name},
                        {"flag", player->flag},
                        {"account", identity.account},
                        {"protocol", kProtocol},
                        {"arenaPack", pack_sha},
                        {"info", info()}};
    if (land) {
        const std::vector<int> wanted = land->wanted();
        if (!wanted.empty()) joined["landWanted"] = wanted;
    }
    return joined;
}

// {"pieces": [{"id": 3, "heights": "<base64>"}, ...]} -> {"ok", "landWanted"}.
json App::take_land(const json& body, const std::string& account) {
    const auto pieces = body.find("pieces");
    if (!land || pieces == body.end() || !pieces->is_array() || pieces->empty()) throw PromodError("no arena land in this request");
    int taken = 0, refused = 0;
    const std::size_t before = land->wanted().size();
    for (const json& piece : *pieces) {
        std::optional<std::string> heights;
        if (piece.is_object() && piece.contains("id") && piece["id"].is_number_integer() && piece.contains("heights") &&
            piece["heights"].is_string())
            heights = base64_decode(piece["heights"].get_ref<const std::string&>());
        const long long id = heights ? piece["id"].get<long long>() : -1;
        if (heights && id >= 0 && id <= 1 << 20 && land->add(static_cast<int>(id), *heights)) ++taken;
        else ++refused;
    }
    land->save();
    const std::vector<int> wanted = land->wanted();
    // A request that brought nothing new is logged once a minute at most: a
    // player may send 20 a second.
    bool worth_a_line = wanted.size() < before;
    if (!worth_a_line && refused) {
        const double now = now_();
        std::lock_guard<std::mutex> guard(locked_lock_);
        worth_a_line = now >= land_refusal_logs_;
        if (worth_a_line) land_refusal_logs_ = now + 60;
    }
    if (worth_a_line)
        log_info("arena land from " + account + ": " + std::to_string(taken) + " taken" +
                     (refused ? ", " + std::to_string(refused) + " refused (not this pack's land)" : "") + ", " +
                     std::to_string(wanted.size()) + " still missing",
                 kWebSource);
    return json{{"ok", true}, {"taken", taken}, {"landWanted", wanted}};
}

Reply App::guarded(const Request& request, const std::function<Reply()>& handler) {
    // An IPv6 /64 counts as one address. A loopback session header counts
    // on its own only when it names a session: made-up ones share the
    // address's allowance, so new headers buy no new requests (nor keys).
    const bool own_session = loopback(request.ip) && !request.session.empty() && promod.player(request.session, request.ip);
    const std::string ip = own_session ? limit_key(request) : address_key(request.ip);
    if (!busy_.try_acquire(ip)) {
        Reply reply = json_reply(429, failure("slow", "too many requests", client_text("too_many_requests")));
        reply.close = true;
        return reply;
    }
    Release release{busy_, ip};
    try {
        if (requests_.delay(ip) > 2) return json_reply(429, failure("slow", "too many requests", client_text("too_many_requests")));
        return handler();
    } catch (const JoinRefused& refused) {
        return json_reply(refused.code == "unavailable" ? 503 : 403, failure(refused.code, refused.what(), refused.text));
    } catch (const TooFast& slow) {
        return json_reply(429, failure("slow", slow.what(), slow.text));
    } catch (const PromodError& error) {
        return json_reply(400, failure("error", error.what(), error.text));
    } catch (const std::exception& error) {
        log_error("request " + request.method + " " + request.path + " failed: " + error.what(), kWebSource);
        return json_reply(500, failure("error", "server error"));
    }
}

Reply App::handle(const Request& request) {
    const std::string path = request.path.substr(0, request.path.find('?'));
    const ordered_json not_found = {{"ok", false}, {"error", "not found"}};
    if (request.method == "GET" || request.method == "HEAD") {
        if (path == "/promod/info") return guarded(request, [&] { return json_reply(200, info()); });
        if (starts_with(path, "/promod/content/"))
            return guarded(request, [&] {
                // The pack is the biggest reply and needs no session: its own,
                // lower rate per address. A client fetches it once a pack.
                if (contents_.delay(address_key(request.ip)) > 1)
                    return json_reply(429, failure("slow", "too many downloads; wait a moment", client_text("too_many_downloads")));
                if (path.substr(path.rfind('/') + 1) != pack_sha)
                    return json_reply(404, ordered_json{{"ok", false}, {"error", "no such content"}});
                Reply reply;
                reply.shared_body = pack;  // HEAD too: httplib sends its length and no body
                reply.content_type = "application/zip";
                reply.cache_control = "public, max-age=31536000, immutable";
                return reply;
            });
        return json_reply(404, not_found);
    }
    if (request.method != "POST") return json_reply(404, not_found);
    if (path == "/promod/join")
        return guarded(request, [&] {
            if (joins_.delay(address_key(request.ip)) > 5) throw JoinRefused("slow", "too many joins; wait a moment", client_text("too_many_joins"));
            return json_reply(200, join(body_of(request), request.ip, request.host, request.local_ip));
        });
    if (path == "/promod/land")
        return guarded(request, [&] {
            std::string account;
            {
                std::lock_guard<std::recursive_mutex> guard(promod.lock);
                if (const auto player = promod.player(request.session, request.ip)) account = player->account;
            }
            if (account.empty()) return json_reply(401, failure("session", "join the server first", client_text("join_first")));
            return json_reply(200, ordered_json(take_land(body_of<json>(request), account)));
        });
    if (path == "/promod/call")
        return guarded(request, [&] {
            const json body = body_of<json>(request);
            if (!promod.player(request.session, request.ip))
                return json_reply(401, failure("session", "join the server first", client_text("join_first")));
            Reply reply;
            // The bytes reply_body() gives request()'s value; a state reply's
            // shared part goes in as it was serialized once for everyone.
            reply.body = promod.request_text(request.session, body, request.ip);
            return reply;
        });
    if (path == "/promod/leave")
        return guarded(request, [&] {
            std::lock_guard<std::recursive_mutex> guard(promod.lock);
            if (promod.player(request.session, request.ip)) promod.disconnect(request.session);
            return json_reply(200, ordered_json{{"ok", true}});
        });
    return json_reply(404, not_found);
}

// -- the HTTP servers -----------------------------------------------------------

std::string address_key(const std::string& ip) {
    in6_addr six{};
    if (inet_pton(AF_INET6, ip.c_str(), &six) != 1) return ip;  // IPv4 (or not an address)
    const auto* bytes = reinterpret_cast<const unsigned char*>(&six);
    static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (std::equal(mapped, mapped + 12, bytes))  // ::ffff:a.b.c.d is that IPv4 address
        return std::to_string(bytes[12]) + "." + std::to_string(bytes[13]) + "." + std::to_string(bytes[14]) + "." +
               std::to_string(bytes[15]);
    auto* writable = reinterpret_cast<unsigned char*>(&six);
    std::fill(writable + 8, writable + 16, 0);
    char text[INET6_ADDRSTRLEN] = {};
    inet_ntop(AF_INET6, &six, text, sizeof(text));
    return std::string(text) + "/64";
}

// The public port's connection guard (web.py ConnectionGuard does the same).
// Lobby clients send a whole request at once, so a connection that has not
// finished its request is a slow client or an attacker holding a worker
// thread. The guard keeps those from starving everyone:
//  - a request must arrive whole within kRequestSeconds of the connection
//    opening or of its last answer, or the connection is closed (also stops
//    clients that trickle a byte now and then); a reply body that httplib
//    sends after its handler (a shared body, such as an arena pack) must
//    instead get a piece through to the client within kRequestSeconds of
//    the last one, so a slow download goes on while a stalled one is cut;
//  - at most kMaxOpen connections are open; a new one closes a waiting one
//    (never one being answered): an idle keep-alive connection if there is
//    one, else the oldest of the address holding the most waiting
//    connections. A connection that is its address's only one is passed over
//    for kGraceSeconds, so a player whose request is a moment late is not
//    pushed out; when every waiting connection is such a one, the oldest is
//    closed after all;
//  - an address whose connections were closed kStrikes times within
//    kStrikeSeconds with a request unfinished (replaced, or out of time; idle
//    keep-alive connections don't count) is not let in again until
//    kStrikeSeconds after its first such close. Loopback is never struck
//    out: a lobby behind a local tunnel sees every
//    player there;
//  - at most `per_address` connections from one address (an IPv6 /64 counts
//    as one address); one more is closed unanswered.
// httplib calls the accept handler and then the task queue's enqueue, one
// after the other on its single accept thread, so the handler leaves the
// connection it admitted in `admitted` for enqueue to pick up. (This needs
// keep-alive parking off, httplib's default: parking re-queues connections
// without the accept handler.)
constexpr std::size_t kMaxOpen = 128;
constexpr double kRequestSeconds = 10;
constexpr double kGraceSeconds = 2;
// Arena packs going out at once to one address (an IPv6 /64 as one): a LAN
// party of two full teams and its spectators behind one router fits.
constexpr int kPackStreamsPerAddress = 12;
constexpr int kStrikes = 3;
constexpr double kStrikeSeconds = 60;

struct ConnectionGuard {
    struct Open {
        socket_t sock;
        std::string key;   // the address, as counted
        double since;      // opened, or answered last
        bool busy = false; // a request is being answered
        bool shut = false; // closed by the guard; ends shortly
        std::uint64_t id;
        bool served = false;  // answered a request: waiting now is keep-alive idling
        bool streaming = false;  // sending a body after its handler returned; `since`: its last progress
    };
    struct Strike {
        int count;
        double first;
    };
    int per_address = 0;
    double request_seconds = kRequestSeconds;
    std::size_t max_open = kMaxOpen;
    std::mutex lock;
    std::map<std::string, Open> open;  // "ip port" -> connection
    std::map<std::string, int> per_key;
    std::map<std::string, Strike> strikes;  // key -> closes with a request unfinished
    double swept = monotonic();
    std::string admitted;
    std::uint64_t next_id = 0;

    static std::string peer(const std::string& ip, int port) { return ip + " " + std::to_string(port); }

    // Shuts the socket down: its worker's read ends, and httplib closes it.
    static void close(Open& connection) {
        connection.shut = true;
        httplib::detail::shutdown_socket(connection.sock);
    }

    static bool loopback(const std::string& key) { return key == "127.0.0.1" || key == "::/64"; }  // ::1 counts under ::/64

    void strike(const Open& connection, double now) {  // lock held
        if (connection.served || loopback(connection.key)) return;  // idle keep-alive, or a local tunnel
        const auto it = strikes.find(connection.key);
        if (it == strikes.end() || now - it->second.first >= kStrikeSeconds) strikes[connection.key] = Strike{1, now};
        else ++it->second.count;
    }

    bool struck_out(const std::string& key, double now) const {  // lock held
        const auto it = strikes.find(key);
        return it != strikes.end() && it->second.count >= kStrikes && now - it->second.first < kStrikeSeconds;
    }

    // The waiting connection a new one replaces (web.py _victim): an idle
    // keep-alive one first, else the oldest of the address with the most
    // waiting; an address's only connection gets kGraceSeconds first.
    // A body still going out (streaming) is replaced only when nothing else
    // can be: else slow downloads, which never count as a strike, could hold
    // every slot and keep all new connections out.
    Open* victim(double now) {  // lock held
        std::map<std::string, int> waiting, streams;   // per address: connections waiting, bodies going out
        for (auto& [name, connection] : open) {
            if (connection.shut) continue;
            if (!connection.busy) ++waiting[connection.key];
            else if (connection.streaming) ++streams[connection.key];
        }
        Open* best = nullptr;
        int best_rank = -1;
        for (auto& [name, connection] : open) {
            if (connection.shut || (connection.busy && !connection.streaming)) continue;
            const int count = connection.streaming ? streams[connection.key] : waiting[connection.key];
            // 3: idle keep-alive; 2: an address holding several, or past its
            // grace; 1: an address's only one, within its grace; 0: a body
            // going out (the address with the most, the slowest first).
            const int rank = connection.streaming ? 0
                             : connection.served ? 3 : (count > 1 || now - connection.since >= kGraceSeconds) ? 2 : 1;
            const auto better = [&](const Open& other) {
                const int other_count = other.streaming ? streams[other.key] : waiting[other.key];
                if (count != other_count) return count > other_count;
                return connection.since < other.since;
            };
            if (!best || rank > best_rank || (rank == best_rank && better(*best))) {
                best = &connection;
                best_rank = rank;
            }
        }
        return best;
    }

    bool admit(socket_t sock) {
        std::string ip;
        int port = 0;
        httplib::detail::get_remote_ip_and_port(sock, ip, port);
        const std::string key = address_key(ip);
        const double now = monotonic();
        std::lock_guard<std::mutex> guard(lock);
        if (per_address > 0 && per_key[key] >= per_address) {
            if (per_key[key] == 0) per_key.erase(key);
            return false;  // httplib closes the socket unanswered
        }
        if (struck_out(key, now)) return false;
        std::size_t live = 0;
        for (auto& [name, connection] : open)
            if (!connection.shut) ++live;
        if (live >= max_open) {
            Open* replaced = victim(now);
            if (!replaced) return false;  // all being answered
            strike(*replaced, now);
            close(*replaced);
        }
        const std::string name = peer(ip, port);
        if (open.count(name)) forget(name);  // left over from a closed connection
        open[name] = Open{sock, key, monotonic(), false, false, ++next_id};
        ++per_key[key];
        admitted = name;
        return true;
    }

    void forget(const std::string& name) {  // lock held
        const auto it = open.find(name);
        if (it == open.end()) return;
        const auto count = per_key.find(it->second.key);
        if (count != per_key.end() && --count->second <= 0) per_key.erase(count);
        open.erase(it);
    }

    void release(const std::string& name, std::uint64_t id) {
        std::lock_guard<std::mutex> guard(lock);
        const auto it = open.find(name);
        if (it != open.end() && it->second.id == id) forget(name);
    }

    std::uint64_t id_of(const std::string& name) {  // lock held
        const auto it = open.find(name);
        return it == open.end() ? 0 : it->second.id;
    }

    void mark(const std::string& ip, int port, bool busy) {
        std::lock_guard<std::mutex> guard(lock);
        const auto it = open.find(peer(ip, port));
        if (it == open.end()) return;
        it->second.busy = busy;
        it->second.streaming = false;
        it->second.since = monotonic();
        it->second.served = it->second.served || busy;
    }

    // A body sent after its handler returned (a content provider) made
    // progress: the connection stays busy (never replaced), but must make
    // progress again within request_seconds.
    void progress(const std::string& ip, int port) {
        std::lock_guard<std::mutex> guard(lock);
        const auto it = open.find(peer(ip, port));
        if (it == open.end()) return;
        it->second.busy = true;
        it->second.streaming = true;
        it->second.since = monotonic();
        it->second.served = true;
    }

    // Bodies going out to this peer's address now (its other connections).
    int streams_from(const std::string& ip) {
        const std::string key = address_key(ip);
        std::lock_guard<std::mutex> guard(lock);
        int count = 0;
        for (const auto& [name, connection] : open)
            if (!connection.shut && connection.streaming && connection.key == key) ++count;
        return count;
    }

    // Closes connections that let request_seconds pass without a whole
    // request, or, sending a body, without a piece of it reaching the peer.
    void reap() {
        const double now = monotonic();
        std::lock_guard<std::mutex> guard(lock);
        for (auto& [name, connection] : open)
            if (!connection.shut && (!connection.busy || connection.streaming) &&
                now - connection.since > request_seconds) {
                strike(connection, now);
                close(connection);
            }
        if (now - swept >= kStrikeSeconds) {
            swept = now;
            for (auto it = strikes.begin(); it != strikes.end();)
                it = now - it->second.first >= kStrikeSeconds ? strikes.erase(it) : std::next(it);
        }
    }
};

class GuardedQueue final : public httplib::TaskQueue {
public:
    GuardedQueue(std::shared_ptr<ConnectionGuard> guard, httplib::TaskQueue* inner) : guard_(std::move(guard)), inner_(inner) {}

    bool enqueue(std::function<void()> fn) override {
        std::string name;
        std::uint64_t id = 0;
        {
            std::lock_guard<std::mutex> lock(guard_->lock);
            name.swap(guard_->admitted);
            id = guard_->id_of(name);
        }
        const auto guard = guard_;
        const bool queued = inner_->enqueue([fn = std::move(fn), guard, name, id] {
            fn();  // serves the connection and closes it
            guard->release(name, id);
        });
        if (!queued) guard_->release(name, id);  // httplib closes it unserved
        return queued;
    }
    void shutdown() override { inner_->shutdown(); }
    void on_idle() override { inner_->on_idle(); }

private:
    std::shared_ptr<ConnectionGuard> guard_;
    std::unique_ptr<httplib::TaskQueue> inner_;
};


namespace {

std::unique_ptr<httplib::Server> new_server(const std::string& name, const std::pair<fs::path, fs::path>& tls) {
    if (tls.first.empty()) return std::make_unique<httplib::Server>();
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
    auto server = std::make_unique<httplib::SSLServer>(tls.first.u8string().c_str(), tls.second.u8string().c_str());
    if (!server->is_valid()) throw PromodError(name + ": cannot use " + tls.first.u8string() + " and its key for TLS");
    return server;
#else
    throw PromodError(name + ": this build has no TLS");
#endif
}

}  // namespace

HttpServer::HttpServer(const std::string& bind, int port, std::function<Reply(const Request&)> route, bool public_port,
                       const std::string& name, int connections_per_ip, const std::pair<fs::path, fs::path>& tls,
                       double request_seconds, int max_open)
    : server_(new_server(name, tls)), stopped_(std::make_unique<StopEvent>()) {
    httplib::Server& server = *server_;
    // A thread per open connection, as Python's ThreadingHTTPServer; the
    // guard keeps them under kMaxOpen, and idle extra threads end after a while.
    if (public_port) {
        guard_ = std::make_shared<ConnectionGuard>();
        guard_->per_address = connections_per_ip;
        if (request_seconds > 0) guard_->request_seconds = request_seconds;
        if (max_open > 0) guard_->max_open = static_cast<std::size_t>(max_open);
        auto guard = guard_;
        server.set_accept_handler([guard](socket_t sock) { return guard->admit(sock); });
        server.new_task_queue = [guard] { return new GuardedQueue(guard, new httplib::ThreadPool(8, 256)); };
    } else {
        server.new_task_queue = [] { return new httplib::ThreadPool(8, 256); };
    }
    // The guard's deadline comes first; httplib's own timeouts only back it up.
    server.set_read_timeout(public_port ? 30 : 10);
    server.set_keep_alive_timeout(public_port ? 30 : 5);
    server.set_write_timeout(10);
    server.set_payload_max_length(kMaxBody);
    server.set_default_headers({{"Server", std::string("PromodServer/") + kVersion}});
    if (public_port)
        // httplib refuses an oversized body itself; answer as web.py does.
        server.set_error_handler([](const httplib::Request&, httplib::Response& res) {
            if (res.status != 413) return httplib::Server::HandlerResponse::Unhandled;
            res.status = 400;
            res.set_content(compact(failure("error", "a JSON body up to 64 KB is required")),
                            "application/json; charset=utf-8");
            res.set_header("Cache-Control", "no-store");
            return httplib::Server::HandlerResponse::Handled;
        });
    const auto guard = guard_;
    const auto answer = [route, guard](const httplib::Request& req, httplib::Response& res) {
        if (guard) guard->mark(req.remote_addr, req.remote_port, true);
        Request request;
        request.method = req.method;
        request.path = req.target;
        request.ip = req.remote_addr;
        request.local_ip = req.local_addr;
        request.host = req.get_header_value("Host");
        if (req.has_header("Content-Length")) request.content_length = req.get_header_value("Content-Length");
        request.session = req.get_header_value(kSessionHeader);
        request.body = req.body;
        request.content_type = req.get_header_value("Content-Type");
        if (!guard) request.admin_token = req.get_header_value(kAdminHeader);  // the admin port only
        Reply reply = route(request);
        if (guard && reply.shared_body && !reply.shared_body->empty() && guard->streams_from(req.remote_addr) >= kPackStreamsPerAddress)
            reply = json_reply(429, failure("slow", "too many downloads; wait a moment", client_text("too_many_downloads")));
        res.status = reply.status;
        const bool provided = reply.shared_body && !reply.shared_body->empty();
        if (provided) {
            // Written from the shared bytes: no copy of a pack per download.
            // httplib sends it after this handler returns, so the guard
            // hears of each piece that reached the peer (a slow download is
            // not cut while it moves, a stalled one is), and the connection
            // waits for its next request only once the body is done (the
            // releaser runs when httplib drops the response). The lambdas
            // hold the guard and the peer's address by value.
            const std::shared_ptr<const std::string> body = std::move(reply.shared_body);
            const std::string ip = req.remote_addr;
            const int port = req.remote_port;
            httplib::ContentProvider provider = [body, guard, ip, port](std::size_t offset, std::size_t length,
                                                                       httplib::DataSink& sink) {
                // Small pieces: the peer must take one per request_seconds.
                constexpr std::size_t kPiece = 64 * 1024;
                if (!sink.write(body->data() + offset, std::min(length, kPiece))) return false;
                if (guard) guard->progress(ip, port);
                return true;
            };
            httplib::ContentProviderResourceReleaser released = nullptr;
            if (guard)
                released = [guard, ip, port](bool) { guard->mark(ip, port, false); };  // waiting for the next request
            res.set_content_provider(body->size(), reply.content_type, std::move(provider), std::move(released));
        } else {
            res.set_content(std::move(reply.body), reply.content_type);  // moved: a state reply is tens of KB
        }
        res.set_header("Cache-Control", reply.cache_control);
        if (reply.close) res.set_header("Connection", "close");
        if (guard) {
            if (provided) guard->progress(req.remote_addr, req.remote_port);  // the body's first piece is due
            else guard->mark(req.remote_addr, req.remote_port, false);       // waiting for the next request
        }
    };
    if (public_port) server.Get(R"(.*)", answer);  // HEAD too
    server.Post(R"(.*)", answer);
    if (!server.bind_to_port(bind, port))
        throw PromodError(name + ": cannot listen on " + bind + ":" + std::to_string(port) + " (in use?)");
    thread_ = std::thread([&server] { server.listen_after_bind(); });
    if (guard_)
        reaper_ = std::thread([this] {
            while (!stopped_->wait(0.5)) guard_->reap();
        });
}

HttpServer::~HttpServer() { stop(); }

void HttpServer::stop() {
    stopped_->set();
    if (reaper_.joinable()) reaper_.join();
    if (server_) server_->stop();
    if (thread_.joinable()) thread_.join();
}

// -- admin.py -----------------------------------------------------------------

namespace {

std::pair<std::string, const Player*> find_player(Promod& promod, const std::string& who) {
    const std::string folded = casefold(who);
    std::pair<std::string, const Player*> best{"", nullptr};
    for (const auto& [token, player] : promod.sessions)
        if ((folded == casefold(player.name) || folded == casefold(player.account) || who == player.address) &&
            (!best.second || player.joined < best.second->joined))
            best = {token, &player};
    return best;
}

std::vector<const Player*> in_join_order(const Promod& promod) {
    std::vector<const Player*> players;
    players.reserve(promod.sessions.size());
    for (const auto& [token, player] : promod.sessions) players.push_back(&player);
    std::sort(players.begin(), players.end(), [](const Player* a, const Player* b) { return a->joined < b->joined; });
    return players;
}

// Python's float() of a JSON value, with its error messages.
double py_float_of(const json& value) {
    if (value.is_boolean()) return value.get<bool>() ? 1 : 0;
    if (value.is_number()) return value.get<double>();
    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        const auto first = text.find_first_not_of(" \t\n\r\f\v");
        const auto last = text.find_last_not_of(" \t\n\r\f\v");
        if (first != std::string::npos) {
            const std::string trimmed = text.substr(first, last - first + 1);
            char* end = nullptr;
            const double parsed = std::strtod(trimmed.c_str(), &end);
            if (end && *end == '\0' && trimmed.find_first_of("xXpP") == std::string::npos) return parsed;
        }
        throw PromodError("could not convert string to float: " + py_repr(text));
    }
    const char* type = value.is_null() ? "NoneType" : value.is_array() ? "list" : "dict";
    throw PromodError(std::string("float() argument must be a string or a real number, not '") + type + "'");
}

}  // namespace

ordered_json admin_handle(App& app, const json& command) {
    if (!command.is_object()) throw PromodError("expected an object");
    const json action = get(command, "action", json());
    Promod& promod = app.promod;
    std::lock_guard<std::recursive_mutex> guard(promod.lock);
    if (action == "players") {
        ordered_json players = ordered_json::array();
        for (const Player* p : in_join_order(promod)) {
            const auto seat = promod.seats.find(p->account);
            players.push_back({{"name", p->name},
                               {"account", p->account},
                               {"ip", p->address},
                               {"flag", p->flag},
                               {"team", seat == promod.seats.end() ? ordered_json() : ordered_json(seat->second)},
                               {"inBattle", p->in_battle}});
        }
        return {{"ok", true}, {"players", players}};
    }
    if (action == "bans") return {{"ok", true}, {"bans", app.gate.bans->entries()}};
    if (action == "version") {
        ordered_json answer{{"ok", true}};
        const json status = app.updates ? app.updates->status()
                                        : json{{"version", kVersion}, {"latest", nullptr}, {"auto", app.config.update_auto}};
        for (const auto& [key, value] : status.items()) answer[key] = value;
        return answer;
    }
    const std::string who = python_str(command.contains("who") ? command.at("who") : json(""));
    if (action == "kick") {
        const auto [token, player] = find_player(promod, who);
        if (!player) return {{"ok", false}, {"error", "no such player"}};
        const std::string name = player->name;
        promod.disconnect(token);
        return {{"ok", true}, {"kicked", name}};
    }
    if (action == "ban") {
        const json hours = get(command, "hours", json());
        const ordered_json until = truthy(hours) ? ordered_json(wall_clock() + py_float_of(hours) * 3600) : ordered_json();
        const std::string reason = utf8_prefix(python_str(command.contains("reason") ? command.at("reason") : json("")), 120);
        const auto [token, player] = find_player(promod, who);
        std::vector<ordered_json> entries;
        // str.isdigit(), for ASCII digits (a Steam ID has no others).
        const bool digits = !who.empty() && std::all_of(who.begin(), who.end(), [](unsigned char c) { return std::isdigit(c); });
        if (player) {
            const auto colon = player->account.find(':');
            const std::string kind = player->account.substr(0, colon);
            const std::string value = colon == std::string::npos ? "" : player->account.substr(colon + 1);
            entries.push_back({{kind == "steam" ? "steamId" : "key", value}});
            entries.push_back({{"ip", player->address}});
            promod.disconnect(token);
        } else if (digits && who.size() >= 17) {
            entries.push_back({{"steamId", who}});
        } else if (!who.empty()) {
            entries.push_back({{"ip", who}});
        } else {
            return {{"ok", false}, {"error", "ban whom?"}};
        }
        ordered_json banned = ordered_json::array();
        for (ordered_json entry : entries) {
            banned.push_back(entry);
            entry["reason"] = reason;
            entry["until"] = until;
            entry["at"] = static_cast<long long>(wall_clock());
            app.gate.bans->add(entry);
        }
        return {{"ok", true}, {"banned", banned}};
    }
    if (action == "unban") return {{"ok", true}, {"removed", app.gate.bans->remove(who)}};
    return {{"ok", false}, {"error", "unknown command"}};
}

fs::path admin_token_path(const fs::path& state) { return state / "admin.token"; }

std::string admin_token(const fs::path& state) {
    const fs::path path = admin_token_path(state);
    std::string token;
    try {
        token = read_file(path);
    } catch (const PromodError&) {
    }
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.pop_back();
    if (token.size() >= 32) {
#ifndef _WIN32
        std::error_code ignored;  // the owner's alone, whoever made it
        fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write, ignored);
#endif
        return token;
    }
    fs::create_directories(state);
    token = token_hex(32);
#ifdef _WIN32
    write_file_atomic(path, token + "\n");  // state/ is the host's own folder
#else
    const fs::path temporary = path.u8string() + ".tmp";
    fs::remove(temporary);
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw PromodError("cannot write " + temporary.u8string());
    const std::string text = token + "\n";
    const bool written = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(fd);
    if (!written) throw PromodError("cannot write " + temporary.u8string());
    fs::rename(temporary, path);
#endif
    return token;
}

std::optional<Reply> admin_refusal(const Request& request, const std::string& token) {
    const auto refuse = [](int status, const std::string& error) {
        Reply reply;
        reply.status = status;
        reply.content_type = "application/json";
        reply.body = ordered_json{{"ok", false}, {"error", error}}.dump(2);
        return reply;
    };
    // Host: only the loopback names.
    std::string host = lower(request.host);
    const auto colon = host.rfind(':');
    if (colon != std::string::npos && host.find(']') == std::string::npos) {
        const std::string port = host.substr(colon + 1);
        if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), [](unsigned char c) { return std::isdigit(c); }))
            return refuse(403, "admin requests must be sent to 127.0.0.1");
        host.resize(colon);
    }
    if (host != "127.0.0.1" && host != "localhost") return refuse(403, "admin requests must be sent to 127.0.0.1");
    std::string type = lower(request.content_type);
    type = type.substr(0, type.find(';'));
    while (!type.empty() && type.back() == ' ') type.pop_back();
    if (type != "application/json") return refuse(415, "admin requests are application/json");
    // Constant time, as hmac.compare_digest.
    unsigned char diff = token.empty() || request.admin_token.size() != token.size() ? 1 : 0;
    for (std::size_t i = 0; i < token.size() && i < request.admin_token.size(); ++i)
        diff |= static_cast<unsigned char>(token[i] ^ request.admin_token[i]);
    if (diff) return refuse(401, std::string("admin requests need the ") + kAdminHeader + " token from state/admin.token");
    return std::nullopt;
}

Reply admin_route(App& app, const Request& request) {
    if (auto refused = admin_refusal(request, app.admin_token)) return *refused;
    Reply reply;
    reply.content_type = "application/json";
    ordered_json answer;
    try {
        const std::string body = request.body.substr(0, 8192);
        if (json_too_deep(body)) throw PromodError("the body is nested too deeply");
        answer = admin_handle(app, json::parse(body.empty() ? std::string("{}") : body));
    } catch (const std::exception& error) {
        answer = {{"ok", false}, {"error", error.what()}};
        reply.status = 400;
    }
    reply.body = answer.dump(2, ' ', true, ordered_json::error_handler_t::replace);
    return reply;
}

int admin_main(const std::vector<std::string>& args) {
    const char* usage =
        "usage: promod-server admin [-c CONFIG] [--hours HOURS] {players,kick,ban,unban,bans,version} [who] [reason]";
    fs::path config_path = "server.cfg";
    std::vector<std::string> positional;
    json hours;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if ((arg == "-c" || arg == "--config" || arg == "--hours") && i + 1 < args.size()) {
            const std::string& value = args[++i];
            if (arg == "--hours") {
                char* end = nullptr;
                const double parsed = std::strtod(value.c_str(), &end);
                if (value.empty() || *end) {
                    std::cerr << usage << "\nerror: argument --hours: invalid float value: '" << value << "'\n";
                    return 2;
                }
                hours = parsed;
            } else {
                config_path = fs::u8path(value);
            }
        } else if (starts_with(arg, "-") && arg != "-") {
            std::cerr << usage << "\nerror: unrecognized arguments: " << arg << "\n";
            return 2;
        } else {
            positional.push_back(arg);
        }
    }
    static const std::set<std::string> actions = {"players", "kick", "ban", "unban", "bans", "version"};
    if (positional.empty() || positional.size() > 3 || !actions.count(positional[0])) {
        std::cerr << usage << "\n";
        return 2;
    }
    positional.resize(3);
    const Config config = load_config(config_path);
    const int port = config.admin();
    std::string token;
    try {
        token = read_file(admin_token_path(config.state));
    } catch (const PromodError&) {
        std::cout << "cannot read " << admin_token_path(config.state).u8string()
                  << ": run this as the user the server runs as, after it has started\n";
        return 1;
    }
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.pop_back();
    const json body = {{"action", positional[0]}, {"who", positional[1]}, {"reason", positional[2]}, {"hours", hours}};
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(10);
    client.set_read_timeout(10);
    const auto result = client.Post("/", {{kAdminHeader, token}}, body.dump(), "application/json");
    if (!result) {
        std::cout << "cannot reach the server on 127.0.0.1:" << port << ": " << httplib::to_string(result.error()) << "\n";
        return 1;
    }
    ordered_json reply;
    try {
        reply = ordered_json::parse(result->body);
    } catch (const ordered_json::parse_error&) {
        std::cout << "cannot reach the server on 127.0.0.1:" << port << ": not a Promod admin reply\n";
        return 1;
    }
    std::cout << reply.dump(2) << "\n";
    return reply.is_object() && truthy(json::parse(reply.value("ok", ordered_json()).dump())) ? 0 : 1;
}

// -- master_client.py -------------------------------------------------------------

// A master's HTTP status and answer as JSON (post): its JSON answer, also on an
// HTTP error status. Its nesting is capped before parsing, as a request's is:
// copying or printing a value thousands of levels deep runs out of a thread's
// stack (the heartbeat's, on Windows).
json master_answer(int status, const std::string& answer) {
    if (json_too_deep(answer)) throw PromodError("the master's answer is nested too deeply");
    if (status >= 300 && status < 400)
        throw PromodError("the master answered with a redirect (HTTP " + std::to_string(status) + "); not followed");
    if (status >= 400) {
        try {
            return json::parse(answer);
        } catch (const json::parse_error&) {
            return {{"ok", false}, {"error", "HTTP " + std::to_string(status)}};
        }
    }
    try {
        return json::parse(answer);
    } catch (const json::parse_error&) {
        throw PromodError("the master's answer is not JSON");  // its bytes stay out of the log
    }
}

namespace {

// Seconds between heartbeats. PROMOD_HEARTBEAT_SECONDS is for tests only
// (the master listing test); the master's 90 s TTL expects about 30.
double heartbeat_interval() {
    const char* value = std::getenv("PROMOD_HEARTBEAT_SECONDS");
    const double seconds = value != nullptr ? std::atof(value) : 0;
    return seconds > 0 ? seconds : 30;
}

// https:// masters: WinHTTP on Windows, so the server uses the
// system's certificate store and Windows Update patches it (no OpenSSL DLLs
// or CA file to ship); OpenSSL elsewhere, when lobby/build.sh finds it.
#if defined(_WIN32) || defined(CPPHTTPLIB_OPENSSL_SUPPORT)
constexpr bool kTlsMasters = true;
#else
constexpr bool kTlsMasters = false;
#endif

bool master_supported(const std::string& url) {
    return starts_with(url, "http://") || (kTlsMasters && starts_with(url, "https://"));
}

constexpr std::size_t kMasterAnswerBytes = 65536;

#if defined(CPPHTTPLIB_OPENSSL_SUPPORT) && !defined(_WIN32)
// The system's CA bundle. The release's static OpenSSL looks only where
// Debian and Ubuntu keep theirs, so the usual files are tried here, as Go
// does. SSL_CERT_FILE or SSL_CERT_DIR set: OpenSSL reads them itself ("").
std::string system_ca_bundle() {
    for (const char* name : {"SSL_CERT_FILE", "SSL_CERT_DIR"})
        if (const char* value = std::getenv(name); value && *value) return {};
    for (const char* path : {"/etc/ssl/certs/ca-certificates.crt",                 // Debian, Ubuntu, Arch
                             "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",  // Fedora, RHEL, Rocky
                             "/etc/pki/tls/certs/ca-bundle.crt",                   // older RHEL
                             "/etc/ssl/ca-bundle.pem",                             // openSUSE
                             "/etc/ssl/cert.pem"}) {                               // Alpine
        std::error_code error;
        if (std::filesystem::is_regular_file(path, error)) return path;
    }
    return {};
}
#endif

#ifdef _WIN32
struct WinHttpHandle {
    HINTERNET handle = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET h) : handle(h) {}
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    ~WinHttpHandle() {
        if (handle) WinHttpCloseHandle(handle);
    }
};

std::wstring widen(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) throw PromodError("the master url is not valid UTF-8");
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

[[noreturn]] void winhttp_failed(const char* step) {
    const DWORD code = GetLastError();
    if (code == ERROR_WINHTTP_SECURE_FAILURE)
        throw PromodError("the master's certificate was refused (not trusted by Windows, expired or for another host)");
    if (code == ERROR_WINHTTP_TIMEOUT) throw PromodError("the master did not answer in time");
    if (code == ERROR_WINHTTP_CANNOT_CONNECT) throw PromodError("cannot connect to the master");
    throw PromodError(std::string(step) + " failed (WinHTTP error " + std::to_string(code) + ")");
}

// POST over https with WinHTTP: the certificate chain, its dates and the
// host name are checked by Windows; TLS 1.2
// or newer; redirects are never followed. The HTTP status and at most
// kMasterAnswerBytes of the answer.
std::pair<int, std::string> winhttp_post(const std::string& url, const std::string& body, double timeout) {
    std::wstring wide = widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS || parts.dwHostNameLength == 0)
        throw PromodError("not a valid https:// master url");
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) path = L"/";

    WinHttpHandle session(WinHttpOpen(L"PromodServer", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.handle) winhttp_failed("WinHttpOpen");
    const int ms = static_cast<int>(timeout * 1000);
    if (!WinHttpSetTimeouts(session.handle, ms, ms, ms, ms)) winhttp_failed("WinHttpSetTimeouts");
    // TLS 1.2 and 1.3 where Windows has it (1.3 from Windows 11 and Server
    // 2022); older systems refuse the 1.3 flag, so they get 1.2 alone.
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)))
            winhttp_failed("WinHttpSetOption(SECURE_PROTOCOLS)");
    }
    WinHttpHandle connection(WinHttpConnect(session.handle, host.c_str(), parts.nPort, 0));
    if (!connection.handle) winhttp_failed("WinHttpConnect");
    WinHttpHandle request(WinHttpOpenRequest(connection.handle, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.handle) winhttp_failed("WinHttpOpenRequest");
    // Redirects are never followed.
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof(never)))
        winhttp_failed("WinHttpSetOption(REDIRECT_POLICY)");
    const wchar_t* headers = L"Content-Type: application/json\r\n";
    if (!WinHttpSendRequest(request.handle, headers, static_cast<DWORD>(-1L), const_cast<char*>(body.data()),
                            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0))
        winhttp_failed("WinHttpSendRequest");
    if (!WinHttpReceiveResponse(request.handle, nullptr)) winhttp_failed("WinHttpReceiveResponse");
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        winhttp_failed("WinHttpQueryHeaders");
    std::string answer;
    char buffer[8192];
    while (answer.size() < kMasterAnswerBytes) {
        DWORD read = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(sizeof(buffer), kMasterAnswerBytes - answer.size()));
        if (!WinHttpReadData(request.handle, buffer, want, &read)) winhttp_failed("WinHttpReadData");
        if (read == 0) break;
        answer.append(buffer, read);
    }
    return {static_cast<int>(status), answer};
}
#endif

// POST a JSON body to a master; its JSON answer, also on an HTTP error status.
json post(const std::string& url, const json& body, double timeout) {
    if (!master_supported(url))
        throw PromodError(kTlsMasters ? "masters must be http:// or https://"
                                      : "this build has no TLS: only http:// masters are supported");
    const bool tls = starts_with(url, "https://");
    int status = 0;
    std::string answer;
#ifdef _WIN32
    if (tls) {
        std::tie(status, answer) = winhttp_post(url, body.dump(), timeout);
    } else
#endif
    {
        const std::string rest = url.substr(tls ? 8 : 7);
        const auto slash = rest.find('/');
        const std::string authority = rest.substr(0, slash);
        const std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
        httplib::Client client((tls ? "https://" : "http://") + authority);
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
        // The master's certificate and name are checked against the system's CAs.
        client.enable_server_certificate_verification(true);
        client.enable_server_hostname_verification(true);
        if (tls) {
            if (const std::string bundle = system_ca_bundle(); !bundle.empty()) client.set_ca_cert_path(bundle);
        }
#endif
        const auto seconds = static_cast<time_t>(timeout);
        client.set_connection_timeout(seconds);
        client.set_read_timeout(seconds);
        client.set_write_timeout(seconds);
        // Bound the whole exchange and the answer size.
        client.set_max_timeout(static_cast<time_t>(timeout * 1000));
        client.set_payload_max_length(kMasterAnswerBytes);
        // Redirects are never followed.
        client.set_follow_location(false);
        const auto result = client.Post(path, {{"User-Agent", "PromodServer"}}, body.dump(), "application/json");
        if (!result) throw PromodError(httplib::to_string(result.error()));
        status = result->status;
        answer = result->body.substr(0, kMasterAnswerBytes);
    }
    return master_answer(status, answer);
}

// A master's own words, for the log: quoted and escaped (no control
// characters), at most 200 characters.
std::string from_master(const json& value) {
    return py_repr(utf8_prefix(value.is_string() ? value.get<std::string>() : compact(ordered_json::parse(value.dump())), 200));
}

std::string trimmed(std::string url) {
    while (!url.empty() && url.back() == '/') url.pop_back();
    return url;
}

}  // namespace

Heartbeat::Heartbeat(const Config& config, App& app) : config_(config), app_(app) {}

Heartbeat::~Heartbeat() { stop(); }

void Heartbeat::start() {
    for (const std::string& url : config_.masters)
        if (!master_supported(url))
            log_warning("master " + url + ": this build has no TLS, so it lists on http:// masters only; not listed there",
                        kMasterSource);
        else if (starts_with(url, "http://"))
            log_info("master " + url + ": plain http://, so the listing token travels in clear; use https:// where the master has it",
                     kMasterSource);
    thread_ = std::thread([this] { run(); });
}

void Heartbeat::stop() {
    stopped_.set();
    if (thread_.joinable()) thread_.join();
    for (const auto& [url, listing] : listings_) {
        try {
            post(trimmed(url) + "/v1/unregister", {{"id", listing.first}, {"token", listing.second}}, 3);
        } catch (const std::exception&) {
        }
    }
    listings_.clear();
}

void Heartbeat::beat(const std::string& url) {
    const std::string base = trimmed(url);
    const json info = json::parse(app_.info().dump());
    const auto listing = listings_.find(url);
    if (listing != listings_.end()) {
        const json reply = post(base + "/v1/heartbeat",
                                {{"id", listing->second.first}, {"token", listing->second.second}, {"info", info}}, 10);
        if (truthy(get(reply, "ok", json()))) {
            if (app_.updates) app_.updates->heard(get(reply, "latest", json()), base);
            return;
        }
        log_info("master " + url + ": " + from_master(get_or(reply, "error", json("refused"))) + "; registering again",
                 kMasterSource);
        listings_.erase(url);
    }
    const json reply = post(base + "/v1/register", {{"port", config_.port}, {"info", info}}, 10);
    if (!truthy(get(reply, "ok", json())))
        throw PromodError(from_master(get_or(reply, "error", json("registration refused"))));
    if (!reply.contains("id")) throw PromodError("'id'");
    if (!reply.contains("token")) throw PromodError("'token'");
    listings_[url] = {reply.at("id"), reply.at("token")};
    if (app_.updates) app_.updates->heard(get(reply, "latest", json()), base);
    log_info("listed on " + url + " as " + from_master(get_or(reply, "address", json("?"))), kMasterSource);
}

void Heartbeat::run() {
    while (!stopped_.is_set()) {
        for (const std::string& url : config_.masters) {
            if (!master_supported(url)) continue;
            try {
                beat(url);
            } catch (const std::exception& error) {
                log_warning("master " + url + ": " + error.what(), kMasterSource);
            }
        }
        stopped_.wait(heartbeat_interval());
    }
}

}  // namespace promod
