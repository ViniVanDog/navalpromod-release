// Join checks, pacing and Unicode: unit tests.
#include "../auth.h"
#include "../tls.h"
#include "../web.h"
#include "../unicode.h"
#include "../../steam_bridge/poll_wait.h"
#include "support.h"

#include <cstdint>
#include <cstdlib>

using namespace promod;
using promod::test::TempDir;

namespace {

json outcome(const std::function<json()>& call) {
    try {
        return {{"ok", call()}};
    } catch (const JoinRefused& refused) {
        return {{"code", refused.code}, {"error", refused.what()}};
    }
}

json identity_json(const Identity& identity) {
    return {{"account", identity.account}, {"name", identity.name},         {"flag", identity.flag},
            {"steam_id", identity.steam_id}, {"key_hash", identity.key_hash}, {"verified", identity.verified}};
}

}  // namespace

TEST_CASE("auth: nicknames") {
    CHECK(clean_name(json("  Ana \t  Smith ")) == "Ana Smith");
    CHECK(clean_name(json("Jóa​o")) == "Jóao");  // NFC, format character dropped
    CHECK(clean_name(json("각")) == "각");          // Hangul composed
    CHECK_THROWS_AS(clean_name(json("[bot]x")), JoinRefused);
    CHECK_THROWS_AS(clean_name(json("a,b")), JoinRefused);
    // the battle server reads a roster name "*" as any captain.
    CHECK_THROWS_AS(clean_name(json("*")), JoinRefused);
    CHECK_THROWS_AS(clean_name(json("a*b")), JoinRefused);
    CHECK_THROWS_AS(clean_name(json("who?")), JoinRefused);
    CHECK_THROWS_AS(clean_name(json(std::string(25, 'x'))), JoinRefused);
    CHECK_THROWS_AS(clean_name(json(5)), JoinRefused);
    CHECK(upper("straße") == "STRASSE");
    CHECK(nfc("Å") == "Å");
    CHECK(nfc("ộ") == nfc("ộ"));
}

TEST_CASE("auth: flags, Steam IDs and tickets") {
    CHECK(clean_flag(json(99999)) == 99999);
    CHECK_THROWS_AS(clean_flag(json(100000)), JoinRefused);
    CHECK_THROWS_AS(clean_flag(json(true)), JoinRefused);
    CHECK_THROWS_AS(clean_flag(json(1.0)), JoinRefused);
    CHECK(steam_id_valid("76561198000000001"));
    CHECK_FALSE(steam_id_valid("06561198000000001"));
    CHECK(parse_steam_ticket(json("00fF")) == std::string("\x00\xff", 2));
    CHECK_FALSE(parse_steam_ticket(json("0")));
    CHECK_FALSE(parse_steam_ticket(json("zz")));
}

TEST_CASE("auth: bans are read again when the file changes") {
    TempDir temp;
    const fs::path path = temp.write("bans.json", R"({"bans": [{"ip": "1.2.3.4", "until": null}]})");
    Bans bans(path);
    CHECK(bans.match("", "1.2.3.4"));
    CHECK_FALSE(bans.match("", "5.6.7.8"));
    bans.add({{"ip", "5.6.7.8"}, {"reason", "x"}, {"until", 10}});
    CHECK_FALSE(bans.match("", "5.6.7.8", "", 20.0));  // expired
    CHECK(bans.match("", "5.6.7.8", "", 5.0));
    CHECK(bans.remove("1.2.3.4") == 1);
    CHECK_FALSE(bans.match("", "1.2.3.4"));
    CHECK(json::parse(read_file(path)).at("bans").size() == 1);
}

namespace {

std::string le(std::uint64_t value, int bytes) {
    std::string out;
    for (int i = 0; i < bytes; ++i) out += static_cast<char>((value >> (8 * i)) & 0xff);
    return out;
}

// A session ticket in GetAuthSessionTicket's layout: the GC section, the
// session header and the ownership ticket with a (zero) 128-byte signature.
std::string steam_ticket(std::uint64_t steam_id, std::uint64_t gc_token, std::uint64_t owner = 0,
                         std::uint32_t session_ip = 0, std::uint32_t owner_ip = 0) {
    const std::string ownership = le(24, 4) + le(4, 4) + le(owner ? owner : steam_id, 8) + le(1234, 4) + le(owner_ip, 4) +
                                  std::string(128, '\0');
    // session header: 2 unknown, external IP, filler, time, count
    const std::string session = le(1, 4) + le(2, 4) + le(session_ip, 4) + le(0, 4) + le(1700000000, 4) + le(1, 4);
    return le(20, 4) + le(gc_token, 8) + le(steam_id, 8) + le(1, 4) + le(24, 4) + session + le(ownership.size(), 4) +
           ownership;
}

constexpr std::uint64_t kSteamA = 76561198000000001ULL;

}  // namespace

TEST_CASE("auth: a Steam ticket is used once") {
    struct Bridge : SteamBridge {
        bool validate(const std::string&, const std::string&) override { return true; }
    };
    TempDir temp;
    double now = 0;
    Gate gate("", true, std::make_shared<Bridge>(), std::make_shared<Bans>(temp.path / "bans.json"), [&] { return now; });
    const std::string ticket = steam_ticket(kSteamA, 7);
    gate.validate("76561198000000001", ticket);
    CHECK_THROWS_AS(gate.validate("76561198000000001", ticket), JoinRefused);
    now = kTicketReplaySeconds + 1;
    gate.validate("76561198000000001", ticket);
}

TEST_CASE("auth: Steam tickets keyed on their GC token, length and SteamID checked") {
    const std::string ticket = steam_ticket(kSteamA, 7);
    const std::string key = steam_ticket_key("76561198000000001", ticket);
    CHECK(key == "gc:0700000000000000:76561198000000001");
    // The same ticket with a byte added, or another (re-signed) tail, is the
    // same ticket for replay purposes, or refused outright.
    CHECK_THROWS_AS(steam_ticket_key("76561198000000001", ticket + "x"), JoinRefused);
    std::string tail = ticket;
    tail.back() = 'z';
    CHECK(steam_ticket_key("76561198000000001", tail) == key);
    // Not for the claimed SteamID (GC section or ownership ticket).
    CHECK_THROWS_WITH(steam_ticket_key("76561198000000002", ticket), "that Steam ticket is not for this Steam ID");
    CHECK_THROWS_AS(steam_ticket_key("76561198000000001", steam_ticket(kSteamA, 7, kSteamA + 1)), JoinRefused);
    // Obviously wrong lengths.
    CHECK_THROWS_AS(steam_ticket_key("76561198000000001", "ticket"), JoinRefused);
    CHECK_THROWS_AS(steam_ticket_key("76561198000000001", ticket.substr(0, 60)), JoinRefused);
    CHECK_THROWS_AS(steam_ticket_key("76561198000000001", std::string(4096, '\0')), JoinRefused);
    // The ownership section alone is keyed on its hash.
    const std::string bare = ticket.substr(56);
    CHECK(steam_ticket_key("76561198000000001", bare).rfind("ticket:", 0) == 0);

    struct Bridge : SteamBridge {
        int calls = 0;
        bool validate(const std::string&, const std::string&) override {
            ++calls;
            return true;
        }
    };
    TempDir temp;
    auto bridge = std::make_shared<Bridge>();
    Gate gate("", true, bridge, std::make_shared<Bans>(temp.path / "bans.json"), [] { return 0.0; });
    gate.validate("76561198000000001", ticket);
    CHECK_THROWS_AS(gate.validate("76561198000000001", tail), JoinRefused);  // replay with another tail
    CHECK(bridge->calls == 1);
}

TEST_CASE("auth: the gate's lock is not held across the Steam bridge call") {
    // The bridge re-enters the gate: with the lock held this would deadlock
    // (std::mutex). The same ticket, still being checked, is refused.
    struct Bridge : SteamBridge {
        Gate* gate = nullptr;
        int depth = 0;
        std::string inner;
        bool validate(const std::string& steam_id, const std::string& ticket) override {
            if (depth++ == 0) {
                try {
                    gate->validate(steam_id, ticket);
                    inner = "accepted";
                } catch (const JoinRefused& refused) {
                    inner = refused.code;
                }
                gate->validate(steam_id, steam_ticket(kSteamA, 8));  // another ticket goes through meanwhile
            }
            return true;
        }
    };
    TempDir temp;
    auto bridge = std::make_shared<Bridge>();
    Gate gate("", true, bridge, std::make_shared<Bans>(temp.path / "bans.json"), [] { return 0.0; });
    bridge->gate = &gate;
    gate.validate("76561198000000001", steam_ticket(kSteamA, 7));
    CHECK(bridge->inner == "steam");
}

TEST_CASE("auth: limiters forget stale addresses") {
    double now = 0;
    TokenBucket bucket(1, 2, [&] { return now; });
    for (int i = 0; i < 100; ++i) bucket.delay("203.0.113." + std::to_string(i));
    CHECK(bucket.size() == 100);
    now = kLimiterSweepSeconds + 10;  // all full again
    bucket.delay("198.51.100.1");
    CHECK(bucket.size() == 1);
    SlidingWindow window(3, 10, [&] { return now; });
    for (int i = 0; i < 100; ++i) window.record("203.0.113." + std::to_string(i));
    CHECK(window.size() == 100);
    now += kLimiterSweepSeconds + 10;
    window.record("198.51.100.1");
    CHECK(window.size() == 1);
}

TEST_CASE("web: connections counted per address, an IPv6 /64 as one") {
    CHECK(address_key("203.0.113.5") == "203.0.113.5");
    CHECK(address_key("::ffff:203.0.113.5") == "203.0.113.5");
    CHECK(address_key("2001:db8:1:2:aaaa:bbbb:cccc:dddd") == "2001:db8:1:2::/64");
    CHECK(address_key("2001:db8:1:2::1") == "2001:db8:1:2::/64");
    CHECK(address_key("2001:db8:1:3::1") == "2001:db8:1:3::/64");
    CHECK(address_key("::1") == "::/64");
    CHECK(address_key("not an address") == "not an address");
}

TEST_CASE("auth: players per address unless all are Steam verified") {
    const auto player = [](const std::string& account, const std::string& address) {
        Player p;
        p.account = account;
        p.address = address;
        return p;
    };
    const auto code = [](const std::string& ip, bool verified, const std::map<std::string, Player>& sessions,
                         int limit) {
        try {
            shared_address(ip, verified, sessions, limit);
        } catch (const JoinRefused& refused) {
            return refused.code;
        }
        return std::string("ok");
    };
    const std::map<std::string, Player> first{{"t1", player("key:aaaa", "203.0.113.5")}};
    CHECK(code("203.0.113.6", false, first, 1) == "ok");        // another address
    CHECK(code("203.0.113.5", false, first, 1) == "address");   // a second client key
    CHECK(code("203.0.113.5", true, first, 1) == "address");    // verified, but the first is not
    const std::map<std::string, Player> steam{{"t1", player("steam:76561198000000001", "203.0.113.5")}};
    CHECK(code("203.0.113.5", false, steam, 1) == "address");   // newcomer not verified
    CHECK(code("203.0.113.5", true, steam, 1) == "ok");         // both verified Steam accounts
    const std::map<std::string, Player> two{{"t1", player("key:aaaa", "203.0.113.5")},
                                            {"t2", player("key:bbbb", "203.0.113.5")}};
    CHECK(code("203.0.113.5", false, first, 2) == "ok");
    CHECK(code("203.0.113.5", false, two, 2) == "address");
    CHECK(code("203.0.113.5", true, two, 2) == "address");
    CHECK(code("203.0.113.5", false, two, 0) == "ok");          // no limit
    const std::map<std::string, Player> local{{"t1", player("key:aaaa", "127.0.0.1")}, {"t2", player("key:bbbb", "::1")}};
    CHECK(code("127.0.0.1", false, local, 1) == "ok");          // local tests
    CHECK(code("::1", false, local, 1) == "ok");
    CHECK(loopback("::ffff:127.0.0.1"));
    CHECK_FALSE(loopback("128.0.0.1"));
    // an IPv6 /64 is one address, and so is an IPv4-mapped address.
    const std::map<std::string, Player> six{{"t1", player("key:aaaa", "2001:db8:1:2::1")}};
    CHECK(code("2001:db8:1:2::ffff", false, six, 1) == "address");
    CHECK(code("2001:db8:1:3::1", false, six, 1) == "ok");
    CHECK(code("::ffff:203.0.113.5", false, first, 1) == "address");
    // most players from loopback, probably a local tunnel.
    CHECK_FALSE(mostly_loopback(local));  // too few to tell
    std::map<std::string, Player> tunnel = local;
    tunnel.emplace("t3", player("key:cccc", "127.0.0.1"));
    CHECK(mostly_loopback(tunnel));
    tunnel.emplace("t4", player("key:dddd", "203.0.113.5"));
    tunnel.emplace("t5", player("key:eeee", "203.0.113.6"));
    CHECK(mostly_loopback(tunnel));  // 3 of 5
    tunnel.emplace("t6", player("key:ffff", "203.0.113.7"));
    CHECK_FALSE(mostly_loopback(tunnel));  // 3 of 6
}

TEST_CASE("auth: protocol 5 and the game build") {
    TempDir temp;
    Gate gate("", false, nullptr, std::make_shared<Bans>(temp.path / "bans.json"));
    const std::string ours(64, 'a'), theirs(64, 'b');
    json body = {{"protocol", 5}, {"name", "Ana"}, {"key", "abcdefghijklmnop"}};
    const auto code = [&](const json& sent) {
        return outcome([&] { return identity_json(gate.identify(sent, "203.0.113.5")); }).value("code", std::string("ok"));
    };
    CHECK(code(body) == "ok");  // no build on either side
    // Older clients are refused: 0.1.2 speaks 4.
    for (const json& protocol : {json(1), json(2), json(3), json(4), json(6), json("4"), json(true), json(nullptr)}) {
        json old = body;
        old["protocol"] = protocol;
        CHECK(code(old) == "protocol");
    }
    // A server with its own battle size asks for a client that shows it (0.1.2).
    CHECK(code(body) == "ok");
    gate.standard_battles = false;
    CHECK(code(body) == "protocol");
    body["battleSizes"] = true;
    CHECK(code(body) == "ok");
    body.erase("battleSizes");
    gate.standard_battles = true;
    body["protocol"] = 5.0;
    CHECK(code(body) == "ok");
    gate.game_build = ours;
    CHECK(code(body) == "ok");  // the client's build unknown
    body["gameBuild"] = ours;
    CHECK(code(body) == "ok");
    body["gameBuild"] = theirs;
    const json refused = outcome([&] { return identity_json(gate.identify(body, "203.0.113.5")); });
    CHECK(refused.at("code") == "build");
    CHECK(refused.at("error") == "this server runs Naval Action build aaaaaaaaaaaa, your copy is bbbbbbbbbbbb; "
                                 "both need the same game build");
    for (const json& unusable : {json(std::string(64, 'B')), json(std::string(63, 'b')), json(""), json(5), json::array()}) {
        body["gameBuild"] = unusable;
        CHECK(code(body) == "ok");  // not a build: no check
    }
    gate.game_build = "";
    body["gameBuild"] = theirs;
    CHECK(code(body) == "ok");  // the server's build unknown
    CHECK(game_build_valid(ours));
    CHECK_FALSE(game_build_valid(std::string(64, 'A')));
}

TEST_CASE("auth: a network-only game takes joins from this computer and private networks, none from the internet") {
    TempDir temp;
    Gate gate("", false, nullptr, std::make_shared<Bans>(temp.path / "bans.json"));
    const json body = {{"protocol", 5}, {"name", "Ana"}, {"key", "abcdefghijklmnop"}};
    const auto code = [&](const std::string& ip) {
        return outcome([&] { return identity_json(gate.identify(body, ip)); }).value("code", std::string("ok"));
    };
    CHECK(code("203.0.113.5") == "ok");  // off: as before
    gate.network_only = true;
    for (const char* near : {"127.0.0.1", "::1", "10.1.2.3", "172.16.0.9", "172.31.255.1", "192.168.1.20", "100.64.0.1",
                             "169.254.3.4", "::ffff:192.168.1.20", "fd00::1", "fe80::1", "25.1.2.3", "26.200.0.9",
                             "::ffff:25.1.2.3", "2620:9b::1901:203"})
        CHECK_MESSAGE(code(near) == "ok", near);
    for (const char* far : {"203.0.113.5", "8.8.8.8", "172.32.0.1", "::ffff:8.8.8.8", "2001:db8::1", "192.169.0.1", "24.255.255.255", "27.0.0.1",
                            "2620:9b:1::1"})
        CHECK_MESSAGE(code(far) == "network", far);
    // Any other VPN: the host names its network; the rest of the internet still can't join.
    gate.networks = {parse_network("203.0.113.0/24"), parse_network("8.8.8.8")};
    CHECK(code("203.0.113.5") == "ok");
    CHECK(code("8.8.8.8") == "ok");
    CHECK(code("203.0.114.5") == "network");
    CHECK(code("8.8.8.9") == "network");
    CHECK(code("2001:db8::1") == "network");
    for (const char* wrong : {"", "all", "0.0.0.0/0", "25.0.0.0/7", "25.0.0.0/33", "25.0.0.0/", "25.0.0/8", "25.0.0.0/8x", "2620:9b::/96"})
        CHECK_THROWS_AS(parse_network(wrong), PromodError);
}

TEST_CASE("rate limits") {
    double now = 0;
    const auto clock = [&] { return now; };
    TokenBucket bucket(1, 2, clock);
    CHECK(bucket.delay("a") == 0);
    CHECK(bucket.delay("a") == 0);
    CHECK(bucket.delay("a") == doctest::Approx(1));  // the next token, reserved
    CHECK(bucket.delay("a") == doctest::Approx(2));  // queued behind it
    CHECK(bucket.delay("b") == 0);
    now = 10;
    CHECK(bucket.delay("a") == 0);
    CHECK(TokenBucket(0, 0).delay("a") == 0);  // off

    KeyedConcurrencyCap cap(2);
    CHECK(cap.try_acquire("a"));
    CHECK(cap.try_acquire("a"));
    CHECK_FALSE(cap.try_acquire("a"));
    cap.release("a");
    CHECK(cap.try_acquire("a"));
    CHECK_THROWS(cap.release("b"));

    SlidingWindow window(2, 10, clock);
    CHECK_FALSE(window.record("a"));
    CHECK_FALSE(window.record("a"));
    CHECK(window.record("a"));
    now = 30;
    CHECK_FALSE(window.record("a"));
}

TEST_CASE("rate limits: a flood of addresses still in use is swept once per doubling, not on every request") {
    double now = 0;
    const auto clock = [&] { return now; };
    TokenBucket bucket(20, 60, clock);
    SlidingWindow window(10, 300, clock);
    const long long bucket_sweeps = bucket.sweeps(), window_sweeps = window.sweeps();
    const std::size_t flood = 3 * kLimiterKeys;
    for (std::size_t i = 0; i < flood; ++i) {
        const std::string key = "198.51." + std::to_string(i / 256) + "." + std::to_string(i % 256);
        CHECK(bucket.delay(key) == 0);
        CHECK_FALSE(window.record(key));
    }
    // Every address is in use (time stands still): nothing to forget, and
    // a sweep only when the count doubles, where each request swept before.
    CHECK(bucket.size() == flood);
    CHECK(window.size() == flood);
    CHECK(bucket.sweeps() - bucket_sweeps <= 3);
    CHECK(window.sweeps() - window_sweeps <= 3);
    // Each still counts as before.
    for (int i = 0; i < 59; ++i) CHECK(bucket.delay("198.51.0.7") == 0);
    CHECK(bucket.delay("198.51.0.7") > 0);
    // Once back to fresh, they are forgotten at the next sweep.
    now = 400;
    bucket.delay("203.0.113.1");
    window.record("203.0.113.1");
    CHECK(bucket.size() == 1);
    CHECK(window.size() == 1);
}

TEST_CASE("web: JSON nested too deeply is refused before it is parsed") {
    // 64 KiB of "[" is refused.
    CHECK(json_too_deep(std::string(64 * 1024, '[')));
    CHECK(json_too_deep(std::string(32 * 1024, '[') + std::string(32 * 1024, ']')));
    CHECK(json_too_deep(R"({"a":)" + std::string(40, '[') + std::string(40, ']') + "}"));
    CHECK_FALSE(json_too_deep(std::string(32, '[') + std::string(32, ']')));
    CHECK(json_too_deep(std::string(33, '[') + std::string(33, ']')));
    // Brackets inside strings, escaped quotes included, do not count.
    CHECK_FALSE(json_too_deep(R"({"name":")" + std::string(1000, '[') + R"(\"[[["})"));
    CHECK_FALSE(json_too_deep(R"({"action":"state","nested":{"a":[1,[2,[3]]]}})"));
}

TEST_CASE("web: the admin port wants its token, JSON and a loopback Host") {
    TempDir temp;
    const std::string token = admin_token(temp.path);
    CHECK(token.size() >= 32);
    CHECK(admin_token(temp.path) == token);  // read back, not replaced
#ifndef _WIN32
    const auto perms = fs::status(admin_token_path(temp.path)).permissions();
    CHECK((perms & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write));
    fs::permissions(admin_token_path(temp.path), fs::perms::all);  // loosened by hand: tightened again
    CHECK(admin_token(temp.path) == token);
    CHECK((fs::status(admin_token_path(temp.path)).permissions() & fs::perms::all) ==
          (fs::perms::owner_read | fs::perms::owner_write));
#endif
    Request good;
    good.method = "POST";
    good.host = "127.0.0.1:8081";
    good.content_type = "application/json; charset=utf-8";
    good.admin_token = token;
    CHECK_FALSE(admin_refusal(good, token));
    Request local = good;
    local.host = "localhost";
    CHECK_FALSE(admin_refusal(local, token));
    const auto status = [&](Request request) {
        const auto refused = admin_refusal(request, token);
        return refused ? refused->status : 0;
    };
    Request rebound = good;
    rebound.host = "other.example:8081";
    CHECK(status(rebound) == 403);
    rebound.host = "127.0.0.1.other.example";
    CHECK(status(rebound) == 403);
    rebound.host = "127.0.0.1:80x";
    CHECK(status(rebound) == 403);
    Request form = good;
    form.content_type = "text/plain";
    CHECK(status(form) == 415);
    form.content_type = "";
    CHECK(status(form) == 415);
    Request anonymous = good;
    anonymous.admin_token = "";
    CHECK(status(anonymous) == 401);
    anonymous.admin_token = token.substr(0, token.size() - 1) + (token.back() == 'a' ? "b" : "a");
    CHECK(status(anonymous) == 401);
    CHECK(status(good) == 0);
    CHECK(admin_refusal(good, "").has_value());  // no token configured: nobody gets in
}

TEST_CASE("auth: a Steam ticket only from the internet connection it was made on") {
    // 203.0.113.9 as Valve may store it: either byte order.
    const std::uint32_t ip = 203u << 24 | 0u << 16 | 113u << 8 | 9u;
    const std::uint32_t reversed = 9u << 24 | 113u << 16 | 0u << 8 | 203u;
    for (const std::uint32_t stored : {ip, reversed}) {
        const std::string ticket = steam_ticket(kSteamA, 7, 0, stored);
        CHECK(steam_ticket_ip(ticket) == stored);
        CHECK(steam_ticket_from_ip(ticket, "203.0.113.9"));
        CHECK(steam_ticket_from_ip(ticket, "::ffff:203.0.113.9"));
        CHECK(steam_ticket_from_ip(ticket, "25.1.2.3"));             // over a VPN: nothing to compare
        CHECK_FALSE(steam_ticket_from_ip(ticket, "198.51.100.4"));   // another connection
        CHECK_FALSE(steam_ticket_from_ip(ticket, "203.0.113.10"));
        // Not comparable: allowed (Valve still checks the ticket).
        CHECK(steam_ticket_from_ip(ticket, "127.0.0.1"));
        CHECK(steam_ticket_from_ip(ticket, "10.1.2.3"));
        CHECK(steam_ticket_from_ip(ticket, "192.168.0.5"));
        CHECK(steam_ticket_from_ip(ticket, "172.20.0.1"));
        CHECK(steam_ticket_from_ip(ticket, "100.64.3.4"));
        CHECK(steam_ticket_from_ip(ticket, "169.254.1.1"));
        CHECK(steam_ticket_from_ip(ticket, "2001:db8::1"));
        CHECK(steam_ticket_from_ip(ticket, "not an address"));
    }
    // No address in the ticket: nothing to compare.
    CHECK(steam_ticket_from_ip(steam_ticket(kSteamA, 7), "198.51.100.4"));
    // A ticket without a GC section: the ownership ticket's address.
    const std::string bare = steam_ticket(kSteamA, 7, 0, 0, ip).substr(56);
    CHECK(steam_ticket_ip(bare) == ip);
    CHECK_FALSE(steam_ticket_from_ip(bare, "198.51.100.4"));
    CHECK(steam_ticket_from_ip(bare, "203.0.113.9"));
    // The session header's address wins over the ownership ticket's (older).
    CHECK(steam_ticket_ip(steam_ticket(kSteamA, 7, 0, ip, reversed + 1)) == ip);
    CHECK(steam_ticket_from_ip("", "203.0.113.9"));  // no ticket bytes: Valve refuses it, not this
}

TEST_CASE("auth: identify refuses a Steam ticket made on another connection") {
    struct Bridge : SteamBridge {
        int asked = 0;
        bool validate(const std::string&, const std::string&) override { ++asked; return true; }
    };
    TempDir temp;
    auto bridge = std::make_shared<Bridge>();
    Gate gate("", true, bridge, std::make_shared<Bans>(temp.path / "bans.json"));
    const std::uint32_t ip = 203u << 24 | 0u << 16 | 113u << 8 | 9u;
    auto body = [&](std::uint64_t token) {
        std::string hex;
        static const char digits[] = "0123456789abcdef";
        for (unsigned char c : steam_ticket(kSteamA, token, 0, ip)) { hex += digits[c >> 4]; hex += digits[c & 15]; }
        return json{{"protocol", kProtocol}, {"name", "Ana"}, {"key", std::string(43, 'k')},
                    {"steamId", "76561198000000001"}, {"steamTicket", hex}};
    };
    CHECK_THROWS_WITH(gate.identify(body(1), "198.51.100.4"),
                      "that Steam ticket was made on another internet connection; restart Steam and reconnect");
    CHECK(bridge->asked == 0);  // refused before Valve is asked
    CHECK(gate.identify(body(2), "203.0.113.9").verified);
    CHECK(gate.identify(body(3), "127.0.0.1").verified);  // a local proxy: not compared
    gate.steam_ticket_ip = false;
    CHECK(gate.identify(body(4), "198.51.100.4").verified);
    CHECK(bridge->asked == 3);
}

#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

TEST_CASE("tls: the lobby makes its own certificate once and serves the lobby over it") {
    TempDir dir;
    const auto files = tls_files(dir.path, {}, {});
    CHECK(files.first == dir.path / "tls.crt");
    CHECK(files.second == dir.path / "tls.key");
    const std::string pin = tls_pin(files.first);
    CHECK(pin.rfind("sha256/", 0) == 0);
    CHECK(pin.size() == 7 + 44);
    CHECK(tls_pin(tls_files(dir.path, {}, {}).first) == pin);  // kept, not made again
#ifndef _WIN32
    CHECK((fs::status(files.second).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
#endif
    CHECK_THROWS_AS(tls_files(dir.path, files.first, {}), PromodError);       // both or neither
    CHECK_THROWS_AS(tls_files(dir.path, dir.path / "no.crt", dir.path / "no.key"), PromodError);
    CHECK(tls_files(dir.path, files.first, files.second) == files);           // given ones used as they are

    int port = 0;
    std::unique_ptr<HttpServer> server;
    for (int candidate = 42700; candidate < 42760 && !server; ++candidate) {
        try {
            server = std::make_unique<HttpServer>(
                "127.0.0.1", candidate,
                [](const Request& request) {
                    Reply reply;
                    reply.body = "{\"path\":\"" + request.path + "\"}";
                    return reply;
                },
                true, "HTTPS", 0, files);
            port = candidate;
        } catch (const PromodError&) {
        }
    }
    REQUIRE(server);
    httplib::SSLClient client("127.0.0.1", port);
    client.enable_server_certificate_verification(false);
    client.set_connection_timeout(5);
    const auto answer = client.Get("/promod/info");
    REQUIRE(answer);
    CHECK(answer->status == 200);
    CHECK(answer->body == "{\"path\":\"/promod/info\"}");
    httplib::Client plain("127.0.0.1", port);  // plain HTTP gets nothing from the TLS port
    plain.set_connection_timeout(2);
    plain.set_read_timeout(2);
    const auto refused = plain.Get("/promod/info");
    CHECK((!refused || refused->status != 200));
    server->stop();
}
#endif

TEST_CASE("auth: a join refusal carries the client's text") {
    const auto text_of = [](const std::function<void()>& call) {
        try {
            call();
        } catch (const JoinRefused& refused) {
            return refused.text;
        }
        return ClientText{};
    };
    CHECK(text_of([] { clean_name(json(42)); }).id == "name_missing");
    const ClientText length = text_of([] { clean_name(json(std::string(40, 'a'))); });
    CHECK(length.id == "name_length");
    CHECK(length.args == std::vector<std::string>{std::to_string(kNameLength)});
    CHECK(text_of([] { clean_flag(json(-1)); }).id == "unknown_flag");
}

TEST_CASE("steam bridge: a wait looks every 20 ms and keeps the whole timeout") {
    using std::chrono::milliseconds;
    using Ms = std::chrono::steady_clock::duration;
    struct Fake {
        Ms now{};
        int pumps = 0;
        std::vector<Ms> pauses;
    };
    const auto run = [](Fake& fake, Ms answer_at, Ms total) {
        return promod_steam::poll_until(
            [&] { return std::chrono::steady_clock::time_point(fake.now); }, [&] { ++fake.pumps; },
            [&] { return fake.now >= answer_at; },
            [&](Ms pause) {
                fake.pauses.push_back(pause);
                fake.now += pause;
            },
            total);
    };
    // Answered 130 ms in: seen at the first look after it, 140 ms, not a second later.
    Fake quick;
    CHECK(run(quick, milliseconds(130), std::chrono::seconds(15)));
    CHECK(quick.now == milliseconds(140));
    CHECK(quick.pumps == 8);
    for (const Ms pause : quick.pauses) CHECK(pause == milliseconds(20));
    // Answered at once: no sleep at all.
    Fake at_once;
    CHECK(run(at_once, Ms{}, std::chrono::seconds(15)));
    CHECK(at_once.pauses.empty());
    // Never answered: gives up after exactly the timeout, with a last look at the deadline.
    Fake never;
    CHECK_FALSE(run(never, std::chrono::hours(1), std::chrono::seconds(15)));
    CHECK(never.now == std::chrono::seconds(15));
    CHECK(never.pumps == 15000 / 20 + 1);
    // Answered right at the deadline still counts; a step never sleeps past it.
    Fake edge;
    CHECK(run(edge, milliseconds(1010), std::chrono::seconds(1) + milliseconds(10)));
    CHECK(edge.now == milliseconds(1010));
    Fake uneven;
    CHECK_FALSE(run(uneven, std::chrono::hours(1), milliseconds(50)));
    CHECK(uneven.pauses == std::vector<Ms>{milliseconds(20), milliseconds(20), milliseconds(10)});
}
