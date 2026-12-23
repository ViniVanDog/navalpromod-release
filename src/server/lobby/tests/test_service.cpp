// The round service: unit tests.
#include "../service.h"
#include "support.h"

#include <cstdlib>
#include <sstream>
#include <thread>

using namespace promod;
using promod::test::TempDir;

TEST_CASE("service: tokens, hashes and perk names") {
    CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256_hex(std::string(1000, 'a')) == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
    CHECK(token_hex(12).size() == 24);
    CHECK(token_urlsafe(24).size() == 32);
    CHECK(token_urlsafe(1).size() == 2);
    CHECK(token_hex(8) != token_hex(8));
    CHECK(perk_name("Default Gunpowder 4", 4) == "Gunpowder");
    CHECK(perk_name("Gunpowder 4") == "Gunpowder 4");
    const Loadout loadout = loadout_profile(ordered_json::parse(
        R"({"fittings": {"Pandora": {"modules": [1]}, "": {}, "Bad": 3},
            "sets": {"line": {"perks": [1, 2], "books": [0, 7]}, "frigates": {"perks": [3]}, "": {}, "x": 5}})"));
    CHECK(loadout.fittings.size() == 1);
    CHECK(loadout.sets.size() == 2);
    CHECK(loadout.sets.at("line").perks == json::array({1, 2}));
    CHECK(loadout.sets.at("line").books == json::array({0, 7}));
    CHECK(loadout.sets.at("frigates").books.empty());
    // Wrong shapes are dropped.
    const Loadout bad = loadout_profile(ordered_json::parse(R"({"sets": {"line": {"perks": [1.5], "books": "z"}}})"));
    CHECK(bad.sets.at("line").perks.empty());
    CHECK(bad.sets.at("line").books.empty());
    // A profile from before 0.2: the first perk list and the first fitting's books, for every set.
    const Loadout old = loadout_profile(ordered_json::parse(
        R"({"fittings": {"A": {"books": [0, 0]}, "B": {"books": [5, 0, 6]}}, "perks": {"x": [1.5], "y": [], "largest": [3, 4]}})"));
    CHECK(old.sets.empty());
    CHECK(old.fallback.perks == json::array({3, 4}));
    CHECK(old.fallback.books == json::array({5, 0, 6}));
    Player player;
    player.fallback = old.fallback;
    CHECK(player.kit_of("line").perks == json::array({3, 4}));
    player.kit("line").perks = json::array({9});
    CHECK(player.kit_of("line").perks == json::array({9}));
    CHECK(player.kit_of("coastal").perks == json::array({3, 4}));
}

TEST_CASE("service: the engagement numbers come from the draft rules") {
    json rules = load_rules();
    const json& block = rules.at("engagement");
    const Engagement e = engagement_rules(rules);
    CHECK(e.seconds == block.at("seconds").get<long long>());
    CHECK(e.grace == block.at("grace").get<long long>());
    CHECK(e.damage == block.at("damage").get<long long>());
    CHECK(e.mercy == block.at("mercy").get<long long>());
    json missing = rules;
    missing.erase("engagement");
    CHECK_THROWS_WITH_AS(engagement_rules(missing), "draft rules have no engagement block", PromodError);
    for (const json& bad : {json(1.5), json(-1), json(true), json("180"), json(nullptr)}) {
        json spoiled = rules;
        spoiled["engagement"]["grace"] = bad;
        CHECK_THROWS_WITH_AS(engagement_rules(spoiled), "draft rules engagement.grace must be a whole number >= 0", PromodError);
    }
}

namespace {

class Replay : public Promod {
public:
    using Promod::Promod;
    json calls = json::array();
    bool running = false;
    void native(const std::string& action, const std::string& name, const json& slot, const std::string& preset) override {
        calls.push_back({action, name, slot, preset});
    }
    void native_released(std::unique_lock<std::recursive_mutex>&, const std::string& action, const std::string& name,
                         const json& slot, const std::string& preset) override {
        native(action, name, slot, preset);
    }
    void spawn() override { running = true; }
    bool listener_running() const override { return running; }
};

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t tab; (tab = line.find('\t', start)) != std::string::npos; start = tab + 1)
        out.push_back(line.substr(start, tab - start));
    out.push_back(line.substr(start));
    return out;
}

}  // namespace

TEST_CASE("service: the client's Captain tab offers exactly the ships each set drafts") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60200;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.economy = economy;
    const Replay service(options);
    const json sets = loadout_pool(economy).at("sets");
    REQUIRE(sets.size() == 3);
    for (const auto& [mode, set] : sets.items()) {
        std::map<long long, long long> offered, drafted;   // template id: rate
        for (const json& ship : set.at("ships")) offered[ship.at("templateId")] = ship.at("rate");
        for (const json& ship : service.pool(mode, json::object())) drafted[ship.at("templateId")] = ship.at("rate");
        CHECK(offered.size() == set.at("ships").size());
        CHECK(offered == drafted);
    }
}

TEST_CASE("service: officer perks and books follow the player from ship to ship in a set") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60200;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    Replay service(options);
    service.advance();
    service.phase = "waiting";
    const auto [token, player] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    const json state = service.request(token, {{"action", "state"}});
    const json ships = state.at("ships");
    REQUIRE(ships.size() >= 2);
    // Two hulls with at least one book slot each.
    std::vector<std::string> picked;
    for (const json& preset : ships) {
        const json described = service.request(token, {{"action", "equipment"}, {"preset", preset}});
        if (!described.at("equipment").at("values").at("books").empty()) picked.push_back(preset);
        if (picked.size() == 2) break;
    }
    REQUIRE(picked.size() == 2);
    const json first = service.request(token, {{"action", "equipment"}, {"preset", picked[0]}});
    json values = first.at("equipment").at("values");
    long long book = 0;
    for (const json& slot : first.at("equipment").at("slots"))
        if (slot.at("kind") == "books" && slot.at("index") == 0 && !slot.at("choices").empty()) book = slot.at("choices")[0].at("id");
    REQUIRE(book != 0);
    values["books"][0] = book;
    const json fitted = service.request(token, {{"action", "fit"}, {"preset", picked[0]}, {"values", values}});
    CHECK(fitted.at("saved").at("books") == json::array({book}));
    long long perk = 0;
    for (const json& group : first.at("perks").at("groups"))
        if (!group.at("choices").empty()) perk = group.at("choices")[0].at("id");
    REQUIRE(perk != 0);
    const json chosen = service.request(token, {{"action", "perks"}, {"preset", picked[0]}, {"perks", json::array({perk})}});
    CHECK(chosen.at("saved").at("perks") == json::array({perk}));
    // The other hull shows the same book (when its first slot takes it) and perk.
    const json second = service.request(token, {{"action", "equipment"}, {"preset", picked[1]}});
    bool takes = false;
    for (const json& slot : second.at("equipment").at("slots"))
        if (slot.at("kind") == "books" && slot.at("index") == 0)
            for (const json& choice : slot.at("choices")) takes = takes || choice.at("id") == book;
    CHECK(second.at("equipment").at("values").at("books")[0] == (takes ? book : 0));
    CHECK(second.at("perks").at("selected") == json::array({perk}));
    CHECK(second.at("loadout").at("set") == fitted.at("saved").at("set"));
    if (!takes) {
        bool reported = false;
        for (const json& left : second.at("loadout").at("leftOff")) reported = reported || left.at("id") == book;
        CHECK(reported);
    }
    // Clearing the book there clears it for the player, everywhere.
    json cleared = second.at("equipment").at("values");
    cleared["books"][0] = 0;
    if (takes) {
        const json saved = service.request(token, {{"action", "fit"}, {"preset", picked[1]}, {"values", cleared}});
        CHECK(saved.at("saved").at("books") == json::array());
        const json again = service.request(token, {{"action", "equipment"}, {"preset", picked[0]}});
        CHECK(again.at("equipment").at("values").at("books")[0] == 0);
    }
}

TEST_CASE("service: each battle set has its own loadout; a levelled perk sails at the server's level") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60200;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    Replay service(options);
    service.advance();
    service.phase = "waiting";
    // A levelled group's first level, and the level the official rules fix.
    long long low = 0, fixed = 0;
    for (const auto& [level_based, templates] : economy->officer_perk_groups())
        if (level_based && templates.size() >= 4 && !low) {
            low = templates[0];
            fixed = templates[3];
        }
    REQUIRE(low != 0);
    const std::string other = service.mode == "line" ? "coastal" : "line";
    ordered_json profile = ordered_json::parse(R"({"sets": {}})");
    profile["sets"][service.mode] = {{"perks", {low}}, {"books", ordered_json::array()}};
    profile["sets"][other] = {{"perks", ordered_json::array()}, {"books", ordered_json::array()}};
    const auto [token, player] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, profile);
    const json state = service.request(token, {{"action", "state"}});
    const std::string preset = state.at("ships")[0];
    const json shown = service.request(token, {{"action", "equipment"}, {"preset", preset}});
    REQUIRE(shown.at("perks").at("level") == 4);
    CHECK(shown.at("perks").at("selected") == json::array({fixed}));
    for (const json& left : shown.at("loadout").at("leftOff")) CHECK(left.at("id") != low);
    // Removing it in the lobby removes it: the first level does not come back.
    const json cleared = service.request(token, {{"action", "perks"}, {"preset", preset}, {"perks", json::array()}});
    CHECK(cleared.at("saved").at("perks") == json::array());
    CHECK(service.request(token, {{"action", "equipment"}, {"preset", preset}}).at("perks").at("selected") == json::array());
    // The other set's loadout is untouched.
    CHECK(player->kit_of(other).perks == json::array());
    player->kit(other).perks = json::array({fixed});
    CHECK(player->kit_of(service.mode).perks == json::array());
}

TEST_CASE("service: a ruleset's slot counts and item values reach equipment, state and roster") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    const Modifiers modifiers = read_modifiers();
    // A real item and one of its effects.
    const long long item = modifiers.begin()->first;
    const std::string effect = modifiers.begin()->second.front().attribute;
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60200;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    json classes = read_json(data_dir() / "class_rules.json");
    for (const char* set : {"line", "frigates", "coastal"})
        for (const char* place : {"largest", "middle", "smallest"}) classes["sets"][set][place]["books"]["maxSlots"] = 2;
    options.class_rules = classes;
    for (const char* set : {"line", "frigates", "coastal"}) options.item_scales[set][item] = {{effect, 1.5}, {"*", 0.5}};
    {
        // An effect the item doesn't have, or no such item, stops the server.
        PromodOptions wrong = options;
        wrong.item_scales["line"][item] = {{"NOT_AN_EFFECT", 2.0}};
        CHECK_THROWS_WITH_AS(Replay{wrong}, doctest::Contains("has no such effect"), PromodError);
        PromodOptions missing = options;
        missing.item_scales["line"] = {{999999999, {{"*", 2.0}}}};
        CHECK_THROWS_WITH_AS(Replay{missing}, doctest::Contains("not an item with effects"), PromodError);
    }
    Replay service(options);
    service.advance();
    service.phase = "waiting";
    const auto [token, player] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    const json state = service.request(token, {{"action", "state"}});
    CHECK(state.at("itemScales").at(std::to_string(item)).at(effect) == 1.5);
    CHECK(state.at("itemScales").at(std::to_string(item)).at("*") == 0.5);
    // Teams sail under no nation, whatever the map's historical ones.
    CHECK(state.at("teamNations") == json::array({0, 0}));
    if (state.contains("teams"))
        for (const json& team : state.at("teams")) CHECK(team.value("nation", 0) == 0);
    for (const json& preset : state.at("ships")) {
        long long books = 0;
        player->kit_pace = {};  // every hull in one go is past a player's equipment rate (kKitRate)
        const json described = service.request(token, {{"action", "equipment"}, {"preset", preset}});
        for (const json& slot : described.at("equipment").at("slots")) books += slot.at("kind") == "books";
        CHECK(books <= 2);
    }
    RosterEntry entry;
    entry.team = 0;
    entry.preset = "BasicCutter";
    entry.name = "Ana";
    // The round's roster carries the set's item values.
    service.entries = {entry};
    service.generation = service.campaign = "0123456789abcdef01234567";
    service.Promod::write_entries();
    const std::string text = read_file(service.roster);
    CHECK(text.find("#item " + std::to_string(item) + " " + effect + " 1.5\n") != std::string::npos);
    CHECK(text.find("#item " + std::to_string(item) + " * 0.5\n") != std::string::npos);
    int ships = 0;
    for (std::size_t start = 0, end; start < text.size(); start = end + 1) {
        end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(start, end - start);
        if (line.rfind("player\t", 0) != 0 && line.rfind("bot\t", 0) != 0) continue;
        const std::vector<std::string> fields = split_tabs(line);
        REQUIRE(fields.size() > 2);
        CHECK(fields[2] == "0");
        ships++;
    }
    CHECK(ships >= 1);
    RosterHead head;
    head.item_scales[item]["*"] = 4;
    CHECK_THROWS_AS(roster_text({entry}, head), PromodError);
}

TEST_CASE("service: a departure keeps the draft; a failed launch sails the same draft once; a restart keeps the set") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60200;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 2;
    options.economy = economy;
    double now = 1000;
    auto service = std::make_unique<Replay>(options);
    service->clock = [&] { return now; };
    service->advance();
    service->phase = "waiting";
    const std::string set = service->mode;
    const std::size_t map = service->index;
    // A restart resumes the set and map the rotation is on.
    {
        Replay again(options);
        CHECK(again.resume_rotation());
        CHECK(again.mode == set);
        CHECK(again.index == map);
    }
    std::vector<std::string> tokens;
    for (int i = 0; i < 5; ++i) {
        const auto [token, player] = service->connect("acc" + std::to_string(i), "P" + std::to_string(i), 0,
                                                      "10.0.0." + std::to_string(i + 1), now, ordered_json::object());
        tokens.push_back(token);
        if (i < 4) service->request(token, {{"action", "seat"}, {"team", i % 2}});
    }
    const auto poll = [&] {
        for (const std::string& token : tokens)
            if (service->player(token)) service->request(token, {{"action", "state"}});
    };
    service->step(now);
    REQUIRE(service->phase == "draft");
    // One of team 0's two players leaves: the draft goes on below the minimum.
    service->disconnect(tokens[0]);
    poll();
    service->step(now);
    CHECK(service->phase == "draft");
    // The fifth player takes the free seat during the draft.
    service->request(tokens[4], {{"action", "seat"}, {"team", 0}});
    // Run the draft to the battle server's start; it never acknowledges.
    std::vector<std::string> first_picks;
    int failures = 0;
    for (int i = 0; i < 200 && failures < 1; ++i) {
        now += 20;
        poll();
        try {
            service->step(now);
        } catch (const std::exception& error) {
            first_picks = service->draft->picks[0];
            service->round_failed(error.what());
            ++failures;
        }
    }
    REQUIRE(failures == 1);
    CHECK(service->phase == "results");
    CHECK(service->replay);
    CHECK(service->failure.find("sailed again") != std::string::npos);
    // After the intermission the same draft sails on the same set and map.
    now += 30;
    poll();
    service->step(now);
    CHECK(service->phase == "loading");
    CHECK(service->mode == set);
    CHECK(service->index == map);
    CHECK(service->draft->picks[0] == first_picks);
    // A second failure moves the rotation on, as before.
    for (int i = 0; i < 20 && failures < 2; ++i) {
        now += 20;
        poll();
        try {
            service->step(now);
        } catch (const std::exception& error) {
            service->round_failed(error.what());
            ++failures;
        }
    }
    REQUIRE(failures == 2);
    CHECK_FALSE(service->replay);
    now += 30;
    poll();
    service->step(now);
    CHECK(service->mode != set);
    // A team left with nobody ends the draft.
    service->phase = "waiting";
    poll();
    service->step(now);
    REQUIRE(service->phase == "draft");
    service->disconnect(tokens[2]);
    poll();
    service->step(now);
    CHECK(service->phase == "draft");  // team 0 keeps one player
    service->disconnect(tokens[4]);
    poll();
    service->step(now);
    CHECK(service->phase == "waiting");
}

TEST_CASE("service: the battle server process, its log and its exit") {
    TempDir dir;
    const fs::path log = dir.path / "battle.log";
    write_file_atomic(log, "earlier\n");
#ifdef _WIN32
    const std::vector<std::string> talk{"cmd", "/c", "echo said \"quoted arg\"& exit 3"};
    const std::vector<std::string> wait_long{"cmd", "/c", "ping -n 30 127.0.0.1 > nul"};
#else
    const std::vector<std::string> talk{"sh", "-c", "echo said \"$1\"; echo oops >&2; exit 3", "sh", "quoted arg"};
    const std::vector<std::string> wait_long{"sleep", "30"};
#endif
    {
        Process process(talk, log);
        CHECK(process.wait(10) == std::optional<int>(3));
        CHECK(process.poll() == std::optional<int>(3));
    }
    const std::string text = read_file(log);
    CHECK(starts_with(text, "earlier\n"));  // appended, as Popen with an "ab" file
    CHECK(text.find("said") != std::string::npos);
    {
        Process process(wait_long, log);
        CHECK_FALSE(process.poll());
        process.terminate();
        CHECK(process.wait(10));
    }
    // Under qemu-user (tools/test_arm64.sh) glibc's posix_spawn child runs as a
    // plain fork, so a failed exec cannot be reported back; real hardware does.
    if (std::getenv("PROMOD_QEMU_USER") == nullptr)
        CHECK_THROWS_AS(Process({"no-such-program-promod"}, log).wait(5), PromodError);
}

TEST_CASE("service: a log the running battle server appends to is rotated in place") {
    TempDir dir;
    const fs::path log = dir.path / "battle.log", older = dir.path / "battle.log.1";
    write_file_atomic(log, "earlier lines\n");
    write_file_atomic(older, "the oldest");
#ifdef _WIN32
    const std::vector<std::string> writer{
        "cmd", "/c", "echo first& ping -n 3 127.0.0.1 > nul & echo second& ping -n 30 127.0.0.1 > nul"};
#else
    const std::vector<std::string> writer{"sh", "-c", "echo first; sleep 2; echo second; sleep 30"};
#endif
    Process process(writer, log);
    const auto wait_for = [&](const std::string& text) {
        for (int i = 0; i < 400 && read_file(log).find(text) == std::string::npos; ++i)  // 20 s: Wine's ping is slow
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return read_file(log).find(text) != std::string::npos;
    };
    REQUIRE(wait_for("first"));
    rotate_log(log, 1000, true);  // under the limit: kept
    CHECK(read_file(older) == "the oldest");
    rotate_log(log, 10, true);
    const std::string moved = read_file(older);
    CHECK(starts_with(moved, "earlier lines\n"));
    CHECK(moved.find("first") != std::string::npos);
    CHECK(fs::file_size(log) == 0);
    CHECK(!fs::exists(dir.path / "battle.log.1.new"));
    REQUIRE(wait_for("second"));  // the child goes on writing, at the start of the emptied log
    const std::string after = read_file(log);
    CHECK(starts_with(after, "second"));
    CHECK(after.find('\0') == std::string::npos);
    process.terminate();
    CHECK(process.wait(10));
}

TEST_CASE("service: M7 L8 seats stay put while a round runs; kit and seat requests are paced") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60200;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    Replay service(options);
    service.advance();
    service.phase = "waiting";
    CHECK(service.ready_up_timeout == 120);
    const auto [token, player] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    const json state = service.request(token, {{"action", "state"}});
    const std::string preset = state.at("ships").at(0);
    int slowed = 0;
    for (int i = 0; i < 30; ++i) {
        try {
            service.request(token, {{"action", "equipment"}, {"preset", preset}});
        } catch (const TooFast&) {
            ++slowed;
        }
    }
    CHECK(slowed > 0);  // a burst of 10, then 2 a second
    slowed = 0;
    for (int i = 0; i < 12; ++i) {
        try {
            service.request(token, {{"action", "seat"}, {"team", i % 2}});
        } catch (const TooFast&) {
            ++slowed;
        }
    }
    CHECK(slowed > 0);  // a burst of 3, then one each 5 s
    service.phase = "active";
    CHECK_THROWS_AS(service.request(token, {{"action", "seat"}, {"team", 1 - service.seats.at("acc")}}), PromodError);
}

TEST_CASE("service: a rejoin does not refill the seat, watch and kit paces") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60210;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    Replay service(options);
    service.advance();
    service.phase = "waiting";
    const auto seat_changes = [&](const std::string& token, int tries) {
        int done = 0;
        for (int i = 0; i < tries; ++i) {
            try {
                const auto seated = service.seats.find("acc");
                service.request(token, {{"action", "seat"}, {"team", seated == service.seats.end() ? 0 : 1 - seated->second}});
                ++done;
            } catch (const TooFast&) {
            }
        }
        return done;
    };
    auto [first, player] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    service.request(first, {{"action", "seat"}, {"team", 0}});
    seat_changes(first, 10);  // the burst is spent
    // Joining again, or leaving and joining, gives the account no new burst.
    auto [second, again] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    CHECK(seat_changes(second, 3) == 0);
    service.disconnect(second);
    auto [third, back] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    CHECK(seat_changes(third, 3) == 0);
    // Another account has its own.
    auto [other, bea] = service.connect("acc2", "Bea", 0, "10.0.0.2", std::nullopt, ordered_json::object());
    int bea_done = 0;
    for (int i = 0; i < 3; ++i) {
        try {
            service.request(other, {{"action", "seat"}, {"team", i % 2}});
            ++bea_done;
        } catch (const TooFast&) {
        }
    }
    CHECK(bea_done == 3);
}

// A round in progress, as the battle server's state file would show it.
class LiveRound : public Replay {
public:
    using Replay::Replay;
    json rows = json::array();
    std::optional<json> shown;
    const std::optional<json>& snapshot() override {
        shown = json{{"ack", 0}, {"error", ""}, {"rows", rows}, {"secondsLeft", 600}, {"over", false}};
        return shown;
    }
};

TEST_CASE("service: enemy idle timers stay hidden; visitors watch only where the server allows it") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    for (const bool visitors : {false, true}) {
        TempDir dir;
        const auto economy = Economy::load();
        PromodOptions options;
        options.catalogue = catalogue;
        options.directory = dir.path;
        options.host = "127.0.0.1";
        options.port = visitors ? 60232 : 60230;
        options.hulls = load_hulls(*economy);
        options.allow_preview = true;
        options.min_per_team = 1;
        options.economy = economy;
        options.visitors_watch = visitors;
        LiveRound service(options);
        service.advance();
        const std::string preset = options.hulls.at(0).preset;
        for (int slot = 0; slot < 4; ++slot)
            service.rows.push_back({{"slot", slot}, {"team", slot % 2}, {"bot", false}, {"alive", slot != 0},
                                    {"name", "Ship" + std::to_string(slot)}, {"preset", preset},
                                    {"controller", "P" + std::to_string(slot)}, {"nativeRank", nullptr},
                                    {"engageLeft", 40.0 + slot}});
        service.phase = "active";
        service.assignments["capt"] = 2;  // drafted on team 0, alive
        service.assignments["sunk"] = 0;  // drafted on team 0, sunk
        auto [captain, c] = service.connect("capt", "Cap", 0, "10.0.0.1", std::nullopt, ordered_json::object());
        auto [sunk, s] = service.connect("sunk", "Sunk", 0, "10.0.0.3", std::nullopt, ordered_json::object());
        auto [visitor, v] = service.connect("visit", "Vis", 0, "10.0.0.2", std::nullopt, ordered_json::object());
        const json mine = service.request(captain, {{"action", "state"}});
        for (const json& row : mine.at("slots"))
            CHECK(row.at("engageLeft").is_null() == (row.at("team") != 0));
        CHECK(mine.at("engageLeft") == 42.0);
        // Kept in a local: a range-for over .at() of a temporary reads it
        // after it is destroyed (AddressSanitizer: heap-use-after-free).
        const json watched = service.request(visitor, {{"action", "state"}});
        for (const json& row : watched.at("slots"))
            CHECK(row.at("engageLeft").is_null());
        // A sunk captain still watches a teammate, whatever the setting.
        CHECK(service.request(sunk, {{"action", "watch"}}).at("watching") == true);
        if (visitors) {
            CHECK(service.request(visitor, {{"action", "watch"}}).at("watching") == true);
        } else {
            CHECK_THROWS_AS(service.request(visitor, {{"action", "watch"}}), PromodError);
            CHECK(!service.watching.count("visit"));
        }
    }
}

TEST_CASE("service: a sunk captain takes over a living bot of their own team") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60234;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    LiveRound service(options);
    service.advance();
    const std::string preset = options.hulls.at(0).preset;
    // Slots 0 (sunk) and 4 are captains of team 0; 2 is its bot, 6 a lost one; 1 an enemy bot.
    for (int slot = 0; slot < 7; ++slot) {
        const bool captain = slot == 0 || slot == 4;
        service.rows.push_back({{"slot", slot}, {"team", slot % 2}, {"bot", !captain}, {"alive", slot != 0 && slot != 6},
                                {"name", "Ship" + std::to_string(slot)}, {"preset", preset},
                                {"controller", captain ? "P" + std::to_string(slot) : ""}, {"nativeRank", nullptr},
                                {"engageLeft", nullptr}});
    }
    service.phase = "active";
    service.assignments["sunk"] = 0;
    service.assignments["capt"] = 4;
    auto [sunk, s] = service.connect("sunk", "Sunk", 0, "10.0.0.3", std::nullopt, ordered_json::object());
    auto [captain, c] = service.connect("capt", "Cap", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    auto [visitor, v] = service.connect("visit", "Vis", 0, "10.0.0.2", std::nullopt, ordered_json::object());
    const auto refused = [&](const std::string& who, const json& slot) {
        try {
            service.request(who, {{"action", "take"}, {"slot", slot}});
        } catch (const PromodError& error) {
            return std::string(error.what());
        }
        return std::string();
    };
    CHECK(refused(captain, 2) == "only a captain whose ship is lost can take over a bot");
    CHECK(refused(visitor, 2) == "that ship cannot be taken over");  // a late joiner: not a bot of this roster
    CHECK(refused(sunk, 1) == "that ship cannot be taken over");  // an enemy's
    CHECK(refused(sunk, 4) == "that ship cannot be taken over");  // a captain's
    CHECK(refused(sunk, 6) == "that ship cannot be taken over");  // lost
    service.sessions.at(sunk).watch_pace = {};
    service.rows[2]["commander"] = "Cap";
    CHECK(refused(sunk, 2) == "another captain already commands that ship");
    service.rows[2].erase("commander");
    service.sessions.at(sunk).watch_pace = {};
    const json taken = service.request(sunk, {{"action", "take"}, {"slot", 2}});
    CHECK(taken.at("inBattle") == true);
    CHECK(taken.at("ownSlot") == 0);  // their own seat, their own career
}

TEST_CASE("service: a player who joins during the round takes a living bot's ship") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60236;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    LiveRound service(options);
    service.advance();
    const std::string preset = options.hulls.at(0).preset;
    // Slot 0 a captain of team 0; 1-3 bots (3 sunk); slot 2 is team 0's bot.
    for (int slot = 0; slot < 4; ++slot) {
        const bool captain = slot == 0;
        RosterEntry entry;
        entry.team = slot % 2;
        entry.preset = preset;
        entry.bot = !captain;
        entry.name = captain ? "Cap" : "[BOT] " + std::to_string(slot);
        service.entries.push_back(entry);
        service.rows.push_back({{"slot", slot}, {"team", slot % 2}, {"bot", !captain}, {"alive", slot != 3},
                                {"name", entry.name}, {"preset", preset}, {"controller", captain ? "P0" : ""},
                                {"nativeRank", nullptr}, {"engageLeft", nullptr}});
    }
    service.generation = service.campaign = "0123456789abcdef01234567";
    service.phase = "active";
    service.assignments["capt"] = 0;
    auto [captain, c] = service.connect("capt", "Cap", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    auto [late, l] = service.connect("late", "Lea", 0, "10.0.0.2", std::nullopt, ordered_json::object());
    const auto refused = [&](const json& slot) {
        service.sessions.at(late).watch_pace = {};
        try {
            service.request(late, {{"action", "take"}, {"slot", slot}});
        } catch (const PromodError& error) {
            return std::string(error.what());
        }
        return std::string();
    };
    CHECK(refused(0) == "that ship cannot be taken over");  // a captain's
    CHECK(refused(3) == "that ship cannot be taken over");  // lost
    CHECK(refused(nullptr) == "that ship cannot be taken over");
    // Team 0 has one human already: a second there would be two against none.
    CHECK(refused(2) == "that team would unbalance the humans");
    CHECK(service.entries[2].bot);
    // Team 1's bot: theirs, in the roster before the battle server admits them.
    service.sessions.at(late).watch_pace = {};
    const json taken = service.request(late, {{"action", "take"}, {"slot", 1}});
    CHECK(service.calls.back() == json::array({"admit", "Lea", 1, preset}));
    CHECK(service.assignments.at("late") == 1);
    CHECK_FALSE(service.entries[1].bot);
    CHECK(service.entries[1].name == "Lea");
    CHECK(service.seats.at("late") == 1);
    CHECK(taken.at("inBattle") == true);
    const std::string roster = read_file(service.roster);
    CHECK(roster.find("#token 1 ") != std::string::npos);
    CHECK(roster.find("#addr 1 10.0.0.2\n") != std::string::npos);
    CHECK(roster.find("#allow 10.0.0.2\n") != std::string::npos);
    // Now a captain of the round: no second ship.
    CHECK(refused(2) == "only a captain whose ship is lost can take over a bot");
}

TEST_CASE("service: a saved loadout that cannot sail falls back to the default, never stops the round") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    TempDir dir;
    const auto economy = Economy::load();
    PromodOptions options;
    options.catalogue = catalogue;
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = 60220;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    Replay service(options);
    service.advance();
    service.phase = "waiting";
    const auto [token, player] = service.connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json::object());
    const json ships = service.request(token, {{"action", "state"}}).at("ships");
    REQUIRE(!ships.empty());
    // What each hull sails with nothing saved.
    std::map<std::string, RosterEntry> plain;
    for (const json& preset : ships) plain[preset] = service.equipped("acc", preset, RosterEntry{});
    // Saved loadouts of every wrong shape a hand-edited profile can carry.
    const std::vector<json> fittings = {
        "cannons", json::array({1, 2, 3}), json{{"cannons", "x"}, {"modules", 7}, {"books", nullptr}},
        json{{"cannons", json::array({json{{"slot", -1}, {"gun", 1e30}}})}, {"modules", json::array({-5, "a", 1e300})}},
        json{{"cannons", json::object()}, {"modules", json::array({json::array()})}, {"books", json::array({1e19})}, {"extra", 1}}};
    const std::vector<json> perks = {json::array({"a", 1.5, nullptr, json::object(), -1, 9223372036854775807LL}),
                                     json::array({json::array(), 1e300})};
    for (const json& preset : ships) {
        for (const json& bad : fittings) {
            for (const json& bad_perks : perks) {
                player->fittings[preset] = bad;
                player->fallback.perks = bad_perks;
                player->sets.clear();
                RosterEntry sailed;
                CHECK_NOTHROW(sailed = service.equipped("acc", preset, RosterEntry{}));
                CHECK(sailed.cannons == plain[preset].cannons);
            }
        }
    }
    player->fittings.clear();
    player->fallback.perks = json::array();
}

TEST_CASE("service: with bots = fill one captain starts a round and bots sail every hull nobody claims") {
    const fs::path catalogue = server_root() / "arenas" / "maps.json";
    if (!fs::exists(catalogue)) return;  // no arena pack: covered by the full run
    for (const bool bots : {false, true}) {
        TempDir dir;
        const auto economy = Economy::load();
        PromodOptions options;
        options.catalogue = catalogue;
        options.directory = dir.path;
        options.host = "127.0.0.1";
        options.port = 60240;
        options.hulls = load_hulls(*economy);
        options.allow_preview = true;
        options.min_per_team = bots ? 5 : 1;  // with bots one captain starts a round whatever the minimum
        options.economy = economy;
        options.bots = bots;
        double now = 1000;
        Replay service(options);
        service.clock = [&] { return now; };
        service.advance();
        service.phase = "waiting";
        const auto [token, player] = service.connect("acc", "Ana", 0, "10.0.0.1", now, ordered_json::object());
        service.request(token, {{"action", "seat"}, {"team", 0}});
        service.step(now);
        if (!bots) {  // one team empty: no round without bots
            CHECK(service.phase == "waiting");
            continue;
        }
        REQUIRE(service.phase == "draft");
        for (int i = 0; i < 200 && service.phase == "draft"; ++i) {
            now += 20;
            service.request(token, {{"action", "state"}});
            service.step(now);
        }
        REQUIRE(service.phase == "loading");
        std::vector<std::string> captains, bot_names;
        std::istringstream roster(read_file(dir.path / "active.roster"));
        for (std::string line; std::getline(roster, line);) {
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> fields;
            std::istringstream cells(line);
            for (std::string cell; std::getline(cells, cell, '\t');) fields.push_back(cell);
            const std::string kind = fields.at(0);
            REQUIRE(fields.size() >= 5);
            if (kind == "player") captains.push_back(fields[4]);
            else {
                CHECK(kind == "bot");
                CHECK(starts_with(fields[4], "[BOT] "));
                CHECK(fields.size() >= 14);  // fitted: the hull's default cannons
                bot_names.push_back(fields[4]);
            }
        }
        CHECK(captains == std::vector<std::string>{"Ana"});
        CHECK(bot_names.size() == 9);
        CHECK(std::set<std::string>(bot_names.begin(), bot_names.end()).size() == bot_names.size());
        for (const RosterEntry& entry : service.entries) CHECK(entry.bot == (entry.name != "Ana"));
        // Bots sail the wood a captain who chose none does.
        const std::vector<long long> wood = service.wood_builds.at(kDefaultWood).get<std::vector<long long>>();
        for (const RosterEntry& entry : service.entries) {
            REQUIRE(entry.modules.size() >= 2);
            CHECK(std::vector<long long>(entry.modules.end() - 2, entry.modules.end()) == wood);
            CHECK(service.round_woods.at(entry.name) == kDefaultWood);
        }
        CHECK(service.assignments.at("acc") >= 0);
    }
}

namespace {

// A lobby waiting for captains, at its first set, with these values of the game.
std::unique_ptr<Replay> waiting_lobby(const TempDir& dir, const std::shared_ptr<const Economy>& economy, int port,
                                      std::optional<json> class_rules = std::nullopt) {
    PromodOptions options;
    options.catalogue = server_root() / "arenas" / "maps.json";
    options.directory = dir.path;
    options.host = "127.0.0.1";
    options.port = port;
    options.hulls = load_hulls(*economy);
    options.allow_preview = true;
    options.min_per_team = 1;
    options.economy = economy;
    if (class_rules) options.class_rules = *class_rules;
    auto service = std::make_unique<Replay>(options);
    service->advance();
    service->phase = "waiting";
    return service;
}

// The first choice of a slot, or 0.
long long choice(const json& equipment, const std::string& kind, int index, std::size_t nth = 0) {
    for (const json& slot : equipment.at("slots"))
        if (slot.at("kind") == kind && slot.at("index") == index && slot.at("choices").size() > nth) return slot.at("choices")[nth].at("id");
    return 0;
}

}  // namespace

TEST_CASE("service: with per-ship loadouts each ship keeps its own modules, books and perks") {
    if (!fs::exists(server_root() / "arenas" / "maps.json")) return;
    TempDir dir;
    const auto economy = Economy::load();
    const auto service = waiting_lobby(dir, economy, 60260);
    const auto ask = [&](const std::string& token, json data) { return service->request(token, data); };
    const std::string token = service->connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json{{"perShip", true}}).first;
    const json ships = ask(token, {{"action", "state"}}).at("ships");
    REQUIRE(ships.size() >= 2);
    const json here = ships[0], there = ships[1];
    const json before = ask(token, {{"action", "equipment"}, {"preset", here}});
    CHECK(before.at("loadout").at("perShip") == true);
    const long long module = choice(before.at("equipment"), "modules", 0), book = choice(before.at("equipment"), "books", 0);
    const long long perk = before.at("perks").at("groups")[0].at("choices")[0].at("id");
    REQUIRE((module && book));
    json values = before.at("equipment").at("values");
    values["modules"][0] = module;
    values["books"][0] = book;
    const json fitted = ask(token, {{"action", "fit"}, {"preset", here}, {"values", values}});
    CHECK(fitted.at("equipment").at("values") == values);
    const json perks = ask(token, {{"action", "perks"}, {"preset", here}, {"perks", json::array({perk})}});
    CHECK(perks.at("perks").at("selected") == json::array({perk}));
    CHECK(perks.at("equipment").at("values") == values);   // the perks did not touch the rest
    const json other = ask(token, {{"action", "equipment"}, {"preset", there}});
    for (const char* kind : {"modules", "books"})
        for (const json& id : other.at("equipment").at("values").at(kind)) CHECK(id == 0);
    CHECK(other.at("perks").at("selected").empty());

    // A join that brings them: the ship's own count, "sets" is for older servers.
    const ordered_json profile = {{"perShip", true},
                                  {"fittings", {{here.get<std::string>(), {{"modules", {module}}, {"books", {book}}, {"perks", {perk}}}}}},
                                  {"sets", {{"line", {{"books", {book}}, {"perks", {perk}}}}, {"frigates", {{"books", {book}}, {"perks", {perk}}}},
                                            {"coastal", {{"books", {book}}, {"perks", {perk}}}}}}};
    const std::string second = service->connect("other", "Bea", 0, "10.0.0.2", std::nullopt, profile).first;
    const json joined = ask(second, {{"action", "equipment"}, {"preset", here}});
    CHECK(joined.at("equipment").at("values").at("modules")[0] == module);
    CHECK(joined.at("equipment").at("values").at("books")[0] == book);
    CHECK(joined.at("perks").at("selected") == json::array({perk}));
    CHECK(ask(second, {{"action", "equipment"}, {"preset", there}}).at("equipment").at("values").at("books")[0] == 0);
    CHECK(ask(second, {{"action", "equipment"}, {"preset", there}}).at("perks").at("selected").empty());
    // The same file read by an older client's rules: books and perks follow the set.
    ordered_json older = profile;
    older.erase("perShip");
    const std::string third = service->connect("older", "Caio", 0, "10.0.0.3", std::nullopt, older).first;
    const json followed = ask(third, {{"action", "equipment"}, {"preset", there}});
    CHECK(followed.at("perks").at("selected") == json::array({perk}));
    CHECK(!followed.at("loadout").contains("perShip"));
}

TEST_CASE("service: what a server's rules forbid is left off the ship, said, and not lost by fitting something else") {
    if (!fs::exists(server_root() / "arenas" / "maps.json")) return;
    TempDir dir;
    const auto economy = Economy::load();
    const auto service = waiting_lobby(dir, economy, 60280);
    const std::string token = service->connect("acc", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json{{"perShip", true}}).first;
    const std::string ship = service->request(token, {{"action", "state"}}).at("ships")[0];
    const json offered = service->request(token, {{"action", "equipment"}, {"preset", ship}}).at("equipment");
    // An item of the game these rules offer nowhere, in the first slot of each kind.
    long long hidden = 0;
    for (const auto& [id, item] : service->class_rules->modifiers) {
        bool anywhere = false;
        for (const json& slot : offered.at("slots"))
            for (const json& one : slot.at("choices")) anywhere = anywhere || one.at("id") == id;
        if (!anywhere && economy->has(id)) { hidden = id; break; }
    }
    REQUIRE(hidden != 0);
    const long long module = choice(offered, "modules", 1), book = choice(offered, "books", 1);
    REQUIRE((module && book));
    Player* player = service->session_of("acc");
    player->fittings[ship] = {{"modules", {hidden, 0, 0}}, {"books", {hidden, 0}}, {"perks", json::array()}, {"wood", "stern"}};
    const json shown = service->request(token, {{"action", "equipment"}, {"preset", ship}});
    CHECK(shown.at("equipment").at("values").at("modules")[0] == 0);
    std::set<std::string> kinds;
    for (const json& left : shown.at("loadout").at("leftOff")) {
        CHECK(left.at("id") == hidden);
        CHECK(!left.at("reason").get<std::string>().empty());
        kinds.insert(left.at("kind"));
    }
    CHECK(kinds == std::set<std::string>{"books", "modules"});
    json values = shown.at("equipment").at("values");
    values["modules"][1] = module;
    values["books"][1] = book;
    service->request(token, {{"action", "fit"}, {"preset", ship}, {"values", values}});
    CHECK(player->fittings[ship].at("modules")[0] == hidden);
    CHECK(player->fittings[ship].at("modules")[1] == module);
    CHECK(player->fittings[ship].at("books")[0] == hidden);
    CHECK(player->fittings[ship].at("books")[1] == book);
    CHECK(player->fittings[ship].at("wood") == "stern");
    for (const long long id : service->equipped("acc", ship, RosterEntry{}).modules) CHECK(id != hidden);
    // Two of one kind, from a hand-edited file: the first sails, nothing throws.
    const json clashes = loadout_pool(economy).at("clashes");
    bool tried = false;
    for (std::size_t n = 0; !tried && choice(offered, "modules", 0, n); ++n) {
        const long long a = choice(offered, "modules", 0, n);
        if (!clashes.contains(std::to_string(a))) continue;
        for (std::size_t m = 0; !tried && choice(offered, "modules", 1, m); ++m) {
            const long long b = choice(offered, "modules", 1, m);
            const json& others = clashes.at(std::to_string(a));
            if (std::find(others.begin(), others.end(), json(b)) == others.end()) continue;
            tried = true;
            player->fittings[ship] = {{"modules", {a, b, 0}}};
            const json sails = service->request(token, {{"action", "equipment"}, {"preset", ship}});
            CHECK(sails.at("equipment").at("values").at("modules") == json::array({a, 0, 0}));
            CHECK(sails.at("loadout").at("leftOff").size() == 1);
        }
    }
    CHECK(tried);
}

TEST_CASE("service: a ship's wood sails as two more modules, is everyone's to see, and is frozen for the round") {
    if (!fs::exists(server_root() / "arenas" / "maps.json")) return;
    TempDir dir;
    const auto economy = Economy::load();
    const auto service = waiting_lobby(dir, economy, 60300);
    double now = 1000;
    service->clock = [&] { return now += 1; };   // slowly enough for the equipment pace
    const std::string token = service->connect("a", "Ana", 0, "10.0.0.1", std::nullopt, ordered_json{{"perShip", true}}).first;
    const std::string other = service->connect("b", "Bob", 0, "10.0.0.2").first, observer = service->connect("c", "Cris", 0, "10.0.0.3").first;
    const json ships = service->request(token, {{"action", "state"}}).at("ships");
    const std::string hull = ships.at(0), second = ships.at(1);
    const auto fit = [&](const std::string& who, const json& wood) {
        return service->request(who, {{"action", "fit"}, {"preset", hull}, {"wood", wood}});
    };
    const auto pair_of = [&](const std::string& account) {
        const auto modules = service->equipped(account, hull, RosterEntry{}).modules;
        REQUIRE(modules.size() >= 2);
        return json(std::vector<long long>(modules.end() - 2, modules.end()));
    };
    REQUIRE(service->wood_builds.size() == 9);
    CHECK(service->wood("a", hull) == kDefaultWood);
    CHECK(pair_of("a") == service->wood_builds.at(kDefaultWood));
    CHECK(pair_of("b") == service->wood_builds.at(kDefaultWood));   // an older client sails it too
    for (const auto& [key, pair] : service->wood_builds.items()) {
        CHECK(fit(token, key).at("equipment").at("wood") == key);
        CHECK(pair_of("a") == pair);
        // The frame first, then the planking.
        CHECK(economy->at(pair[0].get<long long>()).name.find("Frame") != std::string::npos);
        CHECK(economy->at(pair[1].get<long long>()).name.find("Planking") != std::string::npos);
    }
    CHECK(service->wood("a", second) == kDefaultWood);   // a ship at a time
    CHECK_THROWS_AS(fit(token, "seasoned"), PromodError);
    CHECK_THROWS_AS(fit(token, json::array({332, 2372})), PromodError);
    fit(token, "leaks");
    // Another change leaves it alone; an older client's saved fitting has no key it doesn't know.
    service->request(token, {{"action", "fit"}, {"preset", hull}, {"cannonMode", "default"}});
    CHECK(service->wood("a", hull) == "leaks");
    const json saved = service->request(other, {{"action", "fit"}, {"preset", hull}, {"cannonMode", "default"}});
    CHECK(!saved.at("saved").at("fitting").contains("wood"));
    service->seats = {{"a", 0}, {"b", 1}};
    service->start_draft(service->clock());
    service->draft->claims["a"] = {0, hull};
    for (const auto& who : {token, other, observer})
        CHECK(service->request(who, {{"action", "state"}}).at("draft").at("teams").at(0).at("woods").at(hull) == "leaks");
    service->phase = "loading";
    service->assignments["a"] = 0;
    CHECK_THROWS_AS(fit(token, "bow"), PromodError);
    RosterEntry ship;
    ship.preset = hull;
    ship.name = "Ana";
    service->entries = {ship};
    service->round_woods[ship.name] = "leaks";
    service->connect("a", "Ana", 0, "10.0.0.1");   // rejoins with an empty profile
    CHECK(service->wood("a", hull) == "leaks");
    service->phase = "results";
    CHECK(service->wood("a", hull) == kDefaultWood);
    CHECK(service->round_woods.at("Ana") == "leaks");
}
