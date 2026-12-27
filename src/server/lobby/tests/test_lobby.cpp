// The round service on a made-up economy (lobby_fixture.h): what its replies
// say through a whole round, checked against the replies it gave before the
// lobby's caches (fixtures/lobby_round.json holds a SHA-256 of each).
//   PROMOD_LOBBY_GOLDEN_WRITE=1   rewrite fixtures/lobby_round.json
//   PROMOD_LOBBY_GOLDEN_DUMP=dir  write every reply to dir, to compare by hand
#include "../../native/common/shot_luck.h"
#include "../web.h"
#include "lobby_fixture.h"

#include "sqlite3.h"
#include <httplib.h>

#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>

using namespace promod;
using namespace promod::test;
using namespace promod::test::items;

namespace {

struct Transcript {
    json replies = json::array();  // [label, reply]
    std::vector<std::string> texts;  // each reply's bytes, as the web layer sends them
    void add(const std::string& label, const json& reply) { replies.push_back({label, reply}); }
};

// A whole round: two players join with saved loadouts, look at and change
// their ships, sit down, draft against the AI with bots, sail, win and lose.
// as_text: the replies come as the web layer's bytes (request_text()).
Transcript whole_round(bool as_text = false) {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    Transcript out;
    service->advance();
    service->phase = "waiting";
    const ordered_json ana_profile = ordered_json::parse(R"({"perShip": true, "fittings": {
        "P5a": {"modules": [503, 505, 0], "books": [601, 0, 602], "perks": [801, 811], "wood": "fast"},
        "P7a": {"modules": [504], "books": [604, 601, 602]}}})");
    const ordered_json bea_profile = ordered_json::parse(R"({"fittings": {"P6a": {"modules": [501, 503, 504], "cannons": []}},
        "sets": {"coastal": {"perks": [802, 803], "books": [602, 604]}}})");
    const auto [ana, a] = service->connect("ana", "Ana", 3, "10.0.0.1", now, ana_profile);
    const auto [bea, b] = service->connect("bea", "Bea", 0, "10.0.0.2", now, bea_profile);
    const auto ask = [&](const std::string& label, const std::string& token, const json& data) {
        if (as_text) {
            out.texts.push_back(service->request_text(token, data));
            out.add(label, json::parse(out.texts.back()));
        } else {
            out.add(label, service->request(token, data));
            out.texts.push_back(reply_body(out.replies.back().at(1)));
        }
    };
    ask("ana state", ana, {{"action", "state"}});
    ask("bea state", bea, {{"action", "state"}});
    for (const char* preset : {"P5a", "P6b", "P7a"}) ask(std::string("ana equipment ") + preset, ana, {{"action", "equipment"}, {"preset", preset}});
    for (const char* preset : {"P6a", "P5b"}) ask(std::string("bea equipment ") + preset, bea, {{"action", "equipment"}, {"preset", preset}});
    ask("ana fit", ana, {{"action", "fit"}, {"preset", "P5a"}, {"values", {{"modules", {503, 0, 504}}, {"books", {601, 604, 602}}}},
                         {"cannonMode", "default"}, {"wood", "structure"}});
    ask("ana perks", ana, {{"action", "perks"}, {"preset", "P5a"}, {"perks", {801, 812}}});
    ask("bea perks", bea, {{"action", "perks"}, {"preset", "P6a"}, {"perks", {801}}});
    ask("bea fit", bea, {{"action", "fit"}, {"preset", "P6a"}, {"values", {{"modules", {501, 503, 0}}, {"books", {602, 604, 0}}}}});
    ask("ana equipment again", ana, {{"action", "equipment"}, {"preset", "P5a"}});
    ask("ana seat", ana, {{"action", "seat"}, {"team", 0}});
    ask("bea seat", bea, {{"action", "seat"}, {"team", 1}});
    for (int i = 0; i < 40 && service->phase != "loading"; ++i) {
        service->step(now);
        ask("ana draft " + std::to_string(i), ana, {{"action", "state"}});
        ask("bea draft " + std::to_string(i), bea, {{"action", "state"}});
        now += 7;
    }
    REQUIRE(service->phase == "loading");
    ask("ana equipment loading", ana, {{"action", "equipment"}, {"preset", service->entries.at(0).preset}});
    write_file_atomic(service->directory / "active.roster.state", state_file(service->generation, 0, service->entries));
    service->step(now);
    REQUIRE(service->phase == "active");
    ask("ana active", ana, {{"action", "state"}});
    ask("bea active", bea, {{"action", "state"}});
    now += 30;
    service->step(now);  // the notice (none) and the mercy rule
    ask("ana concede", ana, {{"action", "concede"}});
    write_file_atomic(result_path(service->roster), result_file(service->generation, service->entries));
    service->step(now);
    REQUIRE(service->phase == "results");
    ask("ana results", ana, {{"action", "state"}});
    ask("bea results", bea, {{"action", "state"}});
    now += 20;
    service->step(now);
    ask("ana next round", ana, {{"action", "state"}});
    out.add("battle commands", service->calls);
    return out;
}

}  // namespace

// A reply without what 0.1.2 added for battle sizes: the hashes are 0.1.1's
// own, so a client of 0.1.1 reads the same standard round as ever.
static json as_before_battle_sizes(json reply) {
    if (!reply.is_object()) return reply;
    reply.erase("teamSize");
    if (reply.contains("draft") && reply["draft"].is_object()) {
        json& draft = reply["draft"];
        for (const char* key : {"teamSize", "pickMode", "copiesPerShip", "picksBefore", "pickWait"}) draft.erase(key);
        if (draft.contains("teams"))
            for (json& team : draft["teams"]) team.erase("captains"), team.erase("pickWoods"), team.erase("pickers");
    }
    return reply;
}

TEST_CASE("lobby: a standard round's replies say what they said in 0.1.1, and the battle size beside it") {
    const Transcript transcript = whole_round();
    CHECK(transcript.replies.at(0).at(1).at("teamSize") == 5);
    const fs::path golden = fixture("lobby_round.json");
    if (const char* dump = std::getenv("PROMOD_LOBBY_GOLDEN_DUMP"); dump && *dump) {
        fs::create_directories(dump);
        for (std::size_t i = 0; i < transcript.replies.size(); ++i)
            write_file_atomic(fs::path(dump) / (std::to_string(i) + ".json"), transcript.replies[i].dump(1));
    }
    json hashes = json::array();
    for (const json& entry : transcript.replies) hashes.push_back({entry.at(0), sha256_hex(as_before_battle_sizes(entry.at(1)).dump())});
    if (const char* write = std::getenv("PROMOD_LOBBY_GOLDEN_WRITE"); write && *write) {
        write_file_atomic(golden, hashes.dump(1) + "\n");
        return;
    }
    const json expected = read_json(golden);
    REQUIRE(expected.size() == hashes.size());
    for (std::size_t i = 0; i < hashes.size(); ++i) {
        CAPTURE(hashes[i].at(0).get<std::string>());
        CHECK(hashes[i] == expected[i]);
    }
}

TEST_CASE("lobby: a whole round's replies as the web layer sends them are the bytes of the replies themselves") {
    const Transcript values = whole_round(false);
    const Transcript texts = whole_round(true);
    REQUIRE(values.texts.size() == texts.texts.size());
    REQUIRE(values.replies.size() == texts.replies.size());
    for (std::size_t i = 0; i < values.texts.size(); ++i) {
        CAPTURE(values.replies[i].at(0).get<std::string>());
        CHECK(texts.texts[i] == values.texts[i]);
        CHECK(texts.replies[i].dump() == values.replies[i].dump());
    }
}

namespace {

// One value from the ledger's file, read on a connection of its own.
std::string sql_text(const fs::path& path, const std::string& statement) {
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open(path.u8string().c_str(), &db) == SQLITE_OK);
    sqlite3_stmt* step = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, statement.c_str(), -1, &step, nullptr) == SQLITE_OK);
    std::string out;
    while (sqlite3_step(step) == SQLITE_ROW)
        for (int column = 0; column < sqlite3_column_count(step); ++column)
            if (const auto* text = sqlite3_column_text(step, column)) out += std::string(reinterpret_cast<const char*>(text)) + "|";
    sqlite3_finalize(step);
    sqlite3_close(db);
    return out;
}

const json& ranks() {
    static const json value = made_up_economy()->ranks;
    return value;
}

}  // namespace

TEST_CASE("lobby: careers are looked up by an index, also in a ledger made before it") {
    TempDir dir;
    const fs::path path = dir.path / "promod.sqlite3";
    // A ledger from before the index.
    sql_text(path, "CREATE TABLE career_awards (battle TEXT NOT NULL, id TEXT NOT NULL, xp INTEGER NOT NULL, "
                   "before_xp INTEGER NOT NULL, after_xp INTEGER NOT NULL, PRIMARY KEY(battle,id))");
    CHECK(sql_text(path, "SELECT name FROM sqlite_master WHERE type='index' AND name='career_awards_id'").empty());
    {
        Ledger ledger(path);
        CHECK(sql_text(path, "SELECT name FROM sqlite_master WHERE type='index' AND name='career_awards_id'") == "career_awards_id|");
        CHECK(sql_text(path, "EXPLAIN QUERY PLAN SELECT battle,xp,before_xp,after_xp FROM career_awards WHERE id='a' "
                             "ORDER BY rowid DESC LIMIT 1")
                  .find("career_awards_id") != std::string::npos);
        ledger.identity("a", "Ana");
        ledger.identity("b", "Bea");
        CHECK(ledger.settle("one", {{"a", 50}, {"b", 5}}));
        CHECK(ledger.settle("two", {{"a", 120}}));
        CHECK(ledger.settle("three", {{"b", 7}}));
        json ana = ledger.profile("a", ranks());
        CHECK(ana.at("xp") == 170);
        CHECK(ana.at("lastReward") == json{{"generation", "two"}, {"xp", 120}, {"rankBefore", 0}, {"rankAfter", 1}});
        CHECK(ledger.profile("b", ranks()).at("lastReward").at("generation") == "three");
        // Kept until the ledger changes: a new name, a settled round.
        CHECK(ledger.profile("a", ranks()) == ana);
        ledger.identity("a", "Ana II");
        CHECK(ledger.profile("a", ranks()).at("name") == "Ana II");
        CHECK(ledger.settle("four", {{"a", 1000}}));
        ana = ledger.profile("a", ranks());
        CHECK(ana.at("xp") == 1170);
        CHECK(ana.at("lastReward").at("generation") == "four");
        CHECK(ana.at("rank") == 3);
        CHECK_THROWS_AS(ledger.profile("nobody-yet", ranks()), PromodError);
    }
}

TEST_CASE("lobby: a bot's row gets an empty career without the ledger") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    const json bot = service->career_for_name("[BOT] Ship 5a 2");
    CHECK(bot == Ledger::blank("unknown:[BOT] Ship 5a 2", "[BOT] Ship 5a 2", lobby.economy->ranks));
    CHECK(bot.at("xp") == 0);
    CHECK(bot.at("stats").at("kills") == 0);
    CHECK(bot.at("lastReward").is_null());
    const fs::path path = service->directory / "promod.sqlite3";
    CHECK(sql_text(path, "SELECT count(*) FROM identities WHERE id LIKE 'unknown:[BOT]%'") == "0|");
    // What the ledger gives any other name it does not know is the same card.
    const json stranger = service->career_for_name("Stranger");
    CHECK(sql_text(path, "SELECT count(*) FROM identities WHERE id='unknown:Stranger'") == "1|");
    CHECK(stranger == Ledger::blank("unknown:Stranger", "Stranger", lobby.economy->ranks));
}

namespace {

class Counting : public Scripted {
public:
    using Scripted::Scripted;
    int fittings_made = 0;
    json fitting(const std::string& account, const std::string& preset) override {
        ++fittings_made;
        return Scripted::fitting(account, preset);
    }
};

}  // namespace

TEST_CASE("lobby: an equipment reply splices in the hull's slot list as it was serialized once") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    const ordered_json profile = ordered_json::parse(
        R"({"perShip": true, "fittings": {"P5a": {"modules": [503, 504, 0], "books": [601, 602, 604]}}})");
    const auto [token, player] = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, profile);
    const auto ask = [&](const json& data) {
        service->sessions.at(token).kit_pace = {};
        return service->answer(token, data);
    };
    const json equipment = {{"action", "equipment"}, {"preset", "P5a"}};
    const Answer first = ask(equipment);
    REQUIRE(first.spliced.size() == 1);
    CHECK(first.plain.at("equipment").at("slots").is_null());
    CHECK(first.value().at("equipment").at("slots") == first.spliced[0].second->value);
    CHECK(first.text() == reply_body(first.value()));
    // Later replies on the hull hold the same part and serialize no slot list again.
    const long long serialized = Promod::reply_part_serializations();
    for (const json& data : {equipment, json{{"action", "perks"}, {"preset", "P5a"}, {"perks", {801}}},
                             json{{"action", "fit"}, {"preset", "P5a"},
                                  {"values", {{"modules", {503, 0, 504}}, {"books", {601, 602, 0}}}}}}) {
        const Answer again = ask(data);
        REQUIRE(again.spliced.size() == 1);
        CHECK(again.spliced[0].second.get() == first.spliced[0].second.get());
        CHECK(again.text() == reply_body(again.value()));
        CHECK(service->request_text(token, equipment) == reply_body(service->request(token, equipment)));
        service->sessions.at(token).kit_pace = {};
    }
    CHECK(Promod::reply_part_serializations() == serialized);
    // A key that needs escaping and a part under a key that sorts first still give dump()'s bytes.
    Answer made;
    made.plain = {{"a", {{"\u00e9\"x", nullptr}, {"b", 1}}}, {"z", "\u2603"}};
    made.spliced.push_back({{"a", "\u00e9\"x"}, std::make_shared<const ReplyPart>(json{{"k", "\u00ff"}})});
    CHECK(made.text() == reply_body(made.value()));
}

TEST_CASE("lobby: an equipment reply works out the ship's fitting once and scans the items once per hull") {
    MadeUpLobby lobby;
    auto service = lobby.make<Counting>();
    service->advance();
    service->phase = "waiting";
    const ordered_json profile = ordered_json::parse(
        R"({"perShip": true, "fittings": {"P5a": {"modules": [503, 504, 0], "books": [601, 602, 604]}}})");
    const auto [token, player] = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, profile);
    const auto counted = [&](const json& data) {
        service->fittings_made = 0;
        const json reply = service->request(token, data);
        return service->fittings_made;
    };
    CHECK(counted({{"action", "equipment"}, {"preset", "P5a"}}) == 1);
    CHECK(counted({{"action", "perks"}, {"preset", "P5a"}, {"perks", {801}}}) == 1);
    // The fitting before the change, and the one it sails with after it.
    CHECK(counted({{"action", "fit"}, {"preset", "P5a"}, {"values", {{"modules", {503, 0, 504}}, {"books", {601, 602, 0}}}}}) == 2);
    // The item list is scanned for a hull's slots once; its saved items are
    // checked against those, and every later reply reuses them.
    const std::size_t scans = service->fittings->scans();
    for (int i = 0; i < 3; ++i) service->sessions.at(token).kit_pace = {}, counted({{"action", "equipment"}, {"preset", "P5a"}});
    CHECK(service->fittings->scans() == scans);
    // One policy per set and class.
    const auto first = service->class_rules->policy(std::string("coastal"), "largest");
    CHECK(service->class_rules->policy(std::string("coastal"), "largest") == first);
    CHECK(first->key == "largest\t" + first->rule.dump());
    CHECK(service->class_rules->policy(std::nullopt, "largest") != first);
}

TEST_CASE("lobby: a saved item is checked against the slot's choices, cut by the class") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    const Template& hull = service->fittings->economy->at(9101);
    const auto rules = service->class_rules->policy(std::string("coastal"), "largest");
    const json value = service->fittings->conform(hull, {{"modules", {kDenied, kPump, 999}}, {"books", {kGunsBook, "x"}}}, rules.get());
    CHECK(value.at("modules") == json::array({0, kPump, 0}));  // denied, and an id that is no module
    CHECK(value.at("books") == json::array({kGunsBook, 0, 0}));
    // Without a class every integer stays (validate() judges it).
    CHECK(service->fittings->conform(hull, {{"modules", {kDenied, 999}}}).at("modules") == json::array({kDenied, 999, 0}));
}

TEST_CASE("lobby: of a saved loadout's clashing items the first stays and a later legal one is kept") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    // Hull Plate and Copper Plate clash (one family); the Pump does not.
    // Two Books of Guns clash (one of a kind); the Book of Sails does not.
    const ordered_json profile = ordered_json::parse(R"({"perShip": true, "fittings": {
        "P5a": {"modules": [501, 502, 503], "books": [601, 603, 602]}}})");
    const auto [token, player] = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, profile);
    const json sails = service->fitting("ana", "P5a");
    CHECK(sails.at("modules") == json::array({kHullPlate, 0, kPump}));
    CHECK(sails.at("books") == json::array({kGunsBook, 0, kSailsBook}));
    const RosterEntry entry = service->equipped("ana", "P5a", RosterEntry{});
    CHECK(entry.modules == std::vector<long long>{kHullPlate, kPump, kGunsBook, kSailsBook, 2359, 2371});
    // An older client's books for the set, the same way.
    const auto [other, bea] = service->connect(
        "bea", "Bea", 0, "10.0.0.2", 1000.0, ordered_json::parse(R"({"sets": {"coastal": {"books": [603, 601, 604]}}})"));
    CHECK(service->fitting("bea", "P6a").at("books") == json::array({kGunsBookCopy, 0, kSpeedBook}));
}

TEST_CASE("lobby: a fit keeps each hidden item that still sails, item by item") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    // P5a: the forbidden module hides in slot 1, an id that is no item in slot 3.
    // P7a (two module slots): the Hull Plate hides in its third.
    const ordered_json profile = ordered_json::parse(R"({"perShip": true, "fittings": {
        "P5a": {"modules": [505, 0, 999], "books": []},
        "P7a": {"modules": [0, 0, 501], "books": [604, 0, 601]}}})");
    const auto [token, player] = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, profile);
    const json five = service->request(token, {{"action", "fit"}, {"preset", "P5a"}, {"values", {{"modules", {0, kPump, 0}}, {"books", {0, 0, 0}}}}});
    // The forbidden module stays the player's (for a server that allows it); the unknown id goes.
    CHECK(five.at("saved").at("fitting").at("modules") == json::array({kDenied, kPump, 0}));
    CHECK(five.at("equipment").at("values").at("modules") == json::array({0, kPump, 0}));
    // A new item that clashes with a hidden one: the hidden one goes, the rest stay.
    const json seven = service->request(token, {{"action", "fit"}, {"preset", "P7a"},
                                                {"values", {{"modules", {kCopperPlate, kPump}}, {"books", {kGunsBookCopy, kSailsBook}}}}});
    CHECK(seven.at("saved").at("fitting").at("modules") == json::array({kCopperPlate, kPump, 0}));
    CHECK(seven.at("saved").at("fitting").at("books") == json::array({kGunsBookCopy, kSailsBook, 0}));
    const json again = service->request(token, {{"action", "fit"}, {"preset", "P7a"},
                                                {"values", {{"modules", {kCopperPlate, 0}}, {"books", {kSpeedBook, kSailsBook}}}}});
    CHECK(again.at("saved").at("fitting").at("modules") == json::array({kCopperPlate, 0, 0}));
    // A saved module list is read up to its own limit.
    CHECK(kProfileModules == 8);
}

TEST_CASE("lobby: saved id lists read as json::parse read them, without the round trip") {
    const std::string text = R"({"sets": {"coastal": {"perks": [0, 5, -7, 18446744073709551615, 9223372036854775807, -9223372036854775808],
                                              "books": [601, 0]}}})";
    const ordered_json profile = ordered_json::parse(text);
    const Loadout loadout = loadout_profile(profile);
    const json& perks = loadout.sets.at("coastal").perks;
    const json expected = json::parse(profile.at("sets").at("coastal").at("perks").dump());
    CHECK(perks == expected);
    CHECK(perks.dump() == expected.dump());
    REQUIRE(perks.size() == expected.size());
    for (std::size_t i = 0; i < perks.size(); ++i) CHECK(perks[i].type() == expected[i].type());
    // Built in code (signed numbers), as Player::loadout reads its fittings.
    Player player;
    player.per_ship = true;
    player.fittings["P5a"] = {{"books", {json(601LL), json(0LL), json(-1LL)}}, {"perks", json::array({json(801LL)})}};
    const SetLoadout kit = player.loadout("coastal", "P5a");
    CHECK(kit.books.dump() == "[601,0,-1]");
    CHECK(kit.books[0].is_number_unsigned());
    CHECK(kit.books[2].is_number_integer());
    CHECK(kit.perks == json::array({801}));
    // Too long, or not all whole numbers: none.
    CHECK(loadout_profile(ordered_json::parse(R"({"sets": {"x": {"books": [1, 2, 3, 4, 5, 6, 7, 8, 9]}}})")).sets.at("x").books.empty());
    CHECK(loadout_profile(ordered_json::parse(R"({"sets": {"x": {"books": [1, 2.0]}}})")).sets.at("x").books.empty());
}

TEST_CASE("lobby: a join's saved fittings read as the round trip through dump() and parse() read them") {
    const ordered_json profile = ordered_json::parse(R"({"perShip": true, "fittings": {
        "P5a": {"modules": [503, 0, -1, 18446744073709551615], "books": [601, 0], "perks": [801], "wood": "fast",
                "z": {"b": 1.5, "a": [null, true, "\u00e9"]}, "cannons": []},
        "P6b": {"modules": [], "n": -0.0, "big": 1e300}}})");
    const Loadout loadout = loadout_profile(profile);
    REQUIRE(loadout.fittings.size() == 2);
    for (const auto& [preset, fitting] : loadout.fittings) {
        CAPTURE(preset);
        const json expected = json::parse(profile.at("fittings").at(preset).dump());
        CHECK(fitting == expected);
        CHECK(fitting.dump() == expected.dump());
        std::vector<json::value_t> got, want;
        const auto types = [](const json& value, std::vector<json::value_t>& out, const auto& self) -> void {
            out.push_back(value.type());
            if (value.is_structured())
                for (const json& item : value) self(item, out, self);
        };
        types(fitting, got, types);
        types(expected, want, types);
        CHECK(got == want);
    }
    // A join hands connect() the loadout read before the lock.
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    const auto [token, player] = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, loadout_profile(profile));
    const auto [other, same] = service->connect("bea", "Bea", 0, "10.0.0.2", 1000.0, profile);
    CHECK(player->per_ship);
    CHECK(player->fittings == same->fittings);
}

TEST_CASE("lobby: the officer perk groups are read once") {
    const auto economy = made_up_economy();
    const auto& groups = economy->officer_perk_groups();
    CHECK(&economy->officer_perk_groups() == &groups);
    REQUIRE(groups.size() == 2);
    CHECK(groups[0] == std::make_pair(false, std::vector<long long>{kGunpowder, kCarpenter, kSurgeon}));
    CHECK(groups[1] == std::make_pair(true, std::vector<long long>{kRigging1, kRigging2}));
    CHECK(economy->officer_perk_points_spent({kGunpowder, kSurgeon, kRigging2}) == 1 + 2 + 1 + 1);
}

namespace {

class Snapshots : public Scripted {
public:
    using Scripted::Scripted;
    int reads = 0;
    const std::optional<json>& snapshot() override {
        ++reads;
        return Scripted::snapshot();
    }
};

// Rewrites a file with text of the same size, keeping its modification time.
void rewrite_keeping_stamp(const fs::path& path, const std::string& text) {
    const auto time = fs::last_write_time(path);
    REQUIRE(fs::file_size(path) == text.size());
    write_file_atomic(path, text);
    fs::last_write_time(path, time);
}

}  // namespace

TEST_CASE("lobby: the battle's state and result files are read again only when they change") {
    MadeUpLobby lobby;
    auto service = lobby.make<Snapshots>();
    service->generation = "gen1";
    RosterEntry ana;
    ana.name = "Ana", ana.preset = "P5a", ana.team = 0;
    RosterEntry bot;
    bot.name = "[BOT] Ship 6a", bot.preset = "P6a", bot.team = 1, bot.bot = true;
    service->entries = {ana, bot};
    const fs::path state = service->directory / "active.roster.state";
    CHECK_FALSE(service->snapshot());
    write_file_atomic(state, state_file("gen1", 1, service->entries, 600));
    REQUIRE(service->snapshot());
    CHECK(service->snapshot()->at("secondsLeft") == 600.0);
    // The same time and size: the same state, without a read.
    rewrite_keeping_stamp(state, state_file("gen1", 2, service->entries, 500));
    CHECK(service->snapshot()->at("ack") == 1);
    // Another size: read again.
    write_file_atomic(state, state_file("gen1", 3, service->entries, 50));
    CHECK(service->snapshot()->at("ack") == 3);
    // Another round: read again, and not this round's.
    service->generation = "gen2";
    CHECK_FALSE(service->snapshot());
    service->generation = "gen1";
    CHECK(service->snapshot()->at("ack") == 3);

    const fs::path result = result_path(service->roster);
    CHECK_FALSE(service->result());
    write_file_atomic(result, result_file("gen1", service->entries));
    REQUIRE(service->result());
    CHECK(service->result()->win_team == 0);
    std::string other = result_file("gen1", service->entries);
    other.replace(other.find("battle\t1\t0"), 10, "battle\t1\t1");
    rewrite_keeping_stamp(result, other);
    CHECK(service->result()->win_team == 0);  // not read again
    // A coarse clock (FAT, some network folders) can keep the time: read
    // again after kFileReadSeconds whatever the stamp says.
    std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(kFileReadSeconds * 1000) + 100));
    CHECK(service->result()->win_team == 1);
    rewrite_keeping_stamp(state, state_file("gen1", 4, service->entries, 40));
    CHECK(service->snapshot()->at("ack") == 4);
}

TEST_CASE("lobby: a demo's last seal, told once the round is over, is still answered") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.demos = std::make_shared<Demos>(DemoSettings{}, lobby.dir.path / "state");
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    const std::string ana = service->connect("ana", "Ana", 0, "10.0.0.1", now, ordered_json::object()).first;
    const std::string eve = service->connect("eve", "Eve", 0, "10.0.0.2", now, ordered_json::object()).first;  // neither sails nor watches
    service->request(ana, {{"action", "seat"}, {"team", 0}});
    for (int i = 0; i < 40 && service->phase != "loading"; ++i, now += 7) {
        service->step(now);
        for (const std::string& token : {ana, eve}) service->request(token, {{"action", "state"}});
    }
    REQUIRE(service->phase == "loading");
    write_file_atomic(service->directory / "active.roster.state", state_file(service->generation, 0, service->entries));
    service->step(now);
    REQUIRE(service->phase == "active");
    const std::string round = service->generation;
    const auto roster_luck = [&] {
        const std::string text = read_file(service->roster);
        const auto at = text.find("\n#luck ");
        return at == std::string::npos ? std::string() : text.substr(at + 7, 65);
    };
    const std::string luck = roster_luck();
    CHECK(luck.size() == 65);
    CHECK(luck.back() == '\n');
    // No player and no page hears of what draws the shots to come.
    for (const std::string& token : {ana, eve}) CHECK(service->request(token, {{"action", "state"}}).dump().find(luck.substr(0, 64)) == std::string::npos);
    const auto told = [&](const std::string& token, long long n) {
        const std::string start(64, 'a'), block(64, 'b');
        std::string seal = start;
        for (long long i = 0; i < n; ++i) seal = sha256_hex(seal + block);
        const json reply = service->request(token, {{"demo", {{"generation", round}, {"id", start.substr(0, 16)}, {"from", 0}, {"n", n}, {"seal", seal},
                                                              {"blocks", std::vector<std::string>(static_cast<std::size_t>(n), block)}, {"start", start}}}});
        return reply.contains("demoSeals") ? json::parse(reply.at("demoSeals").at("text").get<std::string>()) : json();
    };
    const json while_it_lasts = told(ana, 1);
    CHECK(while_it_lasts.at("battle") == round);
    CHECK_FALSE(while_it_lasts.at("luck").contains("secret"));
    service->write_entries();  // as when somebody joins late
    CHECK(roster_luck() == luck);
    CHECK(told(eve, 1).is_null());
    write_file_atomic(result_path(service->roster), result_file(service->generation, service->entries));
    service->step(now);
    REQUIRE(service->phase == "results");
    const json last = told(ana, 2);
    REQUIRE(!last.is_null());
    CHECK(last.at("luck").at("commit") == while_it_lasts.at("luck").at("commit"));
    CHECK(naval::luck::round_key(round, last.at("luck").at("secret")) + "\n" == luck);
    CHECK(last.at("seals")[0].at("name") == "Ana");  // as they were called in the battle
    CHECK(last.at("seals")[0].at("n") == 2);
    CHECK(last.at("seals").size() == 1);
    CHECK(told(eve, 1).is_null());
}

TEST_CASE("lobby: leaving the last round's battle does not leave the next one") {
    MadeUpLobby lobby;
    auto service = lobby.make<Snapshots>();
    service->advance();
    service->phase = "active";
    const auto [token, player] = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, ordered_json::object());
    const auto left = [&](const json& data) {  // after the second hand-off; still in that battle?
        service->sessions.at(token).in_battle = true;
        service->sessions.at(token).battle_seq = 2;
        json call = data;
        call["action"] = "left";
        return service->request(token, call).at("inBattle").get<bool>();
    };
    CHECK(left({{"seq", 1}}));             // the first battle's scene ended late
    CHECK_FALSE(left({{"seq", 2}}));
    CHECK_FALSE(left(json::object()));     // clients before 0.1.2 do not say which
    CHECK_FALSE(left({{"seq", 0}}));       // a rejoined game that entered none
    CHECK_FALSE(left({{"seq", "1"}}));
}

TEST_CASE("lobby: a poll reads the battle's state once, and only while there is a battle") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    auto service = lobby.make<Snapshots>();
    service->advance();
    service->phase = "waiting";
    const auto [token, player] = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, ordered_json::object());
    const auto reads = [&](const json& data) {
        service->reads = 0;
        service->request(token, data);
        return service->reads;
    };
    CHECK(reads({{"action", "state"}}) == 0);
    CHECK(reads({{"action", "seat"}, {"team", 0}}) == 0);
    service->step(*lobby.now);  // the draft
    REQUIRE(service->phase == "draft");
    CHECK(reads({{"action", "state"}}) == 0);
    service->phase = "active";
    CHECK(reads({{"action", "state"}}) == 1);
    CHECK(reads({{"action", "left"}}) == 1);
    // The pool and its validator are kept per set and arena.
    const json state = service->request(token, {{"action", "state"}});
    CHECK(state.at("shipChoices") == service->pool(service->mode, service->arena()));
    CHECK(service->current_validator() == service->current_validator());
    CHECK(state.at("itemScales") == json{{"2356", {{"*", 1.5}}}});
}

namespace {

// Sends its battle commands for real (no battle server process).
class Commanded : public Promod {
public:
    using Promod::Promod;
    void spawn() override {}
    bool listener_running() const override { return true; }
};

// A battle server stand-in: answers each command in the command file with
// an ack in the state file, once it has seen that the lobby's lock is free
// (it is, unless a command is waited for with the lock held).
struct Acker {
    Promod& service;
    std::vector<RosterEntry> entries;
    std::atomic<bool> done{false};
    std::atomic<int> acked{0}, while_free{0};
    std::thread thread;

    Acker(Promod& s, std::vector<RosterEntry> e) : service(s), entries(std::move(e)) {
        thread = std::thread([this] { run(); });
    }
    ~Acker() {
        done = true;
        thread.join();
    }
    void run() {
        long long last = 0;
        const fs::path path = service.directory / "active.roster.command";
        while (!done) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            std::string text;
            try {
                text = read_file(path);
            } catch (const PromodError&) {
                continue;
            }
            std::vector<std::string> fields;
            std::size_t start = 0;
            for (std::size_t tab; (tab = text.find('\t', start)) != std::string::npos; start = tab + 1)
                fields.push_back(text.substr(start, tab - start));
            if (fields.size() < 3) continue;
            const long long number = std::stoll(fields[1]);
            if (number <= last) continue;
            last = number;
            bool free = false;
            for (int i = 0; i < 500 && !free; ++i) {
                if (service.lock.try_lock()) {
                    service.lock.unlock();
                    free = true;
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            }
            while_free += free;
            write_file_atomic(service.directory / "active.roster.state", state_file(fields[0], number, entries));
            ++acked;
        }
    }
};

}  // namespace

TEST_CASE("lobby: a battle command's ack is waited for with the lock let go") {
    MadeUpLobby lobby;
    auto service = lobby.make<Commanded>();
    service->advance();
    const auto [captain, c] = service->connect("capt", "Cap", 0, "10.0.0.1", 1000.0, ordered_json::object());
    const auto [watcher, w] = service->connect("watch", "Wat", 0, "10.0.0.2", 1000.0, ordered_json::object());
    RosterEntry entry;
    entry.name = "Cap", entry.preset = "P5a", entry.team = 0;
    RosterEntry enemy;
    enemy.name = "[BOT] Ship 6a", enemy.preset = "P6a", enemy.team = 1, enemy.bot = true;
    service->generation = "round1";
    service->entries = {entry, enemy};
    service->assignments["capt"] = 0;
    // A spectator of the last round, still in the battle scene: the new
    // round watches for them while the round loop holds no lock.
    service->watching.insert("watch");
    service->sessions.at(watcher).in_battle = true;
    service->phase = "loading";
    service->phase_deadline = *lobby.now + 60;
    write_file_atomic(service->directory / "active.roster.state", state_file("round1", 0, service->entries));
    {
        Acker acker(*service, service->entries);
        {
            std::unique_lock<std::recursive_mutex> guard(service->lock);
            service->step(*lobby.now, &guard);
            CHECK(guard.owns_lock());
        }
        CHECK(service->phase == "active");
        CHECK(service->watching.count("watch"));
        CHECK(service->sessions.at(watcher).battle_seq == 1);
        // A captain's concede, from a request.
        const json reply = service->request(captain, {{"action", "concede"}});
        CHECK(reply.at("ok") == true);
        CHECK(service->conceded);
        CHECK(acker.acked == 2);
        CHECK(acker.while_free == 2);
    }
}

#ifndef _WIN32
TEST_CASE("lobby: a battle server that never acked is stopped with the lock let go") {
    MadeUpLobby lobby;
    auto service = lobby.make<Commanded>();
    service->advance();
    service->draft = std::make_unique<RoundDraft>(service->current_validator(), service->rules, Seats{}, "seed", *lobby.now,
                                                  service->mode);
    service->draft->phase = "done";
    service->phase = "loading";
    // Takes a moment to go once told to.
    service->process = std::make_unique<Process>(
        std::vector<std::string>{"/bin/sh", "-c", "trap 'sleep 0.3; exit 0' TERM; sleep 30 & wait"}, lobby.dir.path / "battle.log",
        true);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the trap is set
    std::atomic<bool> got{false};
    std::unique_lock<std::recursive_mutex> guard(service->lock);
    std::thread other([&] {
        for (int i = 0; i < 2000 && !got; ++i) {
            if (service->lock.try_lock()) {
                got = true;
                service->lock.unlock();
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    });
    service->round_failed("no ack", &guard);
    CHECK(guard.owns_lock());
    CHECK(got);  // while the battle server stopped: this thread held the lock before and after
    guard.unlock();
    other.join();
    CHECK(service->process == nullptr);
    CHECK(service->phase == "results");
    CHECK(service->replay);
}
#endif

TEST_CASE("web: a reply is serialized once, as the round trip through ordered_json wrote it") {
    const auto old_way = [](const json& value) { return compact(ordered_json::parse(value.dump())); };
    std::vector<json> values = {json::object(), json::array(), json(nullptr), json(0.1), json(-0.0), json(1e300), json(5u),
                                json(-5), json(18446744073709551615ULL), json("ünïcødé \u2603 \"quoted\" \\ \n tab\t"),
                                json{{"z", 1}, {"a", {{"b", 2.5}, {"A", nullptr}}}, {"_", json::array({1, "x", false})}},
                                json{{"nan", std::nan("")}, {"inf", 1e308 * 10}}};
    for (const json& entry : whole_round().replies) values.push_back(entry.at(1));
    for (const json& value : values) CHECK(reply_body(value) == old_way(value));
    // Invalid UTF-8 was an error before (dump() refused it), and still is.
    const json bad = std::string("\xff\xfe");
    CHECK_THROWS(old_way(bad));
    CHECK_THROWS(reply_body(bad));
}

TEST_CASE("web: a request body parsed once reads as the round trip through ordered_json read it") {
    for (const char* body : {R"({"action":"fit","values":{"modules":[503,0,504],"books":[]},"preset":"P5a"})",
                             R"({"b":1,"a":2,"b":3})", R"({"n":-0.0,"big":18446744073709551615,"neg":-9223372036854775808,"f":1e300})",
                             R"({"s":"\u00e9\ud83d\ude00","nested":{"z":[{"y":null}]}})"})
        CHECK(json::parse(body).dump() == json::parse(ordered_json::parse(body).dump()).dump());
}

TEST_CASE("web: rate limits count a loopback request per session, a public one per address") {
    Request request;
    request.ip = "127.0.0.1";
    CHECK(limit_key(request) == "127.0.0.1");
    request.session = "abc";
    CHECK(limit_key(request) == "127.0.0.1 session abc");
    request.ip = "::1";
    CHECK(limit_key(request) == "::/64 session abc");
    request.session = std::string(500, 'x');
    CHECK(limit_key(request).size() == std::string("::/64 session ").size() + 64);
    request.ip = "203.0.113.9";
    CHECK(limit_key(request) == "203.0.113.9");
    request.ip = "2001:db8:1:2::5";
    CHECK(limit_key(request) == "2001:db8:1:2::/64");

    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    Config config;
    Gate gate("", false, nullptr, std::make_shared<Bans>(lobby.dir.path / "bans.json"));
    App app(config, *service, gate, lobby.dir.write("pack.zip", "pack"), [] { return 5.0; });
    const auto [tunnel_a, a] = service->connect("a", "A", 0, "127.0.0.1", 1000.0, ordered_json::object());
    const auto [tunnel_b, b] = service->connect("b", "B", 0, "127.0.0.1", 1000.0, ordered_json::object());
    const auto [public_c, c] = service->connect("c", "C", 0, "198.51.100.7", 1000.0, ordered_json::object());
    const auto [public_d, d] = service->connect("d", "D", 0, "198.51.100.7", 1000.0, ordered_json::object());
    const auto call = [&](const std::string& token, const std::string& ip) {
        Request call;
        call.method = "POST";
        call.path = "/promod/call";
        call.ip = ip;
        call.session = token;
        call.body = R"({"action":"state"})";
        call.content_length = std::to_string(call.body.size());
        return app.handle(call).status;
    };
    // The clock stands still: a burst of 60 and two seconds' worth queued, then 429.
    const auto until_slowed = [&](const std::string& token, const std::string& ip) {
        int served = 0;
        while (served < 500 && call(token, ip) == 200) ++served;
        return served;
    };
    const int burst = until_slowed(tunnel_a, "127.0.0.1");
    CHECK(burst >= 60);
    CHECK(burst < 500);
    CHECK(call(tunnel_b, "127.0.0.1") == 200);  // behind the tunnel: another player's own allowance
    CHECK(until_slowed(public_c, "198.51.100.7") == burst);
    CHECK(call(public_d, "198.51.100.7") == 429);  // the same public address: one allowance
    CHECK(call("made-up", "198.51.100.7") == 429);
    CHECK(call("made-up", "127.0.0.1") == 401);   // a session that is not one is refused as before
    // Made-up session headers behind the tunnel share the address's one
    // allowance: a new header each time buys no new requests.
    int answered = 0;
    while (answered < 500 && call("made-up-" + std::to_string(answered), "127.0.0.1") == 401) ++answered;
    CHECK(answered + 1 == burst);  // "made-up" took the first
    CHECK(call(tunnel_b, "127.0.0.1") == 200);  // a real session keeps its own
}

TEST_CASE("web: the arena pack is served from the bytes read once, GET and HEAD alike") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    Config config;
    Gate gate("", false, nullptr, std::make_shared<Bans>(lobby.dir.path / "bans.json"));
    std::string bytes(700 * 1024 + 17, '\0');  // more than one piece of the provider
    for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>((i * 2654435761u) >> 13);
    App app(config, *service, gate, lobby.dir.write("pack.zip", bytes), [] { return 5.0; });
    const std::string sha = sha256_hex(bytes);
    Request request;
    request.method = "GET";
    request.path = "/promod/content/" + sha;
    request.ip = "198.51.100.7";
    const Reply reply = app.handle(request);
    CHECK(reply.status == 200);
    CHECK(reply.body.empty());
    CHECK(reply.shared_body.get() == app.pack.get());  // the pack itself, not a copy
    int port = 0;
    std::unique_ptr<HttpServer> server;
    for (int candidate = 42760; candidate < 42820 && !server; ++candidate) {
        try {
            server = std::make_unique<HttpServer>(
                "127.0.0.1", candidate, [&app](const Request& request) { return app.handle(request); }, true, "HTTP");
            port = candidate;
        } catch (const PromodError&) {
        }
    }
    REQUIRE(server);
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(5);
    const auto got = client.Get("/promod/content/" + sha);
    REQUIRE(got);
    CHECK(got->status == 200);
    CHECK(got->body == bytes);
    CHECK(got->get_header_value("Content-Length") == std::to_string(bytes.size()));
    CHECK(got->get_header_value("Content-Type") == "application/zip");
    CHECK(got->get_header_value("Cache-Control") == "public, max-age=31536000, immutable");
    const auto head = client.Head("/promod/content/" + sha);
    REQUIRE(head);
    CHECK(head->status == 200);
    CHECK(head->body.empty());
    CHECK(head->get_header_value("Content-Length") == std::to_string(bytes.size()));
    CHECK(head->get_header_value("Content-Type") == "application/zip");
    // A Range is not honoured (the handler answers 200 itself), as before: the whole pack's length.
    const auto part = client.Get("/promod/content/" + sha, httplib::Headers{{"Range", "bytes=10-19"}});
    REQUIRE(part);
    CHECK(part->status == 200);
    CHECK(part->get_header_value("Content-Length") == std::to_string(bytes.size()));
    const auto missing = client.Get("/promod/content/" + std::string(64, '0'));
    REQUIRE(missing);
    CHECK(missing->status == 404);
    CHECK(missing->get_header_value("Content-Type") == "application/json; charset=utf-8");
    server->stop();
}

TEST_CASE("service: battle.log is rotated once each intermission, a listener kept or not") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->log_keep_bytes = 10;
    fs::create_directories(service->directory);
    const fs::path log = service->directory / "battle.log", older = service->directory / "battle.log.1";
    write_file_atomic(log, "round one's lines\n");
    service->phase = "active";
    service->keep_log();  // a round running: left alone
    CHECK(!fs::exists(older));
    service->phase = "results";
    service->keep_log();
    CHECK(read_file(older) == "round one's lines\n");
    CHECK(read_file(log).empty());
    write_file_atomic(log, "still the intermission\n");
    service->keep_log();  // once per intermission
    CHECK(read_file(older) == "round one's lines\n");
    service->phase = "waiting";
    service->keep_log();
    service->phase = "results";
    service->keep_log();  // the next one
    CHECK(read_file(older) == "still the intermission\n");
    CHECK(read_file(log).empty());
}

TEST_CASE("web: a slow download of a shared body runs past the request limit; a stalled one is cut") {
    // The guard's limit is 1 s here (10 s in the lobby); the body is sent
    // after its handler returns, by httplib's content provider.
    auto bytes = std::make_shared<std::string>(12 * 1024 * 1024, '\0');
    for (std::size_t i = 0; i < bytes->size(); ++i) (*bytes)[i] = static_cast<char>((i * 2654435761u) >> 13);
    const std::shared_ptr<const std::string> body = bytes;
    int port = 0;
    std::unique_ptr<HttpServer> server;
    for (int candidate = 42820; candidate < 42880 && !server; ++candidate) {
        try {
            server = std::make_unique<HttpServer>(
                "127.0.0.1", candidate,
                [body](const Request&) {
                    Reply reply;
                    reply.shared_body = body;
                    reply.content_type = "application/zip";
                    return reply;
                },
                true, "HTTP", 0, std::pair<fs::path, fs::path>{}, 1.0);
            port = candidate;
        } catch (const PromodError&) {
        }
    }
    REQUIRE(server);
    // A small receive buffer, so the client's pace reaches the server.
    const auto small_buffer = [](socket_t sock) {
        const int size = 64 * 1024;
        setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&size), sizeof(size));
    };
    using Clock = std::chrono::steady_clock;
    {
        // About 3 MB/s: some 4 s for the whole body, every byte arrives.
        httplib::Client client("127.0.0.1", port);
        client.set_connection_timeout(5);
        client.set_socket_options(small_buffer);
        std::string got;
        const auto start = Clock::now();
        const auto result = client.Get("/pack", [&](const char* data, std::size_t length) {
            got.append(data, length);
            const auto due = start + std::chrono::microseconds(static_cast<long long>(got.size() / 3.0));
            std::this_thread::sleep_until(due);
            return true;
        });
        CHECK(std::chrono::duration<double>(Clock::now() - start).count() > 3);
        REQUIRE(result);
        CHECK(result->status == 200);
        CHECK(got.size() == body->size());
        CHECK((got == *body));
    }
    {
        // Stops reading for 4 s: cut about 1 s after the buffers fill, long
        // before httplib's own 10 s write timeout; the body stays short.
        httplib::Client client("127.0.0.1", port);
        client.set_connection_timeout(5);
        client.set_socket_options(small_buffer);
        std::size_t got = 0;
        const auto result = client.Get("/pack", [&](const char*, std::size_t length) {
            if (got == 0) std::this_thread::sleep_for(std::chrono::seconds(4));
            got += length;
            return true;
        });
        CHECK(!result);
        CHECK(got < body->size());
    }
    server->stop();
}

TEST_CASE("web: slow downloads holding every slot give one up to a new connection") {
    // Three slots here (128 in the lobby): three downloads that keep moving
    // hold them all; a fourth connection still gets in and is answered.
    auto bytes = std::make_shared<std::string>(16 * 1024 * 1024, 'x');
    const std::shared_ptr<const std::string> body = bytes;
    int port = 0;
    std::unique_ptr<HttpServer> server;
    for (int candidate = 42880; candidate < 42940 && !server; ++candidate) {
        try {
            server = std::make_unique<HttpServer>(
                "127.0.0.1", candidate,
                [body](const Request& request) {
                    Reply reply;
                    if (request.path == "/pack") reply.shared_body = body;
                    else reply.body = "{\"ok\":true}";
                    reply.content_type = "application/json";
                    return reply;
                },
                true, "HTTP", 0, std::pair<fs::path, fs::path>{}, 30.0, 3);
            port = candidate;
        } catch (const PromodError&) {
        }
    }
    REQUIRE(server);
    const auto small_buffer = [](socket_t sock) {
        const int size = 64 * 1024;
        setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&size), sizeof(size));
    };
    std::atomic<bool> done{false};
    std::atomic<int> moving{0};
    std::vector<std::thread> slow;
    for (int i = 0; i < 3; ++i)
        slow.emplace_back([&] {
            httplib::Client client("127.0.0.1", port);
            client.set_connection_timeout(5);
            client.set_read_timeout(30);
            client.set_socket_options(small_buffer);
            bool counted = false;
            client.Get("/pack", [&](const char*, std::size_t) {
                if (!counted) { counted = true; ++moving; }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));  // slow, but moving
                return !done.load();
            });
        });
    for (int wait = 0; wait < 200 && moving.load() < 3; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(moving.load() == 3);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(5);
    client.set_read_timeout(5);
    const auto result = client.Get("/state");
    REQUIRE(result);
    CHECK(result->status == 200);
    CHECK(result->body == "{\"ok\":true}");
    done = true;
    for (std::thread& thread : slow) thread.join();
    server->stop();
}

TEST_CASE("web: a reconnect's own session does not count against its address") {
    std::map<std::string, Player> sessions;
    Player one;
    one.account = "client:one";
    one.address = "198.51.100.7";
    sessions["t1"] = one;
    CHECK_THROWS_AS(shared_address("198.51.100.7", false, sessions, 1), JoinRefused);
    CHECK_NOTHROW(shared_address("198.51.100.7", false, sessions, 1, "client:one"));
    CHECK_THROWS_AS(shared_address("198.51.100.7", false, sessions, 1, "client:two"), JoinRefused);
}

namespace {

// Polls a state reply and checks it against one built from nothing (touch()
// forgets the shared part): returns how many times the poll built the
// shared part.
struct Poller {
    Promod& service;
    long long operator()(const std::string& token, const std::string& label) {
        CAPTURE(label);
        const long long before = service.reply_base_builds();
        const json cached = service.request(token, {{"action", "state"}});
        const long long built = service.reply_base_builds() - before;
        const std::string cached_text = service.request_text(token, {{"action", "state"}});
        CHECK(service.reply_base_builds() == before + built);
        service.touch();
        const json fresh = service.request(token, {{"action", "state"}});
        CHECK(cached.dump() == fresh.dump());
        CHECK(cached_text == reply_body(fresh));  // the spliced bytes are a from-scratch build's
        last = cached;
        return built;
    }
    json last;
};

// Seats Ana (team 0) and Bea (team 1) and runs the draft against bots
// until the round goes active; each poll on the way is checked.
void sail(Scripted& service, double& now, const std::string& ana, const std::string& bea, Poller& poll) {
    service.request(ana, {{"action", "seat"}, {"team", 0}});
    service.request(bea, {{"action", "seat"}, {"team", 1}});
    for (int i = 0; i < 40 && service.phase != "loading"; ++i) {
        service.step(now);
        poll(ana, "draft ana " + std::to_string(i));
        poll(bea, "draft bea " + std::to_string(i));
        now += 7;
    }
    REQUIRE(service.phase == "loading");
    write_file_atomic(service.directory / "active.roster.state", state_file(service.generation, 0, service.entries));
    service.step(now);
    REQUIRE(service.phase == "active");
}

}  // namespace

TEST_CASE("lobby: clients polling one lobby state share one build of the reply's common part") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    const auto [ana, a] = service->connect("ana", "Ana", 3, "10.0.0.1", *lobby.now, ordered_json::object());
    const auto [bea, b] = service->connect("bea", "Bea", 0, "10.0.0.2", *lobby.now, ordered_json::object());
    const auto [cid, c] = service->connect("cid", "Cid", 1, "10.0.0.3", *lobby.now, ordered_json::object());
    const auto state = [&](const std::string& token) { return service->request(token, {{"action", "state"}}); };
    const long long before = service->reply_base_builds();
    const json first = state(ana);
    CHECK(service->reply_base_builds() == before + 1);
    const json second = state(bea), third = state(cid);
    state(ana);
    CHECK(service->reply_base_builds() == before + 1);
    // What the three see alike is the same.
    for (const auto& [field, value] : first.items())
        if (field != "name" && field != "flag" && field != "career" && field != "xp" && field != "lobbyReady") {
            CAPTURE(field);
            CHECK(second.at(field) == value);
            CHECK(third.at(field) == value);
        }
}

TEST_CASE("lobby: a state poll's shared part is serialized once per lobby state, not once per client") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    const auto [ana, a] = service->connect("ana", "Ana", 3, "10.0.0.1", *lobby.now, ordered_json::object());
    const auto [bea, b] = service->connect("bea", "B\u00e9a \u2603", 0, "10.0.0.2", *lobby.now, ordered_json::object());
    const auto [cid, c] = service->connect("cid", "Cid", 1, "10.0.0.3", *lobby.now, ordered_json::object());
    const json state = {{"action", "state"}};
    const auto check_text = [&](const std::string& token) {
        const std::string text = service->request_text(token, state);
        CHECK(text == reply_body(service->request(token, state)));
        return text;
    };
    check_text(ana);
    long long serialized = Promod::reply_part_serializations();
    for (int round = 0; round < 3; ++round)
        for (const std::string& token : {ana, bea, cid}) check_text(token);
    CHECK(Promod::reply_part_serializations() == serialized);
    // The clients hold the same parts, not copies of them.
    const Answer first = service->answer(ana, state), second = service->answer(bea, state);
    REQUIRE(first.shared);
    CHECK(first.shared.get() == second.shared.get());
    CHECK(first.teams.get() == second.teams.get());
    CHECK(first.slots.get() == second.slots.get());
    CHECK(first.own.at("name") == "Ana");
    CHECK(second.own.at("name") == "B\u00e9a \u2603");
    CHECK(!first.own.contains("map"));
    // A seat changes the state: the shared fields once, and the team
    // lists once for each canSeat the clients see.
    serialized = Promod::reply_part_serializations();
    service->request_text(ana, {{"action", "seat"}, {"team", 0}});  // its reply is the new state's
    for (const std::string& token : {ana, bea, cid}) check_text(token);
    const long long after_seat = Promod::reply_part_serializations();
    CHECK(after_seat > serialized);
    CHECK(after_seat - serialized <= 4);  // shared fields, slots, two team lists
    for (int round = 0; round < 3; ++round)
        for (const std::string& token : {ana, bea, cid}) check_text(token);
    CHECK(Promod::reply_part_serializations() == after_seat);
    // A part outlives the lobby state it was made for.
    service->touch();
    check_text(bea);
    CHECK(first.text() == reply_body(first.value()));
}

TEST_CASE("lobby: every change a state reply shows builds its common part again, and nothing else does") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    Poller poll{*service, json()};
    service->advance();
    service->phase = "waiting";
    const auto [ana, a] = service->connect("ana", "Ana", 3, "10.0.0.1", now, ordered_json::object());
    const auto [bea, b] = service->connect("bea", "Bea", 0, "10.0.0.2", now, ordered_json::object());
    poll(ana, "first");
    CHECK(poll(ana, "nothing changed") == 0);
    CHECK(poll(bea, "the other client") == 0);
    now += 5;
    CHECK(poll(ana, "time passing, no countdown shown") == 0);

    // Seats: by request, and changed directly.
    long long before = service->reply_base_builds();
    service->request(ana, {{"action", "seat"}, {"team", 0}});
    CHECK(service->reply_base_builds() == before + 1);
    CHECK(poll(bea, "after Ana's seat") == 0);
    CHECK(poll.last.at("teams").at(0).at("captains") == json::array({"Ana"}));
    service->seats["bea"] = 1;
    CHECK(poll(bea, "seat set directly") == 1);
    CHECK(poll.last.at("teams").at(1).at("seated") == 1);
    service->seats.erase("bea");
    CHECK(poll(ana, "seat dropped directly") == 1);
    service->request(bea, {{"action", "seat"}, {"team", 1}});

    // Players joining and leaving, and renamed.
    const auto [cid, c] = service->connect("cid", "Cid", 1, "10.0.0.3", now, ordered_json::object());
    CHECK(poll(ana, "a join") == 1);
    service->disconnect(cid);
    CHECK(poll(ana, "a leave") == 1);
    service->sessions.at(bea).name = "Bea#2";
    CHECK(poll(ana, "a renamed session") == 1);
    CHECK(poll.last.at("teams").at(1).at("captains") == json::array({"Bea#2"}));
    service->sessions.at(bea).name = "Bea";
    CHECK(poll(ana, "renamed back") == 1);

    // The lobby's own settings and its error line.
    service->min_per_team = 2;
    CHECK(poll(ana, "min per team") == 1);
    CHECK(poll.last.at("minPerTeam") == 2);
    service->min_per_team = 1;
    CHECK(poll(ana, "min per team back") == 1);
    service->failure = "the battle server stopped";
    service->failure_text = client_text("battle_stopped", {"x"});
    CHECK(poll(ana, "a failure") == 1);
    CHECK(poll.last.at("errorId") == "battle_stopped");
    service->failure_text.args = {"y"};
    CHECK(poll(ana, "its words") == 1);
    CHECK(poll.last.at("errorArgs") == json::array({"y"}));
    service->failure.clear();
    service->failure_text = {};
    CHECK(poll(ana, "no failure") == 1);
    service->engagement.seconds = 99;
    CHECK(poll(ana, "engagement") == 1);
    CHECK(poll.last.at("engageSeconds") == 99);
    service->touch();
    CHECK(poll(ana, "touched") == 1);

    // The rotation moving on.
    const auto rotation = std::make_pair(service->mode, service->index);
    service->advance();
    CHECK(poll(ana, "advance") == (std::make_pair(service->mode, service->index) != rotation ? 1 : 0));

    // The draft: its view is each player's own and built for every poll; a
    // phase change shows in the common part.
    service->step(now);
    REQUIRE(service->phase == "draft");
    CHECK(poll(ana, "the draft starts") == 1);
    CHECK(poll(bea, "the draft, the other client") == 0);
    const json draft_phase = poll.last.at("phase");
    // A ban, or (a set without bans) a pick, by whoever may make one.
    bool acted = false;
    for (const char* action : {"ban", "pick"})
        for (const json& hull : poll.last.at("ships"))
            for (const std::string& token : {ana, bea}) {
                if (acted) break;
                try {
                    service->request(token, {{"action", action}, {"hull", hull}});
                    acted = true;
                } catch (const PromodError&) {
                }
            }
    CHECK(acted);
    const long long built = poll(ana, "after a draft action");
    CHECK(built == (poll.last.at("phase") != draft_phase ? 1 : 0));
    now += 1;
    CHECK(poll(ana, "the draft clock") == 0);
    CHECK(poll(bea, "the draft clock, the other client") == 0);

    // On to the battle (sail() checks each poll of the draft).
    service->phase = "waiting";
    service->draft.reset();
    sail(*service, now, ana, bea, poll);
    CHECK(poll(ana, "active") == 1);
    CHECK(poll(bea, "active, the other client") == 0);
    const fs::path state = service->directory / "active.roster.state";
    write_file_atomic(state, state_file(service->generation, 0, service->entries, 50));  // another size
    CHECK(poll(ana, "a new battle state") == 1);
    CHECK(poll.last.at("secondsLeft") == 50.0);
    CHECK(poll(bea, "a new battle state, the other client") == 0);
    // The same words written again: read again, but the same state.
    std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(kFileReadSeconds * 1000) + 100));
    write_file_atomic(state, state_file(service->generation, 0, service->entries, 50));
    CHECK(poll(ana, "the same battle state again") == 0);

    // A career paid: the rows' careers change.
    const auto ana_row = [&] {
        for (const json& row : poll.last.at("slots"))
            if (row.at("name") == "Ana") return row;
        FAIL("no row for Ana");
        return json();
    };
    poll(ana, "before settling");
    const long long xp = ana_row().at("career").at("xp");
    REQUIRE(service->ledger->settle("made-up battle", {{"human:ana", 40}}));
    CHECK(poll(ana, "a settled career") == 1);
    CHECK(ana_row().at("career").at("xp") == xp + 40);
    CHECK(poll.last.at("career").at("xp") == xp + 40);

    // Woods and result names, changed directly.
    service->round_woods["Ana"] = "fast";
    CHECK(poll(ana, "a wood") == 1);
    CHECK(ana_row().at("wood") == "fast");
    service->names["Ana"] = "human:bea";
    CHECK(poll(ana, "a career key") == 1);
    CHECK(ana_row().at("career").at("id") != poll.last.at("career").at("id"));  // Bea's career now
    service->names.erase("Ana");
    CHECK(poll(ana, "the career key back") == 1);

    // The result: over, then the results with their countdown.
    write_file_atomic(result_path(service->roster), result_file(service->generation, service->entries));
    CHECK(poll(ana, "a result") == 1);
    CHECK(poll.last.at("secondsLeft") == 0);
    service->step(now);
    REQUIRE(service->phase == "results");
    CHECK(poll(ana, "the results") == 1);
    CHECK(poll(bea, "the results, the other team") == 0);
    CHECK(poll.last.at("roundResult").is_object());
    const json left = poll.last.at("phaseSecondsLeft");
    now += 3;
    CHECK(poll(bea, "the results' countdown") == 0);
    CHECK(poll.last.at("phaseSecondsLeft") == left.get<double>() - 3);
    service->generation = "another";
    CHECK(poll(ana, "another generation") == 1);
}

TEST_CASE("lobby: a state poll reads the battle state where it is kept, and sees it change") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    Poller poll{*service, json()};
    service->advance();
    service->phase = "waiting";
    const auto [ana, a] = service->connect("ana", "Ana", 3, "10.0.0.1", now, ordered_json::object());
    const auto [bea, b] = service->connect("bea", "Bea", 0, "10.0.0.2", now, ordered_json::object());
    sail(*service, now, ana, bea, poll);
    // In place: the same value, not a copy of it.
    const std::optional<json>* kept = &service->snapshot();
    REQUIRE(*kept);
    CHECK(&service->snapshot() == kept);
    poll(ana, "active");
    CHECK(poll(bea, "the other captain") == 0);
    CHECK(poll(ana, "again") == 0);
    // The battle moves on: the next poll's common part is built from it.
    const fs::path state = service->directory / "active.roster.state";
    write_file_atomic(state, state_file(service->generation, 1, service->entries, 99.5));  // another size: read again
    CHECK(poll(ana, "a new state") == 1);
    CHECK(poll.last.at("secondsLeft") == 99.5);
    CHECK(poll(bea, "the new state, the other captain") == 0);
}

TEST_CASE("lobby: what two captains see of one battle differs only where it is their own") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    Poller poll{*service, json()};
    service->advance();
    service->phase = "waiting";
    const auto [ana, a] = service->connect("ana", "Ana", 3, "10.0.0.1", now, ordered_json::object());
    const auto [bea, b] = service->connect("bea", "Bea", 0, "10.0.0.2", now, ordered_json::object());
    sail(*service, now, ana, bea, poll);
    REQUIRE(service->ledger->settle("made-up battle", {{"human:ana", 40}}));
    const long long before = service->reply_base_builds();
    const json one = service->request(ana, {{"action", "state"}});
    const json two = service->request(bea, {{"action", "state"}});
    CHECK(service->reply_base_builds() == before + 1);
    CHECK(one.at("seat") == 0);
    CHECK(two.at("seat") == 1);
    CHECK(one.at("teams").at(0).at("canSeat") == false);
    CHECK(two.at("teams").at(1).at("canSeat") == false);
    CHECK(one.at("name") == "Ana");
    CHECK(two.at("name") == "Bea");
    CHECK(one.at("flag") == 3);
    CHECK(two.at("flag") == 0);
    CHECK(one.at("career").at("xp") == 40);
    CHECK(two.at("career").at("xp") == 0);
    CHECK(one.at("career").at("id") != two.at("career").at("id"));
    CHECK(one.at("ownSlot") != two.at("ownSlot"));
    CHECK(one.at("engageLeft") == 30.0);
    CHECK(two.at("engageLeft") == 30.0);
    CHECK(one.at("concede").at("available") == true);
    CHECK(two.at("concede").at("available") == true);
    // Each sees its own team's idle timers only.
    for (const auto& [reply, team] : {std::make_pair(&one, 0), std::make_pair(&two, 1)})
        for (const json& row : reply->at("slots")) {
            CAPTURE(row.at("name").get<std::string>());
            if (row.at("team") == team) CHECK(row.at("engageLeft") == 30.0);
            else CHECK(row.at("engageLeft").is_null());
        }
    // A concede vote shows in the voter's own reply only, and in neither common part.
    service->request(ana, {{"action", "concede"}, {"vote", false}});
    const std::set<std::string> own = {"seat", "teams", "slots", "name", "flag", "career", "xp", "ownSlot",
                                       "engageLeft", "concede", "battle", "inBattle", "watching", "equipmentLocked",
                                       "lobbyReady", "draft", "phaseSecondsLeft", "roundResult"};
    for (const auto& [field, value] : one.items())
        if (!own.count(field)) {
            CAPTURE(field);
            CHECK(two.at(field) == value);
        }
    // The rows are the same but for the timers.
    json rows_one = one.at("slots"), rows_two = two.at("slots");
    for (json* rows : {&rows_one, &rows_two})
        for (json& row : *rows) row.erase("engageLeft");
    CHECK(rows_one == rows_two);
    // A spectator who never sailed sees no timer at all.
    const auto [cid, c] = service->connect("cid", "Cid", 1, "10.0.0.3", now, ordered_json::object());
    const json three = service->request(cid, {{"action", "state"}});
    for (const json& row : three.at("slots")) CHECK(row.at("engageLeft").is_null());
    CHECK(three.at("seat").is_null());
    CHECK(three.at("ownSlot").is_null());
    CHECK(three.at("concede").at("available") == false);
}

TEST_CASE("web: a master's answer is read as JSON, and one nested too deeply is refused") {
    CHECK(master_answer(200, R"({"ok":true,"id":"a"})").at("id") == "a");
    CHECK(master_answer(500, "<html>").at("error") == "HTTP 500");
    CHECK_THROWS_AS(master_answer(302, "{}"), PromodError);
    CHECK_THROWS_AS(master_answer(200, "not json"), PromodError);
    // Thousands of levels fit in its 64 KB; copying such a value would end the heartbeat thread.
    const std::string deep = std::string(30000, '[') + std::string(30000, ']');
    CHECK_THROWS_AS(master_answer(200, deep), PromodError);
    CHECK_THROWS_AS(master_answer(400, deep), PromodError);
}

TEST_CASE("web: one address gets at most 12 pack downloads at once; other requests still answered") {
    auto bytes = std::make_shared<std::string>(16 * 1024 * 1024, 'x');
    const std::shared_ptr<const std::string> body = bytes;
    int port = 0;
    std::unique_ptr<HttpServer> server;
    for (int candidate = 42940; candidate < 43000 && !server; ++candidate) {
        try {
            server = std::make_unique<HttpServer>(
                "127.0.0.1", candidate,
                [body](const Request& request) {
                    Reply reply;
                    if (request.path == "/pack") reply.shared_body = body;
                    else reply.body = "{\"ok\":true}";
                    reply.content_type = "application/json";
                    return reply;
                },
                true, "HTTP", 0, std::pair<fs::path, fs::path>{}, 30.0);
            port = candidate;
        } catch (const PromodError&) {
        }
    }
    REQUIRE(server);
    const auto small_buffer = [](socket_t sock) {
        const int size = 64 * 1024;
        setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&size), sizeof(size));
    };
    std::atomic<bool> done{false};
    std::atomic<int> moving{0};
    std::vector<std::thread> slow;
    for (int i = 0; i < 12; ++i)
        slow.emplace_back([&] {
            httplib::Client client("127.0.0.1", port);
            client.set_connection_timeout(5);
            client.set_read_timeout(30);
            client.set_socket_options(small_buffer);
            bool counted = false;
            client.Get("/pack", [&](const char*, std::size_t) {
                if (!counted) { counted = true; ++moving; }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                return !done.load();
            });
        });
    for (int wait = 0; wait < 300 && moving.load() < 12; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(moving.load() == 12);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(5);
    client.set_read_timeout(5);
    const auto thirteenth = client.Get("/pack");
    REQUIRE(thirteenth);
    CHECK(thirteenth->status == 429);
    const auto state = client.Get("/state");
    REQUIRE(state);
    CHECK(state->status == 200);
    done = true;
    for (std::thread& thread : slow) thread.join();
    // Once they are done, a download goes again.
    const auto again = client.Get("/pack");
    REQUIRE(again);
    CHECK(again->status == 200);
    server->stop();
}
