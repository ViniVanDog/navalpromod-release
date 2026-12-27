#include "ship_attributes.h"

#include "attribute_ids.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <sstream>
#include <unordered_map>

namespace naval {
namespace {

float evaluate(const std::vector<CurveKey>& keys, float time) {
    return keys.empty() ? time : evaluate_curve(keys.data(), keys.size(), time);
}

const AttributeDef* find_attribute(const ModuleSlot& module, std::string_view attribute) {
    if (!module.attributes) {
        return nullptr;
    }
    const auto found = module.attributes->find(attribute);
    return found == module.attributes->end() ? nullptr : &found->second;
}

// ShipInstance.ApplyAttributeModifier: relative first, then absolute.
float apply_modifier(float value, const AttributeModifier& modifier) {
    if (std::fabs(modifier.relative) > 1e-5f) {
        value *= 1.0f + modifier.relative;
    }
    if (std::fabs(modifier.absolute) > 1e-5f) {
        value += modifier.absolute;
    }
    return value;
}

std::uintptr_t attribute_fingerprint(const ShipLoadout& loadout) {
    std::uintptr_t hash = 1469598103934665603ull;
    for (const auto& module : loadout.modules) {
        hash = (hash ^ reinterpret_cast<std::uintptr_t>(module.attributes.get())) * 1099511628211ull;
    }
    return hash;
}

const ShipLoadout::AttributeIndex& attribute_index(const ShipLoadout& loadout) {
    const std::uintptr_t fingerprint = attribute_fingerprint(loadout);
    const auto& cached = loadout.attribute_index;
    if (cached && cached->fingerprint == fingerprint && cached->modules == loadout.modules.size()) {
        return *cached;
    }
    auto index = std::make_shared<ShipLoadout::AttributeIndex>();
    index->fingerprint = fingerprint;
    index->modules = loadout.modules.size();
    index->effect.resize(loadout.modules.size());
    for (std::size_t i = 0; i < loadout.modules.size(); ++i) {
        const auto& attributes = loadout.modules[i].attributes;
        index->effect[i] = {find_attribute(loadout.modules[i], "MODULE_CALCULATION_INVERSION"),
                            find_attribute(loadout.modules[i], "MODULE_CALCULATION_EFFECT_CURVE")};
        if (!attributes) continue;
        index->owners.push_back(attributes);
        for (const auto& [name, def] : *attributes) index->by_name[std::string_view(name)].emplace_back(i, &def);
    }
    loadout.attribute_index = index;
    return *index;
}

template <typename Map, typename Key>
const AttributeModifier* lookup(const Map& map, const Key& key) {
    const auto found = map.find(key);
    return found == map.end() ? nullptr : &found->second;
}

}  // namespace

float module_hp_ratio(const ModuleSlot& module) {
    return module.base_hp > 0.0f ? module.current_hp / module.base_hp : 0.0f;
}

namespace {

// module_effect_factor with the module's two calculation attributes given
// (ship_attribute takes them from its index).
float effect_factor(const ModuleSlot& module, const AttributeDef* inversion, const AttributeDef* correction) {
    float factor = module_hp_ratio(module);
    if (inversion != nullptr && inversion->value != 0.0f) {
        factor = 1.0f - factor;
    }
    if (correction != nullptr && correction->is_curve && !correction->curve.empty()) {
        factor = evaluate(correction->curve, factor);
    }
    return factor;
}

}  // namespace

float module_effect_factor(const ModuleSlot& module) {
    // Looked up as std::string_view (AttributeMap's std::less<>): both names
    // are longer than std::string's small buffer.
    return effect_factor(module, find_attribute(module, "MODULE_CALCULATION_INVERSION"),
                         find_attribute(module, "MODULE_CALCULATION_EFFECT_CURVE"));
}

namespace {

// ShipInstance's sum over the modules that define an attribute (the first
// half of ship_attribute), before any modifier.
struct ModuleSum {
    bool found = false;
    float absolute = 0.0f;
    float relative = 0.0f;
};

ModuleSum module_sum(const ShipLoadout& loadout, std::string_view attribute) {
    ModuleSum sum;
    // Only the modules that define it, in module order: the same sum as
    // searching every module's map, without the searching.
    const auto& index = attribute_index(loadout);
    const auto defined = index.by_name.find(attribute);
    static const std::vector<std::pair<std::size_t, const AttributeDef*>> none;
    for (const auto& [slot, def] : defined == index.by_name.end() ? none : defined->second) {
        const ModuleSlot& module = loadout.modules[slot];
        if (def->local || def->is_curve) {
            continue;
        }
        sum.found = true;
        float contribution = def->value;
        if (!def->permanent) {
            // A permanent value ignores the module's health: no factor.
            const float factor = def->effect_curve.empty()
                ? effect_factor(module, index.effect[slot].first, index.effect[slot].second)
                : evaluate(def->effect_curve, module_hp_ratio(module));
            contribution = def->negative ? contribution * (1.0f - factor) : contribution * factor;
        }
        (def->relative ? sum.relative : sum.absolute) += contribution;
    }
    return sum;
}

// The second half: the sum combined, then the ship and external modifiers
// and the limit.
bool with_modifiers(ModuleSum sum, const ShipModifiers& modifiers, std::string_view attribute, float& value) {
    float absolute = sum.absolute;
    const float relative = sum.relative;
    const AttributeModifier* ship = lookup(modifiers.ship, attribute);
    const AttributeModifier* external = lookup(modifiers.external_ship, attribute);
    if (!sum.found && ship == nullptr && external == nullptr) {
        value = 0.0f;
        return false;
    }
    if (std::fabs(absolute) > 1e-5f) {
        absolute *= 1.0f + relative;
    } else if (std::fabs(relative) > 1e-5f) {
        absolute = 1.0f + relative;
    }
    value = absolute;
    if (ship != nullptr) {
        value = apply_modifier(value, *ship);
    }
    if (external != nullptr) {
        value = apply_modifier(value, *external);
    }
    if (const AttributeModifier* limit = lookup(modifiers.ship_limits, attribute)) {
        value = std::clamp(value, 0.0f, limit->absolute);
    }
    return true;
}

}  // namespace

bool ship_attribute(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                    std::string_view attribute, float& value) {
    return with_modifiers(module_sum(loadout, attribute), modifiers, attribute, value);
}

void ship_attribute_with_base(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                              std::string_view attribute, float& base, float& value) {
    static const ShipModifiers bare;
    const ModuleSum sum = module_sum(loadout, attribute);
    float read = 0.0f;
    base = with_modifiers(sum, bare, attribute, read) ? read : 0.0f;
    value = with_modifiers(sum, modifiers, attribute, read) ? read : base;
}

float ship_attribute_or(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                        std::string_view attribute, float fallback) {
    float value = 0.0f;
    return ship_attribute(loadout, modifiers, attribute, value) ? value : fallback;
}

const ModuleSlot* module_in_slot(const ShipLoadout& loadout, std::int32_t slot) {
    for (const auto& module : loadout.modules) {
        if (module.slot_id == slot) {
            return &module;
        }
    }
    return nullptr;
}

bool slot_attribute(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                    std::int32_t slot, std::string_view attribute, float& value) {
    const ModuleSlot* module = module_in_slot(loadout, slot);
    const AttributeDef* def = module == nullptr ? nullptr : find_attribute(*module, attribute);
    if (def == nullptr || def->is_curve) {
        value = 0.0f;
        return false;
    }
    value = def->value;
    // The maps compare a (slot, name) view, so the name is not copied.
    const SlotAttributeView key{slot, attribute};
    for (const auto* layer : {&modifiers.slot, &modifiers.external_slot}) {
        if (const AttributeModifier* modifier = lookup(*layer, key)) {
            value *= 1.0f + modifier->relative;
            value += modifier->absolute;
        }
    }
    if (const AttributeModifier* limit = lookup(modifiers.slot_limits, key)) {
        value = std::clamp(value, 0.0f, limit->absolute);
    }
    return true;
}

float slot_attribute_or(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                        std::int32_t slot, std::string_view attribute, float fallback) {
    float value = 0.0f;
    return slot_attribute(loadout, modifiers, slot, attribute, value) ? value : fallback;
}

void materialize_external_base_hp(ShipLoadout& loadout, const ShipModifiers& modifiers) {
    for (ModuleSlot& module : loadout.modules) {
        const auto key = SlotAttributeKey{module.slot_id, "MODULE_BASE_HP"};
        if (modifiers.external_slot.find(key) == modifiers.external_slot.end() || module.base_hp <= 0.0f) {
            continue;
        }
        float adjusted = 0.0f;
        if (!slot_attribute(loadout, modifiers, module.slot_id, "MODULE_BASE_HP", adjusted) || adjusted <= 0.0f) {
            continue;
        }
        const float ratio = std::clamp(module.current_hp / module.base_hp, 0.0f, 1.0f);
        module.plain_base_hp = module.base_hp;
        module.base_hp = adjusted;
        module.current_hp = adjusted * ratio;
    }
}

std::vector<std::int32_t> split_slot(std::int32_t slot) {
    const auto id = [](const char* name) { return naval::slot_id(name); };
    const auto names = [&](std::initializer_list<const char*> list) {
        std::vector<std::int32_t> slots;
        for (const char* name : list) {
            if (id(name) >= 0) {
                slots.push_back(id(name));
            }
        }
        return slots;
    };
    if (slot == id("DECK_1")) return names({"DECK_1_LEFT", "DECK_1_RIGHT"});
    if (slot == id("DECK_2")) return names({"DECK_2_LEFT", "DECK_2_RIGHT"});
    if (slot == id("DECK_3")) return names({"DECK_3_LEFT", "DECK_3_RIGHT"});
    if (slot == id("DECK_4")) return names({"DECK_4_LEFT", "DECK_4_RIGHT"});
    if (slot == id("DECK_ALL")) {
        return names({"DECK_1_LEFT", "DECK_2_LEFT", "DECK_3_LEFT", "DECK_4_LEFT",
                      "DECK_1_RIGHT", "DECK_2_RIGHT", "DECK_3_RIGHT", "DECK_4_RIGHT",
                      "DECK_FRONT", "DECK_2_FRONT", "DECK_3_FRONT", "DECK_4_FRONT",
                      "DECK_BACK", "DECK_2_BACK", "DECK_3_BACK", "DECK_4_BACK",
                      "DECK_CENTRAL"});
    }
    if (slot == id("ARMOR_ALL_SIDES")) {
        return names({"ARMOR_FRONT", "ARMOR_LEFT", "ARMOR_RIGHT", "ARMOR_BACK"});
    }
    return {slot};
}

bool load_item_catalog(const std::string& path, std::map<int, ItemModule>& catalog,
                       std::string& error) {
    std::ifstream input(path);
    if (!input) {
        error = path + " is missing; run tools/prepare.py";
        return false;
    }
    catalog.clear();
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        std::string record;
        fields >> record;
        if (record == "module") {
            ItemModule module;
            fields >> module.id >> module.type >> module.permanent_type >> module.name;
            catalog[module.id] = std::move(module);
        } else if (record == "modifier") {
            int id = 0;
            ItemModifier modifier;
            fields >> id >> modifier.slot >> modifier.attribute >> modifier.absolute >>
                modifier.percentage;
            const auto found = catalog.find(id);
            if (!fields || found == catalog.end()) {
                error = path + ": malformed modifier record";
                return false;
            }
            found->second.modifiers.push_back(std::move(modifier));
        }
    }
    return true;
}

ItemModule scaled_module(const ItemModule& module, const std::map<std::string, float>& factors) {
    ItemModule scaled = module;
    const auto every = factors.find("*");
    for (ItemModifier& modifier : scaled.modifiers) {
        const auto own = factors.find(modifier.attribute);
        const float factor = own != factors.end() ? own->second : every != factors.end() ? every->second : 1.0f;
        modifier.absolute *= factor;
        modifier.percentage *= factor;
    }
    return scaled;
}

void apply_external_module(ShipModifiers& modifiers, const ItemModule& module) {
    for (const ItemModifier& modifier : module.modifiers) {
        AttributeModifier add{modifier.absolute, modifier.percentage / 100.0f};
        const std::int32_t slot = slot_id(modifier.slot);
        if (modifier.slot == "NONE" || slot < 0) {
            AttributeModifier& target = modifiers.external_ship[modifier.attribute];
            target.absolute += add.absolute;
            target.relative += add.relative;
            continue;
        }
        for (const std::int32_t split : split_slot(slot)) {
            AttributeModifier& target = modifiers.external_slot[{split, modifier.attribute}];
            target.absolute += add.absolute;
            target.relative += add.relative;
        }
    }
}

int attribute_index(const std::string& attribute) {
    static const std::unordered_map<std::string, int> indices = [] {
        std::unordered_map<std::string, int> map;
        for (std::size_t i = 0; i < kAttributeNames.size(); ++i) {
            map[kAttributeNames[i]] = static_cast<int>(i);
        }
        return map;
    }();
    const auto found = indices.find(attribute);
    return found == indices.end() ? -1 : found->second;
}

}  // namespace naval
