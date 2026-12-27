// Unit tests for the attribute engine (ship_attributes.cpp) on made-up
// modules: its lookups by name (std::string_view, no std::string built)
// and the effect factor it now skips for permanent values give the very
// same floats as the former code, kept below as the reference; module
// templates are parsed once. No game data needed; built with
// guard_tests.cpp by run.sh.
#include "doctest.h"

#include "../ship_attributes.h"
#include "../damage.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

// The former implementation, word for word but for the names of things:
// std::string keys, the factor worked out for every value.
namespace reference {

float evaluate(const std::vector<naval::CurveKey>& keys, float time) {
    return keys.empty() ? time : naval::evaluate_curve(keys.data(), keys.size(), time);
}

const naval::AttributeDef* find_attribute(const naval::ModuleSlot& module, const std::string& attribute) {
    if (!module.attributes) return nullptr;
    const auto found = module.attributes->find(attribute);
    return found == module.attributes->end() ? nullptr : &found->second;
}

float apply_modifier(float value, const naval::AttributeModifier& modifier) {
    if (std::fabs(modifier.relative) > 1e-5f) value *= 1.0f + modifier.relative;
    if (std::fabs(modifier.absolute) > 1e-5f) value += modifier.absolute;
    return value;
}

float module_effect_factor(const naval::ModuleSlot& module) {
    float factor = naval::module_hp_ratio(module);
    const naval::AttributeDef* inversion = find_attribute(module, std::string("MODULE_CALCULATION_INVERSION"));
    if (inversion != nullptr && inversion->value != 0.0f) factor = 1.0f - factor;
    const naval::AttributeDef* correction = find_attribute(module, std::string("MODULE_CALCULATION_EFFECT_CURVE"));
    if (correction != nullptr && correction->is_curve && !correction->curve.empty()) {
        factor = evaluate(correction->curve, factor);
    }
    return factor;
}

template <typename Map, typename Key>
const naval::AttributeModifier* lookup(const Map& map, const Key& key) {
    const auto found = map.find(key);
    return found == map.end() ? nullptr : &found->second;
}

bool ship_attribute(const naval::ShipLoadout& loadout, const naval::ShipModifiers& modifiers,
                    const std::string& attribute, float& value) {
    bool found = false;
    float absolute = 0.0f, relative = 0.0f;
    for (const naval::ModuleSlot& module : loadout.modules) {
        const naval::AttributeDef* def = find_attribute(module, attribute);
        if (def == nullptr || def->local || def->is_curve) continue;
        found = true;
        const float factor = def->effect_curve.empty() ? reference::module_effect_factor(module)
                                                       : evaluate(def->effect_curve, naval::module_hp_ratio(module));
        float contribution = def->value;
        if (!def->permanent) contribution = def->negative ? contribution * (1.0f - factor) : contribution * factor;
        (def->relative ? relative : absolute) += contribution;
    }
    const naval::AttributeModifier* ship = lookup(modifiers.ship, attribute);
    const naval::AttributeModifier* external = lookup(modifiers.external_ship, attribute);
    if (!found && ship == nullptr && external == nullptr) {
        value = 0.0f;
        return false;
    }
    if (std::fabs(absolute) > 1e-5f) {
        absolute *= 1.0f + relative;
    } else if (std::fabs(relative) > 1e-5f) {
        absolute = 1.0f + relative;
    }
    value = absolute;
    if (ship != nullptr) value = apply_modifier(value, *ship);
    if (external != nullptr) value = apply_modifier(value, *external);
    if (const naval::AttributeModifier* limit = lookup(modifiers.ship_limits, attribute)) {
        value = std::clamp(value, 0.0f, limit->absolute);
    }
    return true;
}

bool slot_attribute(const naval::ShipLoadout& loadout, const naval::ShipModifiers& modifiers, std::int32_t slot,
                    const std::string& attribute, float& value) {
    const naval::ModuleSlot* module = naval::module_in_slot(loadout, slot);
    const naval::AttributeDef* def = module == nullptr ? nullptr : find_attribute(*module, attribute);
    if (def == nullptr || def->is_curve) {
        value = 0.0f;
        return false;
    }
    value = def->value;
    const naval::SlotAttributeKey key{slot, attribute};
    for (const auto* layer : {&modifiers.slot, &modifiers.external_slot}) {
        if (const naval::AttributeModifier* modifier = lookup(*layer, key)) {
            value *= 1.0f + modifier->relative;
            value += modifier->absolute;
        }
    }
    if (const naval::AttributeModifier* limit = lookup(modifiers.slot_limits, key)) {
        value = std::clamp(value, 0.0f, limit->absolute);
    }
    return true;
}

}  // namespace reference

const std::vector<std::string> kNames = {
    "SHIP_TURNING_SPEED", "HOLE_DECREASE_RATE", "RAM_DECREASE_RATE", "CANNON_FIREPOWER", "CANNON_RELOAD_TIME",
    "ARMOR_THICKNESS", "SHIP_MAX_SPEED", "FIRE_PROBABILITY", "CREW",  // short enough for the small buffer
    "MODULE_CALCULATION_INVERSION", "MODULE_CALCULATION_EFFECT_CURVE"};

std::vector<naval::CurveKey> random_curve(std::mt19937& random) {
    std::uniform_real_distribution<float> value(-1.5f, 1.5f);
    std::vector<naval::CurveKey> keys;
    const int count = std::uniform_int_distribution<int>(0, 4)(random);
    float time = 0.0f;
    for (int i = 0; i < count; ++i) {
        time += std::uniform_real_distribution<float>(0.05f, 0.5f)(random);
        keys.push_back({time, value(random), value(random), value(random)});
    }
    return keys;
}

naval::ShipLoadout random_loadout(std::mt19937& random) {
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_real_distribution<float> value(-50.0f, 200.0f);
    naval::ShipLoadout loadout;
    const int modules = std::uniform_int_distribution<int>(1, 8)(random);
    for (int m = 0; m < modules; ++m) {
        naval::ModuleSlot module{};
        module.slot_id = std::uniform_int_distribution<int>(0, 5)(random);
        module.base_hp = unit(random) < 0.1f ? 0.0f : 100.0f + value(random);
        module.current_hp = module.base_hp * unit(random);
        auto attributes = std::make_shared<naval::AttributeMap>();
        for (const std::string& name : kNames) {
            if (unit(random) < 0.4f) continue;
            naval::AttributeDef def;
            def.relative = unit(random) < 0.3f;
            def.local = unit(random) < 0.15f;
            def.permanent = unit(random) < 0.4f;
            def.negative = unit(random) < 0.3f;
            def.is_curve = name == "MODULE_CALCULATION_EFFECT_CURVE" ? unit(random) < 0.8f : unit(random) < 0.1f;
            def.value = name == "MODULE_CALCULATION_INVERSION" ? (unit(random) < 0.5f ? 1.0f : 0.0f) : value(random);
            if (def.is_curve) def.curve = random_curve(random);
            if (unit(random) < 0.3f) def.effect_curve = random_curve(random);
            (*attributes)[name] = def;
        }
        module.attributes = attributes;
        loadout.modules.push_back(module);
    }
    return loadout;
}

naval::ShipModifiers random_modifiers(std::mt19937& random) {
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const auto modifier = [&] {
        return naval::AttributeModifier{unit(random) < 0.5f ? 0.0f : 20.0f * unit(random) - 5.0f,
                                        unit(random) < 0.5f ? 0.0f : unit(random) - 0.5f};
    };
    naval::ShipModifiers modifiers;
    for (const std::string& name : kNames) {
        if (unit(random) < 0.3f) modifiers.ship[name] = modifier();
        if (unit(random) < 0.3f) modifiers.external_ship[name] = modifier();
        if (unit(random) < 0.15f) modifiers.ship_limits[name] = naval::AttributeModifier{150.0f * unit(random), 0.0f};
        for (int slot = 0; slot <= 5; ++slot) {
            if (unit(random) < 0.2f) modifiers.slot[{slot, name}] = modifier();
            if (unit(random) < 0.2f) modifiers.external_slot[{slot, name}] = modifier();
            if (unit(random) < 0.1f) modifiers.slot_limits[{slot, name}] = naval::AttributeModifier{90.0f * unit(random), 0.0f};
        }
    }
    return modifiers;
}

bool same_bits(float a, float b) { return std::memcmp(&a, &b, sizeof(float)) == 0; }

}  // namespace

TEST_CASE("ship_attribute, slot_attribute and module_effect_factor give the former code's very floats") {
    std::mt19937 random(20261222);
    int compared = 0;
    for (int round = 0; round < 400; ++round) {
        const naval::ShipLoadout loadout = random_loadout(random);
        const naval::ShipModifiers modifiers = random_modifiers(random);
        for (const naval::ModuleSlot& module : loadout.modules) {
            CHECK(same_bits(naval::module_effect_factor(module), reference::module_effect_factor(module)));
        }
        for (const std::string& name : kNames) {
            float want = -1.0f, got = -2.0f;
            const bool want_found = reference::ship_attribute(loadout, modifiers, name, want);
            // By a std::string, a literal's pointer and a std::string_view alike.
            const bool got_found = naval::ship_attribute(loadout, modifiers, name, got);
            CAPTURE(round);
            CAPTURE(name);
            CHECK(got_found == want_found);
            CHECK(same_bits(got, want));
            CHECK(same_bits(naval::ship_attribute_or(loadout, modifiers, name.c_str(), 7.0f),
                            want_found ? want : 7.0f));
            for (int slot = 0; slot <= 6; ++slot) {
                float slot_want = -1.0f, slot_got = -2.0f;
                const bool slot_found = reference::slot_attribute(loadout, modifiers, slot, name, slot_want);
                CHECK(naval::slot_attribute(loadout, modifiers, slot, std::string_view(name), slot_got) == slot_found);
                CHECK(same_bits(slot_got, slot_want));
            }
            ++compared;
        }
    }
    CHECK(compared == 400 * static_cast<int>(kNames.size()));
    // A literal works as before, and an unknown name is simply not there.
    naval::ShipLoadout empty;
    naval::ShipModifiers none;
    float value = 1.0f;
    CHECK_FALSE(naval::ship_attribute(empty, none, "SHIP_TURNING_SPEED", value));
    CHECK(value == 0.0f);
    CHECK(naval::slot_attribute_or(empty, none, 3, "CANNON_FIREPOWER", 4.5f) == 4.5f);
}

TEST_CASE("a module template's XML is read once, and its attributes are shared") {
    namespace fs = std::filesystem;
    const fs::path database = fs::temp_directory_path() / ("promod-attribute-test-" + std::to_string(std::random_device{}()));
    fs::create_directories(database / "DesignModel" / "Modules");
    const auto write = [&](float firepower) {
        std::ofstream(database / "DesignModel" / "Modules" / "TestGun.xml")
            << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<ModuleTemplate xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" Type=\"Cannon\">\n"
               "  <Attributes>\n"
               "    <Pair><Key>CANNON_FIREPOWER</Key><Value xsi:type=\"FloatAttribute\" Action=\"Absolute\">"
               "<Value>" << firepower << "</Value></Value></Pair>\n"
               "    <Pair><Key>MODULE_BASE_HP</Key><Value xsi:type=\"FloatAttribute\" Action=\"Absolute\">"
               "<Value>100</Value></Value></Pair>\n"
               "  </Attributes>\n"
               "</ModuleTemplate>\n";
    };
    write(420.0f);
    std::string error;
    naval::ModuleSlot first{}, second{}, third{};
    first.current_hp = 3.0f;
    REQUIRE(naval::replace_module_template(database.string(), first, "TestGun", error));
    REQUIRE(naval::replace_module_template(database.string(), second, "TestGun", error));
    CHECK(first.attributes == second.attributes);  // one parsed map for both
    CHECK(first.cannon_firepower == 420.0f);
    CHECK(second.cannon_firepower == 420.0f);
    CHECK(first.base_hp == 100.0f);
    CHECK(first.current_hp == 3.0f);
    CHECK(first.module_type == "Cannon");
    write(999.0f);  // not read again
    REQUIRE(naval::replace_module_template(database.string(), third, "TestGun", error));
    CHECK(third.cannon_firepower == 420.0f);
    CHECK(third.attributes == first.attributes);
    naval::ModuleSlot missing{};
    CHECK_FALSE(naval::replace_module_template(database.string(), missing, "NoSuchGun", error));
    CHECK_FALSE(error.empty());
    fs::remove_all(database);
}

namespace {

// A one-gun hull in a Database and ship catalog of its own: preset, ship
// template, modules, hit chances and the .ship hull load_ship_loadout and
// load_loadout_model read.
struct TinyShipFiles {
    std::filesystem::path root;
    std::string database, ships, combat;

    TinyShipFiles() {
        namespace fs = std::filesystem;
        root = fs::temp_directory_path() / ("promod-preset-cache-test-" + std::to_string(std::random_device{}()));
        database = (root / "Database").string();
        ships = (root / "ships").string();
        combat = (root / "combat").string();
        fs::create_directories(root / "Database" / "DesignModel" / "Modules");
        fs::create_directories(root / "Database" / "DesignModel" / "Presets");
        fs::create_directories(root / "Database" / "DesignModel" / "Ships");
        fs::create_directories(root / "Database" / "Ships");
        fs::create_directories(root / "ships");
        fs::create_directories(root / "combat" / "internal");
        module("TinyHull", "Structure", 1000.0f, 6.0f);
        module("TinyGun", "Cannon", 1.0f, 0.0f);
        std::ofstream(root / "Database" / "DesignModel" / "Ships" / "TinyShip.xml")
            << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<ShipTemplate Name=\"TinyShip\" />\n";
        std::ofstream(root / "Database" / "Ships" / "TinyShip.xml")
            << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<DynamicShip><slots>"
               "<Slot><slotType>STRUCTURE</slotType><hitProbability>0.25</hitProbability>"
               "<crewHitProbablity>0.5</crewHitProbablity></Slot></slots></DynamicShip>\n";
        preset("TinyPreset", 1);
        hull(ships, 30.0f);
    }
    ~TinyShipFiles() { std::filesystem::remove_all(root); }

    void module(const std::string& name, const std::string& type, float hp, float max_speed) {
        std::ofstream(root / "Database" / "DesignModel" / "Modules" / (name + ".xml"))
            << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<ModuleTemplate xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" Type=\"" << type << "\">\n"
               "  <Attributes>\n"
               "    <Pair><Key>MODULE_BASE_HP</Key><Value xsi:type=\"FloatAttribute\" Action=\"Absolute\">"
               "<Value>" << hp << "</Value></Value></Pair>\n"
               "    <Pair><Key>SHIP_MAX_SPEED</Key><Value xsi:type=\"FloatAttribute\" Action=\"Absolute\">"
               "<Value>" << max_speed << "</Value></Value></Pair>\n"
               "  </Attributes>\n"
               "</ModuleTemplate>\n";
    }
    void preset(const std::string& name, int guns) {
        std::ofstream(root / "Database" / "DesignModel" / "Presets" / (name + ".xml"))
            << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<ShipPreset Template=\"TinyShip\"><Modules>"
               "<Pair><Key>STRUCTURE</Key><Value Template=\"TinyHull\" CurrentHp=\"2\" /></Pair>"
               "<Pair><Key>DECK_1_LEFT</Key><Value Template=\"TinyGun\" CurrentHp=\"" << guns << "\" /></Pair>"
               "</Modules></ShipPreset>\n";
    }
    void hull(const std::string& dir, float length) const {
        std::ofstream(std::filesystem::path(dir) / "TinyShip.ship")
            << "visual TinyShip\nhull " << length << " 8 6 4 8 " << length << "\n"
            << "deck 0 2 DECK_1_LEFT 1\naim 0 -4 2 0\ncannon 0 0 -4 2 1 0 -0.707107 0 0.707107\n";
    }
};

void check_same_ship(const naval::ShipLoadout& a, const naval::ShipModel& model_a, const naval::ShipLoadout& b,
                     const naval::ShipModel& model_b) {
    CHECK(a.preset_name == b.preset_name);
    CHECK(a.ship_template == b.ship_template);
    CHECK(a.visual_name == b.visual_name);
    CHECK(a.hull_prefab_visual == b.hull_prefab_visual);
    REQUIRE(a.modules.size() == b.modules.size());
    for (std::size_t i = 0; i < a.modules.size(); ++i) {
        CHECK(a.modules[i].slot_name == b.modules[i].slot_name);
        CHECK(a.modules[i].template_name == b.modules[i].template_name);
        CHECK(a.modules[i].attributes == b.modules[i].attributes);
        CHECK(a.modules[i].base_hp == b.modules[i].base_hp);
        CHECK(a.modules[i].current_hp == b.modules[i].current_hp);
        CHECK(a.modules[i].hit_probability == b.modules[i].hit_probability);
        CHECK(a.modules[i].crew_hit_probability == b.modules[i].crew_hit_probability);
    }
    CHECK(a.motion.max_speed_mps == b.motion.max_speed_mps);
    CHECK(a.motion.rudder_half_turn_time == b.motion.rudder_half_turn_time);
    CHECK(model_a.hull_length == model_b.hull_length);
    CHECK(model_a.ship_size_y == model_b.ship_size_y);
    REQUIRE(model_a.decks.size() == model_b.decks.size());
    REQUIRE(model_a.decks[0].cannons.size() == model_b.decks[0].cannons.size());
    CHECK(model_a.decks[0].cannons[0].z == model_b.decks[0].cannons[0].z);
    CHECK(model_a.decks[0].cannons[0].side_index == model_b.decks[0].cannons[0].side_index);
}

}  // namespace

TEST_CASE("a preset's loadout and hull are parsed once per directories and preset, and copied out") {
    TinyShipFiles files;
    std::string error;
    naval::ShipLoadout direct;
    naval::ShipModel direct_model;
    REQUIRE(naval::load_ship_loadout(files.database, "TinyPreset", direct, error));
    REQUIRE(naval::load_loadout_model(files.ships, direct, direct_model, error));
    naval::ShipLoadout first;
    naval::ShipModel first_model;
    REQUIRE(naval::load_preset_ship(files.database, files.ships, "TinyPreset", first, first_model, error));
    check_same_ship(first, first_model, direct, direct_model);  // as the two loads give it
    CHECK(first.modules[0].current_hp == 1000.0f);  // the hull spawns repaired
    CHECK(first.modules[0].hit_probability == 0.25f);
    CHECK(first.modules[1].current_hp == 1.0f);  // one gun
    CHECK(first_model.hull_length == 30.0f);

    // Not read again: the files changed on disk, the copy did not.
    files.preset("TinyPreset", 3);
    files.hull(files.ships, 99.0f);
    first.modules[1].current_hp = 0.0f;  // and a caller's copy is its own
    first_model.decks.clear();
    naval::ShipLoadout second;
    naval::ShipModel second_model;
    REQUIRE(naval::load_preset_ship(files.database, files.ships, "TinyPreset", second, second_model, error));
    check_same_ship(second, second_model, direct, direct_model);

    // Another ship catalog directory is another hull.
    const std::string other_ships = (files.root / "other-ships").string();
    std::filesystem::create_directories(other_ships);
    files.hull(other_ships, 55.0f);
    naval::ShipLoadout other;
    naval::ShipModel other_model;
    REQUIRE(naval::load_preset_ship(files.database, other_ships, "TinyPreset", other, other_model, error));
    CHECK(other_model.hull_length == 55.0f);

    // A preset that fails is not kept: tried again once it is there.
    naval::ShipLoadout late;
    naval::ShipModel late_model;
    error.clear();
    CHECK_FALSE(naval::load_preset_ship(files.database, files.ships, "LatePreset", late, late_model, error));
    CHECK_FALSE(error.empty());
    files.preset("LatePreset", 2);
    REQUIRE(naval::load_preset_ship(files.database, files.ships, "LatePreset", late, late_model, error));
    CHECK(late.preset_name == "LatePreset");
    CHECK(late.modules[1].current_hp == 2.0f);
    CHECK(late_model.hull_length == 99.0f);  // the hull as it is on disk now
}

TEST_CASE("a deck's muzzles stand where the game puts them") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("promod-muzzles-" + std::to_string(::getpid()));
    std::filesystem::create_directories(folder);
    const auto write = [&](const char* text) { std::ofstream(folder / "muzzles.txt") << text; };
    std::string error;
    CHECK(naval::load_muzzles(folder.string(), error) == nullptr);  // missing
    for (const char* damaged : {"deck Ocean 0 6.973818\n", "gun f 0.1 x 0.3 Cannon\n", "deck Ocean 0 6.973818 ff\n", "guns\n", ""}) {
        write(damaged);
        error.clear();
        CHECK(naval::load_muzzles(folder.string(), error) == nullptr);
        CHECK_FALSE(error.empty());
    }
    // The Ocean's upper deck and its gun, and one of its decks of combined cannons.
    write("deck Ocean 0 6.973818 ff\ndeck Ocean 2 4.141270 -\ngun f 0.101490 0.431639 -0.344094 Cannon 9 pd Medium\n"
          "gun s 0 0.9 0 Cannon 9 pd Medium\n");
    const auto muzzles = naval::load_muzzles(folder.string(), error);
    REQUIRE(muzzles != nullptr);
    naval::DeckLayoutDeck deck{};
    deck.cannons = {{-4.9f, 6.866465f, -15.6f, 0, 0.0f, -0.707107f, 0.0f, 0.707107f}, {-5.3f, 6.973818f, 20.1f, 1, 0.0f, -0.680504f, 0.0f, 0.732744f}};
    CHECK(muzzles->altitude("Ocean", 0, deck, "Cannon 9 pd Medium") == doctest::Approx(7.4055).epsilon(0.00002));  // the running game's own figure
    CHECK(muzzles->altitude("Ocean", 0, deck, "Cannon nobody knows") == doctest::Approx(6.973818));
    CHECK(muzzles->altitude("Ocean", 2, deck, "Cannon 9 pd Medium") == doctest::Approx(4.14127));
    CHECK(muzzles->altitude("Unknown", 0, deck, "Cannon 9 pd Medium") == doctest::Approx(6.973818));
    // A gun that leans back: its muzzle stands higher.
    deck.cannons = {{0.0f, 7.0f, 0.0f, 0, -0.087156f, 0.0f, 0.0f, 0.996195f}};
    CHECK(muzzles->altitude("Ocean", 0, deck, "Cannon 9 pd Medium") == doctest::Approx(7.0 + 0.984808 * 0.431639 - 0.173648 * 0.344094).epsilon(0.0001));
    CHECK(naval::load_muzzles(folder.string(), error) == muzzles);  // read once
    std::filesystem::remove_all(folder);
}

TEST_CASE("a hull's internal colliders are read once, and a missing file is looked for again") {
    TinyShipFiles files;
    const auto write = [&](const std::string& name) {
        std::ofstream(std::filesystem::path(files.combat) / "internal" / "TinyShip.txt")
            << "template TinyShip\nmesh " << name << " 9 Hull\ntri 0 0 0 1 0 0 0 1 0\ntri 0 0 0 0 1 0 0 0 1\n"
            << "box Ignored 0 Hull\n";
    };
    std::vector<naval::ColliderMesh> meshes;
    std::string error;
    CHECK_FALSE(naval::load_internal_colliders(files.combat, "TinyShip", meshes, error));
    CHECK_FALSE(error.empty());
    write("POWDER");
    REQUIRE(naval::load_internal_colliders(files.combat, "TinyShip", meshes, error));
    REQUIRE(meshes.size() == 1);
    CHECK(meshes[0].name == "POWDER");
    CHECK(meshes[0].layer == 9);
    CHECK(meshes[0].parent == "Hull");
    CHECK(meshes[0].triangles.size() == 2);
    write("CREW");  // not read again
    meshes[0].triangles.clear();
    std::vector<naval::ColliderMesh> again{naval::ColliderMesh{}, naval::ColliderMesh{}};
    REQUIRE(naval::load_internal_colliders(files.combat, "TinyShip", again, error));
    REQUIRE(again.size() == 1);
    CHECK(again[0].name == "POWDER");
    CHECK(again[0].triangles.size() == 2);
    CHECK(again[0].triangles[1][4] == 1.0f);
}

TEST_CASE("ship_attribute_with_base gives both lookups' very floats from one pass") {
    std::mt19937 random(20261223);
    const naval::ShipModifiers bare;
    for (int round = 0; round < 300; ++round) {
        const naval::ShipLoadout loadout = random_loadout(random);
        const naval::ShipModifiers modifiers = random_modifiers(random);
        for (const std::string& name : kNames) {
            float want_base = -1.0f, want_value = -1.0f;
            want_base = reference::ship_attribute(loadout, bare, name, want_base) ? want_base : 0.0f;
            want_value = reference::ship_attribute(loadout, modifiers, name, want_value) ? want_value : want_base;
            float base = -2.0f, value = -2.0f;
            naval::ship_attribute_with_base(loadout, modifiers, name, base, value);
            CAPTURE(round);
            CAPTURE(name);
            CHECK(same_bits(base, want_base));
            CHECK(same_bits(value, want_value));
        }
    }
}

TEST_CASE("the effect factor kept in the index follows the module's health and its template") {
    std::mt19937 random(20261224);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    for (int round = 0; round < 200; ++round) {
        naval::ShipLoadout loadout = random_loadout(random);
        const naval::ShipModifiers modifiers = random_modifiers(random);
        const auto check_all = [&] {
            for (const std::string& name : kNames) {
                float want = -1.0f, got = -2.0f;
                const bool found = reference::ship_attribute(loadout, modifiers, name, want);
                CHECK(naval::ship_attribute(loadout, modifiers, name, got) == found);
                CHECK(same_bits(got, want));
            }
        };
        check_all();  // builds the index
        // Damage and repair: the factor is the module's health at each lookup.
        for (naval::ModuleSlot& module : loadout.modules) module.current_hp = module.base_hp * unit(random);
        check_all();
        // Another template in a slot (an inversion or an effect curve added or
        // gone): the index is rebuilt with that module's own.
        const naval::ShipLoadout other = random_loadout(random);
        loadout.modules.front().attributes = other.modules.front().attributes;
        check_all();
    }
}
