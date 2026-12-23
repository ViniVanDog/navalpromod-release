#include "flooding.h"

#include "damage.h"

#include <algorithm>
#include <cmath>

namespace naval {

namespace {

float global_value(const AttributeMap& globals, const char* name, float fallback) {
    const auto found = globals.find(name);
    return found == globals.end() || found->second.is_curve ? fallback : found->second.value;
}

std::vector<CurveKey> global_curve(const AttributeMap& globals, const char* name) {
    const auto found = globals.find(name);
    return found == globals.end() || !found->second.is_curve ? std::vector<CurveKey>{}
                                                             : found->second.curve;
}

float eval(const std::vector<CurveKey>& curve, float x, float fallback) {
    return curve.empty() ? fallback : evaluate_curve(curve.data(), curve.size(), x);
}

// A characteristic of one slot's module (local attributes included). Unlike
// a raw template lookup this includes permanent-upgrade and book modifiers.
float slot_value(const ShipLoadout& ship, const ShipModifiers& modifiers,
                 const char* slot, const char* attribute, float fallback) {
    const ModuleSlot* module = find_module(ship, slot);
    return module == nullptr ? fallback
        : slot_attribute_or(ship, modifiers, module->slot_id, attribute, fallback);
}

std::vector<CurveKey> slot_curve(const ShipLoadout& ship, const char* slot, const char* attribute) {
    const ModuleSlot* module = find_module(ship, slot);
    if (module == nullptr || !module->attributes) return {};
    const auto found = module->attributes->find(attribute);
    return found == module->attributes->end() || !found->second.is_curve ? std::vector<CurveKey>{}
                                                                         : found->second.curve;
}

void step_sinking(FloodingState& state, const FloodingParams& params, float dt) {
    if (params.hold_depth <= 0.0f) {
        state.sink_depth += params.sinking_speed * dt;
        return;
    }
    if (!state.reached_hold) {
        const float room = std::max(0.0f, params.hold_depth - state.water * params.max_draft);
        state.sink_depth = std::min(state.sink_depth + params.sinking_speed_upper * dt, room);
        state.reached_hold = state.sink_depth >= room;
    } else if (state.hold_forever || state.held_for < params.hold_seconds) {
        state.held_for += dt;
    } else {
        state.sink_depth += params.sinking_speed * dt;
    }
}

}  // namespace

int board_of_slot(std::string_view slot) {
    if (slot == "ARMOR_FRONT") return kBoardFront;
    if (slot == "ARMOR_BACK" || slot == "ARMOR_BALCONY") return kBoardBack;
    if (slot == "ARMOR_LEFT") return kBoardLeft;
    if (slot == "ARMOR_RIGHT") return kBoardRight;
    return -1;
}

FloodingParams flooding_params(const ShipLoadout& ship, const ShipModifiers& modifiers,
                               const AttributeMap& globals) {
    FloodingParams params;
    const float side = global_value(globals, "GLOBAL_SIDEBOARD_WATER_FLOW", 0.0f);
    params.board_flow = {global_value(globals, "GLOBAL_FRONTBOARD_WATER_FLOW", 0.0f),
                         global_value(globals, "GLOBAL_BACKBOARD_WATER_FLOW", 0.0f), side, side};
    params.income_curve = global_curve(globals, "GLOBAL_INCOME_WATER_SPEED_CURVE");
    params.yard_power_curve = global_curve(globals, "GLOBAL_SHIP_FLOODING_YARD_POWER_CURVE");
    params.speed_modifier = global_value(globals, "GLOBAL_FLOODING_SHIP_SPEED_MODIFIER", 0.0f);
    params.sinking_speed = global_value(globals, "GLOBAL_SINKING_SPEED_LOWER", 0.3f);
    params.sinking_speed_upper = global_value(globals, "GLOBAL_SINKING_SPEED_UPPER", 0.033f);
    params.structure_curve = slot_curve(ship, "INTERNAL_STRUCTURE", "STRUCTURE_FLOODING_CURVE");
    // Hull (STRUCTURE module) characteristics; some are local to it.
    const auto hull = [&](const char* attribute) {
        float value = 0.0f;
        if (ship_attribute(ship, modifiers, attribute, value) && value != 0.0f) return value;
        return slot_value(ship, modifiers, "STRUCTURE", attribute, 0.0f);
    };
    params.structure_leaks_per_second = hull("SHIP_STRUCTURE_LEAKS_PER_SECOND");
    params.hole_probability = std::clamp(hull("SHIP_SPAWN_HOLE_PROBABILITY"), 0.0f, 1.0f);
    params.hole_size = hull("SHIP_HOLE_INPUT_RATE");
    params.leaks_limit = hull("SHIP_TOTAL_LEAKS_SIZE_LIMIT");
    params.max_draft = hull("SINKING_MAX_PROBES_OFFSET");
    params.waterline_height = hull("SHIP_WATERLINE_HEIGHT");
    params.heel_leak_curve = global_curve(globals, "GLOBAL_LEAK_CHANCE_BY_HEEL");
    params.ram_hole_size = hull("SHIP_RAM_HOLE_DAMAGE");
    params.ram_input_rate = global_value(globals, "GLOBAL_RAM_INPUT_RATE", 1.0f);
    params.ram_min_knots = global_value(globals, "GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS", 0.0f);
    params.pump_bailing = slot_value(ship, modifiers, "WATER_PUMP", "WATER_PUMP_BAILING", 0.0f);
    // Master Survival and its lower ranks add an explicit fraction on top of
    // the equipped pump's bailing rate.
    params.pump_bailing *= std::max(0.0f, 1.0f +
        ship_attribute_or(ship, modifiers, "PERK_PUMP_WATER_BAILING_MODIFIER", 0.0f));
    return params;
}

bool open_hole(FloodingState& state, const FloodingParams& params, int board, float y,
               float draft, std::mt19937& random) {
    if (board < 0 || board > 3 || state.sunk) {
        return false;
    }
    if (y >= draft) {
        state.board_holes[board] = static_cast<std::uint8_t>(std::min(255, state.board_holes[board] + 1));
        return true;
    }
    if (std::uniform_real_distribution<float>(0.0f, 1.0f)(random) >= params.hole_probability) {
        return false;
    }
    float total = 0.0f;
    for (const auto& leak : state.leaks) total += leak.size;
    const float size = std::max(0.0f, std::min(params.hole_size, params.leaks_limit - total));
    // At SHIP_TOTAL_LEAKS_SIZE_LIMIT no more water can come in: no new leak,
    // so the HUD's underwater count no longer climbs on empty holes.
    if (!(size > 0.0f)) return false;
    state.leaks.push_back({board, size});
    state.underwater_holes[board] = static_cast<std::uint8_t>(std::min(255, state.underwater_holes[board] + 1));
    return true;
}

void note_dry_hole(FloodingState& state, int board, float x, float y, float z) {
    if (board < 0 || board > 3 || state.sunk || state.dry_holes.size() >= kMaxDryHoles) return;
    state.dry_holes.push_back({board, x, y, z});
}

bool flood_dry_hole(FloodingState& state, const FloodingParams& params, std::size_t index,
                    std::mt19937& random) {
    if (index >= state.dry_holes.size()) return false;
    const int board = state.dry_holes[index].board;
    state.dry_holes.erase(state.dry_holes.begin() + static_cast<std::ptrdiff_t>(index));
    auto& above = state.board_holes[static_cast<std::size_t>(board)];
    above = static_cast<std::uint8_t>(above > 0 ? above - 1 : 0);
    const auto before = state.leaks.size();
    open_hole(state, params, board, -1.0f, 0.0f, random);
    return state.leaks.size() > before;
}

bool roll_heel_leak(FloodingState& state, const FloodingParams& params, int board, float heel_deg,
                    float dt, float scale, std::mt19937& random) {
    if (board < 0 || board > 3 || state.sunk || params.heel_leak_curve.empty() || !(scale > 0.0f)) return false;
    const float per_second = std::clamp(eval(params.heel_leak_curve, std::fabs(heel_deg), 0.0f), 0.0f, 1.0f) * scale;
    const float chance = 1.0f - std::pow(std::max(0.0f, 1.0f - std::min(per_second, 1.0f)), dt);
    if (!(chance > 0.0f) || std::uniform_real_distribution<float>(0.0f, 1.0f)(random) >= chance) return false;
    float total = 0.0f;
    for (const auto& leak : state.leaks) total += leak.size;
    const float size = std::max(0.0f, std::min(params.hole_size, params.leaks_limit - total));
    if (!(size > 0.0f)) return false;
    state.leaks.push_back({board, size});
    state.underwater_holes[board] = static_cast<std::uint8_t>(std::min(255, state.underwater_holes[board] + 1));
    return true;
}

bool open_ram_hole(FloodingState& state, const FloodingParams& params, int board, float knots) {
    if (board < 0 || board > 3 || state.sunk || knots < params.ram_min_knots || params.ram_hole_size <= 0.0f) {
        return false;
    }
    state.leaks.push_back({board, params.ram_hole_size * params.ram_input_rate, true});
    state.underwater_holes[board] = static_cast<std::uint8_t>(std::min(255, state.underwater_holes[board] + 1));
    return true;
}

float leak_repair_factor(float speed_mps, float max_speed_mps, float scale, float stopped) {
    const float way = max_speed_mps > 0.0f ? std::clamp(std::fabs(speed_mps) / max_speed_mps, 0.0f, 1.0f) : 0.0f;
    return scale * (stopped + (1.0f - stopped) * way);
}

bool step_flooding(FloodingState& state, const FloodingParams& params, const ShipLoadout& ship,
                   float dt, float hole_repair_per_second, bool* holes_changed,
                   float ram_repair_per_second, float pump_crew_share) {
    if (state.sunk) {
        state.sunk_for += dt;
        step_sinking(state, params, dt);
        return false;
    }
    if (hole_repair_per_second > 0.0f || ram_repair_per_second > 0.0f) {
        for (auto leak = state.leaks.begin(); leak != state.leaks.end();) {
            leak->size -= (leak->ram ? ram_repair_per_second : hole_repair_per_second) * dt;
            if (leak->size > 0.0f) {
                ++leak;
                continue;
            }
            auto& count = state.underwater_holes[static_cast<std::size_t>(leak->board)];
            count = static_cast<std::uint8_t>(count > 0 ? count - 1 : 0);
            if (holes_changed != nullptr) *holes_changed = true;
            leak = state.leaks.erase(leak);
        }
    }
    const float side_flow = params.board_flow[kBoardLeft];
    float in = 0.0f;
    for (const auto& leak : state.leaks) {
        in += leak.size * params.board_flow[static_cast<std::size_t>(leak.board)];
    }
    in *= eval(params.income_curve, state.water, 1.0f);
    const float structure = module_ratio(ship, "INTERNAL_STRUCTURE");
    in += params.structure_leaks_per_second * eval(params.structure_curve, structure, 0.0f) * side_flow;
    const float out = params.pump_bailing * module_ratio(ship, "WATER_PUMP") *
                      std::clamp(pump_crew_share, 0.0f, 1.0f) * side_flow;
    state.inflow = (in - out) * params.flow_scale;
    state.water = std::clamp(state.water + state.inflow * dt, 0.0f, 1.0f);
    const ModuleSlot* structure_module = find_module(ship, "INTERNAL_STRUCTURE");
    const bool structure_gone = structure_module != nullptr && structure_module->current_hp <= 0.0f;
    if (state.water >= 1.0f || structure_gone) {
        state.sunk = true;
        state.water = 1.0f;
        return true;
    }
    return false;
}

float flooding_draft(const FloodingState& state, const FloodingParams& params) {
    return state.water * params.max_draft + state.sink_depth;
}

float flooding_yard_power(const FloodingState& state, const FloodingParams& params) {
    return std::clamp(eval(params.yard_power_curve, state.water, 1.0f), 0.0f, 1.0f);
}

float flooding_speed_factor(const FloodingState& state, const FloodingParams& params) {
    return std::clamp(1.0f - params.speed_modifier * state.water, 0.0f, 1.0f);
}

std::uint8_t flooding_info(const FloodingState& state) {
    if (state.inflow <= 0.0f) return 0;
    return state.water >= 0.5f ? 1 : 2;
}

}  // namespace naval
