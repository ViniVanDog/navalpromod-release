#include "ship_motion.h"

#include "sailing.h"
#include "water_sim.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace naval {
namespace {

// Convertions.knotToMeterPerSecond in the frozen client (a game knot).
constexpr float kKnotToMetersPerSecond = 0.62f;

// GlobalVariables.xml GLOBAL_SHIP_TURNING_CURVE: signed speed fraction to
// turning factor. BaseShipController.Init uses it when the STRUCTURE module
// has no SHIP_TURNING_CURVE (Cutter Structure has none).
constexpr CurveKey kTurningCurve[] = {
    {-1.0f, 0.6f, 0.0f, 0.0f},
    {-0.55f, 0.6f, 0.0f, -0.600000143f},
    {-0.3f, 0.45f, -0.600000143f, -1.66666651f},
    {-0.15f, 0.2f, -1.66666651f, -1.33333325f},
    {0.0f, 0.0f, -1.33333325f, 1.33333325f},
    {0.15f, 0.2f, 1.33333325f, 1.66666651f},
    {0.3f, 0.45f, 1.66666651f, 1.40000021f},
    {0.5f, 0.73f, 1.40000021f, 0.5333332f},
    {0.8f, 0.89f, 0.5333332f, 0.550000131f},
    {1.0f, 1.0f, 0.550000131f, 0.539999962f},
};

// GlobalVariables.xml GLOBAL_SHIP_SPEED_MASS_PENALTY_CURVE.
constexpr CurveKey kSpeedMassPenaltyCurve[] = {
    {0.0f, 0.85f, -0.149815053f, 0.4999999f},
    {0.3f, 1.0f, 0.4999999f, 0.0f},
    {0.65f, 1.0f, 0.0f, -0.428571343f},
    {1.0f, 0.85f, -0.428571343f, -0.25f},
    {1.2f, 0.8f, -0.25f, -0.150000125f},
};

// Assumption: the mass effect was computed server-side from cargo and is
// never set on the client. An unladen battle ship is taken to sit on the
// curve's 1.0 plateau.
constexpr float kAssumedMassEffect = 0.5f;

// CUTTER Sail.xml SAIL_ACCELERATION_CURVE: sail fraction to pulling power.
constexpr CurveKey kSailAccelerationCurve[] = {
    {0.0f, 0.0f, 2.0f, 2.0f},
    {0.3117688f, 0.5263379f, 1.376271f, 1.376271f},
    {1.0f, 1.0f, 0.0f, 0.0f},
};

float move_toward(float current, float target, float max_delta) {
    if (std::fabs(target - current) <= max_delta) {
        return target;
    }
    return current + (target > current ? max_delta : -max_delta);
}

float lerp(float a, float b, float t) {
    return a + (b - a) * std::clamp(t, 0.0f, 1.0f);
}

constexpr float kRadiansToDegrees = 57.29578f;

float wrap_degrees(float degrees) {
    degrees = std::fmod(degrees, 360.0f);
    return degrees < 0.0f ? degrees + 360.0f : degrees;
}

}  // namespace

float evaluate_curve(const CurveKey* keys, std::size_t count, float time) {
    if (count == 0) {
        return 0.0f;
    }
    if (count == 1 || time <= keys[0].time) {
        return keys[0].value;
    }
    if (time >= keys[count - 1].time) {
        return keys[count - 1].value;
    }
    std::size_t index = 0;
    while (index + 1 < count && time > keys[index + 1].time) {
        ++index;
    }
    const CurveKey& a = keys[index];
    const CurveKey& b = keys[index + 1];
    const float span = b.time - a.time;
    if (span <= 0.0f) {
        return b.value;
    }
    const float s = (time - a.time) / span;
    const float s2 = s * s;
    const float s3 = s2 * s;
    return (2.0f * s3 - 3.0f * s2 + 1.0f) * a.value +
        (s3 - 2.0f * s2 + s) * a.out_tangent * span +
        (-2.0f * s3 + 3.0f * s2) * b.value +
        (s3 - s2) * b.in_tangent * span;
}

ShipStats ship_stats_from_attributes(
    float max_speed_knots, float acceleration, float deceleration_multiplier,
    float turning_speed_deg, float rudder_time, float rudder_return_modifier,
    float rudder_flip_modifier, std::vector<CurveKey> sail_acceleration_curve) {
    ShipStats stats{};
    stats.max_speed_mps = max_speed_knots * kKnotToMetersPerSecond *
        evaluate_curve(kSpeedMassPenaltyCurve, kAssumedMassEffect);
    stats.acceleration = acceleration;
    stats.deceleration_multiplier = deceleration_multiplier;
    stats.turning_speed_deg = turning_speed_deg;
    stats.rudder_time = rudder_time;
    stats.rudder_return_modifier = rudder_return_modifier;
    stats.rudder_flip_modifier = rudder_flip_modifier;
    stats.sail_acceleration_curve = std::move(sail_acceleration_curve);
    if (stats.sail_acceleration_curve.empty()) {
        stats.sail_acceleration_curve.assign(
            std::begin(kSailAccelerationCurve), std::end(kSailAccelerationCurve));
    }
    return stats;
}

ShipStats basic_cutter_stats() {
    // SHIP_MAX_SPEED: CUTTER basic Hull 2 + CUTTER Sail 14.51 knots;
    // acceleration, rudder time and modifiers from CUTTER basic Hull,
    // deceleration from CUTTER Sail, turning from Basic CUTTER Rudder.
    return ship_stats_from_attributes(
        2.0f + 14.51f, 0.9f, 1.0f, 13.65f, 2.1f, 1.3f, 2.0f,
        std::vector<CurveKey>(std::begin(kSailAccelerationCurve), std::end(kSailAccelerationCurve)));
}

std::uint8_t sail_level_percent(SailState sail) {
    return static_cast<std::uint8_t>(static_cast<int>(sail) * 25);
}

void step_ship(
    ShipMotion& motion, const ShipStats& stats, const ShipControl& control,
    float dt) {
    if (dt <= 0.0f) {
        return;
    }
    motion.sail = control.sail;

    // Speed: sail level percentage scales the target; more sail pulls harder.
    const float sail_fraction = sail_level_percent(control.sail) / 100.0f;
    const float target_speed = stats.max_speed_mps * sail_fraction * control.sail_power;
    const float rate = target_speed > motion.speed_mps
        ? stats.acceleration *
            std::max(evaluate_curve(stats.sail_acceleration_curve.data(),
                                    stats.sail_acceleration_curve.size(), sail_fraction),
                     0.05f)
        : stats.acceleration * stats.deceleration_multiplier;
    motion.speed_mps = move_toward(motion.speed_mps, target_speed, rate * dt);

    // Rudder: SHIP_TURNING_ACCELERATION_TIME to swing to full deflection,
    // faster when returning to neutral or flipping to the other side.
    const float rudder_target = std::clamp(control.rudder, -1.0f, 1.0f);
    float rudder_rate = 1.0f / std::max(stats.rudder_time, 0.01f);
    if (rudder_target * motion.rudder_position < 0.0f) {
        rudder_rate *= stats.rudder_flip_modifier;
    } else if (std::fabs(rudder_target) < std::fabs(motion.rudder_position)) {
        rudder_rate *= stats.rudder_return_modifier;
    }
    motion.rudder_position =
        move_toward(motion.rudder_position, rudder_target, rudder_rate * dt);

    // Turning scales with speed through the global turning curve, so a
    // stopped ship holds its heading.
    const float speed_fraction = stats.max_speed_mps > 0.0f
        ? std::clamp(motion.speed_mps / stats.max_speed_mps, -1.0f, 1.0f)
        : 0.0f;
    const float turn_rate = motion.rudder_position * stats.turning_speed_deg *
        evaluate_curve(kTurningCurve, speed_fraction);
    motion.heading_deg = wrap_degrees(motion.heading_deg + turn_rate * dt);

    const float radians = motion.heading_deg * 3.14159265358979f / 180.0f;
    motion.x += std::sin(radians) * motion.speed_mps * dt;
    motion.z += std::cos(radians) * motion.speed_mps * dt;
}


float nostalgia_curve(const std::vector<CurveKey>& curve, float value, float fallback) {
    return curve.empty() ? fallback : evaluate_curve(curve.data(), curve.size(), value);
}

// Mathf.Sign: zero counts as positive.
float unity_sign(float value) { return value >= 0.0f ? 1.0f : -1.0f; }

float nostalgia_lerp(float a, float b, float t) {
    return a + (b - a) * std::clamp(t, 0.0f, 1.0f);
}

void update_nostalgia_sail_level(ShipMotion& motion, const ShipStats& stats,
                                 SailState target, float dt) {
    if (motion.sail_level_percent < 0.0f) {
        motion.sail_level_percent = 0.0f;
    }
    motion.sail = target;
    const float target_level = static_cast<float>(sail_level_percent(target));
    // ServerShipController.UpdateSailLevel: `sailLevel <= assigned ?
    // sailRisingSpeed : sailDecreasingSpeed`. Making sail (the level rising,
    // Stop -> Full) uses SAIL_RISING_SPEED and shortening it uses
    // SAIL_DECREASING_SPEED; the retired hulls drop canvas about twice as
    // fast as they take it in (Trincomalee 3.9 vs 2.0 %/s). A missing or
    // zero attribute leaves the sail level unchanged.
    const bool making_sail = motion.sail_level_percent <= target_level;
    const float rate = making_sail ? stats.sail_rising_speed : stats.sail_decreasing_speed;
    motion.sail_level_percent = move_toward(
        motion.sail_level_percent, target_level, std::max(rate, 0.0f) * std::max(dt, 0.0f));
}

void step_nostalgia_ship(ShipMotion& motion, const ShipStats& stats,
                         const ShipControl& control, const SailForces& forces,
                         const NostalgiaSailingTuning& tuning, bool manual_skipper,
                         bool bot, float dt) {
    if (dt <= 0.0f) return;
    motion.sail = control.sail;

    // ServerShipController.UpdateRudder.  Its client-facing axis has its own
    // half-turn time, separate from the hull's turning acceleration.
    const float rudder_target = std::clamp(control.rudder, -1.0f, 1.0f);
    float rudder_rate = 1.0f / std::max(stats.rudder_half_turn_time, 0.01f);
    const bool reversing_or_returning =
        (motion.rudder_position < 0.0f && motion.rudder_position < rudder_target) ||
        (motion.rudder_position > 0.0f && rudder_target < motion.rudder_position);
    rudder_rate *= reversing_or_returning
        ? nostalgia_lerp(1.0f, 4.0f, std::fabs(motion.rudder_position))
        : nostalgia_lerp(1.0f, 0.75f, std::fabs(motion.rudder_position));
    motion.rudder_position = move_toward(motion.rudder_position, rudder_target, rudder_rate * dt);

    const float speed_limit = std::max(stats.max_speed_mps, 0.001f);
    const float speed_fraction = std::clamp(std::fabs(motion.speed_mps) / speed_limit, 0.0f, 1.0f);
    const float turning_influence = nostalgia_curve(stats.turning_speed_influence_curve,
                                                     speed_fraction, 0.0f);
    const float turning_effect = nostalgia_curve(stats.turning_speed_influence_effect_curve,
                                                  std::fabs(motion.rudder_turn_speed_deg) /
                                                      std::max(stats.turning_speed_deg, 0.001f),
                                                  0.0f);
    const float rudder_force_modifier = nostalgia_lerp(
        1.0f, std::clamp(1.0f - turning_effect * tuning.rudder_target_force_modifier, 0.0f, 1.0f),
        std::clamp(turning_influence, 0.0f, 1.0f));

    // SteeringCalcTargetVelocityNewPhysics.  The retired server applied the
    // result through a Unity rigidbody; this is the equivalent signed
    // keel-speed integration in the authoritative kinematic listener.
    float target_speed = speed_limit * forces.forward * rudder_force_modifier;
    if (target_speed < 0.0f) target_speed *= 0.55f;
    const float effective_speed = motion.speed_mps * (motion.speed_mps < 0.0f ? 1.82f : 1.0f);
    const bool accelerating = std::fabs(target_speed) >= std::fabs(effective_speed);
    const float extra_a = accelerating ? stats.physics_acc_extra_force_mps
                                       : stats.physics_dec_extra_force_mps;
    const float extra_b = accelerating ? stats.physics_acc_extra_force_b_mps
                                       : stats.physics_dec_extra_force_b_mps;
    float coefficient = accelerating ? stats.physics_acc_coef : stats.physics_dec_coef;
    const auto& coefficient_curve = accelerating ? stats.physics_acc_coef_curve
                                                  : stats.physics_dec_coef_curve;
    coefficient *= nostalgia_curve(coefficient_curve, speed_fraction, 1.0f);
    if (coefficient <= 0.0f) {
        // Hulls without the new-inertia attributes use their legacy per-hull
        // acceleration values, but retain the NOSTALGIA force/torque system.
        coefficient = stats.acceleration;
    }
    const float extra = nostalgia_lerp(extra_a, extra_b, speed_fraction);
    const float signed_delta = target_speed - effective_speed;
    const float max_delta = std::fabs(signed_delta + (signed_delta >= 0.0f ? extra : -extra)) *
                            coefficient * dt;
    motion.speed_mps = move_toward(motion.speed_mps, target_speed, max_delta);

    // Players' helm flips while the hull backs faster than 0.3 knots and
    // returns above -0.1 knots; bots never flip. Each flip blends out of the
    // previous turn speed over five seconds.
    if (!bot) {
        constexpr float kKnot = 0.514444f;
        if (motion.steering_sign > 0.0f ? motion.speed_mps < -0.3f * kKnot
                                        : motion.speed_mps > -0.1f * kKnot) {
            motion.steering_blend_turn_deg = motion.final_turn_speed_deg;
            motion.steering_blend_alpha = 1.0f;
            motion.steering_sign = -motion.steering_sign;
        }
    }
    if (motion.steering_blend_alpha > 0.0f) {
        motion.steering_blend_alpha = std::max(motion.steering_blend_alpha - dt * 0.2f, 0.0f);
    }

    const int sail_state = static_cast<int>(control.sail);
    const float battle_turn_bonus = nostalgia_curve(tuning.battle_sails_turning_speed_bonus,
                                                     static_cast<float>(sail_state), 0.0f);
    const float rudder_force = nostalgia_curve(stats.turning_curve, speed_fraction, speed_fraction);
    const float rudder_target_turn = motion.rudder_position * motion.steering_sign *
                                     stats.turning_speed_deg * (1.0f + battle_turn_bonus) *
                                     std::clamp(rudder_force, 0.0f, 1.0f);
    float rudder_turn_rate = stats.turning_speed_deg /
        std::max(stats.rudder_time, 0.01f);
    if (rudder_target_turn != 0.0f &&
        unity_sign(rudder_target_turn) != unity_sign(motion.rudder_turn_speed_deg)) {
        rudder_turn_rate *= nostalgia_lerp(1.0f, 24.0f,
                                           std::fabs(rudder_target_turn) /
                                               std::max(stats.turning_speed_deg, 0.001f));
    }
    motion.rudder_turn_speed_deg = move_toward(motion.rudder_turn_speed_deg, rudder_target_turn,
                                                rudder_turn_rate * dt);
    motion.final_turn_speed_deg = motion.steering_blend_alpha > 0.0f
        ? nostalgia_lerp(motion.rudder_turn_speed_deg, motion.steering_blend_turn_deg,
                         motion.steering_blend_alpha)
        : motion.rudder_turn_speed_deg;

    // ApplyManualMastEffect: yards induce a turn only while the player holds
    // the manual skipper.  At speed the global curve restores full yard
    // authority; close to zero the hull-specific modifier is retained.
    const float yard_speed_modifier = nostalgia_lerp(
        stats.speed_yard_power_modifier, 1.0f,
        nostalgia_curve(tuning.speed_yard_power_curve, speed_fraction, speed_fraction));
    const float rhea_bonus = nostalgia_curve(tuning.battle_sails_rheas_turning_speed_bonus,
                                              static_cast<float>(sail_state), 0.0f);
    const float mast_target_turn = manual_skipper
        ? stats.turning_speed_rheas_deg * (1.0f + rhea_bonus) * yard_speed_modifier *
              (forces.front_mast_torque + forces.rear_mast_torque)
        : 0.0f;
    float mast_turn_rate = stats.turning_speed_rheas_deg /
        std::max(stats.turning_acceleration_rheas, 0.01f);
    if (mast_target_turn != 0.0f &&
        unity_sign(mast_target_turn) != unity_sign(motion.mast_turn_speed_deg)) {
        mast_turn_rate *= nostalgia_lerp(1.0f, 24.0f,
                                         std::fabs(mast_target_turn) /
                                             std::max(stats.turning_speed_rheas_deg, 0.001f));
    }
    motion.mast_turn_speed_deg = move_toward(motion.mast_turn_speed_deg, mast_target_turn,
                                              mast_turn_rate * dt);
    motion.heading_deg = wrap_degrees(motion.heading_deg +
                                      (motion.final_turn_speed_deg + motion.mast_turn_speed_deg) * dt);

    // ApplyStaysailsDrift, represented as a lateral water-relative velocity.
    // The original applies an impulse; damping makes it settle at the same
    // sign and preserves the observable leeway without adding a Rigidbody.
    const float drift_target = forces.jib_drift_side * stats.staysails_drift;
    motion.lateral_speed_mps = move_toward(motion.lateral_speed_mps, drift_target,
                                           std::max(mast_turn_rate, 0.1f) * dt * 0.05f);

    const float radians = motion.heading_deg * 3.14159265358979323846f / 180.0f;
    const float forward_x = std::sin(radians);
    const float forward_z = std::cos(radians);
    const float right_x = forward_z;
    const float right_z = -forward_x;
    motion.x += (forward_x * motion.speed_mps + right_x * motion.lateral_speed_mps) * dt;
    motion.z += (forward_z * motion.speed_mps + right_z * motion.lateral_speed_mps) * dt;
}


WavePitchingStats wave_pitching_stats(
    float ship_size_x, float ship_size_z, float water_line_offset,
    float roll_speed, float pitch_speed, float height_speed,
    float ascending_acceleration, float descending_acceleration) {
    WavePitchingStats stats{};
    stats.ship_size_x = ship_size_x;
    stats.ship_size_z = ship_size_z;
    stats.water_line_offset = water_line_offset;
    // SimpleWavePitching.Start scales the response down for longer ships.
    const float length = std::clamp(stats.ship_size_z, 30.0f, 150.0f);
    const float t = (length - 30.0f) / 120.0f;
    const float response = 1.0f + (0.3f - 1.0f) * t;
    stats.roll_speed = roll_speed * response;
    stats.pitch_speed = pitch_speed * response;
    stats.ascending_acceleration = ascending_acceleration * response;
    stats.descending_acceleration = descending_acceleration * response;
    stats.height_speed = height_speed * (1.0f + (0.5f - 1.0f) * t);
    return stats;
}


// SimpleWavePitching.UpdateWavePitching + ApplyWavePitching. Probe positions
// use the heading only (the original also tilts them by the current pitch and
// roll, a sub-centimetre horizontal difference for these angles).
void float_ship(
    ShipMotion& motion, WavePitchingState& state, const WavePitchingStats& stats,
    const WaterSim& water, float dt) {
    const float radians = motion.heading_deg * 3.14159265358979f / 180.0f;
    const float forward_x = std::sin(radians);
    const float forward_z = std::cos(radians);
    const float right_x = forward_z;
    const float right_z = -forward_x;
    const float bow = stats.ship_size_z * 0.4f;
    const float beam = stats.ship_size_x * 0.4f;
    // Offsets order: bow, stern, port, starboard.
    const float local[4][2] = {{0.0f, bow}, {0.0f, -bow}, {-beam, 0.0f}, {beam, 0.0f}};
    float world[4][2];
    for (int i = 0; i < 4; ++i) {
        world[i][0] = motion.x + right_x * local[i][0] + forward_x * local[i][1];
        world[i][1] = motion.z + right_z * local[i][0] + forward_z * local[i][1];
        const float sample = water.height_at(world[i][0], world[i][1]);
        const float rate = state.probe_y[i] < sample
            ? stats.ascending_acceleration
            : stats.descending_acceleration;
        state.probe_y[i] = lerp(state.probe_y[i], sample, dt * rate);
    }

    const float centre = water.height_at(motion.x, motion.z);
    // The original averages bow and stern twice plus the centre.
    state.height = lerp(
        state.height,
        (state.probe_y[0] + state.probe_y[1] + state.probe_y[0] + state.probe_y[1] + centre) * 0.2f,
        dt * stats.height_speed);

    auto slope_degrees = [&](int from, int to) {
        const float dx = world[to][0] - world[from][0];
        const float dz = world[to][1] - world[from][1];
        return std::atan2(state.probe_y[to] - state.probe_y[from], std::hypot(dx, dz)) *
            kRadiansToDegrees;
    };
    state.pitch_deg = lerp(state.pitch_deg, slope_degrees(0, 1), dt * stats.pitch_speed);
    state.roll_deg = lerp(state.roll_deg, slope_degrees(2, 3), dt * stats.roll_speed);

    motion.y = state.height + stats.water_line_offset;
    motion.pitch_deg = state.pitch_deg;
    motion.roll_deg = state.roll_deg;
}

}  // namespace naval
