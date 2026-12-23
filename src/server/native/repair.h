// Battle repairs: a port of the client's shared RepairManager, RepairTimer
// and RepairTimerItem (NavalAction.Common.Data.RepairSystem).
//
// A repair kit slot (REPAIR_ARMOR, REPAIR_SAIL, REPAIR_CREW, REPAIR_GENERIC)
// holds repair items as its hit points. One repair uses
// CalculateRepairRequirements items (the repaired module's base HP x
// REPAIR_PERCENT / REPAIR_VOLUME_PER_ITEM) and restores REPAIR_PERCENT of the
// module's base HP over REPAIR_MODULE_TIME (+5 s), scaled down when the kit
// holds fewer items than one repair needs. REPAIR_TYPE 1 modules (rudder,
// pump, powder room) knocked under 1 % come back to half after their own
// REPAIR_MODULE_TIME on their own.

#pragma once

#include "design_data.h"
#include "ship_attributes.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace naval {

struct RepairTimer {
    std::string slot;  // the module being repaired
    float crew_requirement = 0.0f;
    float time_left = 0.0f;
    float left = 0.0f;    // hit points still to restore
    float volume = 0.0f;  // hit points per second
    float accumulator = 0.0f;
    float tick = 0.0f;
    float ceiling = 0.0f;  // RepairTimer _initialHpValue when set, else base HP
    bool finished = false;
};

struct AutoRepair {
    std::string slot;
    float elapsed = 0.0f;
    float repair_time = 0.0f;
};

// RepairManager.ERepairStatus
constexpr std::uint8_t kRepairHull = 1;
constexpr std::uint8_t kRepairSails = 2;
constexpr std::uint8_t kRepairCrew = 4;
constexpr std::uint8_t kRepairFast = 8;

struct RepairState {
    std::vector<RepairTimer> timers;
    std::vector<AutoRepair> autos;
    float crew_requirements = 0.0f;
    bool active = false;
    // Game time each kit's REPAIR_COOLDOWN ends, by kit slot.
    std::map<std::string, float> cooldown_until;
};

// CalculateRepairRequirements: items one repair from this kit uses.
int repair_requirements(const ShipLoadout& ship, const ShipModifiers& modifiers,
                        const std::string& kit_slot);

// RepairManager.StartRepair for one module; false when the module is whole,
// the kit is empty or a value is missing.
bool start_repair(RepairState& state, const ShipLoadout& ship, const ShipModifiers& modifiers,
                  const AttributeMap& globals, const std::string& slot, const std::string& kit_slot,
                  float amount_bonus = 1.0f, float ceiling = 0.0f);

// RepairManager.Used: takes one repair's items from the kit.
bool use_kit(ShipLoadout& ship, const ShipModifiers& modifiers, const std::string& kit_slot);

// RepairManager.AddDamagedModule: a REPAIR_TYPE 1 module under 1 % starts
// its automatic recovery.
bool add_damaged_module(RepairState& state, const ShipLoadout& ship, const ShipModifiers& modifiers,
                        const std::string& slot);

// RepairManager.Update. Returns the slots whose hit points changed and sets
// `all_finished` when the last timed repair ends (REPAIR_IS_FINISHED).
std::vector<std::string> update_repairs(RepairState& state, ShipLoadout& ship, float dt,
                                        bool& all_finished);

// RepairManager.ForceUpdateRepairStatus: what is being repaired.
std::uint8_t repair_status(const RepairState& state);

}  // namespace naval
