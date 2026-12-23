// A lobby built from a made-up economy, catalogue and class rules, so the
// round service can be tested without the game's data or the arena pack:
// nine hulls (three each of rates 5, 6 and 7, the Coastal set), a few
// modules, books and officer perks, and a Ledger in a temporary folder.
#pragma once

#include "../service.h"
#include "support.h"

namespace promod::test {

// Item ids of the made-up economy.
namespace items {
constexpr long long kHullPlate = 501, kCopperPlate = 502;  // one permanent family: they clash
constexpr long long kPump = 503, kSailCloth = 504;
constexpr long long kDenied = 505;  // denied to every class
constexpr long long kGunsBook = 601, kSailsBook = 602, kGunsBookCopy = 603;  // 601 and 603 share a name: they clash
constexpr long long kSpeedBook = 604;
constexpr long long kGunpowder = 801, kCarpenter = 802, kSurgeon = 803;
constexpr long long kRigging1 = 811, kRigging2 = 812;  // a levelled perk
}  // namespace items

inline json perk_reference(long long id) { return {{"TemplateReference", {{"TemplateId", id}}}}; }

inline std::shared_ptr<Economy> made_up_economy() {
    using namespace items;
    auto economy = std::make_shared<Economy>();
    economy->design = {{"OfficersDescription", {{"OfficerMaxSlots", 3}, {"OfficerRanksXPRequirements", {0, 10, 20}}}},
                       {"OfficerPerksGroups",
                        {{{"IsLevelBased", false},
                          {"PerkItemTemplates", {perk_reference(kGunpowder), perk_reference(kCarpenter), perk_reference(kSurgeon)}}},
                         {{"IsLevelBased", true}, {"PerkItemTemplates", {perk_reference(kRigging1), perk_reference(kRigging2)}}}}},
                       {"GlobalIgnoreUpgradesGroup", false}};
    economy->ranks = json::array({{{"Name", "Cadet"}, {"XP", 0}},
                                  {{"Name", "Ensign"}, {"XP", 100}},
                                  {{"Name", "Lieutenant"}, {"XP", 300}},
                                  {{"Name", "Captain"}, {"XP", 1000}}});
    const auto add = [&](long long id, const std::string& cls, const std::string& name, json raw, long long price = -1) {
        Template t;
        t.id = id;
        t.template_class = cls;
        t.name = name;
        t.base_price = price;
        t.raw = std::move(raw);
        economy->add(t);
    };
    const auto module = [&](long long id, const std::string& name, long long type, long long family) {
        add(id, "ModuleTemplate", name,
            {{"ModuleType", type}, {"ApiExport", 1}, {"PermanentType", family}, {"Limitation1_Value", 1}, {"ModuleLevel", 0}});
    };
    module(kHullPlate, "Hull Plate", 1, 1);
    module(kCopperPlate, "Copper Plate", 1, 1);
    module(kPump, "Pump", 1, 2);
    module(kSailCloth, "Sail Cloth", 1, 3);
    module(kDenied, "Forbidden Thing", 1, 4);
    module(kGunsBook, "Book of Guns", 0, 0);
    module(kSailsBook, "Book of Sails", 0, 0);
    module(kGunsBookCopy, "Book of Guns", 0, 0);
    module(kSpeedBook, "Book of Speed", 0, 0);
    add(kGunpowder, "PerkTemplate", "Default Gunpowder", json::object(), 1);
    add(kCarpenter, "PerkTemplate", "Default Carpenter", json::object(), 1);
    add(kSurgeon, "PerkTemplate", "Default Surgeon", json::object(), 2);
    add(kRigging1, "PerkTemplate", "Default Rigging 1", json::object(), 1);
    add(kRigging2, "PerkTemplate", "Default Rigging 2", json::object(), 1);
    for (int i = 0; i < 9; ++i)
        add(9101 + i, "ShipTemplate", "Ship " + std::to_string(9101 + i),
            {{"PersistentModulesCount", 3}, {"UpgradeModulesCount", 3}, {"Class", 5 + i / 3}});
    return economy;
}

inline std::vector<Hull> made_up_hulls() {
    std::vector<Hull> out;
    const char* letters = "abc";
    for (int i = 0; i < 9; ++i) {
        const long long rate = 5 + i / 3;
        const double br = (rate == 5 ? 60 : rate == 6 ? 50 : 40) + i % 3;
        out.push_back({9101 + i, "Ship " + std::to_string(rate) + letters[i % 3],
                       "P" + std::to_string(rate) + letters[i % 3], rate, br, "candidate", true, false});
    }
    return out;
}

inline json made_up_class_rules() {
    const auto kind = [](long long slots, json deny) {
        return json{{"maxSlots", slots}, {"allow", nullptr}, {"deny", std::move(deny)}, {"blockedEffects", json::array()},
                    {"cut", false}, {"anySize", true}};
    };
    const auto rules = [&](long long slots) {
        return json{{"modules", kind(slots, {items::kDenied})},
                    {"books", kind(slots, json::array())},
                    {"perks", {{"points", 3}, {"maxPerks", 2}, {"allow", nullptr}, {"deny", json::array()},
                               {"blockedEffects", json::array()}, {"cut", false}}}};
    };
    return {{"schemaVersion", 1},
            {"effectGroups", {{"range", {{"CANNON_MAX_DISTANCE", "increase"}}}}},
            {"classes", {{"largest", rules(3)}, {"middle", rules(3)}, {"smallest", rules(2)}}}};
}

// The battle server's state file for a round: one row per entry.
inline std::string state_file(const std::string& generation, long long ack, const std::vector<RosterEntry>& entries,
                              double seconds_left = 600) {
    std::string text = generation + "\t" + std::to_string(ack) + "\t\t" + std::to_string(seconds_left) + "\t0\t0\t0\t0\n";
    for (std::size_t i = 0; i < entries.size(); ++i)
        text += std::to_string(i) + "\t" + std::to_string(entries[i].team) + "\t" + (entries[i].bot ? "1" : "0") + "\t1\t" +
                entries[i].name + "\t" + entries[i].preset + "\t" + (entries[i].bot ? "" : entries[i].name) + "\t\t30\n";
    return text;
}

// A service whose battle server commands are only recorded.
class Scripted : public Promod {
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

// The battle's result file for a round: the first entry sinks every enemy.
inline std::string result_file(const std::string& generation, const std::vector<RosterEntry>& entries) {
    std::string text = "generation\t" + generation + "\nbattle\t1\t" + std::to_string(entries.at(0).team) + "\t612.5\n";
    for (const RosterEntry& entry : entries) {
        const bool sunk = entry.team != entries[0].team;
        text += "ship\t" + entry.name + "\t" + (entry.bot ? "1" : "0") + "\t" + std::to_string(entry.team) + "\t" +
                entry.preset + "\t" + (sunk ? "sunk" : "alive") + "\t300\t10\t1\t200\t220\t1\t1\t1\t1\t1\t1\t1\t1.5\t1,0,2\n";
    }
    for (std::size_t i = 0; i < entries.size(); ++i)
        if (entries[i].team != entries[0].team)
            text += "hp\t" + std::to_string(i) + "\t2000\t0\nhit\t" + std::to_string(i) + "\t0\t1000\t5\n";
    return text;
}

// Everything a made-up lobby needs on disk; the service is built while the
// game folder points at it (Fittings and ClassRules read modules.txt there).
struct MadeUpLobby {
    TempDir dir;
    std::shared_ptr<Economy> economy = made_up_economy();
    PromodOptions options;
    std::shared_ptr<double> now = std::make_shared<double>(1000);

    explicit MadeUpLobby(long long port = 60300) {
        std::string modules;
        for (long long id : {501, 502, 503, 504, 505, 601, 602, 603, 604, 2356, 2359, 2364, 2365, 2366, 2371, 2376, 2377, 2378})
            modules += "module " + std::to_string(id) + "\n";
        dir.write("game/extracted/items/modules.txt", modules);
        const json maps = {{"schemaVersion", 1},
                           {"teamSize", 5},
                           {"maps", {{{"id", "made-up"},
                                      {"name", "Made-up Bay"},
                                      {"enabled", true},
                                      {"tier", {{"allowedRates", {5, 6, 7}}, {"status", "confirmed"}}},
                                      {"battleProfile", {{"scene", "made_up_scene"}, {"terrainCentre", {1.5, -2.5}}}},
                                      {"waterProfile", "calm"}}}}};
        options.catalogue = dir.write("maps.json", maps.dump());
        options.directory = dir.path / "state";
        options.host = "127.0.0.1";
        options.port = port;
        options.hulls = made_up_hulls();
        options.min_per_team = 1;
        options.economy = economy;
        options.class_rules = made_up_class_rules();
        options.preset_ready = [](const std::string&) { return true; };
        options.item_scales["coastal"][2356] = {{"*", 1.5}};
    }

    // Builds the service (any Promod subclass taking PromodOptions) with
    // fixed tokens and a fixed clock.
    template <class Service>
    std::unique_ptr<Service> make() {
        const fs::path before = game_dir();
        set_game_dir(dir.path / "game");
        std::unique_ptr<Service> service;
        try {
            service = std::make_unique<Service>(options);
        } catch (...) {
            set_game_dir(before);
            throw;
        }
        set_game_dir(before);
        auto counter = std::make_shared<long long>(0);
        service->hex_token = [counter](std::size_t n) {
            std::string out = std::to_string(++*counter);
            return std::string(n * 2 > out.size() ? n * 2 - out.size() : 0, '0') + out;
        };
        service->url_token = [counter](std::size_t) { return "token" + std::to_string(++*counter); };
        service->clock = [now = now] { return *now; };
        return service;
    }
};

}  // namespace promod::test
