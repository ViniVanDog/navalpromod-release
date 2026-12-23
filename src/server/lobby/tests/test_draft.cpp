// Draft: unit tests.
#include "../draft.h"
#include "support.h"

#include <cstdlib>
#include <functional>

using namespace promod;

TEST_CASE("draft: Python repr and round of floats") {
    CHECK(float_repr(125.0) == "125.0");
    CHECK(float_repr(36.6) == "36.6");
    CHECK(float_repr(0.1) == "0.1");
    CHECK(float_repr(1e16) == "1e+16");
    CHECK(float_repr(1.5e-5) == "1.5e-05");
    CHECK(float_repr(0.0001) == "0.0001");
    CHECK(float_repr(123456789012345.6) == "123456789012345.6");
    CHECK(float_repr(-2.5) == "-2.5");
    CHECK(py_round(0.25, 1) == 0.2);   // half to even on the exact binary value
    CHECK(py_round(0.35, 1) == 0.3);   // 0.35 is 0.34999...
    CHECK(py_round(14.96, 1) == 15.0);
}

TEST_CASE("draft: BR values are exact decimals") {
    CHECK(br_value(json(595)).micros == 595000000);
    CHECK(br_value(json(595)).text == "595");
    CHECK(br_value(json(595.0)).text == "595.0");
    CHECK(br_value(json(36.6)).micros == 36600000);
    CHECK(br_value(json("1.5e2")).micros == 150000000);
    for (const json& bad : {json(0), json(-1), json("x"), json("nan"), json(true), json(nullptr)})
        CHECK_THROWS_AS(br_value(bad), PromodError);
}

static json pool(std::initializer_list<std::tuple<const char*, int, double>> ships) {
    json out = json::array();
    for (const auto& [preset, rate, br] : ships)
        out.push_back({{"preset", preset}, {"name", preset}, {"rate", rate}, {"br", br}, {"templateId", 1}});
    return out;
}

TEST_CASE("draft: 2/2/1 lineups, bans and legal picks (values from the Python validator)") {
    json rules = {{"sets", {{"t", {{"rates", {3, 4, 5}}, {"mode", "at-or-below"}, {"teamCap", 40}}}}},
                  {"excludedPresets", json::array()}};
    const json ships = pool({{"A", 3, 15}, {"B", 3, 12}, {"C", 3, 10}, {"D", 4, 8}, {"E", 4, 7}, {"F", 4, 5}, {"G", 5, 3},
                             {"H", 5, 2}});
    const auto v = set_validator(rules, "t", ships);
    CHECK(v->lineups.size() == 9);
    CHECK(v->lineups[0] == std::vector<std::string>{"A", "C", "D", "F", "H"});
    CHECK(v->legal_picks(0, {{{"A", "B"}, {}}}, {}).empty());  // A+B leaves nothing under 40
    CHECK(v->completion().witnesses[1] == std::vector<std::string>{"A", "C", "D", "F", "H"});
    CHECK_THROWS_WITH_AS(v->legal_picks(0, {{{"A", "A"}, {}}}, {}), "duplicate hull within team", PromodError);
    CHECK_THROWS_WITH_AS(v->completion({{{"A"}, {}}}, {"A"}), "picked hull is banned", PromodError);
    CHECK_THROWS_WITH_AS(v->completion({}, {"Z"}), "unknown or ineligible hull ID", PromodError);
    // A minimum: the picks that would leave the team under it are locked.
    CHECK(v->floor == 0);
    rules["sets"]["t"]["brSpread"] = 3;
    const auto spread = set_validator(rules, "t", ships);
    CHECK(spread->floor == 37000000);
    CHECK(spread->lineups.size() == 8);
    CHECK(v->legal_picks(0, {{{"B", "C", "E", "F"}, {}}}, {}) == std::vector<std::string>{"G", "H"});
    CHECK(spread->legal_picks(0, {{{"B", "C", "E", "F"}, {}}}, {}) == std::vector<std::string>{"G"});
    rules["sets"]["t"].erase("brSpread");
    rules["sets"]["t"]["mode"] = "exact";
    rules["sets"]["t"]["teamCap"] = 35;
    CHECK_THROWS_WITH_AS(set_validator(rules, "t", ships), "t: no legal team exact 35 BR", PromodError);
    rules["sets"]["t"]["teamCap"] = 37;
    const auto exact = set_validator(rules, "t", ships);
    CHECK(exact->lineups.size() == 2);
    CHECK(exact->legal_picks(1, {{{}, {"C"}}}, {}) == (std::vector<std::string>{"B", "D", "E", "F", "G", "H"}));
}

TEST_CASE("draft: excluded presets never reach a pool (the Mortar Brig stays out)") {
    // The shipped rules: BrigMR is the Mortar Brig (template 267), a 13-inch
    // mortar on a brig; Victory is the event copy of Victory 1765.
    const json shipped = read_json(fs::path(__FILE__).parent_path().parent_path().parent_path() / "data" / "draft_rules.json");
    const json& excluded = shipped.at("excludedPresets");
    CHECK(std::find(excluded.begin(), excluded.end(), "BrigMR") != excluded.end());
    CHECK(std::find(excluded.begin(), excluded.end(), "Victory") != excluded.end());
    // An excluded hull is no pick, whatever its rate and BR.
    json rules = {{"sets", {{"t", {{"rates", {3, 4, 5}}, {"mode", "at-or-below"}, {"teamCap", 40}}}}},
                  {"excludedPresets", {"H"}}};
    const auto v = set_validator(rules, "t", pool({{"A", 3, 15}, {"B", 3, 12}, {"C", 3, 10}, {"D", 4, 8}, {"E", 4, 7},
                                                    {"F", 4, 5}, {"G", 5, 3}, {"H", 5, 2}}));
    CHECK_THROWS_WITH_AS(v->completion({{{"H"}, {}}}, {}), "unknown or ineligible hull ID", PromodError);
    // A set's own list leaves it out of that set only.
    const json ships = pool({{"A", 3, 15}, {"B", 3, 12}, {"C", 3, 10}, {"D", 4, 8}, {"E", 4, 7}, {"F", 4, 5}, {"G", 5, 3}, {"H", 5, 2}});
    rules["excludedPresets"] = json::array();
    rules["sets"]["u"] = rules["sets"]["t"];
    rules["sets"]["t"]["excludedPresets"] = {"H"};
    CHECK(set_validator(rules, "t", ships)->ships.count("H") == 0);
    CHECK(set_validator(rules, "u", ships)->ships.count("H") == 1);
    CHECK(excluded_preset(shipped, "frigates", "Hercules"));
    CHECK_FALSE(excluded_preset(shipped, "coastal", "Hercules"));
}

TEST_CASE("draft: hidden bans that clash keep one, drawn") {
    json rules = read_json(fs::path(__FILE__).parent_path().parent_path().parent_path() / "data" / "draft_rules.json");
    rules["sets"] = {{"t", {{"rates", {3, 4, 5}}, {"mode", "at-or-below"}, {"teamCap", 40}}}};
    rules["excludedPresets"] = json::array();
    rules["hiddenBans"] = true;
    // Banning A or B alone leaves a legal 2/2/1 draft; both leave one rate-3 hull.
    const auto v = set_validator(rules, "t", pool({{"A", 3, 15}, {"B", 3, 12}, {"C", 3, 10}, {"D", 4, 8}, {"E", 4, 7},
                                                    {"F", 4, 5}, {"G", 5, 3}, {"H", 5, 2}}));
    const std::map<std::string, std::string> names{{"a", "Ana"}, {"b", "Bo"}, {"s", "Spec"}};
    int dropped_first = 0, dropped_second = 0;
    for (int seed = 0; seed < 16; ++seed) {
        RoundDraft draft(v, rules, {{"a", 0}, {"b", 1}}, "seed" + std::to_string(seed), 0, std::string("t"));
        REQUIRE(draft.bannable == std::set<std::string>{"A", "B"});
        draft.nominate(0, "a", "A", 1);
        CHECK(draft.phase == "bans");
        const json own = draft.public_view("a", 0, names, 1);
        const json other = draft.public_view("b", 1, names, 1);
        const json spectator = draft.public_view("s", std::nullopt, names, 1);
        CHECK(own.at("teams")[0].at("nomination") == "A");
        CHECK(other.at("teams")[0].at("nomination").is_null());      // hidden from the other team
        CHECK(spectator.at("teams")[0].at("nomination").is_null());  // and from spectators
        // Team 1's options do not depend on team 0's hidden nomination.
        CHECK(draft.ban_options(1) == std::vector<std::string>{"A", "B"});
        draft.nominate(1, "b", "B", 2);
        CHECK(draft.phase != "bans");
        REQUIRE(draft.bans.size() == 1);
        (draft.bans[0] == "A" ? dropped_second : dropped_first) += 1;
        CHECK(v->completion({}, draft.bans).feasible);
        // Once both have nominated, everyone sees both (the dropped one as "").
        const json after = draft.public_view("s", std::nullopt, names, 2);
        CHECK(after.at("teams")[0].at("nomination") == *draft.nominations[0]);
        CHECK(after.at("teams")[1].at("nomination") == *draft.nominations[1]);
    }
    CHECK(dropped_first > 0);
    CHECK(dropped_second > 0);
}

static json ban_rules(bool hidden, const char* banner) {
    json rules = {{"sets", {{"t", {{"rates", {3, 4, 5}}, {"mode", "at-or-below"}, {"teamCap", 1000},
                                    {"bans", {{"perTeam", 2}, {"upperShare", 1}}}}}}},
                  {"excludedPresets", json::array()},
                  {"phaseSeconds", {{"bans", 30.0}, {"pick", 20.0}, {"claim", 15.0}, {"loadout", 90.0}}},
                  {"hiddenBans", hidden}, {"banner", banner}};
    return rules;
}

static const json& ban_pool() {
    static const json ships = pool({{"A", 3, 15}, {"B", 3, 14}, {"C", 3, 13}, {"D", 3, 12}, {"E", 4, 8}, {"F", 4, 7},
                                    {"G", 4, 6}, {"H", 4, 5}, {"I", 5, 3}, {"J", 5, 2}});
    return ships;
}

static bool has(const std::vector<std::string>& list, const std::string& item) {
    return std::find(list.begin(), list.end(), item) != list.end();
}

// Someone seated on that team other than who.
static std::string other_than(const Seats& seats, const std::string& who, int team) {
    for (const auto& [account, seat] : seats)
        if (seat == team && account != who) return account;
    return "";
}

TEST_CASE("draft: hidden bans stay hidden until both teams lock; a captain bans every round") {
    const json rules = ban_rules(true, "captain");
    const Seats seats = {{"a1", 0}, {"a2", 0}, {"b1", 1}, {"b2", 1}};
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    REQUIRE(draft.hidden_bans);
    REQUIRE(draft.captain_bans);
    const std::string captain0 = *draft.banner[0], captain1 = *draft.banner[1];
    const std::string other0 = captain0 == "a1" ? "a2" : "a1";
    const std::map<std::string, std::string> names;

    draft.nominate(0, captain0, "A", 1);
    const json seen_by_b = draft.public_view(captain1, 1, names, 1);
    CHECK(seen_by_b["teams"][0]["nomination"].is_null());
    CHECK(seen_by_b["teams"][0]["nominated"] == true);
    CHECK(seen_by_b["hiddenBans"] == true);
    CHECK(draft.public_view(captain0, 0, names, 1)["teams"][0]["nomination"] == "A");
    CHECK(draft.public_view("watcher", std::nullopt, names, 1)["teams"][0]["nomination"].is_null());
    CHECK(has(draft.ban_options(1), "A"));  // team B can't tell that A is taken

    draft.nominate(1, captain1, "A", 2);  // the same ship: one ban
    CHECK(draft.bans == std::vector<std::string>{"A"});
    CHECK(draft.ban_round == 1);
    CHECK(draft.banner[0] == captain0);  // the captain bans again
    CHECK(draft.banner[1] == captain1);

    // The captain leaves: the ban passes to the teammate, not to the AI.
    draft.tick(3, Seats{{other0, 0}, {"b1", 1}, {"b2", 1}});
    CHECK(draft.banner[0] == other0);
    CHECK(!draft.nominations[0]);
    draft.nominate(0, other0, "B", 4);
    CHECK(!draft.ban_by_ai[0]);
}

TEST_CASE("draft: visible bans show at once; a new drawn player bans each round") {
    const json rules = ban_rules(false, "rotating");
    const Seats seats = {{"a1", 0}, {"a2", 0}, {"b1", 1}, {"b2", 1}};
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    CHECK(!draft.hidden_bans);
    CHECK(!draft.captain_bans);
    const std::string first0 = *draft.banner[0], first1 = *draft.banner[1];
    const std::map<std::string, std::string> names;
    draft.nominate(0, first0, "A", 1);
    CHECK(draft.public_view(first1, 1, names, 1)["teams"][0]["nomination"] == "A");
    CHECK(!has(draft.ban_options(1), "A"));  // seen, so not offered twice
    draft.nominate(1, first1, "B", 2);
    CHECK(draft.bans == std::vector<std::string>{"A", "B"});
    CHECK(draft.banner[0] != first0);
    CHECK(draft.banner[1] != first1);
}

TEST_CASE("draft: the banner's ban options are worked out once per ban state, not on every poll") {
    for (const bool hidden : {false, true}) {
        CAPTURE(hidden);
        const json rules = ban_rules(hidden, "captain");
        const Seats seats = {{"a1", 0}, {"a2", 0}, {"b1", 1}, {"b2", 1}};
        RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
        const std::string captain0 = *draft.banner[0], captain1 = *draft.banner[1];
        const std::map<std::string, std::string> names;
        const auto options = [&](const std::string& who, int team) {
            const json view = draft.public_view(who, team, names, 1);
            CHECK(view.at("banOptions") == json(draft.ban_options(team)));  // what a fresh check gives
            return view.at("banOptions");
        };
        const json first = options(captain1, 1);
        CHECK(draft.ban_option_builds() == 1);
        for (int poll = 0; poll < 5; ++poll) CHECK(options(captain1, 1) == first);
        CHECK(draft.ban_option_builds() == 1);
        options(captain0, 0);  // the other team's banner: its own
        CHECK(draft.ban_option_builds() == 2);
        CHECK_FALSE(draft.public_view(other_than(seats, captain1, 1), 1, names, 1).contains("banOptions"));
        // Team A's nomination: seen by team B's options only when bans are visible.
        draft.nominate(0, captain0, "A", 1);
        const json after = options(captain1, 1);
        CHECK(draft.ban_option_builds() == (hidden ? 2 : 3));
        CHECK(has(after.get<std::vector<std::string>>(), "A") == hidden);
        // The bans settle: new options for the next round.
        draft.nominate(1, captain1, "B", 2);
        REQUIRE(draft.phase == "bans");
        const long long before = draft.ban_option_builds();
        const json next = options(captain1, 1);
        CHECK(draft.ban_option_builds() == before + 1);
        CHECK(!has(next.get<std::vector<std::string>>(), "A"));
        CHECK(!has(next.get<std::vector<std::string>>(), "B"));
    }
}

TEST_CASE("draft: hidden bans that together leave no legal team keep only one") {
    // Only two rate-5 hulls exist, so banning both leaves no 2/2/1 team.
    const json rules = ban_rules(true, "rotating");
    const Seats seats = {{"a1", 0}, {"b1", 1}};
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    draft.nominate(0, "a1", "I", 1);
    draft.nominate(1, "b1", "J", 2);
    REQUIRE(draft.bans.size() == 1);
    CHECK((draft.bans[0] == "I" || draft.bans[0] == "J"));
}

TEST_CASE("draft: interleaved bans: ban, 2 picks, ban, 3 picks; a picked ship can't be banned") {
    json rules = ban_rules(false, "captain");
    rules["banOrder"] = "interleaved";
    const Seats seats = {{"a1", 0}, {"a2", 0}, {"b1", 1}, {"b2", 1}};
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    REQUIRE(draft.interleaved);
    CHECK(draft.phase == "bans");
    const std::string captain0 = *draft.banner[0], captain1 = *draft.banner[1];
    draft.nominate(0, captain0, "A", 1);
    draft.nominate(1, captain1, "B", 2);
    CHECK(draft.phase == "picks");
    CHECK(draft.pick_limit() == 2);
    draft.pick(0, *draft.picker(0), "C", 3);
    draft.pick(0, *draft.picker(0), "E", 4);
    CHECK(!draft.picking(0));  // team A waits for the second ban round
    CHECK(draft.phase == "picks");
    draft.pick(1, *draft.picker(1), "D", 5);
    draft.pick(1, *draft.picker(1), "F", 6);
    CHECK(draft.phase == "bans");
    CHECK(draft.ban_round == 1);
    CHECK(draft.banner[0] == captain0);
    const auto options = draft.ban_options(0);
    for (const char* picked : {"C", "D", "E", "F"}) CHECK(!has(options, picked));
    CHECK_THROWS_AS(draft.nominate(0, captain0, "C", 7), PromodError);
    draft.nominate(0, captain0, "G", 7);
    draft.nominate(1, captain1, "H", 8);
    CHECK(draft.bans == std::vector<std::string>{"A", "B", "G", "H"});
    CHECK(draft.pick_limit() == 5);
    CHECK(draft.public_view(captain0, 0, {}, 8)["banOrder"] == "interleaved");
    // Two players a team: the last three seats have nobody, so the AI picks them at once.
    CHECK(draft.picks[0].size() == 5);
    CHECK(draft.picks[1].size() == 5);
    CHECK(draft.phase == "loadout");
}

TEST_CASE("draft: bans first is the default") {
    const json rules = ban_rules(false, "rotating");
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, Seats{{"a1", 0}, {"b1", 1}}, "seed", 0, std::string("t"));
    CHECK(!draft.interleaved);
    draft.nominate(0, "a1", "A", 1);
    draft.nominate(1, "b1", "B", 2);
    CHECK(draft.phase == "bans");
    CHECK(draft.ban_round == 1);
}

namespace {

// ban_preview as it was before the bitsets: sets of presets, and every
// lineup walked for each count. The reference the faster one must match.
json reference_ban_preview(const DraftValidator& validator, const std::array<std::string, 2>& nominations,
                           const std::vector<std::string>& prior) {
    const auto as_set = [](const std::vector<std::string>& list) { return std::set<std::string>(list.begin(), list.end()); };
    const std::set<std::string> baseline = as_set(validator.legal_picks(0, {}, prior));
    json individual = json::array();
    for (const std::string& hull : nominations) {
        std::vector<std::string> bans = prior;
        if (!hull.empty()) bans.push_back(hull);
        const DraftResult result = validator.completion({}, bans);
        const std::set<std::string> allowed = as_set(validator.legal_picks(0, {}, bans));
        json lost = json::array();
        if (result.feasible)
            for (const std::string& p : baseline)
                if (!allowed.count(p) && p != hull) lost.push_back(p);
        individual.push_back({{"hull", hull}, {"feasible", result.feasible}, {"indirectlyUnavailable", lost}});
    }
    std::vector<std::string> bans = prior;
    for (const std::string& hull : nominations)
        if (!hull.empty()) bans.push_back(hull);
    const DraftResult result = validator.completion({}, bans);
    const bool distinct = !(!nominations[0].empty() && !nominations[1].empty() && nominations[0] == nominations[1]);
    const std::set<std::string> allowed = as_set(validator.legal_picks(0, {}, bans));
    const std::string rule = validator.mode == "exact" ? "exactly" : "at or below";
    const std::set<std::string> prior_set = as_set(prior), ban_set = as_set(bans);
    const auto clear_of = [&](const std::set<std::string>& set) {
        long long count = 0;
        for (const auto& team : validator.lineups) {
            bool hit = false;
            for (const std::string& p : team) hit = hit || set.count(p);
            count += !hit;
        }
        return count;
    };
    json baseline_unavailable = json::array(), combined = json::array();
    for (const auto& [preset, ship] : validator.ships)
        if (!baseline.count(preset)) baseline_unavailable.push_back(preset);
    if (result.feasible)
        for (const std::string& p : baseline)
            if (!allowed.count(p) && !ban_set.count(p)) combined.push_back(p);
    return json{{"ready", !nominations[0].empty() && !nominations[1].empty()},
                {"feasible", result.feasible && distinct},
                {"reason", !distinct ? "Choose two different hulls: each team must use a distinct shared ban."
                           : result.feasible ? ""
                                             : "Both teams need five ships in 2/2/1 " + rule + " " + validator.cap.text +
                                                   " BR; these bans leave no legal completion."},
                {"startingCompletions", clear_of(prior_set)},
                {"remainingCompletions", clear_of(ban_set)},
                {"individual", individual},
                {"baselineUnavailable", baseline_unavailable},
                {"combinedUnavailable", combined}};
}

// Calls both; a refusal must be the same refusal.
std::string preview_or_error(const std::function<json()>& preview) {
    try {
        return preview().dump();
    } catch (const PromodError& error) {
        return std::string("error: ") + error.what();
    }
}

}  // namespace

TEST_CASE("draft: the ban preview counts lineups with bitsets and says what it said before") {
    json rules = {{"sets", {{"t", {{"rates", {3, 4, 5}}, {"mode", "at-or-below"}, {"teamCap", 50}, {"brSpread", 6}}}}},
                  {"excludedPresets", json::array()}};
    // Six hulls a rate: hundreds of lineups, more than one 64-bit word.
    const json ships = pool({{"A", 3, 15}, {"B", 3, 14}, {"C", 3, 13}, {"D", 3, 12}, {"E", 3, 11}, {"F", 3, 10},
                             {"G", 4, 9}, {"H", 4, 8}, {"I", 4, 7.5}, {"J", 4, 7}, {"K", 4, 6}, {"L", 4, 5},
                             {"M", 5, 4}, {"N", 5, 3.5}, {"O", 5, 3}, {"P", 5, 2.5}, {"Q", 5, 2}, {"R", 5, 1}});
    const auto v = set_validator(rules, "t", ships);
    REQUIRE(v->lineups.size() > 128);
    std::vector<std::string> hulls{""};
    for (const auto& [preset, ship] : v->ships) hulls.push_back(preset);
    const std::vector<std::vector<std::string>> priors = {{}, {"A"}, {"A", "G"}, {"M", "N", "O", "P"}, {"Q", "R", "M", "N", "O"}};
    long long compared = 0;
    for (const auto& prior : priors)
        for (const std::string& first : hulls)
            for (const std::string& second : hulls) {
                const std::array<std::string, 2> nominations{first, second};
                CAPTURE(first);
                CAPTURE(second);
                CHECK(preview_or_error([&] { return ban_preview(*v, nominations, prior); }) ==
                      preview_or_error([&] { return reference_ban_preview(*v, nominations, prior); }));
                ++compared;
            }
    CHECK(compared == 5 * 19 * 19);
    CHECK(v->lineups_without({}) == static_cast<long long>(v->lineups.size()));
    CHECK(v->lineups_without({"unknown"}) == static_cast<long long>(v->lineups.size()));
}

TEST_CASE("draft: the state's ban impact and legal picks are kept until a ban or a pick") {
    const json rules = ban_rules(false, "rotating");
    const Seats seats = {{"a1", 0}, {"b1", 1}};
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    draft.nominate(0, "a1", "A", 1);
    draft.nominate(1, "b1", "E", 2);
    draft.nominate(0, "a1", "B", 3);
    draft.nominate(1, "b1", "F", 4);
    REQUIRE(draft.phase == "picks");
    const std::map<std::string, std::string> names;
    const auto expect = [&](const json& view) {
        CHECK(view.at("banImpact") ==
              ban_preview(*draft.validator, {draft.nominations[0].value_or(""), draft.nominations[1].value_or("")}, draft.bans));
        if (view.contains("legalPicks")) CHECK(view.at("legalPicks") == draft.legal(view.at("turn").get<int>()));
    };
    const json first = draft.public_view("a1", 0, names, 5);
    REQUIRE(first.contains("legalPicks"));
    expect(first);
    CHECK(draft.public_view("a1", 0, names, 5) == first);
    expect(draft.public_view("b1", 1, names, 5));
    draft.pick(0, *draft.picker(0), first.at("legalPicks").at(0), 6);
    const json after = draft.public_view("a1", 0, names, 6);
    expect(after);
    expect(draft.public_view("b1", 1, names, 6));
    // Changed by hand (as a test may): still worked out from what it is now.
    draft.bans.pop_back();
    expect(draft.public_view("a1", 0, names, 6));
    draft.nominations[0] = "I";
    expect(draft.public_view("b1", 1, names, 6));
}
