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

// Every legal team, listed one by one: what the validator counts without listing.
static std::vector<std::vector<std::string>> every_team(const DraftValidator& v) {
    std::vector<std::string> names;
    for (const auto& [preset, ship] : v.ships) names.push_back(preset);
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> team;
    const std::function<void(std::size_t, long long)> add = [&](std::size_t from, long long total) {
        if (total > v.cap.micros) return;
        if (static_cast<long long>(team.size()) == v.team_size()) {
            bool ok = total >= v.floor;
            for (const auto& [rate, count] : v.quotas) {
                long long n = 0;
                for (const std::string& p : team) n += v.ships.at(p).at("rate").dump() == rate;
                ok = ok && n == count;
            }
            if (ok) out.push_back(team);
            return;
        }
        for (std::size_t i = from; i < names.size(); ++i) {
            if (std::count(team.begin(), team.end(), names[i]) >= v.copies) continue;
            team.push_back(names[i]);
            add(i, total + br_value(v.ships.at(names[i]).at("br")).micros);
            team.pop_back();
        }
    };
    add(0, 0);
    return out;
}

// Whether a listed team holds all of these picks (each copy) and none of the bans.
static bool holds(const std::vector<std::string>& team, const std::vector<std::string>& picks, const std::vector<std::string>& bans) {
    for (const std::string& p : picks)
        if (std::count(team.begin(), team.end(), p) < std::count(picks.begin(), picks.end(), p)) return false;
    for (const std::string& b : bans)
        if (std::count(team.begin(), team.end(), b)) return false;
    return true;
}

TEST_CASE("draft: 2/2/1 lineups, bans and legal picks (values from the Python validator)") {
    json rules = {{"sets", {{"t", {{"rates", {3, 4, 5}}, {"mode", "at-or-below"}, {"teamCap", 40}}}}},
                  {"excludedPresets", json::array()}};
    const json ships = pool({{"A", 3, 15}, {"B", 3, 12}, {"C", 3, 10}, {"D", 4, 8}, {"E", 4, 7}, {"F", 4, 5}, {"G", 5, 3},
                             {"H", 5, 2}});
    const auto v = set_validator(rules, "t", ships);
    CHECK(v->lineups() == 9);
    CHECK(every_team(*v).size() == 9);
    CHECK(v->legal_picks(0, {{{"A", "B"}, {}}}, {}).empty());  // A+B leaves nothing under 40
    CHECK(v->completion().feasible);
    CHECK_THROWS_WITH_AS(v->legal_picks(0, {{{"A", "A"}, {}}}, {}), "duplicate hull within team", PromodError);
    CHECK_THROWS_WITH_AS(v->completion({{{"A"}, {}}}, {"A"}), "picked hull is banned", PromodError);
    CHECK_THROWS_WITH_AS(v->completion({}, {"Z"}), "unknown or ineligible hull ID", PromodError);
    // A minimum: the picks that would leave the team under it are locked.
    CHECK(v->floor == 0);
    rules["sets"]["t"]["brSpread"] = 3;
    const auto spread = set_validator(rules, "t", ships);
    CHECK(spread->floor == 37000000);
    CHECK(spread->lineups() == 8);
    CHECK(v->legal_picks(0, {{{"B", "C", "E", "F"}, {}}}, {}) == std::vector<std::string>{"G", "H"});
    CHECK(spread->legal_picks(0, {{{"B", "C", "E", "F"}, {}}}, {}) == std::vector<std::string>{"G"});
    rules["sets"]["t"].erase("brSpread");
    rules["sets"]["t"]["mode"] = "exact";
    rules["sets"]["t"]["teamCap"] = 35;
    CHECK_THROWS_WITH_AS(set_validator(rules, "t", ships), "t: no legal team exact 35 BR", PromodError);
    rules["sets"]["t"]["teamCap"] = 37;
    const auto exact = set_validator(rules, "t", ships);
    CHECK(exact->lineups() == 2);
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

// ban_preview the slow way: sets of presets, and every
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
    static const DraftValidator* listed_for = nullptr;  // listed once: the test asks a thousand times
    static std::vector<std::vector<std::string>> listed;
    if (listed_for != &validator) listed = every_team(validator), listed_for = &validator;
    const auto clear_of = [&](const std::set<std::string>& set) {
        long long count = 0;
        for (const auto& team : listed) {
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

TEST_CASE("draft: the ban preview counts the legal teams right and says what it said before") {
    json rules = {{"sets", {{"t", {{"rates", {3, 4, 5}}, {"mode", "at-or-below"}, {"teamCap", 50}, {"brSpread", 6}}}}},
                  {"excludedPresets", json::array()}};
    // Six hulls a rate: hundreds of teams.
    const json ships = pool({{"A", 3, 15}, {"B", 3, 14}, {"C", 3, 13}, {"D", 3, 12}, {"E", 3, 11}, {"F", 3, 10},
                             {"G", 4, 9}, {"H", 4, 8}, {"I", 4, 7.5}, {"J", 4, 7}, {"K", 4, 6}, {"L", 4, 5},
                             {"M", 5, 4}, {"N", 5, 3.5}, {"O", 5, 3}, {"P", 5, 2.5}, {"Q", 5, 2}, {"R", 5, 1}});
    const auto v = set_validator(rules, "t", ships);
    REQUIRE(v->lineups() > 128);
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
    CHECK(v->lineups_without({}) == static_cast<long long>(every_team(*v).size()));
    CHECK(v->lineups_without({"unknown"}) == static_cast<long long>(every_team(*v).size()));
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

TEST_CASE("draft: the standard sets draft as Promod 0.1.1 did, from the same seeds") {
    // Written by 0.1.1 itself: real ships and rules, captains who pick, wait
    // and leave turns to the AI, both ban orders.
    const json fixture = read_json(fs::path(__FILE__).parent_path() / "fixtures" / "standard_drafts.json");
    const json rules = load_rules(data_dir() / "draft_rules.json");
    std::map<std::string, std::shared_ptr<DraftValidator>> made;
    for (const auto& [mode, ships] : fixture.at("pools").items()) {
        made[mode] = set_validator(rules, mode, ships);
        CHECK(made[mode]->lineups() == fixture.at("teams").at(mode).get<long long>());
    }
    REQUIRE(fixture.at("drafts").size() >= 100);
    for (const json& expected : fixture.at("drafts")) {
        const std::string mode = expected.at("set");
        const int s = expected.at("seed");
        const std::string seed = mode + std::to_string(s);
        CAPTURE(seed);
        json own = rules;
        if (s % 3 == 1) own["banOrder"] = "interleaved", own["hiddenBans"] = true, own["banner"] = "captain";
        Rng rng(seed + "x");
        Seats seats;
        for (int i = 0; i < s % 6; ++i) seats["a" + std::to_string(i)] = 0;
        for (int i = 0; i < (s / 6) % 6; ++i) seats["b" + std::to_string(i)] = 1;
        RoundDraft draft(made[mode], own, seats, seed, 0, mode);
        double now = 0;
        for (int step = 0; step < 200 && draft.phase != "done"; ++step) {
            now += rng.below(3) ? 1 : 25;
            draft.tick(now, seats);
            for (int t = 0; t < 2; ++t) {
                const auto team = static_cast<std::size_t>(t);
                if (draft.phase == "bans" && draft.banner[team] && !draft.nominations[team]) {
                    const auto options = draft.ban_options(t);
                    if (!options.empty() && rng.below(2)) draft.nominate(t, *draft.banner[team], rng.choice(options), now);
                } else if (draft.picking(t) && draft.picker(t)) {
                    const auto options = draft.legal(t);
                    if (!options.empty() && rng.below(2)) draft.pick(t, *draft.picker(t), rng.choice(options), now);
                }
            }
        }
        CHECK(json(draft.bans) == expected.at("bans"));
        CHECK(json(draft.picks) == expected.at("picks"));
        CHECK(json(draft.claims) == expected.at("claims"));
        CHECK(draft.phase == expected.at("phase"));
    }
}

TEST_CASE("draft: other team sizes, repeated ships and any-rate teams match a full list of teams") {
    const json ships = pool({{"A", 3, 15}, {"B", 3, 13}, {"C", 3, 10.5}, {"D", 4, 8}, {"E", 4, 7}, {"F", 4, 5.5},
                             {"G", 5, 4}, {"H", 5, 2}, {"I", 6, 1.5}, {"J", 6, 1}});
    const json base = {{"rates", {3, 4, 5}}, {"places", {3, 4, 5}}, {"mode", "at-or-below"}};
    const auto with = [&](json more) { json out = base; out.update(more); return out; };
    const std::vector<json> cases = {
        with({{"teamCap", 15}, {"teamSize", 1}, {"shipsPerRate", {{"3", 1}}}, {"rates", {3}}}),
        with({{"teamCap", 52}, {"teamSize", 7}, {"shipsPerRate", {{"3", 2}, {"4", 2}, {"5", 2}, {"6", 1}}}, {"rates", {3, 4, 5, 6}}}),
        with({{"teamCap", 60}, {"brSpread", 9}, {"teamSize", 6}, {"copiesPerShip", 2}, {"shipsPerRate", {{"3", 3}, {"4", 2}, {"5", 1}}}}),
        with({{"teamCap", 45}, {"teamSize", 6}, {"copiesPerShip", 6}, {"shipsPerRate", {{"3", 1}, {"4", 4}, {"5", 1}}}}),
        with({{"teamCap", 40}, {"brSpread", 5}, {"teamSize", 6}, {"anyRate", 6}, {"copiesPerShip", 3}}),
        with({{"teamCap", 44}, {"mode", "exact"}, {"teamSize", 6}, {"anyRate", 6}, {"copiesPerShip", 2}})};
    Rng rng("sizes");
    for (std::size_t n = 0; n < cases.size(); ++n) {
        CAPTURE(n);
        const json rules = {{"sets", {{"t", cases[n]}}}, {"excludedPresets", json::array()}};
        const auto v = set_validator(rules, "t", ships);
        const auto teams = every_team(*v);
        REQUIRE(!teams.empty());
        CHECK(v->lineups() == static_cast<long long>(teams.size()));
        for (int round = 0; round < 60; ++round) {
            // Picks from one legal team, so they are possible together; bans from the rest.
            auto picks = rng.shuffled(teams[static_cast<std::size_t>(rng.below(teams.size()))]);
            picks.resize(static_cast<std::size_t>(rng.below(picks.size() + 1)));
            std::vector<std::string> bans;
            for (const auto& [preset, ship] : v->ships)
                if (!std::count(picks.begin(), picks.end(), preset) && rng.below(4) == 0) bans.push_back(preset);
            long long count = 0;
            std::set<std::string> next;
            for (const auto& team : teams) {
                if (!holds(team, picks, bans)) continue;
                ++count;
                for (const std::string& p : team)
                    if (std::count(team.begin(), team.end(), p) > std::count(picks.begin(), picks.end(), p)) next.insert(p);
            }
            CHECK(v->lineups(picks, bans) == count);
            const DraftValidator::Picks both{picks, {}};
            bool other = false;
            for (const auto& team : teams) other = other || holds(team, {}, bans);
            CHECK(v->completion(both, bans).feasible == (count > 0 && other));
            const auto legal = v->legal_picks(0, both, bans);
            CHECK(std::set<std::string>(legal.begin(), legal.end()) == (count && other ? next : std::set<std::string>{}));
        }
    }
}

TEST_CASE("draft: a repeated ship goes to one captain each") {
    json rules = ban_rules(false, "rotating");
    rules["sets"]["t"].update({{"teamSize", 6}, {"copiesPerShip", 3}, {"bans", {{"perTeam", 0}}}, {"places", {3, 4, 5}},
                               {"shipsPerRate", {{"3", 3}, {"4", 2}, {"5", 1}}}});
    const Seats seats = {{"a1", 0}, {"a2", 0}, {"a3", 0}, {"b1", 1}};
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    REQUIRE(draft.phase == "picks");
    for (int turn = 0; turn < 4 && draft.phase == "picks"; ++turn) {
        const int team = draft.picking(0) ? 0 : 1;
        const auto who = draft.picker(team);
        REQUIRE(who.has_value());
        draft.pick(team, *who, "A", 1);
    }
    CHECK(draft.phase == "loadout");
    CHECK(draft.picks[0].size() == 6);
    CHECK(std::count(draft.picks[0].begin(), draft.picks[0].end(), "A") == 3);
    const auto sailing = draft.captains(0);
    std::set<std::string> who;
    for (std::size_t i = 0; i < sailing.size(); ++i)
        if (sailing[i]) {
            who.insert(*sailing[i]);
            CHECK(draft.picks[0][i] == "A");
        }
    CHECK(who == std::set<std::string>{"a1", "a2", "a3"});
    CHECK(draft.free_hulls(0).size() == 3);
    // One leaves: a copy is free again, and a newcomer can claim it.
    draft.release("a2");
    const auto free = draft.free_hulls(0);
    CHECK(std::count(free.begin(), free.end(), "A") == 1);
    const Seats later = {{"a1", 0}, {"a3", 0}, {"a4", 0}, {"b1", 1}};
    draft.tick(2, later);
    draft.claim(0, "a4", "A", 2);
    CHECK_THROWS_AS(draft.claim(0, "a4", "A", 2), PromodError);
    CHECK(draft.captains(0, later) == draft.captains(0));
    const json view = draft.public_view("a4", 0, {{"a4", "Dora"}}, 3);
    CHECK(view.at("teams").at(0).at("captains").size() == 6);
    CHECK(view.at("teamSize") == 6);
}

TEST_CASE("draft: free pick has no bans or turns, and leaves room for the other seats") {
    json rules = ban_rules(false, "rotating");
    rules["sets"]["t"].update({{"teamSize", 8}, {"anyRate", 8}, {"copiesPerShip", 2}, {"pickMode", "free"}, {"teamCap", 60}});
    rules["phaseSeconds"]["freePick"] = 40;
    const Seats seats = {{"a1", 0}, {"a2", 0}, {"b1", 1}};
    const auto v = set_validator(rules, "t", ban_pool());
    RoundDraft draft(v, rules, seats, "seed", 0, std::string("t"));
    REQUIRE(draft.phase == "picks");
    CHECK(draft.bannable.empty());
    CHECK(draft.seconds_left(10, 0) == 30);
    json view = draft.public_view("a2", 0, {}, 1);
    CHECK(view.at("pickMode") == "free");
    CHECK(view.at("youPick") == true);
    CHECK(!view.at("legalPicks").empty());
    // Any order, both at once, and a captain may change until the time is up.
    draft.pick(0, "a2", view.at("legalPicks").at(0), 1);
    CHECK(draft.phase == "picks");
    draft.pick(0, "a2", view.at("legalPicks").at(1), 2);
    CHECK(draft.picks[0].size() == 1);
    CHECK(draft.claims.at("a2").second == view.at("legalPicks").at(1));
    CHECK(draft.public_view("a2", 0, {}, 2).at("youPick") == false);
    // One who leaves takes their ship out again.
    draft.tick(3, Seats{{"a1", 0}, {"b1", 1}});
    CHECK(draft.picks[0].empty());
    CHECK_THROWS_AS(draft.pick(0, "a1", "nothing", 4), PromodError);
    draft.pick(1, "b1", draft.legal(1).front(), 4);
    CHECK(draft.phase == "picks");
    draft.tick(41, Seats{{"a1", 0}, {"b1", 1}});  // time is up: the AI fills in, a1 included
    CHECK(draft.phase == "loadout");
    for (std::size_t t = 0; t < 2; ++t) {
        CHECK(draft.picks[t].size() == 8);
        CHECK(v->completion({draft.picks[t], {}}, {}).feasible);  // within the team BR and the copies
    }
    CHECK(draft.claims.count("a1") == 1);
}

TEST_CASE("draft: the weak-draft check finds the sizes the hosting guide gives") {
    const json fixture = read_json(fs::path(__FILE__).parent_path() / "fixtures" / "standard_drafts.json");
    const auto strength = [&](const json& per_rate, double cap) {
        json rules = load_rules(data_dir() / "draft_rules.json");
        long long size = 0;
        for (const auto& [rate, count] : per_rate.items()) size += count.get<long long>();
        rules["sets"]["line"].update({{"teamSize", size}, {"places", {1, 2, 3}}, {"shipsPerRate", per_rate}, {"teamCap", cap}, {"copiesPerShip", 1}});
        return draft_strength(*set_validator(rules, "line", fixture.at("pools").at("line")), rules, "line");
    };
    const DraftStrength today = strength({{"1", 2}, {"2", 2}, {"3", 1}}, 1075);
    const DraftStrength eight = strength({{"1", 2}, {"2", 2}, {"3", 4}}, 1499);
    CHECK(today.sameness <= 0.72);
    CHECK(today.blocked <= 0.25);
    CHECK(eight.sameness <= 0.72);
    CHECK(eight.blocked <= 0.25);
    const DraftStrength eleven = strength({{"1", 3}, {"2", 3}, {"3", 5}}, 2300);
    CHECK((eleven.sameness > 0.72 || eleven.blocked > 0.25));
}

TEST_CASE("draft: any size and mix of rates a host names drafts to the end, with limits that fit it") {
    const json fixture = read_json(fs::path(__FILE__).parent_path() / "fixtures" / "standard_drafts.json");
    json ships = json::array();
    std::set<std::string> seen;
    for (const auto& [set, list] : fixture.at("pools").items())
        for (const json& ship : list)
            if (seen.insert(ship.at("preset")).second) ships.push_back(ship);
    const json standard = load_rules(data_dir() / "draft_rules.json");
    // As draft_with_values writes a host's teamSize and shipsPerRate.
    const auto spec = [&](const std::string& set, const std::map<long long, long long>& per_rate, long long size, bool free, long long bans) {
        json rules = standard;
        json& own = rules["sets"][set];
        own["autoCap"] = true;
        own["teamSize"] = size;
        if (free) own["pickMode"] = "free";
        if (per_rate.empty()) own["anyRate"] = size;
        else {
            own["places"] = own.at("rates");
            own["rates"] = json::array();
            for (const auto& [rate, count] : per_rate) own["shipsPerRate"][std::to_string(rate)] = count, own["rates"].push_back(rate);
        }
        if (!free) own["bans"]["perTeam"] = bans;
        return rules;
    };
    const auto play = [&](const json& rules, const std::string& set, long long size, const std::string& seed) {
        const auto v = set_validator(rules, set, ships);
        const Seats seats{{"a", 0}, {"b", 1}};
        Rng rng(seed);
        RoundDraft draft(v, rules, seats, seed, 0, set);
        double now = 0;
        for (int step = 0; step < 400 && draft.phase != "loadout" && draft.phase != "done"; ++step) {
            draft.tick(now += 11, seats);
            for (int t = 0; t < 2 && draft.phase == "bans"; ++t) {
                const auto team = static_cast<std::size_t>(t);
                if (!draft.banner[team] || draft.nominations[team]) continue;
                const auto options = draft.ban_options(t);
                CHECK(!options.empty());  // a captain asked for a ban has one to make
                if (!options.empty()) draft.nominate(t, *draft.banner[team], rng.choice(options), now);
            }
        }
        REQUIRE(draft.phase == "loadout");
        for (const auto& team : draft.picks) CHECK(static_cast<long long>(team.size()) == size);
        return std::pair(draft.ban_rounds, draft.bans.size());
    };
    Rng rng("any size");
    const std::string sets[] = {"line", "frigates", "coastal"};
    for (const std::string& set : sets)
        for (long long size : {1, 2, 4, 5, 12, 25}) {
            CAPTURE(set);
            CAPTURE(size);
            play(spec(set, {}, size, true, 0), set, size, "free");                  // any rate
            for (long long rate = 1; rate <= 7; rate += size == 12 ? 1 : 3)           // one rate alone, most bans
                play(spec(set, {{rate, size}}, size, false, 6), set, size, "one rate");
        }
    for (int i = 0; i < 60; ++i) {
        const std::string set = sets[i % 3];
        std::map<long long, long long> per_rate;
        const long long size = 1 + static_cast<long long>(rng.below(25));
        for (long long n = 0; n < size; ++n) ++per_rate[1 + static_cast<long long>(rng.below(7))];
        CAPTURE(set);
        CAPTURE(json(per_rate).dump());
        play(spec(set, per_rate, size, i % 4 == 3, static_cast<long long>(rng.below(7))), set, size, std::to_string(i));
    }
    // 18v18 with six bans a team: the whole number of them, with more of the same ship.
    for (const char* seed : {"a", "b", "c", "d"}) {
        const auto [rounds, banned] = play(spec("line", {{1, 4}, {2, 4}, {3, 6}, {4, 4}}, 18, false, 6), "line", 18, seed);
        CHECK(rounds == 6);
        CHECK(banned == 12);
    }
    // Six ships need no repeats; six ships and twelve bans do.
    CHECK(set_validator(spec("line", {{1, 2}, {2, 2}, {3, 2}}, 6, false, 2), "line", ships)->copies == 1);
    const auto banned_out = set_validator(spec("line", {{1, 2}, {2, 2}, {3, 2}}, 6, false, 6), "line", ships);
    CHECK(banned_out->copies == 2);
    CHECK(banned_out->ban_rounds == 6);
    // One ship a team: no more rounds than leave it one.
    const auto [few, gone] = play(spec("coastal", {{1, 1}}, 1, false, 6), "coastal", 1, "few");
    CHECK(few < 6);
    CHECK(gone < 6);
    // The set's own mix gets its own limits back, and 8v8 what the study found.
    const auto five = set_validator(spec("frigates", {{3, 2}, {4, 2}, {5, 1}}, 5, false, 2), "frigates", ships);
    CHECK(five->cap.micros == 595000000);
    CHECK(five->floor >= 570000000);
    CHECK(five->floor <= 571000000);
    const auto eight = set_validator(spec("line", {{1, 2}, {2, 2}, {3, 4}}, 8, false, 2), "line", ships);
    CHECK(eight->cap.to_double() == doctest::Approx(1499).epsilon(0.01));
    CHECK(eight->copies == 1);
    CHECK(set_validator(spec("line", {}, 25, true, 0), "line", ships)->copies == 3);
    // Not enough of the same ship allowed, or a limit nobody fits: refused, as before.
    json rules = spec("line", {{2, 8}}, 8, false, 0);
    rules["sets"]["line"]["copiesPerShip"] = 1;
    CHECK_THROWS_WITH_AS(set_validator(rules, "line", ships), doctest::Contains("raise copiesPerShip"), PromodError);
}

TEST_CASE("draft: a big team's captains pick several at once, each told how many are before them") {
    json rules = ban_rules(false, "rotating");
    rules["sets"]["t"].update({{"teamSize", 10}, {"anyRate", 10}, {"copiesPerShip", 3}, {"teamCap", 1000}});
    rules["sets"]["t"]["bans"]["perTeam"] = 0;
    rules["phaseSeconds"]["pick"] = 20;
    Seats seats;
    for (int i = 0; i < 7; ++i) seats["a" + std::to_string(i)] = 0;
    seats["b0"] = 1;
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    REQUIRE(draft.phase == "picks");
    CHECK(draft.at_once == 2);
    const auto order = draft.pick_order[0];
    CHECK(draft.pickers(0) == std::vector<std::string>{order[0], order[1]});
    for (long long i = 0; i < 7; ++i) CHECK(draft.picks_before(0, order[static_cast<std::size_t>(i)]) == std::max(0LL, i - 1));
    CHECK(draft.pick_wait(0, order[2], 0) == 20);
    CHECK(draft.pick_wait(0, order[3], 0) == 20);   // both turns end then
    CHECK(draft.pick_wait(0, order[6], 0) == 60);
    // The second is quicker: the third comes in at once, with a whole turn of their own.
    CHECK_THROWS_AS(draft.pick(0, order[2], draft.legal(0).front(), 5), PromodError);
    draft.pick(0, order[1], draft.legal(0).front(), 5);
    CHECK(draft.pickers(0) == std::vector<std::string>{order[0], order[2]});
    CHECK_THROWS_AS(draft.pick(0, order[1], draft.legal(0).front(), 5), PromodError);  // one ship each
    CHECK(draft.seconds_left(5, 0, order[0]) == 15);
    CHECK(draft.seconds_left(5, 0, order[2]) == 20);
    CHECK(draft.seconds_left(5, 0, order[1]) == 15);  // no turn of their own: the first that ends
    CHECK(draft.pick_wait(0, order[3], 5) == 15);
    CHECK(draft.pick_wait(0, order[4], 5) == 20);
    const json next = draft.public_view(order[3], 0, {}, 5), had = draft.public_view(order[1], 0, {}, 5);
    CHECK(next.at("picksBefore") == 1);
    CHECK(next.at("pickWait") == 15);
    CHECK(next.at("youPick") == false);
    CHECK(had.at("picksBefore").is_null());
    CHECK(draft.public_view(order[2], 0, {}, 5).at("youPick") == true);
    CHECK(next.at("teams").at(0).at("pickers").size() == 2);
    // One whose turn it is leaves: the next one's begins. One who takes too long gets the AI's.
    seats.erase(order[2]);
    draft.tick(6, seats);
    CHECK(draft.pickers(0) == std::vector<std::string>{order[0], order[3]});
    CHECK(draft.seconds_left(6, 0, order[3]) == 20);
    draft.tick(20, seats);
    CHECK(draft.pick_by_ai[0] == std::vector<bool>{false, true});
    CHECK(draft.pickers(0) == std::vector<std::string>{order[3], order[4]});
    CHECK(draft.phase == "picks");
    // Nobody ever takes longer than five turns in all: here three of two, and the AI fills up.
    for (double now = 21; now <= 60 && draft.phase == "picks"; ++now) draft.tick(now, seats);
    CHECK(draft.phase == "loadout");
    CHECK(draft.picks[0].size() == 10);
    CHECK(draft.captains(0).size() == 10);
}

TEST_CASE("draft: five a side pick one by one, whatever the bans are, and know their place from the start") {
    json rules = ban_rules(false, "captain");
    rules["banOrder"] = "interleaved";
    const Seats seats = {{"a1", 0}, {"a2", 0}, {"a3", 0}, {"b1", 1}};
    RoundDraft draft(set_validator(rules, "t", ban_pool()), rules, seats, "seed", 0, std::string("t"));
    CHECK(draft.at_once == 1);
    const auto order = draft.pick_order[0];
    CHECK(draft.phase == "bans");
    CHECK(draft.picks_before(0, order[0]) == 0);
    CHECK(draft.picks_before(0, order[2]) == 2);
    CHECK(draft.public_view(order[0], 0, {}, 0).at("youPick") == false);
    CHECK_FALSE(draft.pick_wait(0, order[2], 0));  // nobody knows how long the bans take
    draft.nominate(0, *draft.banner[0], "A", 1);
    draft.nominate(1, *draft.banner[1], "B", 2);
    CHECK(draft.pickers(0) == std::vector<std::string>{order[0]});
    CHECK(draft.picks_before(0, order[2]) == 2);
    CHECK_FALSE(draft.pick_wait(0, order[2], 2));  // a ban round comes between
}
