// The seeded random numbers, the cfg, the data pack and progression: unit tests.
#include "../battle.h"
#include "../config.h"
#include "../datapack.h"
#include "../model.h"
#include "../rng.h"
#include "../sys.h"
#include "../update.h"
#include "../web.h"
#include "support.h"
#include "sqlite3.h"

#include <ctime>
#include <thread>
#ifndef _WIN32
#include <csignal>
#include <signal.h>
#endif
#include <map>

using namespace promod;
using promod::test::TempDir;

TEST_CASE("rng: SplitMix64 reference outputs from state 0") {
    Rng r(std::uint64_t{0});
    CHECK(r.next() == 0xE220A8397B1DCDAFULL);
    CHECK(r.next() == 0x6E789E6AA1B965F4ULL);
    CHECK(r.next() == 0x06C45D188009454FULL);
}

TEST_CASE("rng: FNV-1a 64 reference values") {
    CHECK(fnv1a64("") == 0xCBF29CE484222325ULL);
    CHECK(fnv1a64("a") == 0xAF63DC4C8601EC8CULL);
}

TEST_CASE("rng: string seed and draws match Python's random") {
    Rng r(std::string("seed"));
    CHECK(r.next() == 359285151353829869ULL);
    CHECK(r.next() == 2762501745979095204ULL);
    Rng s(std::string("3f9a1c"));
    CHECK(s.shuffled(std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}) == std::vector<int>{9, 4, 5, 6, 1, 7, 2, 3, 8, 0});
    const std::vector<char> letters{'a', 'b', 'c', 'd', 'e', 'f'};
    CHECK(s.choice(letters) == 'a');
    std::vector<std::uint64_t> draws;
    for (int i = 0; i < 8; ++i) draws.push_back(s.below(7));
    CHECK(draws == std::vector<std::uint64_t>{4, 0, 0, 6, 6, 3, 1, 6});
    Rng x(std::string("x"));
    CHECK(x.below(3) == 2);
    CHECK(x.below((1ULL << 63) + 1) == 7727960952571422728ULL);
}

TEST_CASE("rng: below stays in range") {
    Rng r(std::string("range"));
    for (std::uint64_t n : {1ULL, 2ULL, 3ULL, 10ULL, 1000ULL, ~0ULL})
        for (int i = 0; i < 50; ++i) CHECK(r.below(n) < n);
    CHECK_THROWS(r.below(0));
}

static Config load_text(const std::string& text) {
    TempDir dir;
    return load_config(dir.write("server.cfg", text));
}

TEST_CASE("config: the ruleset supplies format, sailing and battle") {
    const Config config = load_text("[server]\nname = x\n");
    CHECK(config.name == "x");
    CHECK(config.ruleset == "public");
    CHECK(config.min_per_team == 1);
    CHECK_FALSE(config.ready_up);
    CHECK(config.fire_chance_scale == 0.25);
    CHECK(config.repair_uses == 3);
    CHECK(config.cannon_flight_scale == 1.5);
    CHECK(config.nostalgia_table.filename() == "nostalgia_sailing.tsv");
    const Config match = load_text("[server]\nruleset = match\n");
    CHECK(match.min_per_team == 5);
    CHECK(match.ready_up);
    CHECK(match.rules->label == "Match 5v5");
    // The hash the Python generator wrote into official.json: both lobbies agree.
    CHECK_FALSE(match.rules->modified);
    CHECK(match.rules->changed.empty());
}

TEST_CASE("config: an unknown ruleset is refused with the choices") {
    CHECK_THROWS_WITH_AS(load_text("[server]\nruleset = nope\n"), doctest::Contains("found: match, public"), PromodError);
}

TEST_CASE("config: settings that moved to the ruleset are refused") {
    for (const char* text : {"[server]\nmin_per_team = 3\n", "[server]\nround_minutes = 20\n",
                             "[battle]\nfire_chance_scale = 0\n", "[sailing]\nmodel = legacy\n"})
        CHECK_THROWS_WITH_AS(load_text(text), doctest::Contains("moved to the ruleset"), PromodError);
    CHECK_THROWS_WITH_AS(load_text("[sailing]\nnostalgia_database = x\n"), doctest::Contains("moved to [paths]"),
                         PromodError);
}

namespace {

struct RulesetCopy {
    TempDir dir;
    fs::path root = dir.path / "rulesets";
    RulesetCopy() { fs::copy(ruleset_root(), root, fs::copy_options::recursive); }
    json document(const std::string& id) const { return read_json(root / id / "ruleset.json"); }
    void save(const std::string& id, const json& document) const {
        write_file_atomic(root / id / "ruleset.json", document.dump());
    }
};

}  // namespace

TEST_CASE("ruleset: a changed value, CRLF, overrides and copies") {
    RulesetCopy copy;
    const Ruleset shipped = load_ruleset("match", copy.root);
    CHECK_FALSE(shipped.modified);  // official.json is current
    CHECK(shipped.changed.empty());
    CHECK(shipped.values.at("format.banner") == "captain");
    json document = copy.document("match");
    document["battle"]["cannonFlightScale"] = 1.0;
    copy.save("match", document);
    Ruleset changed = load_ruleset("match", copy.root);
    CHECK(changed.modified);
    CHECK(changed.changed == std::vector<std::string>{"battle.cannonFlightScale 1.5\xE2\x86\x92" "1.0"});

    RulesetCopy crlf;
    const fs::path source = crlf.root / "public" / "ruleset.json";
    std::string text = read_file(source), doubled;
    for (char c : text) doubled += c == '\n' ? std::string("\r\n") : std::string(1, c);
    write_file_atomic(source, doubled);
    CHECK_FALSE(load_ruleset("public", crlf.root).modified);

    // A rule file in a ruleset's folder is refused: the items, guns, draft
    // and sailing table are the same on every server.
    for (const char* name : kRuleFiles) {
        RulesetCopy own;
        write_file_atomic(own.root / "match" / name, read_file(data_dir() / name));
        CHECK_THROWS_WITH_AS(load_ruleset("match", own.root), doctest::Contains("rule files can't be replaced"), PromodError);
    }

    RulesetCopy custom;
    fs::copy(custom.root / "match", custom.root / "mycup", fs::copy_options::recursive);
    const Ruleset mycup = load_ruleset("mycup", custom.root);
    CHECK(mycup.modified);
    CHECK(mycup.changed.empty());
    CHECK(mycup.hash == load_ruleset("match", custom.root).hash);
}

TEST_CASE("ruleset: daylight, spawns and bots are ruleset values") {
    RulesetCopy copy;
    json document = copy.document("public");
    CHECK(document.at("battle").at("daylight") == "sweep");
    document["battle"]["daylight"] = "hold";
    document["battle"]["spawnRandom"] = false;
    document["battle"]["spawnDistanceMin"] = 500;
    document["battle"]["spawnDistanceMax"] = 900;
    document["battle"]["spawnGapMin"] = 2.5;
    document["battle"]["spawnGapMax"] = 4;
    document["battle"]["spawnAngle"] = 30;
    document["battle"]["leakRepairScale"] = 4;
    document["battle"]["leakRepairStopped"] = 5;
    document["battle"]["botSkill"] = 0.4;
    document["battle"]["botSkillSpread"] = 0.2;
    document["battle"]["botMaxOnPlayer"] = 0;
    document["battle"]["botRepairs"] = true;
    copy.save("public", document);
    const Ruleset changed = load_ruleset("public", copy.root);
    CHECK(changed.modified);
    CHECK(std::find(changed.changed.begin(), changed.changed.end(),
                    std::string("battle.daylight \"sweep\"\xE2\x86\x92\"hold\"")) != changed.changed.end());
    Config config;
    apply_ruleset(config, changed);
    CHECK(config.daylight_hold);
    CHECK_FALSE(config.spawn_random);
    CHECK(config.spawn_distance_min == doctest::Approx(500));
    CHECK(config.spawn_distance_max == doctest::Approx(900));
    CHECK(config.spawn_gap_min == doctest::Approx(2.5));
    CHECK(config.spawn_gap_max == doctest::Approx(4));
    CHECK(config.spawn_angle == doctest::Approx(30));
    CHECK(config.leak_repair_scale == doctest::Approx(4));
    CHECK(config.leak_repair_stopped == doctest::Approx(5));
    CHECK(config.bot_skill == doctest::Approx(0.4));
    CHECK(config.bot_skill_spread == doctest::Approx(0.2));
    CHECK(config.bot_max_on_player == 0);
    CHECK(config.bot_repairs);
    // Left out: sweep and random spawns at the defaults.
    json bare = copy.document("match");
    for (const char* key : {"daylight", "spawnRandom", "spawnDistanceMin", "spawnDistanceMax", "spawnGapMin",
                            "spawnGapMax", "spawnAngle", "leakRepairScale", "leakRepairStopped", "botSkill", "botSkillSpread", "botMaxOnPlayer", "botRepairs",
                            "botMatchAim", "botMaxMiss"})
        bare["battle"].erase(key);
    copy.save("public", bare);
    Config defaults;
    defaults.daylight_hold = true;
    defaults.spawn_random = false;
    apply_ruleset(defaults, load_ruleset("public", copy.root));
    CHECK_FALSE(defaults.daylight_hold);
    CHECK(defaults.spawn_random);
    CHECK(defaults.spawn_distance_max == doctest::Approx(800));
    CHECK(defaults.leak_repair_scale == doctest::Approx(2.5));
    CHECK(defaults.leak_repair_stopped == doctest::Approx(3));
    CHECK(defaults.bot_skill == doctest::Approx(0.7));
    CHECK(defaults.bot_max_on_player == 0);
    CHECK(defaults.bot_match_aim);
    CHECK(defaults.bot_max_miss == doctest::Approx(0.02));
    CHECK_FALSE(defaults.bot_repairs);
    const std::pair<const char*, json> bad[] = {{"daylight", "night"}, {"spawnRandom", 1},
                                               {"spawnDistanceMin", 50}, {"spawnGapMin", 1},
                                               {"spawnAngle", 120}, {"botSkill", 1.5},
                                               {"leakRepairScale", 0}, {"leakRepairStopped", 0.5},
                                               {"botSkillSpread", 0.9}, {"botMaxOnPlayer", -1},
                                               {"botMaxOnPlayer", 2.5}, {"botRepairs", "on"},
                                               {"botMatchAim", 1}, {"botMaxMiss", 0.5}};
    for (const auto& [key, value] : bad) {
        json wrong = copy.document("match");
        wrong["battle"][key] = value;
        copy.save("public", wrong);
        CHECK_THROWS_AS(load_ruleset("public", copy.root), PromodError);
    }
    json crossed = copy.document("match");
    crossed["battle"]["spawnDistanceMin"] = 900;
    crossed["battle"]["spawnDistanceMax"] = 500;
    copy.save("public", crossed);
    CHECK_THROWS_WITH_AS(load_ruleset("public", copy.root), doctest::Contains("must not be above"), PromodError);
}

TEST_CASE("ruleset: values and ids are checked") {
    RulesetCopy copy;
    const std::pair<const char*, const char*> paths_[] = {{"battle", "cannonFlightScale"}, {"battle", "cannonDispersionScale"},
                                                          {"format", "minPerTeam"}, {"format", "minPerTeam"},
                                                          {"format", "readyUp"}, {"sailing", "model"},
                                                          {"battle", "repairUses"}};
    const json bad[] = {6, 0, 26, 2.5, 1, "arcade", true};
    for (std::size_t i = 0; i < 7; ++i) {
        json document = copy.document("public");
        document[paths_[i].first][paths_[i].second] = bad[i];
        copy.save("public", document);
        CHECK_THROWS_AS(load_ruleset("public", copy.root), PromodError);
    }
    json missing = copy.document("match");
    missing["battle"].erase("repairUses");
    copy.save("public", missing);
    CHECK_THROWS_AS(load_ruleset("public", copy.root), PromodError);
    json extra = copy.document("match");
    extra["format"]["maxPerTeam"] = 5;
    copy.save("public", extra);
    CHECK_THROWS_AS(load_ruleset("public", copy.root), PromodError);
    for (const char* id : {"", "Match", "../match", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})
        CHECK_THROWS_AS(load_ruleset(id, copy.root), PromodError);
}

TEST_CASE("ruleset: the host's folder comes first; every change is listed") {
    RulesetCopy shipped;
    TempDir host;
    const fs::path extra = host.path / "mine";
    fs::create_directories(extra / "match");
    json document = shipped.document("match");
    document["format"]["roundMinutes"] = 20;
    write_file_atomic(extra / "match" / "ruleset.json", document.dump());
    fs::copy(shipped.root / "public", extra / "cup", fs::copy_options::recursive);
    CHECK(available_rulesets(shipped.root, extra) == std::vector<std::string>{"cup", "match", "public"});
    CHECK(available_rulesets(shipped.root, host.path / "missing") == std::vector<std::string>{"match", "public"});
    const Ruleset shadowed = load_ruleset("match", shipped.root, std::nullopt, extra);
    CHECK(shadowed.folder == extra / "match");
    CHECK(shadowed.changed == std::vector<std::string>{"format.roundMinutes 15\xE2\x86\x92" "20"});
    CHECK(load_ruleset("public", shipped.root, std::nullopt, extra).folder == shipped.root / "public");
    CHECK(load_ruleset("cup", shipped.root, std::nullopt, extra).modified);
    CHECK_THROWS_WITH_AS(load_ruleset("nope", shipped.root, std::nullopt, extra),
                         doctest::Contains("(found: cup, match, public)"), PromodError);

    // All twelve values and all four rule files changed: sixteen entries, values first.
    json all = shipped.document("public");
    all["format"] = {{"minPerTeam", 2}, {"readyUp", true}, {"roundMinutes", 30}, {"intermission", 60}};
    all["sailing"] = {{"model", "legacy"}, {"heelScale", 1}, {"sailRateScale", 1}};
    all["battle"] = {{"floodingScale", 1},           {"cannonFlightScale", 1}, {"cannonDispersionScale", 1},
                     {"fireChanceScale", 0},         {"repairUses", 0}};
    shipped.save("public", all);
    // A server whose data/ rule files differ from the release's is modified too.
    TempDir data;
    for (const char* name : kRuleFiles) write_file_atomic(data.path / name, read_file(data_dir() / name) + "\n");
    const Ruleset everything = load_ruleset("public", shipped.root, data.path);
    CHECK(everything.changed.size() == 16);
    CHECK(everything.changed.front() == "battle.cannonDispersionScale 0.8\xE2\x86\x92" "1");
    CHECK(everything.changed.back() == "file nostalgia_sailing.tsv");
    CHECK(everything.info().at("changed").size() == 16);
    CHECK(everything.info().at("modified") == true);
}

TEST_CASE("ruleset: timers, engagement, each set's values and item values") {
    RulesetCopy copy;
    json document = copy.document("match");
    document["format"]["pickSeconds"] = 25;
    document["format"]["hiddenBans"] = true;
    document["format"]["banner"] = "captain";
    document["format"]["banOrder"] = "interleaved";
    document["battle"]["mercy"] = 0;
    document["sets"] = {{"coastal", {{"teamCap", 250}, {"bansPerTeam", 1}, {"upgradeSlots", 2}, {"bookSlots", 3},
                                     {"perkSlots", 4}, {"items", {{"1200", {{"*", 2.0}}}}}}},
                        {"line", {{"items", {{"1100", {{"SHIP_MAX_SPEED", 0}}}}}}}};
    document["items"] = {{"1100", {{"SHIP_MAX_SPEED", 1.5}, {"*", 0.5}}}, {"1200", {{"*", 1.25}, {"offered", false}}}, {"1300", {{"offered", false}}}};
    document["sets"]["line"]["items"]["1200"] = {{"offered", true}};
    copy.save("match", document);
    const Ruleset ruleset = load_ruleset("match", copy.root);
    CHECK(ruleset.modified);
    CHECK(ruleset.values.at("sets.coastal.bookSlots") == 3);
    CHECK(ruleset.values.at("sets.coastal.items.1200.*") == 2.0);
    CHECK(ruleset.values.at("items.1100.SHIP_MAX_SPEED") == 1.5);
    bool listed = false;
    for (const std::string& change : ruleset.changed) listed = listed || change == "format.pickSeconds -\xE2\x86\x92" "25";
    CHECK(listed);

    const json draft = draft_with_values(read_json(data_dir() / "draft_rules.json"), ruleset);
    CHECK(draft.at("phaseSeconds").at("pick") == 25);
    CHECK(draft.at("hiddenBans") == true);
    CHECK(draft.at("banner") == "captain");
    CHECK(draft.at("banOrder") == "interleaved");
    CHECK(!read_json(data_dir() / "draft_rules.json").contains("hiddenBans"));  // left out: visible, a new player each round
    for (const json& bad : {json("someone"), json(1)}) {
        json wrong = document;
        wrong["format"]["banner"] = bad;
        copy.save("match", wrong);
        CHECK_THROWS_WITH_AS(load_ruleset("match", copy.root), doctest::Contains("format.banner must be 'captain' or 'rotating'"),
                             PromodError);
    }
    {
        json wrong = document;
        wrong["format"]["banOrder"] = "mixed";
        copy.save("match", wrong);
        CHECK_THROWS_WITH_AS(load_ruleset("match", copy.root),
                             doctest::Contains("format.banOrder must be 'first' or 'interleaved'"), PromodError);
    }
    copy.save("match", document);
    CHECK(draft.at("phaseSeconds").at("bans") == read_json(data_dir() / "draft_rules.json").at("phaseSeconds").at("bans"));
    CHECK(draft.at("engagement").at("mercy") == 0);
    CHECK(draft.at("sets").at("coastal").at("teamCap") == 250);
    CHECK(draft.at("sets").at("coastal").at("bans").at("perTeam") == 1);
    CHECK(draft.at("sets").at("line") == read_json(data_dir() / "draft_rules.json").at("sets").at("line"));
    const json classes = class_rules_with_values(read_json(data_dir() / "class_rules.json"), ruleset);
    for (const char* place : {"largest", "middle", "smallest"}) {
        const json& rule = classes.at("sets").at("coastal").at(place);
        CHECK(rule.at("modules").at("maxSlots") == 2);
        CHECK(rule.at("books").at("maxSlots") == 3);
        CHECK(rule.at("perks").at("maxPerks") == 4);
    }
    CHECK(classes.at("classes") == read_json(data_dir() / "class_rules.json").at("classes"));
    // Items turned off, everywhere but where a set has them again; their numbers are apart.
    for (const char* place : {"largest", "middle", "smallest"})
        for (const char* kind : {"modules", "books", "perks"}) {
            CHECK(classes.at("sets").at("coastal").at(place).at(kind).at("off") == json({1200, 1300}));
            CHECK(classes.at("sets").at("line").at(place).at(kind).at("off") == json::array({1300}));
        }
    CHECK(ruleset.values.at("items.1300.offered") == false);
    CHECK(item_scales(ruleset, "line").count(1300) == 0);

    // The set's own values over the ruleset's, effect by effect.
    const ItemScales coastal = item_scales(ruleset, "coastal");
    CHECK(coastal.at(1100).at("SHIP_MAX_SPEED") == 1.5);
    CHECK(coastal.at(1100).at("*") == 0.5);
    CHECK(coastal.at(1200).at("*") == 2.0);
    const ItemScales line = item_scales(ruleset, "line");
    CHECK(line.at(1100).at("SHIP_MAX_SPEED") == 0);
    CHECK(line.at(1200).at("*") == 1.25);
    CHECK(item_scales(load_ruleset("public", copy.root), "line").empty());
}

TEST_CASE("ruleset: battle size, repeated ships and free pick") {
    RulesetCopy copy;
    const auto load = [&](const json& line, long long captains = 1) {
        json document = copy.document("public");
        document["format"]["minPerTeam"] = captains;
        document["sets"] = {{"line", line}};
        copy.save("public", document);
        return load_ruleset("public", copy.root);
    };
    const json draft = read_json(data_dir() / "draft_rules.json");
    // A draft of 13 with 4th rates: guns and slots still go by the set's own three rates.
    json rules = draft_with_values(draft, load({{"teamSize", 13}, {"shipsPerRate", {{"1", 2}, {"2", 2}, {"3", 5}, {"4", 4}}},
                                                {"teamCap", 2066}}, 13));
    const json& line = rules.at("sets").at("line");
    CHECK(line.at("rates") == json({1, 2, 3, 4}));
    CHECK(line.at("places") == json({1, 2, 3}));
    CHECK(line.at("teamSize") == 13);
    CHECK_FALSE(rules.at("sets").at("coastal").contains("teamSize"));
    CHECK(place_index(line, 1) == 0);
    CHECK(place_index(line, 3) == 2);
    CHECK(place_index(line, 4) == 2);  // smaller than the smallest: as the smallest
    // shipsPerRate alone says the size; free pick may leave the rates open.
    CHECK(draft_with_values(draft, load({{"shipsPerRate", {{"1", 3}, {"3", 5}}}, {"teamCap", 1600}})).at("sets").at("line").at("teamSize") == 8);
    rules = draft_with_values(draft, load({{"teamSize", 25}, {"pickMode", "free"}, {"copiesPerShip", 3}, {"teamCap", 5000}}));
    CHECK(rules.at("sets").at("line").at("anyRate") == 25);
    CHECK(rules.at("sets").at("line").at("rates") == json({1, 2, 3}));
    CHECK(draft_with_values(draft, load({{"guns", {{"1", "navy"}, {"fallback", "long"}}}})).at("sets").at("line").at("guns").at("1") == "navy");
    // What does not fit together is refused, and says why.
    const std::pair<json, const char*> bad[] = {
        {{{"teamSize", 8}, {"shipsPerRate", {{"1", 2}, {"2", 2}}}}, "has 4 ships, but teamSize is 8"},
        {{{"teamSize", 8}}, "needs shipsPerRate"},
        {{{"teamSize", 26}}, "teamSize must be 1-25"},
        {{{"teamSize", 0}}, "teamSize must be 1-25"},
        {{{"shipsPerRate", {{"1", 20}, {"2", 20}}}}, "at most 25"},
        {{{"shipsPerRate", {{"8", 5}}}}, "is not a rate"},
        {{{"shipsPerRate", {{"1", 0}, {"2", 5}}}}, "must be 1-25 ships"},
        {{{"shipsPerRate", json::object()}}, "must name ships per rate"},
        {{{"copiesPerShip", 0}}, "copiesPerShip must be 1-25"},
        {{{"pickMode", "open"}}, "must be 'draft' or 'free'"},
        {{{"pickMode", "free"}, {"bansPerTeam", 1}}, "has no bans"},
        {{{"brSpread", 0}}, "brSpread must be"},
        {{{"guns", json::object()}}, "must name a gun family per rate"},
        {{{"guns", "navy"}}, "must name a gun family per rate"},
        {{{"guns", {{"8", "navy"}}}}, "is not a rate"},
        {{{"guns", {{"1", 5}}}}, "must name a gun family"}};
    for (const auto& [set, reason] : bad) {
        CAPTURE(reason);
        CHECK_THROWS_WITH_AS(load(set), doctest::Contains(reason), PromodError);
    }
    CHECK_THROWS_WITH_AS(load({{"teamCap", 1000}}, 6), doctest::Contains("format.minPerTeam must be 1-5"), PromodError);
    CHECK_THROWS_AS(load({{"teamSize", 8}, {"shipsPerRate", {{"1", 2}, {"2", 2}, {"3", 4}}}}, 9), PromodError);
}

TEST_CASE("ruleset: set and item values are checked") {
    const std::vector<std::pair<std::string, json>> bad = {
        {"sets", {{"pirates", {{"teamCap", 200}}}}},
        {"sets", {{"coastal", {{"bansPerTeam", 7}}}}},
        {"sets", {{"coastal", {{"bookSlots", 6}}}}},
        {"sets", {{"coastal", {{"perkSlots", 1.5}}}}},
        {"sets", {{"coastal", {{"teamCap", 0}}}}},
        {"sets", {{"coastal", {{"pickOrder", json::array()}}}}},
        {"sets", {{"coastal", {{"items", {{"1100", {{"*", 4}}}}}}}}},
        {"items", {{"abc", {{"*", 1}}}}},
        {"items", {{"1100", {{"ship_max_speed", 1}}}}},
        {"items", {{"1100", json::object()}}},
        {"items", {{"1100", {{"*", -0.5}}}}},
        {"items", {{"1100", {{"*", true}}}}},
        {"items", {{"1100", {{"offered", 0}}}}},
        {"format", {{"pickSeconds", 2}}},
        {"battle", {{"engageDamage", 30}}},
    };
    for (const auto& [section, value] : bad) {
        RulesetCopy copy;
        json document = copy.document("match");
        if (section == "format" || section == "battle") document[section].update(value);
        else document[section] = value;
        copy.save("match", document);
        CHECK_THROWS_AS(load_ruleset("match", copy.root), PromodError);
    }
}

TEST_CASE("ruleset: the hash folds CRLF only") {
    TempDir dir;
    const fs::path lf = dir.write("lf", "a\nb\n"), crlf = dir.write("crlf", "a\r\nb\r\n"), cr = dir.write("cr", "a\rb\r");
    CHECK(rule_digest(lf) == rule_digest(crlf));
    CHECK(rule_digest(lf) != rule_digest(cr));
    CHECK(rule_digest(dir.write("tail", "a\r")) == sha256_hex("a\r"));
}

TEST_CASE("config: [paths] rulesets sits beside server.cfg and is searched first") {
    TempDir dir;
    fs::create_directories(dir.path / "own" / "mycup");
    json document = read_json(ruleset_root() / "match" / "ruleset.json");
    document["label"] = "My Cup";
    document["format"]["minPerTeam"] = 3;
    write_file_atomic(dir.path / "own" / "mycup" / "ruleset.json", document.dump());
    const Config config = load_config(dir.write("server.cfg", "[server]\nruleset = mycup\n[paths]\nrulesets = own\n"));
    CHECK(config.rulesets == dir.path / "own");
    CHECK(config.min_per_team == 3);
    CHECK(config.ready_up);
    CHECK(config.rules->label == "My Cup");
    CHECK(config.rules->modified);
    CHECK(config.rules->changed.empty());  // not a shipped id: nothing to compare with
}

TEST_CASE("config: players_per_ip defaults to one and is bounded") {
    CHECK(load_text("[server]\nname = x\n").players_per_ip == 1);
    CHECK(load_text("[server]\nplayers_per_ip = 0\n").players_per_ip == 0);
    for (const char* bad : {"-1", "65"})
        CHECK_THROWS_AS(load_text(std::string("[server]\nplayers_per_ip = ") + bad + "\n"), PromodError);
}

TEST_CASE("config: connections_per_ip defaults to 16 and is bounded") {
    CHECK(load_text("[server]\nname = x\n").connections_per_ip == 16);
    CHECK(load_text("[server]\nconnections_per_ip = 0\n").connections_per_ip == 0);
    for (const char* bad : {"-1", "257"})
        CHECK_THROWS_AS(load_text(std::string("[server]\nconnections_per_ip = ") + bad + "\n"), PromodError);
}

TEST_CASE("config: networks lists the VPNs that may join, and refuses what is not a network") {
    const auto load = [](const std::string& networks) { return load_text("[server]\nnetwork_only = on\nnetworks = " + networks + "\n"); };
    CHECK(load("").networks.empty());
    CHECK(load("30.0.0.0/8, 203.0.113.7") .networks == std::vector<std::string>{"30.0.0.0/8", "203.0.113.7"});
    CHECK_THROWS_WITH_AS(load("0.0.0.0/0"), doctest::Contains("is not a network"), PromodError);
}

TEST_CASE("config: maps lists the arenas to keep") {
    CHECK(load_text("[server]\nmaps = santos@coastal, guanabara@line\n").maps ==
          std::vector<std::string>{"santos@coastal", "guanabara@line"});
    CHECK(load_text("[server]\nname = x\n").maps.empty());
}

TEST_CASE("config: how bots play, with defaults; the old server.cfg keys moved") {
    const auto plain = load_text("[server]\n");
    CHECK(plain.bot_skill == doctest::Approx(0.7));
    CHECK(plain.bot_skill_spread == doctest::Approx(0.1));
    CHECK(plain.bot_max_on_player == 0);
    CHECK(plain.bot_match_aim);
    CHECK(plain.bot_max_miss == doctest::Approx(0.02));
    CHECK_FALSE(plain.bot_repairs);
    CHECK(plain.allow_preview);
    CHECK_FALSE(load_text("[server]\nallow_preview = off\n").allow_preview);
    CHECK_FALSE(plain.daylight_hold);
    CHECK(plain.spawn_random);
    CHECK(plain.spawn_distance_min == doctest::Approx(400));
    CHECK(plain.spawn_distance_max == doctest::Approx(800));
    CHECK(plain.spawn_gap_min == doctest::Approx(2));
    CHECK(plain.spawn_gap_max == doctest::Approx(3));
    CHECK(plain.spawn_angle == doctest::Approx(45));
    for (const char* key : {"daylight = hold", "spawn_random = off", "spawn_distance_min = 500", "spawn_angle = 30"})
        CHECK_THROWS_WITH_AS(load_text(std::string("[server]\n") + key + "\n"), doctest::Contains("moved to the ruleset"),
                             PromodError);
    for (const char* key : {"bot_skill = 0.4", "bot_skill_spread = 0.2", "bot_max_on_player = 0", "bot_repairs = on"})
        CHECK_THROWS_WITH_AS(load_text(std::string("[server]\n") + key + "\n"), doctest::Contains("moved to the ruleset"),
                             PromodError);
}

TEST_CASE("roster: the round's bot settings go to the battle server") {
    RosterEntry entry;
    entry.preset = "Frigate";
    entry.name = "[BOT] Frigate";
    entry.bot = true;
    RosterHead head;
    CHECK(roster_text({entry}, head).find("#bots") == std::string::npos);
    head.bots = BotSettings{};
    const std::string plain = roster_text({entry}, head);
    CHECK(plain.find("#bots 0.7\n#botspread 0.1\n#botcap 0\n#botmatchaim\n#botmaxmiss 0.02\n") != std::string::npos);
    CHECK(plain.find("#botrepairs") == std::string::npos);
    head.bots->repairs = true;
    CHECK(roster_text({entry}, head).find("#botrepairs\n") != std::string::npos);
    CHECK(roster_text({entry}, head).find("#daylight") == std::string::npos);
    head.spawn = SpawnSettings{};
    CHECK(roster_text({entry}, head).find("#spawn 400.0 800.0 2.0 3.0 45.0\n") != std::string::npos);
    head.spawn->angle = 100;
    CHECK_THROWS_AS(roster_text({entry}, head), PromodError);
    head.spawn.reset();
    head.daylight_hold = true;
    CHECK(roster_text({entry}, head).find("#daylight hold\n") != std::string::npos);
    head.bots->skill = 2;
    CHECK_THROWS_AS(roster_text({entry}, head), PromodError);
}

TEST_CASE("roster: each captain's join token, and the battle server told to require it") {
    RosterEntry captain;
    captain.preset = "Frigate";
    captain.name = "Ana";
    RosterEntry bot = captain;
    bot.name = "[BOT] Frigate";
    bot.bot = true;
    RosterHead head;
    CHECK(roster_text({captain, bot}, head).find("#token") == std::string::npos);
    CHECK(roster_text({captain, bot}, head).find("#require-token") == std::string::npos);
    const std::string key = "0123456789abcdef0123456789abcdef";
    const std::string token = seat_token(key, "gen", 0);
    CHECK(token.size() == 32);
    CHECK(token == seat_token(key, "gen", 0));          // the same seat, the same round: a reconnect gets it again
    CHECK(token != seat_token(key, "gen", 1));          // another seat
    CHECK(token != seat_token(key, "next-gen", 0));     // another round
    CHECK(token != seat_token(std::string(32, 'f'), "gen", 0));  // another lobby's round
    CHECK_THROWS_AS(seat_token("", "gen", 0), PromodError);
    head.tokens[0] = token;
    const std::string text = roster_text({captain, bot}, head);
    CHECK(text.find("#token 0 " + token + "\n#require-token\n") != std::string::npos);
    head.tokens[5] = token;  // no such slot
    CHECK_THROWS_AS(roster_text({captain, bot}, head), PromodError);
    head.tokens.erase(5);
    head.tokens[1] = "not hex, with spaces";
    CHECK_THROWS_AS(roster_text({captain, bot}, head), PromodError);
}

TEST_CASE("config: bots are off or fill") {
    CHECK_FALSE(load_text("[server]\n").bots);
    CHECK(load_text("[server]\nbots = fill\n").bots);
    CHECK_FALSE(load_text("[server]\nbots = off\n").bots);
    CHECK_THROWS_WITH_AS(load_text("[server]\nbots = on\n"), doctest::Contains("off or fill"), PromodError);
}

TEST_CASE("config: configparser rules") {
    const Config config = load_text(
        "; comment\n[server]\nNAME = My server ; inline comment\nport: 27961\nmotd = a;b\n"
        "password = p#w\n[paths]\nstate = ~/promod-state\n");
    CHECK(config.name == "My server");
    CHECK(config.port == 27961);
    CHECK(config.motd == "a;b");      // no blank before ';': part of the value
    CHECK(config.password == "p#w");
    CHECK(config.state.filename() == "promod-state");
    CHECK_THROWS_AS(load_text("name = x\n"), PromodError);                  // no section
    CHECK_THROWS_AS(load_text("[server]\nport = 27960x\n"), PromodError);
    CHECK_THROWS_AS(load_text("[server]\npublic_ip = 1.2.3\n"), PromodError);
    CHECK_THROWS_AS(load_text("[server]\npublic_ip = ::1\n"), PromodError);
    CHECK(load_text("[server]\npublic_ip = 203.0.113.5\n").public_ip == "203.0.113.5");
    CHECK_THROWS_AS(load_text("[master]\nurls = ftp://x\n"), PromodError);
    CHECK(load_text("[server]\nname = x\n").admin() == 27969);
}

TEST_CASE("config: relative paths sit beside server.cfg") {
    TempDir dir;
    const Config config = load_config(dir.write("sub/server.cfg", "[paths]\narenas = arenas\n"));
    CHECK(config.arenas == fs::weakly_canonical(dir.path / "sub" / "arenas"));
}

TEST_CASE("datapack: decodes what the Python tool packed") {
    std::map<std::string, std::string> files;
    datapack::entries(promod::test::fixture("tiny.pak"),
                      [&](const std::string& name, const std::string& data) { files[name] = data; });
    REQUIRE(files.size() == 3);
    CHECK(files["a/b/one.txt"] == "first file\n");
    CHECK(files["top.json"] == "{\"x\": 1}");
    std::string expected;
    for (int k = 0; k < 4; ++k)
        for (int i = 0; i < 256; ++i) expected += static_cast<char>(i);
    CHECK(files["a/two.bin"] == expected);
    CHECK(datapack::read_header(promod::test::fixture("tiny.pak")).value["gameBuild"] == "fixture-build");
}

TEST_CASE("datapack: ensure decodes once, with the Python stamp") {
    TempDir dir;
    const fs::path dest = dir.path / "state" / "gamedata";
    datapack::ensure(promod::test::fixture("tiny.pak"), dest);
    CHECK(read_file(dest / "a" / "b" / "one.txt") == "first file\n");
    CHECK(read_file(dest / ".pack") == datapack::read_header(promod::test::fixture("tiny.pak")).raw);
    std::ofstream(dest / "a" / "b" / "one.txt", std::ios::binary) << "edited";
    datapack::ensure(promod::test::fixture("tiny.pak"), dest);  // same pack: left alone
    CHECK(read_file(dest / "a" / "b" / "one.txt") == "edited");
}

TEST_CASE("datapack: a damaged pack or not a pack is refused") {
    TempDir dir;
    std::string raw = read_file(promod::test::fixture("tiny.pak"));
    raw[raw.size() - 10] = static_cast<char>(raw[raw.size() - 10] ^ 0xFF);
    const fs::path bad = dir.write("bad.pak", raw);
    CHECK_THROWS_AS(datapack::entries(bad, [](const std::string&, const std::string&) {}), PromodError);
    CHECK_THROWS_AS(datapack::ensure(bad, dir.path / "out"), PromodError);
    CHECK_FALSE(fs::exists(dir.path / "out.tmp"));
    CHECK_THROWS_AS(datapack::read_header(dir.write("text.pak", "hello world, not a pack")), PromodError);
}

static json ranks() {
    return json::array({{{"XP", 0}, {"Name", "R0"}}, {{"XP", 100}, {"Name", "R1"}}, {{"XP", "300"}, {"Name", "R2"}}});
}

TEST_CASE("model: rank profile") {
    json p = rank_profile(ranks(), 150);
    CHECK(p["rank"] == 1);
    CHECK(p["title"] == "R1");
    CHECK(p["nextRankXP"] == 300);
    CHECK(p["xpToNext"] == 150);
    CHECK(p["progress"].get<double>() == doctest::Approx(0.25));
    json top = rank_profile(ranks(), 1000000);
    CHECK(top["maxRank"] == true);
    CHECK(top["nextRankXP"].is_null());
    CHECK(top["xpToNext"] == 0);
}

static json counters(int wins, int losses, int draws, double damage) {
    return json{{"rounds", 1}, {"wins", wins}, {"losses", losses}, {"draws", draws},
                {"kills", 0},  {"shipsLost", 0}, {"hullDamage", damage}};
}

TEST_CASE("model: ledger settles a round once and rolls bad statistics back") {
    TempDir dir;
    Ledger ledger(dir.path / "promod.sqlite3");
    CHECK(ledger.identity("person", "Person") == 0);
    CHECK(ledger.settle("first", {{"person", 3}}, json{{"person", counters(0, 0, 1, 100)}}));
    CHECK_FALSE(ledger.settle("first", {{"person", 3}}));
    json profile = ledger.profile("person", ranks());
    CHECK(profile["xp"] == 3);
    CHECK(profile["stats"]["draws"] == 1);
    CHECK(profile["stats"]["hullDamage"] == 100);
    CHECK(profile["lastReward"]["xp"] == 3);
    for (const json& bad : {counters(0, 0, 1, std::nan("")), counters(1, 0, 1, 0), [] {
             json c = counters(0, 0, 1, 0);
             c["kills"] = 0.5;
             return c;
         }()}) {
        CHECK_THROWS_AS(ledger.settle("invalid", {{"person", 100}}, json{{"person", bad}}), PromodError);
        CHECK(ledger.profile("person", ranks()) == profile);
    }
    CHECK_THROWS_AS(ledger.settle("nobody", {{"stranger", 5}}), PromodError);
    CHECK_THROWS_AS(ledger.profile("stranger", ranks()), PromodError);
    CHECK(ledger.rotation() == json{{"mode", nullptr}, {"maps", json::object()}});
    ledger.save_rotation(json{{"mode", "line"}, {"maps", {{"line", "santos@line"}}}});
    CHECK(ledger.rotation()["maps"]["line"] == "santos@line");
}

namespace {

// Runs one statement on the ledger's file (its connection closed or idle).
long long sql(const fs::path& path, const std::string& statement) {
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open(path.u8string().c_str(), &db) == SQLITE_OK);
    sqlite3_stmt* step = nullptr;
    REQUIRE(sqlite3_prepare_v2(db, statement.c_str(), -1, &step, nullptr) == SQLITE_OK);
    long long value = -1;
    if (sqlite3_step(step) == SQLITE_ROW) value = sqlite3_column_int64(step, 0);
    sqlite3_finalize(step);
    sqlite3_close(db);
    return value;
}

}  // namespace

TEST_CASE("model: identities are written when they change and forgotten after 180 idle days") {
    TempDir dir;
    const fs::path path = dir.path / "promod.sqlite3";
    const long long now = static_cast<long long>(std::time(nullptr));
    {
        Ledger ledger(path);
        ledger.identity("person", "Person");
        ledger.identity("ghost", "Ghost");
        ledger.identity("veteran", "Veteran");
        CHECK(ledger.settle("round", {{"person", 3}}));
        CHECK(ledger.settle("round2", {{"veteran", 0}}, json{{"veteran", counters(0, 0, 1, 0)}}));
        CHECK(sql(path, "SELECT seen FROM identities WHERE id='person'") >= now);
        // A poll an hour later with the same name writes nothing.
        sql(path, "UPDATE identities SET seen=" + std::to_string(now - 3600) + " WHERE id='person'");
        ledger.identity("person", "Person");
        CHECK(sql(path, "SELECT seen FROM identities WHERE id='person'") == now - 3600);
        // A new name, or a stamp a day old, is written.
        ledger.identity("person", "Person II");
        CHECK(sql(path, "SELECT seen FROM identities WHERE id='person'") >= now);
        CHECK(sql(path, "SELECT count(*) FROM identities WHERE name='Person II'") == 1);
        sql(path, "UPDATE identities SET seen=" + std::to_string(now - 2 * 86400) + " WHERE id='person'");
        ledger.identity("person", "Person II");
        CHECK(sql(path, "SELECT seen FROM identities WHERE id='person'") >= now);
    }
    const std::string old = std::to_string(now - (kIdentityDays + 1) * 86400);
    sql(path, "UPDATE identities SET seen=" + old);
    {
        Ledger reopened(path);  // prunes on open
    }
    CHECK(sql(path, "SELECT count(*) FROM identities WHERE id='ghost'") == 0);    // nothing earned
    CHECK(sql(path, "SELECT count(*) FROM identities WHERE id='person'") == 1);   // XP kept
    CHECK(sql(path, "SELECT count(*) FROM identities WHERE id='veteran'") == 1);  // a career kept
}

TEST_CASE("model: an older ledger gains the seen column") {
    TempDir dir;
    const fs::path path = dir.path / "promod.sqlite3";
    sql(path, "CREATE TABLE identities(id TEXT PRIMARY KEY, name TEXT NOT NULL, xp INTEGER NOT NULL DEFAULT 0)");
    sql(path, "INSERT INTO identities(id,name) VALUES ('old','Old')");
    Ledger ledger(path);
    CHECK(ledger.identity("old", "Old") == 0);
    CHECK(sql(path, "SELECT count(*) FROM identities WHERE seen>0") == 1);
}

TEST_CASE("model: team balance") {
    CHECK(team_allowed({0, 0}, 0, 5));
    CHECK_FALSE(team_allowed({1, 0}, 0, 5));
    CHECK(team_allowed({1, 0}, 1, 5));
    CHECK_FALSE(team_allowed({5, 5}, 0, 5));
    CHECK_FALSE(team_allowed({0, 0}, true, 5));
    CHECK_FALSE(team_allowed({0, 0}, 2, 5));
    CHECK(team_allowed({5, 5}, 0, 8));
    CHECK_FALSE(team_allowed({1, 1}, 0, 1));
    // Four captains of one side left: the other can't grow, this one can be filled.
    CHECK(team_allowed({6, 2}, 1, 8));
    CHECK_FALSE(team_allowed({6, 2}, 0, 8));
}

TEST_CASE("model: the shipped catalogue loads; an unfinished map cannot be enabled") {
    const json sets = read_json(data_dir() / "draft_rules.json")["sets"];
    const json maps = load_maps(data_dir() / "maps.json", false, &sets);
    CHECK(maps.size() > 0);
    json raw = read_json(data_dir() / "maps.json");
    raw["maps"][0]["enabled"] = true;
    TempDir dir;
    CHECK_THROWS_AS(load_maps(dir.write("bad.json", raw.dump()), false, nullptr), PromodError);
}

TEST_CASE("update: versions, release times and the notice") {
    CHECK(version_valid("0.1.0"));
    CHECK(version_valid("12.0.999999"));
    for (const char* bad : {"", "1.2", "1.2.3.4", "1..3", "a.b.c", "+1.0.0", "1.0.0 ", "1234567.0.0"})
        CHECK_FALSE(version_valid(bad));
    CHECK(newer_version("0.2.0", "0.1.9"));
    CHECK(newer_version("1.10.0", "1.9.0"));
    CHECK_FALSE(newer_version("0.1.0", "0.1.0"));
    CHECK_FALSE(newer_version("0.0.9", "0.1.0"));
    CHECK_FALSE(newer_version("x", "0.1.0"));
    CHECK(iso_seconds("1970-01-01T00:00:00Z") == 0.0);
    CHECK(iso_seconds("2026-12-14T10:00:00Z") == 1797242400.0);
    CHECK(iso_seconds("2000-02-29T23:59:59Z") == 951868799.0);
    for (const char* bad : {"", "2026-12-14", "2026-12-14T10:00:00", "2026-13-01T00:00:00Z", "2026-12-14T10:00:00+01"})
        CHECK_FALSE(iso_seconds(bad).has_value());
    CHECK(update_notice("0.2.0") == std::string("This server runs Promod ") + kVersion + "; 0.2.0 is out. Host: please update.");
}

TEST_CASE("config: [update] auto and delay_days") {
    const Config plain = load_text("[server]\nname = x\n");
    CHECK(plain.update_auto == "notify");
    CHECK(plain.update_delay_days == 3);
    const Config off = load_text("[update]\nauto = off\ndelay_days = 0\n");
    CHECK(off.update_auto == "off");
    CHECK(off.update_delay_days == 0);
#ifndef _WIN32
    CHECK(load_text("[update]\nauto = on\n").update_auto == "on");
#endif
    CHECK_THROWS_WITH_AS(load_text("[update]\nauto = yes\n"), doctest::Contains("off, notify or on"), PromodError);
    CHECK_THROWS_WITH_AS(load_text("[update]\ndelay_days = 90\n"), doctest::Contains("0-60"), PromodError);
}

TEST_CASE("config: the shipped server.cfg.example loads, [update] at its defaults") {
    const Config example = load_text(read_file(server_root() / "server.cfg.example"));
    CHECK(example.update_auto == "notify");
    CHECK(example.update_delay_days == 3);
    CHECK(example.masters == std::vector<std::string>{"http://master.navalpromod.org:27950"});
}

#ifndef _WIN32
static std::string read_text(const fs::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

TEST_CASE("sys: a process in its own group is killed with its children") {
    TempDir dir;
    const fs::path pid_file = dir.path / "child.pid";
    const auto running = [](const std::string& pid) {
        // Gone, or a zombie no one has reaped yet, is not running.
        std::ifstream stat("/proc/" + pid + "/stat");
        std::string line;
        if (!std::getline(stat, line)) return false;
        const auto close = line.rfind(')');
        return close != std::string::npos && line.size() > close + 2 && line[close + 2] != 'Z';
    };
    for (const bool group : {true, false}) {
        fs::remove(pid_file);
        Process process({"/bin/sh", "-c", "sleep 60 & echo $! > '" + pid_file.u8string() + "'; wait"},
                        dir.path / "log.txt", group);
        for (int i = 0; i < 200 && read_text(pid_file).empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::string child = read_text(pid_file);
        while (!child.empty() && std::isspace(static_cast<unsigned char>(child.back()))) child.pop_back();
        REQUIRE_FALSE(child.empty());
        CHECK(running(child));
        process.kill();
        CHECK(process.wait(5).has_value());
        bool alive = true;
        for (int i = 0; i < 100 && alive; ++i) {
            alive = running(child);
            if (alive) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        // With its own group the shell's child dies too; without, it is left
        // behind (what update.sh's curl or tar did before).
        CHECK(alive == !group);
        if (alive) ::kill(std::stoi(child), SIGKILL);
    }
}
#endif

TEST_CASE("common: a file is written over the one before, again and again") {
    promod::test::TempDir dir;
    const fs::path file = dir.path / "active.roster";
    for (const char* text : {"round 1", "round 2", "round 3"}) {
        promod::write_file_atomic(file, text);
        CHECK(promod::read_file(file) == text);
        CHECK(!fs::exists(dir.path / "active.roster.tmp"));
    }
}

TEST_CASE("sys: a log over its limit moves to .1, replacing an older one, before it is opened again") {
    promod::test::TempDir dir;
    const fs::path log = dir.path / "battle.log", older = dir.path / "battle.log.1";
    promod::rotate_log(log, 10);  // none yet: nothing happens
    CHECK(!fs::exists(log));
    CHECK(!fs::exists(older));
    promod::write_file_atomic(log, "0123456789");
    promod::rotate_log(log, 10);  // at the limit: kept
    CHECK(promod::read_file(log) == "0123456789");
    CHECK(!fs::exists(older));
    promod::write_file_atomic(older, "the oldest");
    promod::write_file_atomic(log, "0123456789A");
    promod::rotate_log(log, 10);
    CHECK(!fs::exists(log));
    CHECK(promod::read_file(older) == "0123456789A");
    CHECK(promod::kLogKeepBytes == 50ull * 1024 * 1024);
}
