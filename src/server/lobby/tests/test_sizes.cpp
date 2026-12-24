// Rounds of other sizes than 5 a side, through the lobby itself.
#include "lobby_fixture.h"
#include "support.h"

#include <set>

using namespace promod;
using namespace promod::test;

namespace {

// The made-up lobby with its coastal set changed.
json rules_with(const json& set) {
    json rules = load_rules(data_dir() / "draft_rules.json");
    rules["modeCycle"] = {"coastal"};
    rules["sets"]["coastal"].update(set);
    return rules;
}

// Time goes on, every captain's client asking for the state, until the battle loads.
void until_loading(Scripted& service, double& now, const std::vector<std::string>& tokens) {
    for (int i = 0; i < 80 && service.phase != "loading"; ++i) {
        now += 5;
        for (const std::string& token : tokens) service.request(token, {{"action", "state"}});
        service.step(now);
    }
}

}  // namespace

TEST_CASE("sizes: a free-pick round of 13 a side with repeated ships, bots in the empty hulls") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.rules = rules_with({{"teamSize", 13}, {"anyRate", 13}, {"copiesPerShip", 3}, {"pickMode", "free"}, {"teamCap", 700}, {"brSpread", 200}});
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    CHECK_FALSE(service->standard_battles());
    CHECK(service->team_size() == 13);
    service->advance();
    service->phase = "waiting";
    std::vector<std::string> tokens;
    for (int i = 0; i < 13; ++i) {  // 7 on one team: more than the old five seats
        const std::string name = "Captain" + std::to_string(i);
        tokens.push_back(service->connect(name, name, 0, "10.0.1." + std::to_string(i + 1), now, ordered_json::object()).first);
    }
    for (int i = 0; i < 13; ++i) service->request(tokens[static_cast<std::size_t>(i)], {{"action", "seat"}, {"team", i % 2}});
    service->step(now);
    json state = service->request(tokens[0], {{"action", "state"}});
    REQUIRE(state.at("phase") == "draft-picks");
    CHECK(state.at("teamSize") == 13);
    CHECK(state.at("draft").at("pickMode") == "free");
    // Four captains of one team take the same kind of ship: three may.
    const std::string wanted = state.at("draft").at("legalPicks").at(0);
    int taken = 0;
    for (int i = 0; i < 8; i += 2) {
        now += 1.1;
        try {
            service->request(tokens[static_cast<std::size_t>(i)], {{"action", "pick"}, {"hull", wanted}});
            ++taken;
        } catch (const PromodError&) {}
    }
    CHECK(taken == 3);
    until_loading(*service, now, tokens);
    REQUIRE(service->phase == "loading");
    REQUIRE(service->entries.size() == 26);
    std::set<std::string> names;
    std::map<std::pair<long long, std::string>, int> copies;
    int captains = 0, same = 0;
    for (const auto& entry : service->entries) {
        names.insert(entry.name);
        captains += !entry.bot;
        same += !entry.bot && entry.team == 0 && entry.preset == wanted;
        CHECK(++copies[{entry.team, entry.preset}] <= 3);
    }
    CHECK(names.size() == 26);  // bots in the same kind of ship are told apart
    CHECK(captains == 13);      // everyone who sat down sails
    CHECK(same == 3);
}

TEST_CASE("sizes: a 1v1, and seats by the set's own size") {
    MadeUpLobby lobby;
    lobby.options.min_per_team = 5;  // the ruleset asks for more captains than this set has seats
    lobby.options.rules = rules_with({{"teamSize", 1}, {"shipsPerRate", {{"6", 1}}}, {"places", {5, 6, 7}}, {"rates", {6}}, {"teamCap", 60}, {"brSpread", 59}});
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    std::vector<std::string> tokens;
    for (int i = 0; i < 3; ++i)
        tokens.push_back(service->connect("c" + std::to_string(i), "C" + std::to_string(i), 0, "10.0.2." + std::to_string(i + 1), now, ordered_json::object()).first);
    CHECK(service->captains_needed() == 1);
    service->request(tokens[0], {{"action", "seat"}, {"team", 0}});
    CHECK_THROWS_AS(service->request(tokens[1], {{"action", "seat"}, {"team", 0}}), PromodError);
    now += 10;
    service->request(tokens[1], {{"action", "seat"}, {"team", 1}});
    now += 10;
    CHECK_THROWS_AS(service->request(tokens[2], {{"action", "seat"}, {"team", 1}}), PromodError);
    until_loading(*service, now, tokens);
    REQUIRE(service->phase == "loading");
    CHECK(service->entries.size() == 2);
}

TEST_CASE("sizes: a size no team can fill is refused when the server starts") {
    MadeUpLobby lobby;
    lobby.options.rules = rules_with({{"teamSize", 13}, {"shipsPerRate", {{"5", 4}, {"6", 5}, {"7", 4}}}, {"places", {5, 6, 7}}, {"teamCap", 2000}, {"copiesPerShip", 1}, {"brSpread", 1999}});
    CHECK_THROWS_AS(lobby.make<Scripted>(), PromodError);  // three ships a rate, one copy each
}

namespace {

// Captains come and sit down where there is room, or leave.
struct Crowd {
    Scripted& service;
    double& now;
    std::vector<std::string> tokens;
    int made = 0;

    void come(int count) {
        for (int i = 0; i < count; ++i, ++made) {
            const std::string name = "Guest" + std::to_string(made);
            tokens.push_back(service.connect(name, name, 0, "10.0.3." + std::to_string(made + 1), now, ordered_json::object()).first);
        }
    }
    void leave(int count) {
        for (int i = 0; i < count; ++i) {
            service.disconnect(tokens.back());
            tokens.pop_back();
        }
    }
    // How many found a seat, asking as a client does: only for a team that says it is open.
    int sit() {
        for (const std::string& token : tokens) {
            const json state = service.request(token, {{"action", "state"}});
            if (!state.at("seat").is_null()) continue;
            for (int team = 0; team < 2; ++team)
                if (state.at("teams").at(static_cast<std::size_t>(team)).at("canSeat") == true) {
                    service.request(token, {{"action", "seat"}, {"team", team}});
                    break;
                }
        }
        return static_cast<int>(service.present().size());
    }
    void next_round() {
        service.phase = "results";
        service.phase_deadline = now + 12;
        service.step(now);
    }
};

}  // namespace

TEST_CASE("sizes: with autoGrow the next round makes room for everyone who arrived, never the running one") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.auto_grow = true;
    lobby.options.max_players = 50;
    lobby.options.rules = rules_with({{"teamCap", 1000}, {"pickMode", "free"}, {"teamSize", 2}, {"anyRate", 2}, {"autoCap", true}});
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    CHECK_FALSE(service->standard_battles());  // clients from before 0.1.2 cannot show it
    service->advance();
    service->phase = "waiting";
    Crowd crowd{*service, now, {}};
    crowd.come(3);
    CHECK(crowd.sit() == 3);
    service->step(now);
    REQUIRE(service->phase == "draft");
    CHECK(service->team_size() == 2);
    // Eight more come while it drafts: this round stays as it is, and full teams stay full.
    crowd.come(8);
    CHECK(crowd.sit() == 4);
    until_loading(*service, now, crowd.tokens);
    REQUIRE(service->phase == "loading");
    CHECK(service->team_size() == 2);
    CHECK(service->entries.size() == 4);
    // Once it is over they may sit down, and the next one has a ship for each.
    crowd.next_round();
    REQUIRE(service->phase == "results");
    CHECK(service->team_size() == 2);  // the scoreboard is still the last round's
    CHECK(crowd.sit() == 11);
    now += 13;
    service->step(now);
    REQUIRE(service->phase == "draft");
    CHECK(service->team_size() == 6);
    CHECK(service->request(crowd.tokens[0], {{"action", "state"}}).at("teamSize") == 6);
    until_loading(*service, now, crowd.tokens);
    REQUIRE(service->phase == "loading");
    CHECK(service->entries.size() == 12);
    int captains = 0;
    for (const auto& entry : service->entries) captains += !entry.bot;
    CHECK(captains == 11);
    // They leave: back to the host's own size, and no smaller.
    crowd.leave(9);
    crowd.next_round();
    now += 13;
    service->step(now);
    REQUIRE(service->phase == "draft");
    CHECK(service->team_size() == 2);
}

TEST_CASE("sizes: autoGrow stops at half the slots, and does nothing when it is off") {
    for (const bool on : {true, false}) {
        MadeUpLobby lobby;
        lobby.options.auto_grow = on;
        lobby.options.max_players = 9;
        lobby.options.rules = rules_with({{"teamCap", 1000}, {"pickMode", "free"}, {"teamSize", 2}, {"anyRate", 2}, {"autoCap", true}});
        auto service = lobby.make<Scripted>();
        service->advance();
        service->phase = "waiting";
        Crowd crowd{*service, *lobby.now, {}};
        crowd.come(9);
        CHECK(crowd.sit() == (on ? 8 : 4));
        service->step(*lobby.now);
        CHECK(service->team_size() == (on ? 4 : 2));
    }
}

TEST_CASE("sizes: a grown set keeps the host's own mix of rates, or the page's usual one") {
    const json line = {{"rates", {1, 2, 3}}, {"teamCap", 1075}, {"mode", "at-or-below"}};
    const json usual = grown_set(line, "line", 12);
    CHECK(usual.at("shipsPerRate") == json{{"1", 2}, {"2", 2}, {"3", 4}, {"4", 4}});
    CHECK(usual.at("rates") == json{1, 2, 3, 4});
    CHECK(usual.at("places") == json{1, 2, 3});  // guns and slots stay the set's own
    json own = line;
    own["shipsPerRate"] = {{"1", 1}, {"3", 3}, {"5", 0}};
    own["places"] = {1, 2, 3};
    own["rates"] = {1, 3, 5};
    own["teamSize"] = 4;
    const json grown = grown_set(own, "line", 8);
    CHECK(grown.at("shipsPerRate") == json{{"1", 2}, {"3", 6}});
    CHECK(grown.at("teamSize") == 8);
    own = {{"rates", {1, 2, 3}}, {"anyRate", 3}, {"teamSize", 3}, {"teamCap", 900}, {"pickMode", "free"}};
    CHECK(grown_set(own, "line", 9).at("anyRate") == 9);
}

TEST_CASE("sizes: a map without the ships of a bigger team keeps the biggest it has") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.auto_grow = true;
    lobby.options.max_players = 20;
    lobby.options.rules = rules_with({{"teamSize", 1}, {"shipsPerRate", {{"5", 1}}}, {"places", {5, 6, 7}}, {"rates", {5}}, {"autoCap", true}});
    auto service = lobby.make<Scripted>();
    for (auto hull = service->hulls.begin(); hull != service->hulls.end();)  // a second ship would be a 6th rate
        hull = hull->second.rate == 6 ? service->hulls.erase(hull) : std::next(hull);
    service->advance();
    service->phase = "waiting";
    Crowd crowd{*service, *lobby.now, {}};
    crowd.come(6);
    crowd.sit();
    service->step(*lobby.now);
    CHECK(service->phase == "draft");
    CHECK(service->team_size() == 1);
    CHECK(service->request(crowd.tokens[0], {{"action", "state"}}).at("teamSize") == 1);
}

TEST_CASE("sizes: a 5v5 that may grow asks for a client that can show it") {
    for (const bool on : {false, true}) {
        MadeUpLobby lobby;
        lobby.options.auto_grow = on;
        CHECK(lobby.make<Scripted>()->standard_battles() == !on);
    }
}

namespace {

// A big free-pick set and then one of five ships, both of the made-up hulls.
json big_then_small(bool free) {
    json rules = load_rules(data_dir() / "draft_rules.json");
    rules["modeCycle"] = {"line", "coastal"};
    json& line = rules["sets"]["line"];
    json& coastal = rules["sets"]["coastal"];
    line = coastal;
    line.update({{"teamSize", 8}, {"anyRate", 8}, {"copiesPerShip", 3}, {"pickMode", "free"}, {"teamCap", 1000}, {"brSpread", 900}});
    coastal.update({{"teamCap", 1000}, {"brSpread", 900}});
    if (free) coastal.update({{"teamSize", 5}, {"anyRate", 5}, {"pickMode", "free"}});
    return rules;
}

std::set<std::string> sailing(const Scripted& service) {
    std::set<std::string> out;
    for (const auto& [account, slot] : service.assignments) out.insert(account);
    return out;
}

}  // namespace

TEST_CASE("sizes: after a bigger round, those a smaller one has no ship for sit out, in turn") {
    for (const bool free : {false, true}) {
        CAPTURE(free);
        MadeUpLobby lobby;
        lobby.options.max_players = 16;
        lobby.options.rules = big_then_small(free);
        auto service = lobby.make<Scripted>();
        double& now = *lobby.now;
        service->advance();
        service->phase = "waiting";
        REQUIRE(service->mode == "line");
        Crowd crowd{*service, now, {}};
        crowd.come(16);
        CHECK(crowd.sit() == 16);
        service->step(now);
        until_loading(*service, now, crowd.tokens);
        REQUIRE(service->phase == "loading");
        CHECK(sailing(*service).size() == 16);
        CHECK(service->resting.empty());

        const auto small_round = [&] {
            crowd.next_round();
            now += 13;
            service->step(now);
            REQUIRE(service->mode == "coastal");
            REQUIRE(service->phase == "draft");
            CHECK(service->resting.size() == 6);
            int told = 0;
            for (const std::string& token : crowd.tokens) {
                const json state = service->request(token, {{"action", "state"}});
                CHECK_FALSE(state.at("seat").is_null());  // their seat is theirs in the next big one
                if (!state.contains("sitsOut")) continue;
                ++told;
                CHECK(state.at("sitsOut") == true);
                CHECK(state.at("draft").at("youPick") == false);
                CHECK_THROWS_WITH_AS(service->request(token, {{"action", "pick"}, {"hull", "P5a"}}),
                                     "you sit this round out: it has fewer ships than captains", PromodError);
            }
            CHECK(told == 6);
        };
        small_round();
        const std::set<std::string> rested = service->resting;
        until_loading(*service, now, crowd.tokens);
        REQUIRE(service->phase == "loading");
        CHECK(service->entries.size() == 10);
        CHECK(sailing(*service).size() == 10);

        crowd.next_round();  // the big one: everyone again
        now += 13;
        service->step(now);
        until_loading(*service, now, crowd.tokens);
        REQUIRE(service->phase == "loading");
        CHECK(sailing(*service).size() == 16);
        CHECK_FALSE(service->request(crowd.tokens[15], {{"action", "state"}}).contains("sitsOut"));

        small_round();
        for (const std::string& account : rested) CHECK(service->resting.count(account) == 0);  // others' turn to sit out
        // A captain leaves during the draft: one of the same team who sat out takes the place.
        const auto drafted = service->drafting();
        const std::string gone = drafted.begin()->first;
        const int team = drafted.begin()->second;
        for (auto it = service->sessions.begin(); it != service->sessions.end(); ++it)
            if (it->second.account == gone) {
                const std::string token = it->first;
                crowd.tokens.erase(std::find(crowd.tokens.begin(), crowd.tokens.end(), token));
                service->disconnect(token);
                break;
            }
        service->step(now += 1);
        CHECK(service->resting.size() == 5);
        int seated = 0;
        for (const auto& [account, side] : service->drafting()) seated += side == team;
        CHECK(seated == 5);
        until_loading(*service, now, crowd.tokens);
        REQUIRE(service->phase == "loading");
        CHECK(sailing(*service).size() == 10);
    }
}

TEST_CASE("sizes: a player who joins a big battle late takes a bot past five captains a team") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.rules = rules_with({{"teamSize", 8}, {"anyRate", 8}, {"copiesPerShip", 3}, {"pickMode", "free"}, {"teamCap", 1000}, {"brSpread", 900}});
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    Crowd crowd{*service, now, {}};
    crowd.come(10);
    CHECK(crowd.sit() == 10);
    service->step(now);
    until_loading(*service, now, crowd.tokens);
    REQUIRE(service->phase == "loading");
    write_file_atomic(service->directory / "active.roster.state", state_file(service->generation, 0, service->entries));
    service->step(now);
    REQUIRE(service->phase == "active");
    const auto bot_of = [&](int team) {
        for (std::size_t i = 0; i < service->entries.size(); ++i)
            if (service->entries[i].bot && service->entries[i].team == team) return static_cast<long long>(i);
        return -1LL;
    };
    crowd.come(2);
    service->request(crowd.tokens[10], {{"action", "take"}, {"slot", bot_of(0)}});
    CHECK(service->assignments.size() == 11);
    // Still within one of each other: 6 against 5.
    CHECK_THROWS_AS(service->request(crowd.tokens[11], {{"action", "take"}, {"slot", bot_of(0)}}), PromodError);
    now += 10;
    service->request(crowd.tokens[11], {{"action", "take"}, {"slot", bot_of(1)}});
    CHECK(service->assignments.size() == 12);
}

TEST_CASE("sizes: five a side whose rates need a ship twice asks for a client that can show it") {
    MadeUpLobby lobby;
    lobby.options.rules = rules_with({{"teamSize", 5}, {"places", {5, 6, 7}}, {"rates", {5}}, {"shipsPerRate", {{"5", 5}}}, {"autoCap", true}});
    auto service = lobby.make<Scripted>();
    CHECK(service->validator("coastal", service->arena())->copies > 1);
    CHECK_FALSE(service->standard_battles());
}

TEST_CASE("sizes: the captains a round needs are those of the sets it plays") {
    for (const bool both : {false, true}) {
        MadeUpLobby lobby;
        lobby.options.min_per_team = 5;
        json rules = big_then_small(false);
        rules["sets"]["line"].update({{"teamSize", 1}, {"anyRate", 1}, {"teamCap", 60}, {"brSpread", 59}});
        if (!both) rules["modeCycle"] = {"line"};
        lobby.options.rules = rules;
        CHECK(lobby.make<Scripted>()->most_captains_needed() == (both ? 5 : 1));
    }
}

TEST_CASE("sizes: a client that holds the slots' careers is sent them once, until they change") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    Crowd crowd{*service, now, {}};
    crowd.come(2);
    crowd.sit();
    service->step(now);
    until_loading(*service, now, crowd.tokens);
    write_file_atomic(service->directory / "active.roster.state", state_file(service->generation, 0, service->entries));
    service->step(now);
    REQUIRE(service->phase == "active");
    const auto poll = [&](const std::optional<std::string>& held) {
        json call = {{"action", "state"}};
        if (held) call["careers"] = *held;
        const json made = service->request(crowd.tokens[0], call);
        CHECK(service->request_text(crowd.tokens[0], call) == made.dump(-1, ' ', true));
        return made;
    };
    const auto careers = [](const json& state) {
        std::size_t with = 0;
        for (const json& row : state.at("slots")) with += row.contains("career");
        return with;
    };
    const json old = poll(std::nullopt);  // a client from before: all of them, each time, and no key
    CHECK(careers(old) == service->entries.size());
    CHECK_FALSE(old.contains("careers"));
    const json first = poll("");
    CHECK(careers(first) == service->entries.size());
    CHECK(first.at("slots") == old.at("slots"));
    const std::string key = first.at("careers");
    const json second = poll(key);
    CHECK(careers(second) == 0);
    CHECK(second.at("careers") == key);
    json filled = second.at("slots");
    for (std::size_t i = 0; i < filled.size(); ++i) filled[i]["career"] = first.at("slots").at(i).at("career");
    CHECK(filled == first.at("slots"));  // nothing else is left out
    CHECK(second.at("career") == first.at("career"));  // the player's own always comes
    CHECK(careers(poll(std::nullopt)) == service->entries.size());
    REQUIRE(service->ledger->settle("made-up battle", {{service->names.begin()->second, 40}}));
    const json paid = poll(key);
    CHECK(careers(paid) == service->entries.size());
    CHECK(paid.at("careers") != key);
    CHECK(careers(poll(paid.at("careers").get<std::string>())) == 0);
}

TEST_CASE("sizes: when captains of one side leave, others may fill it or move over to it") {
    MadeUpLobby lobby;
    lobby.options.min_per_team = 8;
    lobby.options.rules = rules_with({{"teamSize", 8}, {"anyRate", 8}, {"copiesPerShip", 3}, {"pickMode", "free"}, {"teamCap", 1000}, {"brSpread", 900}});
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    Crowd crowd{*service, now, {}};
    crowd.come(12);
    CHECK(crowd.sit() == 12);
    const auto tokens = crowd.tokens;
    int gone = 0;
    for (const std::string& token : tokens)
        if (gone < 4 && service->seats.at(service->player(token)->account) == 1) {
            crowd.tokens.erase(std::find(crowd.tokens.begin(), crowd.tokens.end(), token));
            service->disconnect(token);
            ++gone;
        }
    REQUIRE(service->counts().second == std::array<int, 2>{6, 2});
    now += 10;
    const std::string moves = crowd.tokens[0];
    REQUIRE(service->request(moves, {{"action", "state"}}).at("seat") == 0);
    service->request(moves, {{"action", "seat"}, {"team", 1}});
    CHECK(service->counts().second == std::array<int, 2>{5, 3});
    crowd.come(3);
    CHECK(crowd.sit() == 11);
    CHECK(service->counts().second == std::array<int, 2>{6, 5});
}

TEST_CASE("sizes: a captain who sits down during a free pick has until its end to pick, too") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.rules = rules_with({{"teamSize", 5}, {"anyRate", 5}, {"copiesPerShip", 3}, {"pickMode", "free"}, {"teamCap", 1000}, {"brSpread", 900}});
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    Crowd crowd{*service, now, {}};
    crowd.come(2);
    CHECK(crowd.sit() == 2);
    service->step(now);
    crowd.come(1);
    now += 2;
    CHECK(crowd.sit() == 3);
    const auto pick = [&](std::size_t who) {
        const json draft = service->request(crowd.tokens[who], {{"action", "state"}}).at("draft");
        return service->request(crowd.tokens[who], {{"action", "pick"}, {"hull", draft.at("legalPicks").at(0)}});
    };
    pick(0);
    CHECK(pick(1).at("phase") == "draft-picks");  // the newcomer has none yet
    CHECK(pick(2).at("phase") == "loadout");       // now everyone has
}

TEST_CASE("sizes: a captain who sat out and takes a bot sails") {
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.max_players = 16;
    lobby.options.rules = big_then_small(false);
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    Crowd crowd{*service, now, {}};
    crowd.come(14);
    CHECK(crowd.sit() == 14);
    const auto tokens = crowd.tokens;
    int gone = 0;
    for (const std::string& token : tokens)
        if (gone < 5 && service->seats.at(service->player(token)->account) == 1) {
            crowd.tokens.erase(std::find(crowd.tokens.begin(), crowd.tokens.end(), token));
            service->disconnect(token);
            ++gone;
        }
    crowd.next_round();
    now += 13;
    service->step(now);
    REQUIRE(service->mode == "coastal");
    CHECK(service->resting.size() == 2);  // seven against five ships; the other side has two
    until_loading(*service, now, crowd.tokens);
    write_file_atomic(service->directory / "active.roster.state", state_file(service->generation, 0, service->entries));
    service->step(now);
    REQUIRE(service->phase == "active");
    std::string waits;
    for (const std::string& token : crowd.tokens)
        if (service->request(token, {{"action", "state"}}).contains("sitsOut")) waits = token;
    REQUIRE_FALSE(waits.empty());
    long long bot = -1;
    for (std::size_t i = 0; i < service->entries.size(); ++i)
        if (service->entries[i].bot && service->entries[i].team == 1) bot = static_cast<long long>(i);
    now += 5;
    const json sails = service->request(waits, {{"action", "take"}, {"slot", bot}});
    CHECK(sails.at("ownSlot") == bot);
    CHECK_FALSE(sails.contains("sitsOut"));
    CHECK(service->resting.size() == 1);
}

TEST_CASE("sizes: a bigger battle has longer to load") {
    CHECK(map_switch_seconds(2) == 8);
    CHECK(map_switch_seconds(10) == 8);  // five a side, as before
    CHECK(map_switch_seconds(16) == 11);
    CHECK(map_switch_seconds(50) == 28);
    MadeUpLobby lobby;
    lobby.options.bots = true;
    lobby.options.rules = rules_with({{"teamSize", 25}, {"anyRate", 25}, {"copiesPerShip", 9}, {"pickMode", "free"}, {"teamCap", 5000}, {"brSpread", 4900}});
    auto service = lobby.make<Scripted>();
    double& now = *lobby.now;
    service->advance();
    service->phase = "waiting";
    service->running = true;  // it sailed a round before this one
    Crowd crowd{*service, now, {}};
    crowd.come(1);
    CHECK(crowd.sit() == 1);
    until_loading(*service, now, crowd.tokens);
    REQUIRE(service->entries.size() == 50);
    now += 20;
    service->step(now);
    CHECK(service->phase == "loading");
    now += 9;
    CHECK_THROWS_AS(service->step(now), PromodError);
}
