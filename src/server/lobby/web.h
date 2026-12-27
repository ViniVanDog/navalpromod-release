// The server's only public TCP listener (web.py): plain HTTP with JSON bodies.
//   GET  /promod/info              public facts for the browser and the master (also its ping)
//   POST /promod/join              name, flag, key, password, Steam ticket -> session token
//   POST /promod/call              lobby and battle actions (X-Promod-Session header)
//   POST /promod/leave             end the session
//   POST /promod/land              arena land from the player's own game (land.h)
//   GET  /promod/content/<sha256>  the arena pack the client pastes into its terrain
// Also the host's admin endpoint on 127.0.0.1 (admin.py) and the master
// server heartbeat (master_client.py). See docs/devs/HTTP protocol.md.
#pragma once

#include "auth.h"
#include "config.h"
#include "land.h"
#include "service.h"
#include "update.h"

namespace httplib {
class Server;
}

namespace promod {
struct ConnectionGuard;
class StopEvent;
}

namespace promod {

constexpr std::size_t kMaxBody = 64 * 1024;
constexpr const char* kSessionHeader = "X-Promod-Session";
constexpr const char* kVersion = "0.1.3";

// One HTTP reply, before it goes on the wire.
struct Reply {
    int status = 200;
    std::string body;
    // Served instead of body when set, without a copy (the arena pack).
    std::shared_ptr<const std::string> shared_body;
    std::string content_type = "application/json; charset=utf-8";
    std::string cache_control = "no-store";
    bool close = false;
};

// What the handlers need from an HTTP request.
struct Request {
    std::string method, path, ip, local_ip, host;
    std::optional<std::string> content_length;  // the header as sent
    std::string session;                        // X-Promod-Session
    std::string body;
    std::string content_type;                   // Content-Type
    std::string admin_token;                    // X-Promod-Admin (the admin port only)
};

// At most `limit` players per IP address (0: no limit), more only when
// everyone on it (newcomer included) is Steam verified; loopback is exempt.
// Throws JoinRefused("address", ...).
bool loopback(const std::string& ip);
// except_account: a session of that account does not count (a reconnect replaces it).
void shared_address(const std::string& ip, bool verified, const std::map<std::string, Player>& sessions, int limit,
                    const std::string& except_account = {});
// What a request's rate and in-flight limits count it under: its address
// (an IPv6 /64 as one); from loopback, where a lobby behind a local tunnel
// or proxy sees every player, its address and session header, so each
// player there has an allowance of their own. A public address is keyed by
// itself alone, whatever session it names. (App counts a loopback request
// under its session only when that session is one.)
std::string limit_key(const Request& request);
// True when at least 3 players are on and most of them came from loopback:
// the lobby is probably behind a local tunnel or proxy, so every player
// shares one address and players_per_ip and join lockouts cannot tell them
// apart (X-Forwarded-For is not trusted; docs/hosts explains).
bool mostly_loopback(const std::map<std::string, Player>& sessions);

class App {
public:
    App(const Config& config, Promod& promod, Gate& gate, const fs::path& arena_pack,
        std::function<double()> now = nullptr);

    ordered_json info();
    json ruleset_info() const;
    std::string battle_host(const std::string& host_header, const std::string& local_ip) const;
    ordered_json join(const ordered_json& body, const std::string& ip, const std::string& host_header,
                      const std::string& local_ip);
    // Routes a request as web.py's Handler does (rate limits included).
    Reply handle(const Request& request);

    const Config& config;
    Promod& promod;
    Gate& gate;
    Updates* updates = nullptr;  // set by main when a master is configured
    Land* land = nullptr;        // set by main
    std::string admin_token;     // set by main: what the admin port requires
    std::shared_ptr<const std::string> pack;  // the arena pack, read once; each download holds it
    std::string pack_sha;
    double started;

private:
    json take_land(const json& body, const std::string& account);
    Reply guarded(const Request& request, const std::function<Reply()>& handler);
    std::function<double()> now_;
    TokenBucket requests_, joins_;
    TokenBucket contents_;  // the arena pack: 1 a second, burst 3, per address
    SlidingWindow failed_joins_;
    std::map<std::string, double> locked_out_;  // IP -> monotonic time its lockout ends
    double land_refusal_logs_ = -1e18;  // when the next request with nothing but wrong land is logged
    std::mutex locked_lock_;            // for both
    KeyedConcurrencyCap busy_;
    double loopback_warned_ = -1e18;  // last "behind a tunnel?" warning
};

std::string compact(const ordered_json& value);  // json.dumps(value, separators=(',', ':'))
// A lobby reply's body, serialized once: what compact(ordered_json::parse(value.dump())) gives
// (keys in json's sorted order; invalid UTF-8 is an error, as dump() made it).
std::string reply_body(const json& value);

// JSON nested deeper than this is refused before it is parsed. Lobby bodies
// nest 5 levels at most.
constexpr int kMaxJsonDepth = 32;
// True when text opens more than limit arrays/objects inside one another
// (brackets inside strings do not count). Linear, no recursion.
bool json_too_deep(const std::string& text, int limit = kMaxJsonDepth);
// A master's HTTP status and answer as JSON; throws PromodError on a redirect,
// an answer that is not JSON or one nested too deeply.
json master_answer(int status, const std::string& answer);

// An httplib server on its own thread, answering through `route`: the public
// one (GET, HEAD and POST) or the admin one (POST only).
class HttpServer {
public:
    // The public port guards its connections (see ConnectionGuard in
    // web.cpp): a request must arrive whole within 10 s, at most 128
    // connections are open, and connections_per_ip from one address (0: no
    // per-address limit; an IPv6 /64 counts as one address).
    // A reply body sent after its handler (a shared body) must instead reach
    // the client a piece (64 KB) at a time, each within those 10 s.
    // tls: the certificate and key files to serve TLS with (tls.h); empty:
    // plain HTTP. request_seconds: the 10 s, and max_open: the 128 open
    // connections, for tests (0: the lobby's).
    HttpServer(const std::string& bind, int port, std::function<Reply(const Request&)> route, bool public_port,
               const std::string& name, int connections_per_ip = 0,
               const std::pair<fs::path, fs::path>& tls = {}, double request_seconds = 0, int max_open = 0);
    ~HttpServer();
    void stop();

private:
    std::unique_ptr<httplib::Server> server_;
    std::thread thread_;
    std::shared_ptr<ConnectionGuard> guard_;
    std::unique_ptr<StopEvent> stopped_;
    std::thread reaper_;
};

// The address a connection is counted under: the IP, or for IPv6 its /64
// ("2001:db8:1:2::/64"), since one machine can hold a whole /64.
std::string address_key(const std::string& ip);

// admin.py: the commands behind `promod-server admin ...`. The admin port
// listens on 127.0.0.1 only, and every request also needs:
//  - X-Promod-Admin: the token in <state>/admin.token (made at start, 0600);
//  - Content-Type: application/json;
//  - Host: 127.0.0.1 or localhost, with any port.
constexpr const char* kAdminHeader = "X-Promod-Admin";
fs::path admin_token_path(const fs::path& state);
// The token, made (random, owner-only) when the file is missing or empty.
std::string admin_token(const fs::path& state);
// Why an admin request is refused (an HTTP status and reply), or nothing.
std::optional<Reply> admin_refusal(const Request& request, const std::string& token);
ordered_json admin_handle(App& app, const json& command);
Reply admin_route(App& app, const Request& request);
int admin_main(const std::vector<std::string>& args);

// master_client.py: register, then a heartbeat every 30 s.
class Heartbeat {
public:
    Heartbeat(const Config& config, App& app);
    ~Heartbeat();
    void start();
    void stop();
    void beat(const std::string& url);

private:
    void run();
    const Config& config_;
    App& app_;
    std::map<std::string, std::pair<json, json>> listings_;  // master url -> (id, token), as the master sent them
    StopEvent stopped_;
    std::thread thread_;
};

}  // namespace promod
