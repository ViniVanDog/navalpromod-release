// Class rules, the cut and fittings: unit tests.
#include "../fittings.h"
#include "../numbers.h"
#include "support.h"

#include <cstdlib>

using namespace promod;
using promod::test::TempDir;

TEST_CASE("rules: the cut keeps each modifier's leaders and drops the outclassed") {
    Modifiers modifiers;
    modifiers[1] = {{"ARMOR_ALL_SIDES", "MODULE_BASE_HP", 0, 10}};     // best on every side
    modifiers[2] = {{"ARMOR_FRONT", "MODULE_BASE_HP", 0, 10}};         // ties on the bow only: outclassed
    modifiers[3] = {{"ARMOR_FRONT", "MODULE_BASE_HP", 0, 12}};         // best bow
    modifiers[4] = {{"REGULAR", "SHIP_MAX_SPEED", 0, 3}, {"REGULAR", "SHIP_TURNING_SPEED", 0, -1}};
    modifiers[5] = {{"REGULAR", "SHIP_MAX_SPEED", 0, 3}};              // same speed, no penalty: 4 goes
    modifiers[6] = {{"REGULAR", "BOARDING_ATTACK", 0, 50}};            // inert: no effect at all
    modifiers[7] = {{"REGULAR", "SOMETHING_NEW", 0, 1}};               // unknown: held for review
    const auto result = leaders({1, 2, 3, 4, 5, 6, 7}, modifiers);
    CHECK(result.keep == std::vector<long long>{1, 3, 5, 7});
    CHECK(result.held.count(7));
    const auto kept = undominated({4, 5}, modifiers, {{4, 1}, {5, 2}}, 10);
    CHECK(kept == std::vector<long long>{4, 5});  // 5 is better but costs more
    CHECK(undominated({4, 5}, modifiers, {{4, 2}, {5, 2}}, 10) == std::vector<long long>{5});
    CHECK(scaled_float(0.1, 9) == 100000000);
    CHECK(scaled_float(-12.00005, 9) == -12000050000);
}

TEST_CASE("fittings: conform keeps only the keys a fitting has") {
    TempDir temp;
    auto economy = std::make_shared<Economy>();
    Template ship;
    ship.id = 9001;
    ship.template_class = "ShipTemplate";
    ship.name = "Test hull";
    ship.raw = {{"PersistentModulesCount", 2}, {"UpgradeModulesCount", 1}};
    economy->add(ship);
    const Fittings fittings(economy, temp.write("modules.txt", ""));
    // A saved fitting with an extra key (a client's, or an edited profile):
    // validate() refuses unknown keys, so conform must drop it, or the round
    // could not be written when this player is drafted.
    const json saved = {{"cannons", json::array()}, {"modules", {5, "x"}}, {"books", json::array()}, {"extra", 1}};
    const json conformed = fittings.conform(economy->at(9001), saved);
    CHECK_FALSE(conformed.contains("extra"));
    CHECK(conformed.at("modules") == json::array({5, 0}));
    CHECK(conformed.at("books") == json::array({0}));
    CHECK(conformed.at("cannons") == json::array());
    CHECK_FALSE(fittings.conform(economy->at(9001), {{"modules", json::array()}}).contains("cannons"));
    CHECK_THROWS_AS(fittings.conform(economy->at(9001), {{"modules", 3}}), PromodError);
}

TEST_CASE("fittings: only cannon slots name a deck") {
    TempDir temp;
    auto economy = std::make_shared<Economy>();
    Template ship;
    ship.id = 9002;
    ship.template_class = "ShipTemplate";
    ship.name = "Test hull";
    ship.raw = {{"PersistentModulesCount", 1}, {"UpgradeModulesCount", 1}};
    economy->add(ship);
    const Fittings fittings(economy, temp.write("modules.txt", ""));
    // No decks on this hull: modules and books carry no deck.
    const Fittings::SlotList slots = fittings.slots(economy->at(9002), nullptr, false);
    for (const Slot& slot : *slots) CHECK(slot.deck.empty());
}

TEST_CASE("rules: a class rejection has the client's text") {
    CHECK(ClassPolicy::rejection_text("excluded for this class").id == "class_excluded");
    CHECK(ClassPolicy::rejection_text("turned off on this server").id == "item_off");
    CHECK(ClassPolicy::rejection_text("outside this class allowlist").id == "class_allowlist");
    const ClientText blocked = ClassPolicy::rejection_text("forbidden bonus for this class: armour, speed");
    CHECK(blocked.id == "class_blocked_bonus");
    CHECK(blocked.args == std::vector<std::string>{"armour, speed"});
    CHECK(ClassPolicy::rejection_text("not offered to this class: another level, no battle effect, beyond its points or "
                                      "outclassed for its cost")
              .id == "class_perk_not_offered");
    CHECK(ClassPolicy::rejection_text("something else").id.empty());
}
