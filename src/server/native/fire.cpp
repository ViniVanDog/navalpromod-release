#include "fire.h"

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
    return found == globals.end() || !found->second.is_curve ? std::vector<CurveKey>{} : found->second.curve;
}

float eval(const std::vector<CurveKey>& curve, float x, float fallback) {
    return curve.empty() ? fallback : evaluate_curve(curve.data(), curve.size(), x);
}

}  // namespace

FireParams fire_params(const ShipLoadout& ship, const ShipModifiers& modifiers, const AttributeMap& globals) {
    FireParams params;
    // Hull (STRUCTURE module) characteristics, as flooding reads them.
    const auto hull = [&](const char* attribute) {
        float value = 0.0f;
        if (ship_attribute(ship, modifiers, attribute, value) && value != 0.0f) return value;
        const ModuleSlot* module = find_module(ship, "STRUCTURE");
        return module == nullptr ? 0.0f : slot_attribute_or(ship, modifiers, module->slot_id, attribute, 0.0f);
    };
    params.increase_rate = hull("FIRE_INCREASE_RATE");
    params.spread_distance = hull("FIRE_SPREAD_DISTANCE");
    params.growth_from_hit = hull("SHIP_FIRE_GROWTH_FROM_HIT");
    params.armor_damage_per_second = global_value(globals, "GLOBAL_ARMOR_FIRE_DAMAGE_PER_SECOND", 0.0f);
    params.structure_damage_per_second = global_value(globals, "GLOBAL_STRUCTURE_FIRE_DAMAGE_PER_SECOND", 0.0f);
    params.sail_damage_per_second = global_value(globals, "GLOBAL_SAIL_FIRE_DAMAGE_PER_SECOND", 0.0f);
    params.fight_delay = global_value(globals, "GLOBAL_EXTINGUISH_FIRE_THRESHOLD", 0.0f);
    params.shock_radius = params.spread_distance * 0.5f;
    params.ignition_curve = global_curve(globals, "GLOBAL_SHIP_FIRE_PROBABILITY");
    params.explosion_curve = global_curve(globals, "GLOBAL_SHIP_EXPLOSION_MODIFIER");
    const float side = global_value(globals, "GLOBAL_SHIP_FIRE_SIDE_ARMOR_PROBABILITY_MULTIPLIER", 1.0f);
    params.board_multiplier = {global_value(globals, "GLOBAL_SHIP_FIRE_FRONT_ARMOR_PROBABILITY_MULTIPLIER", 1.0f),
                               global_value(globals, "GLOBAL_SHIP_FIRE_BACK_ARMOR_PROBABILITY_MULTIPLIER", 1.0f),
                               side, side};
    return params;
}

float fire_ignition_chance(const FireParams& params, float cannon_fire_probability, float armor_ratio, int board) {
    if (!(cannon_fire_probability > 0.0f) || board < 0 || board > 3) return 0.0f;
    const float by_armor = eval(params.ignition_curve, std::clamp(armor_ratio, 0.0f, 1.0f), 1.0f);
    return std::clamp(cannon_fire_probability * by_armor * params.board_multiplier[static_cast<std::size_t>(board)],
                      0.0f, 1.0f);
}

void ignite(FireState& state, const FireParams& params, const std::array<float, 3>& centre, int board,
            int attacker) {
    if (state.exploded) return;
    if (state.burning) {
        state.radius = std::min(state.radius + params.growth_from_hit,
                                params.spread_distance > 0.0f ? params.spread_distance : state.radius + 1.0f);
        return;
    }
    state.burning = true;
    state.centre = centre;
    state.radius = 0.0f;
    state.age = 0.0f;
    state.board = board;
    state.attacker = attacker;
    state.sync_in = 0.0f;
}

float powder_coverage(const FireState& state, const FireParams& params) {
    if (!state.burning || params.powder.empty() || !(state.radius > 0.0f)) return 0.0f;
    const float squared = state.radius * state.radius;
    int inside = 0;
    for (const auto& vertex : params.powder) {
        const float dx = vertex[0] - state.centre[0], dy = vertex[1] - state.centre[1], dz = vertex[2] - state.centre[2];
        inside += dx * dx + dy * dy + dz * dz <= squared ? 1 : 0;
    }
    return static_cast<float>(inside) / static_cast<float>(params.powder.size());
}

unsigned char fire_critical(const FireState& state, const FireParams& params) {
    if (!state.burning) return 0;
    return params.shock_radius > 0.0f && state.radius >= params.shock_radius ? 2 : 1;
}

float smoke_radius(const FireState& state, const FireParams& params) {
    if (!state.burning) return 0.0f;
    const float limit = params.spread_distance > 0.0f ? params.spread_distance * 1.5f : state.radius * 1.5f + 2.0f;
    return std::min(state.radius * 1.5f + 2.0f, limit);
}

FireStep step_fire(FireState& state, const FireParams& params, float extinguish_per_second, float dt,
                   float explosion_scale, std::mt19937& random) {
    FireStep step;
    if (!state.burning) return step;
    state.age += dt;
    const float fought = state.age > params.fight_delay ? std::max(0.0f, extinguish_per_second) : 0.0f;
    state.radius += (params.increase_rate - fought) * dt;
    if (params.spread_distance > 0.0f) state.radius = std::min(state.radius, params.spread_distance);
    if (state.radius <= 0.0f) {
        state.radius = 0.0f;
        state.burning = false;
        step.went_out = true;
        return step;
    }
    const float per_second = std::max(0.0f, eval(params.explosion_curve, powder_coverage(state, params), 0.0f)) *
                             std::max(0.0f, explosion_scale);
    const float chance = 1.0f - std::pow(std::max(0.0f, 1.0f - std::min(per_second, 1.0f)), dt);
    if (chance > 0.0f && std::uniform_real_distribution<float>(0.0f, 1.0f)(random) < chance) {
        state.exploded = true;
        state.burning = false;
        step.explode = true;
    }
    return step;
}

HullContact nearest_hull_point(const std::array<float, 3>& local, float hull_length, float hull_width,
                               float hull_height, float surface_height) {
    const float half_length = std::max(hull_length, 1.0f) * 0.5f;
    const float half_width = std::max(hull_width, 1.0f) * 0.5f;
    const float top = surface_height;
    const float bottom = surface_height - std::max(hull_height, 1.0f);
    HullContact contact;
    contact.point = {std::clamp(local[0], -half_width, half_width), std::clamp(local[1], bottom, top),
                     std::clamp(local[2], -half_length, half_length)};
    const float dx = local[0] - contact.point[0], dy = local[1] - contact.point[1], dz = local[2] - contact.point[2];
    contact.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    // The board facing the point: the side whose face is relatively nearest.
    const float across = std::fabs(local[0]) / half_width, along = std::fabs(local[2]) / half_length;
    contact.board = across >= along ? (local[0] < 0.0f ? 2 : 3) : (local[2] > 0.0f ? 0 : 1);
    return contact;
}

float fire_spread_chance(float distance, float radius) {
    if (!(radius > 0.0f) || distance >= radius) return 0.0f;
    return 0.15f * (1.0f - std::max(0.0f, distance) / radius);
}

float blast_falloff(float distance, float reach) {
    if (!(reach > 0.0f) || distance >= reach) return 0.0f;
    const float left = 1.0f - std::max(0.0f, distance) / reach;
    return left * left;
}

}  // namespace naval
