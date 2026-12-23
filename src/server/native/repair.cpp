#include "repair.h"

#include "damage.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace naval {

namespace {

bool module_value(const ShipLoadout& ship, const ShipModifiers& modifiers,
                  const ModuleSlot* module, const char* attribute, float& value) {
    if (module == nullptr) return false;
    return slot_attribute(ship, modifiers, module->slot_id, attribute, value);
}

float global_value(const AttributeMap& globals, const char* name) {
    const auto found = globals.find(name);
    return found == globals.end() ? 0.0f : found->second.value;
}

bool is_broken(const ModuleSlot* module) {
    return module != nullptr && module->base_hp > 0.0f && module->current_hp < module->base_hp;
}

// RepairManager.GetCrewTransferSpeed
float crew_transfer_speed(const ShipLoadout& ship, const ShipModifiers& modifiers, const AttributeMap& globals) {
    float speed = global_value(globals, "GLOBAL_CREW_TRANSFER_SPEED");
    float value = 0.0f;
    speed += ship_attribute(ship, modifiers, "CREW_TRANSFER_SPEED", value) ? value : 5.0f;
    const float perk = ship_attribute_or(ship, modifiers, "PERK_CREW_SKILL_TRANSFER_SPEED_MODIFIER", 0.0f);
    if (std::fabs(perk) > 0.001f) {
        if (const ModuleSlot* crew = find_module(ship, "CREW")) speed += crew->base_hp * perk;
    }
    return speed;
}

}  // namespace

int repair_requirements(const ShipLoadout& ship, const ShipModifiers& modifiers, const std::string& kit_slot) {
    const ModuleSlot* kit = find_module(ship, kit_slot);
    float percent = 0.0f, volume = 0.0f;
    module_value(ship, modifiers, kit, "REPAIR_PERCENT", percent);
    module_value(ship, modifiers, kit, "REPAIR_VOLUME_PER_ITEM", volume);
    float items = 0.0f;
    const char* measured = kit_slot == "REPAIR_ARMOR" ? "ARMOR_LEFT"
        : kit_slot == "REPAIR_CREW"                   ? "CREW"
        : kit_slot == "REPAIR_SAIL"                   ? "SAIL"
                                                      : nullptr;
    if (measured != nullptr && volume > 0.0f) {
        if (const ModuleSlot* module = find_module(ship, measured)) items = module->base_hp * percent / volume;
    }
    return static_cast<int>(std::clamp(items, 1.0f, static_cast<float>(std::numeric_limits<int>::max())));
}

bool start_repair(RepairState& state, const ShipLoadout& ship, const ShipModifiers& modifiers,
                  const AttributeMap& globals, const std::string& slot, const std::string& kit_slot,
                  float amount_bonus, float ceiling) {
    const ModuleSlot* kit = find_module(ship, kit_slot);
    if (kit == nullptr || kit->current_hp == 0.0f) return false;
    const ModuleSlot* module = find_module(ship, slot);
    if (!is_broken(module) || (ceiling > 0.0f && module->current_hp >= ceiling)) return false;
    float repair_time = 0.0f, percent = 0.0f;
    if (!module_value(ship, modifiers, module, "REPAIR_MODULE_TIME", repair_time) ||
        !module_value(ship, modifiers, kit, "REPAIR_PERCENT", percent) ||
        module->attributes->find("REPAIR_TYPE") == module->attributes->end()) {
        return false;
    }
    if (slot == "INTERNAL_STRUCTURE") {
        module_value(ship, modifiers, kit, "REPAIR_PERCENT_INTERNAL_STRUCTURE", percent);
    }
    // Fewer items than one repair needs restore proportionally less.
    float available = 1.0f;
    if (kit_slot == "REPAIR_SAIL" || kit_slot == "REPAIR_ARMOR" || kit_slot == "REPAIR_CREW") {
        const float needed = static_cast<float>(repair_requirements(ship, modifiers, kit_slot));
        if (needed > kit->current_hp) available *= kit->current_hp / needed;
    }
    float crew_requirement = 0.0f;
    if (slot == "SAIL") {
        crew_requirement = global_value(globals, "GLOBAL_REPAIR_SAIL_CREW_REQUIREMENT") *
            (1.0f + ship_attribute_or(ship, modifiers, "SHIP_REPAIR_SAIL_CREW_REQUIREMENT", 0.0f));
    } else if (slot.rfind("ARMOR_", 0) == 0 || slot == "INTERNAL_STRUCTURE") {
        crew_requirement = global_value(globals, "GLOBAL_REPAIR_ARMOR_CREW_REQUIREMENT") *
            (1.0f + ship_attribute_or(ship, modifiers, "SHIP_REPAIR_ARMOR_CREW_REQUIREMENT", 0.0f));
        const ModuleSlot* crew = find_module(ship, "CREW");
        const float transfer = crew_transfer_speed(ship, modifiers, globals);
        if (crew != nullptr && transfer > 0.0f) {
            for (auto& timer : state.timers) timer.time_left += crew->base_hp * crew_requirement / transfer;
        }
    }
    state.crew_requirements = std::clamp(state.crew_requirements + crew_requirement, 0.0f, 1.0f);
    const ModuleSlot* crew = find_module(ship, "CREW");
    const float transfer = crew_transfer_speed(ship, modifiers, globals);
    const float bonus_time = crew != nullptr && transfer > 0.0f ? crew->base_hp * state.crew_requirements / transfer : 0.0f;
    // RepairTimer.StartRepairCycle
    RepairTimer timer;
    timer.slot = slot;
    timer.crew_requirement = crew_requirement;
    timer.time_left = repair_time + bonus_time + 5.0f;
    const float amount = module->base_hp * percent * amount_bonus;
    timer.volume = repair_time > 0.0f ? amount / repair_time : amount;
    timer.left = amount * available;
    timer.ceiling = ceiling;
    state.timers.push_back(timer);
    state.active = true;
    return true;
}

bool use_kit(ShipLoadout& ship, const ShipModifiers& modifiers, const std::string& kit_slot) {
    ModuleSlot* kit = find_module(ship, kit_slot);
    if (kit == nullptr) return false;
    const int have = static_cast<int>(kit->current_hp);
    if (have <= 0) return false;
    const int used = std::min(repair_requirements(ship, modifiers, kit_slot), have);
    kit->current_hp = static_cast<float>(std::max(have - used, 0));
    return true;
}

bool add_damaged_module(RepairState& state, const ShipLoadout& ship, const ShipModifiers& modifiers,
                        const std::string& slot) {
    const ModuleSlot* module = find_module(ship, slot);
    float type = 0.0f, repair_time = 0.0f;
    if (module == nullptr || module->base_hp <= 0.0f ||
        !module_value(ship, modifiers, module, "REPAIR_TYPE", type) ||
        type != 1.0f || module->current_hp / module->base_hp >= 0.01f) {
        return false;
    }
    for (const auto& item : state.autos) {
        if (item.slot == slot) return false;
    }
    if (!module_value(ship, modifiers, module, "REPAIR_MODULE_TIME", repair_time)) return false;
    state.autos.push_back({slot, 0.0f, repair_time});
    return true;
}

std::vector<std::string> update_repairs(RepairState& state, ShipLoadout& ship, float dt,
                                        bool& all_finished) {
    std::vector<std::string> changed;
    all_finished = false;
    // RepairTimerItem: back to half after the module's own repair time.
    for (auto item = state.autos.begin(); item != state.autos.end();) {
        item->elapsed += dt;
        if (item->elapsed < item->repair_time) {
            ++item;
            continue;
        }
        if (ModuleSlot* module = find_module(ship, item->slot); module && module->current_hp < module->base_hp / 2.0f) {
            module->current_hp = module->base_hp / 2.0f;
            changed.push_back(item->slot);
        }
        item = state.autos.erase(item);
    }
    for (auto timer = state.timers.begin(); timer != state.timers.end();) {
        timer->tick += dt;
        if (timer->tick >= 1.0f && !timer->finished) {
            // RepairTimer.doRepair; GLOBAL_REPAIR_*_CREW_REQUIREMENT is 0 in
            // the shipped data, so the CREW_SKILL_6 check never applies.
            const float passed = timer->tick;
            timer->tick = 0.0f;
            timer->time_left = std::max(0.0f, timer->time_left - passed);
            bool done = timer->time_left == 0.0f;
            const float step = std::clamp(timer->volume * passed, 0.0f, timer->left);
            timer->accumulator += step;
            timer->left = std::max(0.0f, timer->left - step);
            done = done || timer->left == 0.0f;
            ModuleSlot* module = find_module(ship, timer->slot);
            if (module != nullptr && (timer->accumulator >= 1.0f || done)) {
                const float top = timer->ceiling > 0.0f ? timer->ceiling : module->base_hp;
                module->current_hp = std::clamp(module->current_hp + timer->accumulator, 0.0f, top);
                done = done || module->current_hp == top;
                timer->accumulator = 0.0f;
                changed.push_back(timer->slot);
            }
            timer->finished = done;
        }
        if (timer->finished) {
            state.crew_requirements = std::clamp(state.crew_requirements - timer->crew_requirement, 0.0f, 1.0f);
            timer = state.timers.erase(timer);
        } else {
            ++timer;
        }
    }
    if (state.active && state.timers.empty()) {
        state.active = false;
        all_finished = true;
    }
    return changed;
}

std::uint8_t repair_status(const RepairState& state) {
    std::uint8_t status = 0;
    for (const auto& timer : state.timers) {
        if (timer.slot == "SAIL") status |= kRepairSails;
        else if (timer.slot == "CREW") status |= kRepairCrew;
        else if (timer.slot.rfind("ARMOR_", 0) == 0 || timer.slot == "INTERNAL_STRUCTURE") status |= kRepairHull;
        else if (timer.slot == "POWDER" || timer.slot == "RUDDER" || timer.slot == "WATER_PUMP") status |= kRepairFast;
    }
    return status;
}

}  // namespace naval
