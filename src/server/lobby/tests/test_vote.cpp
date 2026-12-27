// The votes after a round's results, on the set and then on the map: what they
// offer, who votes, what wins, and how long they take.
#include "lobby_fixture.h"

using namespace promod;
using namespace promod::test;

namespace {

// A lobby just past a coastal round at "a", with coastal arenas a-d and, when
// `sets`, frigates arenas e-g, and captains seated on both sides.
struct Voting {
    MadeUpLobby lobby;
    std::unique_ptr<Scripted> service;
    std::map<std::string, std::string> tokens;

    explicit Voting(double seconds = 20, bool sets = true, const std::set<std::string>& without_land = {}) {
        json maps = json::parse(read_file(lobby.options.catalogue));
        const json one = maps["maps"][0];
        maps["maps"] = json::array();
        for (const char* id : {"a", "b", "c", "d", "e", "f", "g"}) {
            const bool frigates = id[0] >= 'e';
            if (frigates && !sets) continue;
            json arena = one;
            arena["id"] = id;
            arena["name"] = std::string("Bay ") + id;
            maps["maps"].push_back(arena);
        }
        std::ofstream(lobby.options.catalogue, std::ios::binary) << maps.dump();
        lobby.options.vote_seconds = seconds;
        lobby.options.arena_ready = [without_land](const std::string& id) { return without_land.count(id) == 0; };
        service = lobby.make<Scripted>();
        if (sets) {
            service->modes = {"coastal", "frigates"};
            // The made-up hulls are coastal ones: the second set sails them too, under its own name.
            const json label = service->rules["sets"]["frigates"]["label"];
            service->rules["sets"]["frigates"] = service->rules["sets"]["coastal"];
            service->rules["sets"]["frigates"]["label"] = label;
            for (json& arena : service->maps) arena["modes"] = {arena["id"] >= json("e") ? "frigates" : "coastal"};
        }
        service->go_to("coastal", 0);
        service->phase = "waiting";
        for (const char* name : {"ana", "bea", "cid", "visitor"})
            tokens[name] = service->connect(name, name, 0, "10.0.0.1", *lobby.now, ordered_json::object()).first;
        int team = 0;
        for (const char* name : {"ana", "bea", "cid"}) service->request(tokens[name], {{"action", "seat"}, {"team", team++ % 2}});
        service->phase = "results";
        service->phase_deadline = *lobby.now + service->intermission;
        service->vote_due = true;
    }
    // The results are over: the vote on the set.
    Voting& begun() { after(service->intermission); return *this; }
    // Everyone's vote for a set, and so on to its maps.
    Voting& on_map(const std::string& set) {
        begun();
        for (const char* name : {"ana", "bea", "cid"}) cast_set(name, set);
        after(0);
        return *this;
    }
    json view(const std::string& who) { return service->request(tokens[who], {{"action", "state"}}).value("vote", json()); }
    json cast_set(const std::string& who, const std::string& set) {
        return service->request(tokens[who], {{"action", "vote"}, {"set", set}}).at("vote");
    }
    json cast(const std::string& who, const std::string& map) {
        return service->request(tokens[who], {{"action", "vote"}, {"map", map}}).at("vote");
    }
    // What the running vote offers, in order: sets or maps.
    std::vector<std::string> offered() {
        std::vector<std::string> out;
        const json shown = view("ana");
        for (const json& choice : shown.at("choices")) out.push_back(choice.at(shown.at("on") == "set" ? "set" : "map"));
        return out;
    }
    std::string next() { return service->mode + " " + service->arena().at("id").get<std::string>(); }
    void after(double seconds) {
        *lobby.now += seconds;
        for (auto& [token, player] : service->sessions) player.seen = *lobby.now;
        service->step(*lobby.now);
    }
};

}  // namespace

using Names = std::vector<std::string>;
static std::set<std::string> any_order(const Names& names) { return {names.begin(), names.end()}; }

TEST_CASE("vote: after the results the set, then its maps; not the one just fought, only with land") {
    Voting v;
    v.after(v.service->intermission - 1);
    CHECK(v.view("ana").is_null());  // the results have the screen to themselves
    v.after(1);
    CHECK(v.view("ana").at("on") == "set");
    CHECK(v.offered() == Names{"frigates", "coastal"});  // the rotation's next first
    const json first = v.view("ana").at("choices").at(0);
    CHECK(first.at("setLabel") == v.service->rules.at("sets").at("frigates").at("label"));
    CHECK(first.at("rates") == v.service->rules.at("sets").at("frigates").at("rates"));
    for (const char* name : {"ana", "bea", "cid"}) v.cast_set(name, "coastal");
    v.after(0);
    CHECK(v.view("ana").at("on") == "map");
    CHECK(v.service->phase == "results");
    CHECK(v.offered().size() == 3);
    CHECK(any_order(v.offered()) == std::set<std::string>{"b", "c", "d"});
    CHECK(v.view("ana").at("voted") == 0);  // a vote of its own
    CHECK(v.view("ana").at("choices").at(0).at("name") == "Bay " + v.offered()[0]);
    Voting dry(20, true, {"b", "e", "f"});
    CHECK(any_order(dry.on_map("coastal").offered()) == std::set<std::string>{"c", "d"});
    // A set without land is not offered; the other one then needs no vote.
    Voting one_set(20, true, {"e", "f", "g"});
    CHECK(one_set.begun().view("ana").at("on") == "map");
}

TEST_CASE("vote: twelve maps at most") {
    Voting v(20, false);
    for (int i = 0; i < 12; ++i) {
        json arena = v.service->maps.back();
        arena["id"] = "more" + std::to_string(i);
        v.service->maps.push_back(arena);
    }
    CHECK(v.begun().offered().size() == 12);
    CHECK(any_order(v.offered()).size() == 12);  // none twice
    CHECK(any_order(v.offered()).count("a") == 0);
}

TEST_CASE("vote: by turns a favourite, from the server's own history, and one at random") {
    Voting v(20, false);
    v.begun();
    Ledger& ledger = *v.service->ledger;
    const auto offer = [&] {
        v.service->vote_on_map("coastal", *v.lobby.now);
        Names out;
        const json shown = v.view("ana");
        for (const json& choice : shown.at("choices")) out.push_back(choice.at("map").get<std::string>() + " " + choice.at("why").get<std::string>());
        return out;
    };
    // Nothing known yet: nobody's favourite.
    CHECK(v.view("ana").at("choices").at(0).at("why") == "");
    CHECK(v.view("ana").at("choices").at(1).at("why") == "random");
    // b: often offered, 6 of 40 votes; c: 4 of 6, the favourite though it has fewer; d: never voted for.
    ledger.add_history("coastal", "b", {6, 40});
    ledger.add_history("coastal", "c", {4, 6});
    ledger.add_history("coastal", "d", {0, 30});
    std::set<Names> offers;
    for (int i = 0; i < 40; ++i) offers.insert(offer());
    CHECK(offers == std::set<Names>{{"c favourite", "b random", "d "}, {"c favourite", "d random", "b favourite"}});
    // Another set's history is its own.
    ledger.add_history("line", "c", {0, 1000});
    CHECK(offer().front() == "c favourite");
}

TEST_CASE("vote: the votes cast on maps are kept, over a restart too") {
    Voting v;
    const Names coastal = v.on_map("coastal").offered();
    v.cast("ana", coastal[1]);
    v.cast("bea", coastal[1]);
    v.cast("cid", coastal[2]);
    v.after(0);
    Ledger again(v.service->directory / "promod.sqlite3");
    auto kept = again.arena_history();
    CHECK(kept.size() == 3);  // all that was offered
    const Ledger::ArenaPast won = kept[{"coastal", coastal[1]}], passed = kept[{"coastal", coastal[0]}];
    CHECK((won.votes == 2 && won.ballots == 3));
    CHECK((passed.votes == 0 && passed.ballots == 3));
    // Later votes add up.
    again.add_history("coastal", coastal[1], {1, 4});
    kept = v.service->ledger->arena_history();
    CHECK((kept[{"coastal", coastal[1]}].votes == 3 && kept[{"coastal", coastal[1]}].ballots == 7));
    // A vote nobody cast teaches nothing.
    Voting none;
    none.on_map("coastal").after(20);
    CHECK(none.service->phase != "results");
    CHECK(none.service->ledger->arena_history().empty());
}

TEST_CASE("vote: the most votes win; a changed vote counts once; the rotation goes on from there") {
    Voting v;
    v.begun();
    v.cast_set("ana", "frigates");
    v.cast_set("bea", "coastal");
    CHECK(v.cast_set("ana", "coastal").at("voted") == 2);
    const json last = v.cast_set("cid", "frigates");
    CHECK(last.at("voted") == 3);
    CHECK(last.at("voters") == 3);
    CHECK(last.at("choices").at(0).at("yours") == true);
    CHECK(v.view("ana").at("choices").at(0).at("yours") == false);
    CHECK(v.view("ana").at("choices").at(1).at("votes") == 2);
    v.after(0);
    const Names coastal = v.offered();
    v.cast("ana", coastal[0]);
    v.cast("bea", coastal[2]);
    v.cast("cid", coastal[2]);
    v.after(0);
    CHECK(v.next() == "coastal " + coastal[2]);
    CHECK(!v.service->vote);
    v.service->advance();
    CHECK(v.next() == "frigates e");
}

TEST_CASE("vote: no votes leave it to the rotation, a tie to the one listed first") {
    Voting none;
    none.begun().after(20);
    CHECK(none.view("ana").at("on") == "map");
    CHECK(any_order(none.offered()) == std::set<std::string>{"e", "f", "g"});  // the rotation's set
    none.after(20);
    CHECK(none.next() == "frigates e");
    CHECK(none.service->phase != "results");
    // The set voted for, its map left to the rotation: not the one just fought.
    Voting half;
    half.on_map("coastal").after(20);
    CHECK(half.next() == "coastal b");
    Voting tie;
    tie.begun();
    tie.cast_set("ana", "coastal");
    tie.cast_set("bea", "frigates");
    tie.after(20);
    const Names frigates = tie.offered();
    CHECK(any_order(frigates).count("e") == 1);
    tie.cast("ana", frigates[2]);
    tie.cast("bea", frigates[1]);
    tie.after(20);
    CHECK(tie.next() == "frigates " + frigates[1]);
}

TEST_CASE("vote: only seated captains still here count, only for what is offered, only while it runs") {
    Voting v;
    CHECK_THROWS_WITH_AS(v.cast_set("ana", "coastal"), "the vote is over", PromodError);  // not begun
    v.begun();
    CHECK(v.view("visitor").at("canVote") == false);
    CHECK(v.view("ana").at("canVote") == true);
    CHECK_THROWS_WITH_AS(v.cast_set("visitor", "frigates"), "choose a team first", PromodError);
    CHECK_THROWS_AS(v.cast_set("ana", "line"), PromodError);
    CHECK_THROWS_AS(v.cast("ana", "b"), PromodError);  // a map, while the set is voted on
    CHECK_THROWS_AS(v.service->request(v.tokens["ana"], {{"action", "vote"}}), PromodError);
    v.cast_set("ana", "coastal");
    v.service->disconnect(v.tokens["ana"]);
    CHECK(v.view("bea").at("voted") == 0);
    CHECK(v.view("bea").at("voters") == 2);
    v.after(20);
    CHECK_THROWS_AS(v.cast("bea", "b"), PromodError);        // of the set that lost
    CHECK_THROWS_AS(v.cast_set("bea", "frigates"), PromodError);  // too late for the set
    v.service->phase = "waiting";
    CHECK(v.view("bea").is_null());
    CHECK_THROWS_WITH_AS(v.cast("bea", "e"), "the vote is over", PromodError);
}

TEST_CASE("vote: each lasts its time or until everyone voted; none when there is no choice") {
    Voting v;
    v.begun().after(19);
    CHECK(v.view("ana").at("on") == "set");
    v.after(1);
    CHECK(v.view("ana").at("on") == "map");
    v.after(19);
    CHECK(v.service->phase == "results");
    v.after(1);
    CHECK(v.service->phase != "results");
    Voting quick;
    quick.on_map("coastal");
    for (const char* name : {"ana", "bea"}) quick.cast(name, "b");
    quick.after(1);
    CHECK(quick.service->phase == "results");
    quick.cast("cid", "b");
    quick.after(0);
    CHECK(quick.service->phase != "results");
    CHECK(quick.next() == "coastal b");
    Voting off(0);
    CHECK(off.begun().view("ana").is_null());
    CHECK(off.service->phase != "results");
    CHECK(off.next() == "frigates e");
    // One map is no choice: with one set, and after a vote on the set.
    Voting only(20, false, {"b", "c"});
    only.begun();
    CHECK(only.view("ana").is_null());
    CHECK(only.next() == "coastal d");
    Voting single(20, true, {"e", "g"});
    single.on_map("frigates");
    CHECK(single.next() == "frigates f");
    CHECK(single.service->phase != "results");
    // Nobody seated: nobody to wait for.
    Voting empty;
    empty.service->seats.clear();
    CHECK(empty.begun().service->phase != "results");
    CHECK(empty.next() == "frigates e");
}

TEST_CASE("vote: a failed round has none") {
    Voting v;
    v.service->round_failed("broken");
    CHECK(v.begun().view("ana").is_null());
    Voting later;
    later.begun().service->round_failed("broken");
    CHECK(later.view("ana").is_null());
}

// A pack lists where in an arena a round may begin: each round draws one, and says the same to everybody.
TEST_CASE("rounds of an arena start in the places its pack lists") {
    MadeUpLobby lobby;
    json maps = json::parse(read_file(lobby.options.catalogue));
    const json places = {{10.0, 20.0}, {30.0, 40.0}, {50.0, 60.0}, {70.0, 80.0}};
    maps["maps"][0]["battleProfile"]["starts"] = places;
    std::ofstream(lobby.options.catalogue, std::ios::binary) << maps.dump();
    auto service = lobby.make<Scripted>();
    std::map<std::string, int> drawn;
    for (int round = 0; round < 400; ++round) {
        service->generation = "round-" + std::to_string(round);
        const json place = service->battle_centre();
        CHECK(place == service->battle_centre());
        ++drawn[place.dump()];
    }
    CHECK(drawn.size() == places.size());
    for (const auto& [place, times] : drawn) CHECK(times > 60);
    maps["maps"][0]["battleProfile"]["starts"] = {{10.0}};
    std::ofstream(lobby.options.catalogue, std::ios::binary) << maps.dump();
    CHECK_THROWS_AS(lobby.make<Scripted>(), PromodError);
}
