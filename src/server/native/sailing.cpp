#include "sailing.h"

#include <algorithm>
#include <cmath>

namespace naval {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr int kMainSail = 0;
constexpr int kSpanker = 1;
constexpr int kJib = 2;
constexpr int kControlFront = 1;
constexpr int kControlRear = 2;
constexpr int kControlSingle = 3;
// EWindToSailCurveType. Default is outside BaseMast.StaticCalcSailForcesFor's
// switch (it would give no force); every hull uses it with a 0-180 degree
// SailWindCurve, read here over the full wind-to-sail-normal angle. That
// reading reproduces the live polars' shapes (knowledge note 12).
constexpr int kCurveNormal90 = 1;
constexpr int kCurveTangent180 = 3;

struct Flat {
    float x;
    float z;
};

float dot(Flat a, Flat b) { return a.x * b.x + a.z * b.z; }

// Unity Vector3.Angle between horizontal directions, degrees.
float angle_between(Flat a, Flat b) {
    const float lengths = std::sqrt(dot(a, a) * dot(b, b));
    if (lengths < 1e-9f) {
        return 0.0f;
    }
    return std::acos(std::clamp(dot(a, b) / lengths, -1.0f, 1.0f)) * 180.0f / kPi;
}

// Quaternion.Euler(0, degrees, 0) applied to a horizontal vector.
Flat rotate(Flat v, float degrees) {
    const float r = degrees * kPi / 180.0f;
    return {v.x * std::cos(r) + v.z * std::sin(r), -v.x * std::sin(r) + v.z * std::cos(r)};
}

float evaluate(const std::vector<CurveKey>& keys, float time) {
    return keys.empty() ? 0.0f : evaluate_curve(keys.data(), keys.size(), time);
}

// Wind (blowing-to direction) for a ship-wind angle, in ship space. The
// angle grows the other way from Euler Y (wind towards starboard is 270), so
// this is the forward axis turned by minus the angle.
Flat wind_in_ship_space(float ship_wind_angle_deg) {
    return rotate({0.0f, 1.0f}, -ship_wind_angle_deg);
}

float mast_angle(const SailMast& mast, const YardState& yards, float ship_wind_angle_deg) {
    if (mast.type == kSpanker) {
        return yards.spanker;
    }
    switch (mast.control) {
        case kControlFront:
        case kControlSingle: return yards.front;
        case kControlRear: return yards.rear;
        default: return auto_yard_angle(mast, ship_wind_angle_deg);
    }
}

struct MastForces {
    float forward = 0.0f;
    float torque = 0.0f;
    float roll = 0.0f;
};

// BaseMast.StaticCalcSailForcesFor, including its torque/heel output.  The
// spanker is deliberately evaluated with ignoreShipDirection=true, exactly
// like ServerShip.MastsCalculatePhysics in the NOSTALGIA build.
MastForces mast_forces(const SailMast& mast, Flat wind, float angle_deg) {
    const Flat forward{0.0f, 1.0f};
    const Flat side{1.0f, 0.0f};
    MastForces result;
    if (mast.type == kJib) {
        // StaticCalcStaticRiggingSailForceFor: curve over angle(wind, ship).
        result.forward = evaluate(mast.wind_curve, angle_between(wind, forward));
        result.roll = result.forward * (dot(wind, side) >= 0.0f ? 1.0f : -1.0f);
        return result;
    }

    // Square sails face forward and turn on the mast; the spanker lies along
    // the centreline.  This mirrors the normal/tangent offsets at
    // ServerShip.cs:341 and :366.
    const bool spanker = mast.type == kSpanker;
    const Flat normal = rotate(spanker ? side : forward, angle_deg);
    const Flat tangent = rotate(spanker ? forward : side, angle_deg);
    const float facing = dot(wind, normal) >= 0.0f ? 1.0f : -1.0f;
    const Flat pushed{normal.x * facing, normal.z * facing};
    const float to_normal = angle_between(wind, normal);
    int curve_type = mast.curve_type;
    // The server maps a Default curve to Normal180 for square sails and to
    // Normal90 for spankers before calling BaseMast.
    if (curve_type == 0) curve_type = spanker ? kCurveNormal90 : 2;
    float magnitude = 0.0f;
    if (curve_type == kCurveTangent180) {
        magnitude = evaluate(mast.wind_curve, angle_between(wind, tangent));
    } else if (curve_type == kCurveNormal90 && to_normal > 90.0f) {
        magnitude = evaluate(mast.wind_curve, 180.0f - to_normal);
    } else {  // Normal180
        magnitude = evaluate(mast.wind_curve, to_normal);
    }
    const Flat force{pushed.x * magnitude, pushed.z * magnitude};
    if (mast.use_ship_dir_curve && !mast.ship_dir_curve.empty()) {
        const float to_ship = angle_between(force, forward);
        const float length = std::sqrt(dot(force, force));
        const bool full_range = mast.ship_dir_curve.back().time >= 135.0f;
        result.forward = (full_range || to_ship <= 90.0f)
            ? length * evaluate(mast.ship_dir_curve, to_ship)
            : -length * evaluate(mast.ship_dir_curve, 180.0f - to_ship);
    } else {
        result.forward = dot(force, forward);
        if (spanker) {
            result.forward = std::sqrt(dot(force, force)) *
                (result.forward >= 0.0f ? 1.0f : -1.0f);
        }
    }
    if (!mast.torque_curve.empty()) {
        float torque_angle = to_normal > 90.0f ? 180.0f - to_normal : to_normal;
        const Flat torque_force{pushed.x * evaluate(mast.torque_curve, torque_angle),
                                pushed.z * evaluate(mast.torque_curve, torque_angle)};
        result.torque = dot(torque_force, side);
        result.roll = result.torque;
    }
    return result;
}

float mast_sail_fraction(const SailMast& mast, float sail_level_percent, bool depower_sails) {
    if (mast.sails.empty()) {
        // Catalogs made before sailstate records: the mast follows the level.
        return std::clamp(sail_level_percent / 100.0f, 0.0f, 1.0f);
    }
    float raised = 0.0f;
    for (const MastSail& sail : mast.sails) {
        if (sail.rising_threshold <= sail_level_percent && (!depower_sails || sail.rotatable)) {
            raised += 1.0f;
        }
    }
    return raised / static_cast<float>(mast.sails.size());
}

[[maybe_unused]] float mast_forward_force(const SailMast& mast, Flat wind, float angle_deg) {
    return mast_forces(mast, wind, angle_deg).forward;
}

float group_limit(const ShipModel& model, int control) {
    for (const auto& mast : model.masts) {
        if (mast.type == kMainSail && mast.control == control) {
            return static_cast<float>(mast.max_angle);
        }
    }
    return 0.0f;
}

const SailMast* group_mast(const ShipModel& model, int type, int control) {
    for (const auto& mast : model.masts) {
        if (mast.type == type && (control < 0 || mast.control == control)) {
            return &mast;
        }
    }
    return nullptr;
}

float move_toward(float value, float target, float step) {
    if (std::fabs(target - value) <= step) {
        return target;
    }
    return value + (target > value ? step : -step);
}

}  // namespace

float ship_wind_angle(float ship_heading_deg, float wind_heading_deg) {
    const Flat forward = rotate({0.0f, 1.0f}, ship_heading_deg);
    const Flat wind = rotate({0.0f, 1.0f}, wind_heading_deg);
    float angle = angle_between(wind, forward);
    // Vector3.Cross(wind, up) = (-wind.z, 0, wind.x).
    if (dot(forward, Flat{-wind.z, wind.x}) > 0.0f) {
        angle = 360.0f - angle;
    }
    return angle;
}

float auto_yard_angle(const SailMast& mast, float ship_wind_angle_deg) {
    // BaseMast.StaticCalcHalfedShipWindAngle.
    const bool second_half = ship_wind_angle_deg >= 180.0f;
    const float halfed = second_half ? 360.0f - ship_wind_angle_deg : ship_wind_angle_deg;
    const float angle =
        evaluate(second_half ? mast.auto_angle_half1 : mast.auto_angle_half0, halfed);
    const float limit = static_cast<float>(mast.max_angle);
    return limit > 0.0f ? std::clamp(angle, -limit, limit) : angle;
}

SailForces nostalgia_sail_forces(const ShipModel& model, float ship_wind_angle_deg,
                                 const YardState& yards, float sail_level_percent,
                                 bool depower_sails, const std::vector<float>* mast_health,
                                 const SailForceBonuses& bonuses) {
    const Flat wind = wind_in_ship_space(ship_wind_angle_deg);
    SailForces total;
    for (std::size_t index = 0; index < model.masts.size(); ++index) {
        const SailMast& mast = model.masts[index];
        if (mast.type > kJib) continue;  // flags
        const float health = mast_health != nullptr && index < mast_health->size()
            ? (*mast_health)[index] : 1.0f;
        const float sails_weight = health * mast_sail_fraction(mast, sail_level_percent,
                                                                depower_sails);
        total.overall_sails_weight += sails_weight * mast.weight;
        const MastForces force = mast_forces(
            mast, wind, mast_angle(mast, yards, ship_wind_angle_deg));
        const float force_bonus = mast.type == kMainSail ? bonuses.main
            : mast.type == kSpanker ? bonuses.spanker
            : mast.type == kJib ? bonuses.jib
            : 0.0f;
        const float force_weight = sails_weight * mast.weight * std::max(0.0f, 1.0f + force_bonus);
        total.forward += force.forward * force_weight;
        total.roll += force.roll * force_weight;
        if (mast.type == kJib) {
            total.jib_drift += force_weight;
            total.jib_drift_side += force_weight * dot(wind, Flat{1.0f, 0.0f});
        } else if (mast.type == kMainSail || (mast.type == kSpanker && mast.spanker_torque)) {
            const float torque = force.torque * sails_weight * mast.torque_weight;
            if (mast.control == kControlFront || mast.control == kControlSingle) {
                total.front_mast_torque += torque;
            } else if (mast.control == kControlRear) {
                total.rear_mast_torque -= torque;
            }
        }
    }
    return total;
}

namespace {

float mast_angle_to_wind(const SailMast& mast, Flat wind, float current_angle) {
    const Flat forward{0.0f, 1.0f};
    if (mast.type == kJib) {
        return angle_between(wind, forward);
    }
    // MastsCalculatePhysics deliberately measures a spanker's tangent rather
    // than its normal for this part of ServerShipController's calculation.
    return angle_between(wind, rotate(forward, current_angle));
}

float flat_cross_y(Flat a, Flat b) {
    // Unity Vector3.Cross(a, b).y for XZ-plane vectors.
    return a.z * b.x - a.x * b.z;
}

Flat flat_add(Flat a, Flat b) { return {a.x + b.x, a.z + b.z}; }
Flat flat_sub(Flat a, Flat b) { return {a.x - b.x, a.z - b.z}; }
Flat flat_scale(Flat a, float value) { return {a.x * value, a.z * value}; }

float triangle_area(Flat a, Flat b, Flat c) {
    return std::fabs(flat_cross_y(flat_sub(a, b), flat_sub(a, c))) * 0.5f;
}

float model_length(const ShipModel& model) {
    return model.ship_size_y > 0.0f ? model.ship_size_y : model.hull_length;
}

float model_beam(const ShipModel& model) {
    return model.ship_size_x > 0.0f ? model.ship_size_x : model.hull_width;
}

}  // namespace

float nostalgia_wind_shadow_coefficient(
    const ShipModel& model, float ship_wind_angle_deg, const YardState& yards,
    float sail_level_percent, bool depower_sails,
    const NostalgiaSailingTuning& tuning,
    const std::vector<float>* mast_health) {
    const Flat wind = wind_in_ship_space(ship_wind_angle_deg);
    float coefficient = 0.0f;
    for (std::size_t index = 0; index < model.masts.size(); ++index) {
        const SailMast& mast = model.masts[index];
        const std::vector<CurveKey>* curve = nullptr;
        float wind_angle = mast_angle_to_wind(mast, wind,
                                              mast_angle(mast, yards, ship_wind_angle_deg));
        if (mast.type == kMainSail) {
            curve = &tuning.wind_shadow_main_sail_curve;
            wind_angle += 90.0f;
            if (wind_angle > 180.0f) wind_angle = 360.0f - wind_angle;
        } else if (mast.type == kSpanker || mast.type == kJib) {
            curve = &tuning.wind_shadow_jib_sail_curve;
            if (wind_angle > 90.0f) wind_angle = 180.0f - wind_angle;
        } else {
            continue;
        }
        if (curve == nullptr || curve->empty()) continue;
        const float health = mast_health != nullptr && index < mast_health->size()
            ? (*mast_health)[index] : 1.0f;
        const float raised = health * mast_sail_fraction(mast, sail_level_percent, depower_sails);
        coefficient += raised * mast.weight * evaluate(*curve, wind_angle);
    }
    return coefficient;
}

float nostalgia_wind_shadow_coverage(
    const ShipModel& source_model, const ShipMotion& source_motion,
    const ShipModel& target_model, const ShipMotion& target_motion,
    float wind_heading_deg, float shadow_length, float& distance) {
    distance = -1.0f;
    const float source_length = model_length(source_model);
    const float source_beam = model_beam(source_model);
    const float target_length = model_length(target_model);
    if (source_length <= 0.0f || source_beam <= 0.0f || target_length <= 0.0f ||
        shadow_length <= 0.0f) {
        return 0.0f;
    }

    const Flat source{source_motion.x, source_motion.z};
    const Flat forward = rotate({0.0f, 1.0f}, source_motion.heading_deg);
    const Flat right{forward.z, -forward.x};
    const Flat wind = rotate({0.0f, 1.0f}, wind_heading_deg);
    float sign = flat_cross_y(wind, forward) < 0.0f ? -1.0f :
                 flat_cross_y(wind, forward) > 0.0f ? 1.0f : 0.0f;
    if (angle_between(wind, forward) > 90.0f) sign *= -1.0f;

    Flat front = flat_add(source, flat_scale(forward, source_length * 0.5f));
    Flat rear = flat_add(source, flat_scale(forward, -source_length * 0.5f));
    front = flat_add(front, flat_scale(right, source_beam * 0.5f * sign));
    rear = flat_add(rear, flat_scale(right, -source_beam * 0.5f * sign));
    const Flat rear_wind = flat_add(rear, flat_scale(wind, shadow_length));
    const Flat front_wind = flat_add(front, flat_scale(wind, shadow_length));
    const float area = triangle_area(front, rear, rear_wind) +
                       triangle_area(front, rear_wind, front_wind);
    if (area <= 0.0f) return 0.0f;

    const Flat target{target_motion.x, target_motion.z};
    const Flat target_forward = rotate({0.0f, 1.0f}, target_motion.heading_deg);
    const Flat probes[] = {
        target,
        flat_add(target, flat_scale(target_forward, -target_length / 3.0f)),
        flat_add(target, flat_scale(target_forward, target_length / 3.0f)),
    };
    float coverage = 0.0f;
    for (Flat probe : probes) {
        const float total = triangle_area(front, rear, probe) +
                            triangle_area(rear, rear_wind, probe) +
                            triangle_area(rear_wind, front_wind, probe) +
                            triangle_area(front_wind, front, probe);
        if (std::fabs(area - total) < 1.0f) coverage += 1.0f;
    }
    coverage /= 3.0f;
    if (coverage > 0.0f) {
        distance = std::sqrt(dot(flat_sub(target, source), flat_sub(target, source)));
    }
    return coverage;
}

float sail_forward_force(const ShipModel& model, float ship_wind_angle_deg,
                         const YardState& yards, const std::vector<float>* mast_health,
                         const SailForceBonuses& bonuses) {
    return nostalgia_sail_forces(model, ship_wind_angle_deg, yards, 100.0f, false,
                                 mast_health, bonuses).forward;
}

namespace {

YardState auto_trimmed(const ShipModel& model, float angle) {
    YardState trimmed;
    if (const SailMast* front = group_mast(model, kMainSail, kControlFront)) {
        trimmed.front = auto_yard_angle(*front, angle);
    } else if (const SailMast* single = group_mast(model, kMainSail, kControlSingle)) {
        trimmed.front = auto_yard_angle(*single, angle);
    }
    if (const SailMast* rear = group_mast(model, kMainSail, kControlRear)) {
        trimmed.rear = auto_yard_angle(*rear, angle);
    }
    if (const SailMast* spanker = group_mast(model, kSpanker, -1)) {
        trimmed.spanker = auto_yard_angle(*spanker, angle);
    }
    return trimmed;
}

}  // namespace

float trimmed_sail_power(const ShipModel& model, float reference_force, float ship_wind_angle_deg,
                         const SailForceBonuses& bonuses) {
    if (reference_force <= 1e-6f) {
        return 1.0f;
    }
    return std::clamp(sail_forward_force(model, ship_wind_angle_deg, auto_trimmed(model, ship_wind_angle_deg),
                                         nullptr, bonuses) /
                          reference_force,
                      -1.0f, 1.0f);
}

float reference_sail_force(const ShipModel& model) {
    float best = 0.0f;
    for (int degrees = 0; degrees <= 360; degrees += 5) {
        const float angle = static_cast<float>(degrees);
        YardState trimmed;
        if (const SailMast* front = group_mast(model, kMainSail, kControlFront)) {
            trimmed.front = auto_yard_angle(*front, angle);
        } else if (const SailMast* single = group_mast(model, kMainSail, kControlSingle)) {
            trimmed.front = auto_yard_angle(*single, angle);
        }
        if (const SailMast* rear = group_mast(model, kMainSail, kControlRear)) {
            trimmed.rear = auto_yard_angle(*rear, angle);
        }
        if (const SailMast* spanker = group_mast(model, kSpanker, -1)) {
            trimmed.spanker = auto_yard_angle(*spanker, angle);
        }
        best = std::max(best, sail_forward_force(model, angle, trimmed));
    }
    return best;
}

void step_yards(YardState& yards, const ShipModel& model, const ShipLoadout& loadout,
                float front_command, float rear_command, float ship_wind_angle_deg, float dt) {
    step_yards(yards, model, loadout.rhea_turn_speed, loadout.spanker_turn_speed, front_command,
               rear_command, ship_wind_angle_deg, dt);
}

void step_yards(YardState& yards, const ShipModel& model, float rhea_turn_speed, float spanker_turn_speed,
                float front_command, float rear_command, float ship_wind_angle_deg, float dt) {
    const float yard_step = std::max(rhea_turn_speed, 0.0f) * dt;
    const float spanker_step = std::max(spanker_turn_speed, 0.0f) * dt;
    const auto turn_group = [&](float& angle, bool& manual, float command, int control) {
        const SailMast* mast = group_mast(model, kMainSail, control);
        if (mast == nullptr && control == kControlFront) {
            mast = group_mast(model, kMainSail, kControlSingle);
        }
        if (mast == nullptr) {
            return;
        }
        const float limit = group_limit(model, mast->control);
        if (std::fabs(command) > 0.01f) {
            manual = true;
            angle = std::clamp(angle + std::clamp(command, -1.0f, 1.0f) * yard_step,
                               -limit, limit);
        } else if (!manual) {
            angle = move_toward(angle, auto_yard_angle(*mast, ship_wind_angle_deg), yard_step);
        }
    };
    turn_group(yards.front, yards.front_manual, front_command, kControlFront);
    turn_group(yards.rear, yards.rear_manual, rear_command, kControlRear);
    if (const SailMast* spanker = group_mast(model, kSpanker, -1)) {
        yards.spanker = move_toward(yards.spanker, auto_yard_angle(*spanker, ship_wind_angle_deg),
                                    spanker_step);
    }
}

float sail_power(const ShipModel& model, float reference_force, float ship_wind_angle_deg,
                 const YardState& yards, const std::vector<float>* mast_health,
                 const SailForceBonuses& bonuses) {
    if (reference_force <= 1e-6f) {
        return 1.0f;  // hulls without sail data keep the plain speed model
    }
    return std::clamp(
        sail_forward_force(model, ship_wind_angle_deg, yards, mast_health, bonuses) / reference_force,
        -1.0f, 1.0f);
}

}  // namespace naval
