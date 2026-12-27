// Who may join (auth.py), the in-memory pacing helpers (rate_limit.py) and
// the Steam ticket bridge client (steam.py).
#pragma once

#include <cstdint>

#include "common.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <thread>

namespace promod {

// 3: the client sends a per-server derived key (HMAC-SHA256 of its own key
// over the server address, see docs/devs/HTTP protocol.md), never its raw
// key; older protocols are refused.
constexpr long long kProtocol = 5;  // 5: from 0.1.3, whose helm messages report the aim; older clients are asked to update
constexpr std::size_t kNameLength = 24;
// Characters no nickname may hold: roster/command field separators and the
// battle server's roster wildcards.
constexpr const char* kNameForbidden = ",:=\\*?";
constexpr double kTicketReplaySeconds = 10 * 60;
constexpr long long kNavalActionAppId = 311310;

// A join the client shows to the player, with a short reason code.
class JoinRefused : public PromodError {
public:
    JoinRefused(std::string code, const std::string& message) : PromodError(message), code(std::move(code)) {}
    JoinRefused(std::string code, const std::string& message, ClientText text)
        : PromodError(message, std::move(text)), code(std::move(code)) {}
    std::string code;
};

std::string clean_name(const json& value);
long long clean_flag(const json& value);
bool steam_id_valid(const std::string& text);        // ^[1-9][0-9]{16,24}$
bool game_build_valid(const std::string& text);      // 64 lower-case hex (a SHA-256)
std::optional<std::string> parse_steam_ticket(const json& value);  // hex -> bytes
// What one Steam session ticket (ISteamUser::GetAuthSessionTicket) is known
// by in the replay cache: its GC token and SteamID, or for a ticket without
// a GC section its exact bytes. The ticket must be exactly as long as its
// own sections say, and the SteamID inside it must be the one the client
// claims. Throws
// JoinRefused("steam", ...) otherwise. The ticket's signature is Valve's to
// check (the bridge); this only refuses what cannot be a genuine ticket.
std::string steam_ticket_key(const std::string& steam_id, const std::string& ticket);
// The internet (IPv4) address Steam saw when the ticket was made: the
// session header's when the ticket has a GC section, else the ownership
// ticket's. 0 when the ticket says none. As the ticket stores it (Valve's
// byte order is not documented, so steam_ticket_from_ip compares both).
std::uint32_t steam_ticket_ip(const std::string& ticket);
// Whether a join from `ip` may carry this ticket: true when the ticket names
// that IPv4 address, or when either side can't be compared (no address in the
// ticket; a join from IPv6, a private, loopback, link-local or shared
// address, e.g. behind a local proxy).
// This computer or a private network's address (not reachable from the
// internet as itself): 127/8, ::1, 10/8, 172.16/12, 192.168/16, 100.64/10,
// 169.254/16, the VPNs' 25/8 (Hamachi) and 26/8 (Radmin), and an IPv6
// fc00::/7, fe80::/10 or Hamachi's 2620:9b::/96.
bool network_address(const std::string& ip);
// One IPv4 network of [server] networks, "26.0.0.0/8"; throws PromodError.
struct Network { std::uint32_t net = 0; int bits = 32; };
Network parse_network(const std::string& text);
bool steam_ticket_from_ip(const std::string& ticket, const std::string& ip);
constexpr std::size_t kSteamChecksWaiting = 4;  // joins waiting for the bridge at once; more are told to retry

struct Identity {
    std::string account;  // steam:<id> when verified, else key:<hash of the client key>
    std::string name;
    long long flag = 0;
    std::string steam_id;  // reported (or verified) SteamID64, '' when absent
    std::string key_hash;
    bool verified = false;
};

// bans.json: {"bans": [{"steamId"|"ip"|"key": ..., "reason": ..., "until": epoch|null}]},
// read again whenever it changes, so a host can edit it by hand.
class Bans {
public:
    explicit Bans(fs::path path);
    std::optional<ordered_json> match(const std::string& steam_id = "", const std::string& ip = "",
                                      const std::string& key_hash = "", std::optional<double> now = std::nullopt);
    void add(const ordered_json& entry);
    long long remove(const std::string& value);
    ordered_json entries();  // a copy, after reloading

private:
    void load();
    void save();
    fs::path path_;
    std::mutex lock_;
    std::optional<fs::file_time_type> stamp_;
    std::vector<ordered_json> entries_;
};

class SteamAuthError : public PromodError {
public:
    using PromodError::PromodError;
};

// The steam_auth_bridge child: VALIDATE<TAB>steamid<TAB>hex in, OK or REJECT out.
class SteamBridge {
public:
    virtual ~SteamBridge() = default;
    virtual bool validate(const std::string& steam_id, const std::string& ticket) = 0;
};

// One request at a time. A bridge that crashes or gives no answer is stopped
// and started again at the next request, so a late answer is never read as
// another player's. The bridge gives up on Valve after 15 s and answers
// REJECT itself, so waiting 20 s means a timeout here is a stuck bridge.
class SteamNativeBridge : public SteamBridge {
public:
    explicit SteamNativeBridge(const std::vector<std::string>& command, double startup_timeout = 20,
                               double validation_timeout = 20);
    ~SteamNativeBridge() override;
    bool validate(const std::string& steam_id, const std::string& ticket) override;
    void close();

    // A start that failed is not retried for this long: a bridge that cannot
    // log on to Steam must not cost every join its startup wait.
    static constexpr double kRetryStartSeconds = 10;

private:
    void start();
    void stop();
    std::string read_reply(double timeout, const std::set<std::string>& expected);
    std::timed_mutex lock_;  // one ticket at a time; a join waits for it at most validation_timeout
    std::vector<std::string> command_;
    std::string pending_;
    double startup_timeout_, validation_timeout_;
    double next_start_ = 0;
    int pid_ = -1, in_ = -1, out_ = -1, err_ = -1;
    std::thread stderr_reader_;
};

class Gate {
public:
    Gate(std::string password, bool verify_steam, std::shared_ptr<SteamBridge> bridge, std::shared_ptr<Bans> bans,
         std::function<double()> now = nullptr);
    void check_password(const json& given) const;
    // Both sides must run the same Naval Action build (unknown on either: no check).
    void check_build(const json& given) const;
    Identity identify(const json& body, const std::string& ip);
    void validate(const std::string& steam_id, const std::string& ticket);
    // [server] steam_ticket_ip: refuse a ticket made on another internet
    // connection than the join's (steam_ticket_from_ip).
    bool steam_ticket_ip = true;
    // [server] network_only: a join from a public address is refused.
    bool network_only = false;
    // [server] networks: more networks that may join a network_only server.
    std::vector<Network> networks;
    bool in_networks(const std::string& ip) const;
    // Every set of the ruleset is the standard 5v5 draft; else a client must say it shows battle sizes.
    bool standard_battles = true;

    std::string password;
    bool verify_steam;
    std::shared_ptr<SteamBridge> bridge;
    std::shared_ptr<Bans> bans;
    std::string game_build;  // sha256 of the pristine Assembly-CSharp.dll the game data came from; "" unknown

private:
    std::function<double()> now_;
    std::map<std::string, double> consumed_;  // ticket key -> when it may be seen again
    std::set<std::string> checking_;          // ticket keys with the bridge right now
    std::mutex lock_;  // consumed_ and checking_ only: never held across a bridge call
};

// -- rate_limit.py ----------------------------------------------------------

// Reserve a future token and delay the caller; a rate of zero disables it.
class TokenBucket {
public:
    TokenBucket(double rate_per_second, double burst, std::function<double()> now = nullptr);
    double delay(const std::string& key);
    std::size_t size();  // keys held (tests)
    long long sweeps() const { return sweeps_; }  // (tests)

private:
    struct Bucket {
        double tokens, updated_at;
    };
    void sweep(double now);  // lock held: forget full buckets (the same as new ones)
    double rate_, burst_;
    std::function<double()> now_;
    std::mutex lock_;
    std::map<std::string, Bucket> buckets_;
    double next_sweep_ = 0;
    std::size_t sweep_at_ = 0;  // swept at once beyond this many keys (see kLimiterKeys)
    long long sweeps_ = 0;
};

// The limiters forget an address once it is back to a fresh state: at most
// every kLimiterSweepSeconds, or at once when they hold more than
// kLimiterKeys addresses, or twice as many as the last sweep kept (so a
// flood of addresses still in use costs one sweep per doubling, not one per
// request).
constexpr double kLimiterSweepSeconds = 60;
constexpr std::size_t kLimiterKeys = 4096;
inline std::size_t next_sweep_size(std::size_t kept) { return std::max(kLimiterKeys, 2 * kept); }

// Bound simultaneous work per key without queueing; zero is off.
class KeyedConcurrencyCap {
public:
    explicit KeyedConcurrencyCap(long long limit);
    bool try_acquire(const std::string& key);
    void release(const std::string& key);

private:
    long long limit_;
    std::mutex lock_;
    std::map<std::string, long long> active_;
};

// True when a key exceeds a rolling failure threshold; zero is off.
class SlidingWindow {
public:
    SlidingWindow(long long limit, double window_seconds, std::function<double()> now = nullptr);
    bool record(const std::string& key);
    std::size_t size();  // keys held (tests)
    long long sweeps() const { return sweeps_; }  // (tests)

private:
    double next_sweep_ = 0;
    std::size_t sweep_at_ = 0;  // as TokenBucket's
    long long sweeps_ = 0;
    long long limit_;
    double window_;
    std::function<double()> now_;
    std::mutex lock_;
    std::map<std::string, std::deque<double>> events_;
};

}  // namespace promod
