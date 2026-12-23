// The ship attribute engine, ported from the client's shared
// ShipInstance / ModuleInstance (Assets.Scripts.Common.Data.Model.Realm). Every
// combat and handling value the server needs is read through it, so module
// damage, upgrades, books, woods and perks change the ship the way the vanilla
// game does.

#pragma once

#include "design_data.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace naval {

// ShipAttributeModifier: added after (absolute) / multiplied into (relative)
// the calculated value. Relative is a fraction (0.0125 = +1.25%).
struct AttributeModifier {
    float absolute = 0.0f;
    float relative = 0.0f;
};

using SlotAttributeKey = std::pair<std::int32_t, std::string>;  // SlotId, AttributeId name
using SlotAttributeView = std::pair<std::int32_t, std::string_view>;

// SlotAttributeKey's own order (slot, then name), also against a
// SlotAttributeView, so a lookup by (slot, name) copies no string.
struct SlotAttributeLess {
    using is_transparent = void;
    template <typename A, typename B>
    bool operator()(const A& left, const B& right) const {
        if (left.first != right.first) return left.first < right.first;
        return std::string_view(left.second) < std::string_view(right.second);
    }
};
template <typename Value>
using SlotAttributeMap = std::map<SlotAttributeKey, Value, SlotAttributeLess>;

// The modifier layers of a ShipInstance, in the order SHIP_INIT serialises
// them: ship and slot modifiers, ship and slot limits (ApplyOnCalculatedValue
// entries, used as upper clamps), then the external modules (upgrades, books,
// woods and perks applied by the open world).
// The maps are looked up by name without copying it (std::less<>,
// SlotAttributeLess).
struct ShipModifiers {
    std::map<std::string, AttributeModifier, std::less<>> ship;
    SlotAttributeMap<AttributeModifier> slot;
    std::map<std::string, AttributeModifier, std::less<>> ship_limits;
    SlotAttributeMap<AttributeModifier> slot_limits;
    std::map<std::string, AttributeModifier, std::less<>> external_ship;
    SlotAttributeMap<AttributeModifier> external_slot;
};

// ModuleInstance.UpdateEffectFactor: the HP ratio (inverted with
// MODULE_CALCULATION_INVERSION) through MODULE_CALCULATION_EFFECT_CURVE.
float module_hp_ratio(const ModuleSlot& module);
float module_effect_factor(const ModuleSlot& module);

// ShipInstance.TryGetAttributeValue(AttributeId): non-local module attributes
// summed (absolute) and accumulated (relative) with each non-permanent value
// scaled by its module's effect factor (or its EffectCurve over the HP
// ratio), absolute * (1 + relative), then ship and external modifiers, then
// the limit clamp.
// The name is a std::string_view: a literal costs no std::string.
bool ship_attribute(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                    std::string_view attribute, float& value);
float ship_attribute_or(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                        std::string_view attribute, float fallback = 0.0f);
// Both of ship_attribute_or(loadout, ShipModifiers{}, attribute, 0) (`base`)
// and ship_attribute_or(loadout, modifiers, attribute, base) (`value`), the
// very same floats, from one pass over the modules instead of two (a hull's
// handling reads thirteen such pairs every step).
void ship_attribute_with_base(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                              std::string_view attribute, float& base, float& value);

// ShipInstance.TryGetAttributeValue(SlotId, AttributeId): the slot module's
// own template value with slot and external slot modifiers and the slot limit.
bool slot_attribute(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                    std::int32_t slot, std::string_view attribute, float& value);
float slot_attribute_or(const ShipLoadout& loadout, const ShipModifiers& modifiers,
                        std::int32_t slot, std::string_view attribute, float fallback = 0.0f);
const ModuleSlot* module_in_slot(const ShipLoadout& loadout, std::int32_t slot);

// ShipInstance applies MODULE_BASE_HP external modifiers before components
// such as rigging cache their health.  Full network deserialization skips
// that client-side mutation, so materialise it into the serialized slots too.
void materialize_external_base_hp(ShipLoadout& loadout, const ShipModifiers& modifiers);

// Naval.Model.Design.SlotIdSplitter: group slots (DECK_1..4, DECK_ALL,
// ARMOR_ALL_SIDES) to the slots they stand for.
std::vector<std::int32_t> split_slot(std::int32_t slot);

// A live-API module (upgrade, book, wood, refit, perk) and its modifiers,
// from extracted/items/modules.txt (later build than the frozen client).
struct ItemModifier {
    std::string slot;       // SlotId name, NONE for the whole ship
    std::string attribute;  // AttributeId name
    float absolute = 0.0f;
    float percentage = 0.0f;
};

struct ItemModule {
    int id = 0;
    std::string type;  // Permanent, Regular (books), Hidden (woods, refits, perks)
    std::string permanent_type;
    std::string name;
    std::vector<ItemModifier> modifiers;
};

bool load_item_catalog(const std::string& path, std::map<int, ItemModule>& catalog,
                       std::string& error);

// Promod rulesets tune item values, never items: effect name ("*" every
// one) -> factor on both the absolute and the percentage part. A named
// effect wins over "*"; an effect named in neither is kept.
ItemModule scaled_module(const ItemModule& module, const std::map<std::string, float>& factors);

// Adds a fitted module's modifiers to the external layer, as the open world
// did before sending the ship to battle.
void apply_external_module(ShipModifiers& modifiers, const ItemModule& module);

// Wire index of an AttributeId name, or -1.
int attribute_index(const std::string& attribute);

}  // namespace naval
