// Server-side kinematic ship motion for the local battle listener.
//
// The frozen client does no movement prediction: every ship, including the
// player's own, is placed from server SHIP_UPDATE positions. This model turns
// the client's InputContent (sail state and rudder axis) into a position and
// heading. It is driven by the vanilla ship data (preset modules and global
// curves); wind and yards scale it through sail_power (sailing.h).
//
// float_ship() then rides the hull on the shared ocean (water_sim.h) with the
// client's own kinematic SimpleWavePitching logic.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace naval {

class WaterSim;

// One UnityEngine.Keyframe as stored in the client's design-model XML.
struct CurveKey {
    float time;
    float value;
    float in_tangent;
    float out_tangent;
};

// UnityEngine.AnimationCurve.Evaluate for the default clamped wrap mode:
// cubic Hermite between keys using the stored tangents.
float evaluate_curve(const CurveKey* keys, std::size_t count, float time);

template <std::size_t N>
float evaluate_curve(const CurveKey (&keys)[N], float time) {
    return evaluate_curve(keys, N, time);
}

// eSAIL_STATE as sent in InputContent.vertical.
enum class SailState : std::uint8_t {
    Stop = 0,
    Slow = 1,
    Half = 2,
    Battle = 3,
    Full = 4,
};

struct ShipStats {
    float max_speed_mps;           // SHIP_MAX_SPEED knots -> m/s, mass-scaled
    float acceleration;            // SHIP_ACCELERATION, m/s^2 (assumed unit)
    float deceleration_multiplier; // SHIP_DEACCELERATION_MULTIPLIER
    float turning_speed_deg;       // SHIP_TURNING_SPEED, degrees/second
    float rudder_time;             // SHIP_TURNING_ACCELERATION_TIME, seconds
    float rudder_return_modifier;  // SHIP_RUDDER_RETURN_TO_NEUTRAL_ACC_MODIFIER
    float rudder_flip_modifier;    // SHIP_RUDDER_FLIP_TO_OPPOSITE_SIDE_ACC_MODIFIER
    std::vector<CurveKey> sail_acceleration_curve;  // SAIL module's curve

    // NOSTALGIA ServerShipController navigation attributes.  They are inert
    // for the legacy integrator and are populated directly from the selected
    // database/profile by design_data.cpp.
    bool use_new_inertia = false;
    float physics_acc_extra_force_mps = 0.0f;
    float physics_acc_extra_force_b_mps = 0.0f;
    float physics_dec_extra_force_mps = 0.0f;
    float physics_dec_extra_force_b_mps = 0.0f;
    float physics_acc_coef = 0.0f;
    float physics_dec_coef = 0.0f;
    std::vector<CurveKey> physics_acc_coef_curve;
    std::vector<CurveKey> physics_dec_coef_curve;
    std::vector<CurveKey> turning_curve;
    std::vector<CurveKey> turning_speed_influence_curve;
    std::vector<CurveKey> turning_speed_influence_effect_curve;
    std::vector<CurveKey> rolling_curve;
    float turning_speed_rheas_deg = 0.0f;
    float turning_acceleration_rheas = 1.0f;
    float rudder_half_turn_time = 1.0f;
    float sail_rising_speed = 0.0f;
    float sail_decreasing_speed = 0.0f;
    float max_roll_angle = 0.0f;
    float staysails_drift = 0.0f;
    float speed_yard_power_modifier = 1.0f;
};

// Ship-level module sums (design_data.cpp) to motion stats; max speed is in
// game knots and gets the knot conversion and mass multiplier here.
ShipStats ship_stats_from_attributes(
    float max_speed_knots, float acceleration, float deceleration_multiplier,
    float turning_speed_deg, float rudder_time, float rudder_return_modifier,
    float rudder_flip_modifier, std::vector<CurveKey> sail_acceleration_curve);

// The frozen BasicCutter preset: CUTTER basic Hull, CUTTER Sail and
// Basic CUTTER Rudder modules (Database/DesignModel/Modules).
ShipStats basic_cutter_stats();

struct ShipControl {
    SailState sail = SailState::Stop;
    float rudder = 0.0f;  // InputContent.horizontal, -1 (left) .. 1 (right)
    // InputContent.rheaFront / rheaRear: yard turn commands, -1 .. 1.
    float front_yards = 0.0f;
    float rear_yards = 0.0f;
    // Sail power from the wind and the yards (sailing.h): scales the target
    // speed; negative with the sails aback. 1 without wind modelling.
    float sail_power = 1.0f;
};

struct ShipMotion {
    float x = 0.0f;
    float y = 0.0f;  // water height under the hull
    float z = 0.0f;
    float heading_deg = 0.0f;  // Unity Euler Y; 0 faces +Z, clockwise positive
    float pitch_deg = 0.0f;    // Unity Euler X; positive = bow down
    float roll_deg = 0.0f;     // Unity Euler Z; positive = starboard up
    float speed_mps = 0.0f;    // signed velocity along the keel
    float lateral_speed_mps = 0.0f;  // NOSTALGIA jib/staysail drift
    float rudder_position = 0.0f;  // -1 .. 1 after the rudder ramp
    float rudder_turn_speed_deg = 0.0f;
    float mast_turn_speed_deg = 0.0f;
    // ServerShipController.steeringTurningSpeedSignCoef: -1 while backing, so
    // the stern follows the helm. A flip blends from the previous turn speed.
    float steering_sign = 1.0f;
    float steering_blend_alpha = 0.0f;
    float steering_blend_turn_deg = 0.0f;
    float final_turn_speed_deg = 0.0f;
    // -1 preserves the legacy enum-to-25%-step behaviour.  NOSTALGIA moves
    // this continuously at SAIL_RISING/DECREASING_SPEED.
    float sail_level_percent = -1.0f;
    SailState sail = SailState::Stop;
};

// Global curves consumed by NOSTALGIA's ServerShip/ServerShipController.
// Curves are empty when the legacy profile is selected.
struct NostalgiaSailingTuning {
    std::vector<CurveKey> sails_area_to_speed_curve;
    std::vector<CurveKey> battle_sails_turning_speed_bonus;
    std::vector<CurveKey> battle_sails_rheas_turning_speed_bonus;
    std::vector<CurveKey> speed_yard_power_curve;
    float rudder_target_force_modifier = 0.0f;
    // ServerShipController wind-shadow globals. A ship projects its hull
    // downwind and the leeward ship loses the corresponding sail force.
    float wind_shadow_length_multiplier = 0.0f;
    float wind_shadow_length_hull_multiplier = 0.0f;
    std::vector<CurveKey> wind_shadow_main_sail_curve;
    std::vector<CurveKey> wind_shadow_jib_sail_curve;
    std::vector<CurveKey> wind_shadow_distance_to_strength_curve;
    std::vector<CurveKey> wind_shadow_ratio_diff_curve;
    std::vector<CurveKey> wind_shadow_hull_ratio_diff_curve;
};

struct SailForces;

// SimpleWavePitching serialized values for one ship prefab.
struct WavePitchingStats {
    float ship_size_x;
    float ship_size_z;
    float water_line_offset;
    float roll_speed;
    float pitch_speed;
    float height_speed;
    float ascending_acceleration;
    float descending_acceleration;
};

// SimpleWavePitching with Start()'s scaling by ship length. The interpolation
// speeds default to the component's serialized defaults (roll 2, pitch 2,
// height 5, ascending/descending 10); prefabs may override them.
WavePitchingStats wave_pitching_stats(
    float ship_size_x, float ship_size_z, float water_line_offset,
    float roll_speed = 2.0f, float pitch_speed = 2.0f, float height_speed = 5.0f,
    float ascending_acceleration = 10.0f, float descending_acceleration = 10.0f);

// SimpleWavePitching runtime state: bow, stern, port, starboard probe heights.
struct WavePitchingState {
    float probe_y[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float height = 0.0f;
    float pitch_deg = 0.0f;
    float roll_deg = 0.0f;
};

void float_ship(
    ShipMotion& motion, WavePitchingState& state, const WavePitchingStats& stats,
    const WaterSim& water, float dt);

// Client sail level percentage for a sail state (HUD reads it as level / 25).
std::uint8_t sail_level_percent(SailState sail);

void step_ship(
    ShipMotion& motion, const ShipStats& stats, const ShipControl& control,
    float dt);

// ServerShipController's sail-level interpolation and kinematic equivalent of
// its NOSTALGIA steering/yard/drift calculations.  `forces` is produced by
// nostalgia_sail_forces after the level was updated for this tick.
void update_nostalgia_sail_level(ShipMotion& motion, const ShipStats& stats,
                                 SailState target, float dt);
void step_nostalgia_ship(ShipMotion& motion, const ShipStats& stats,
                         const ShipControl& control, const SailForces& forces,
                         const NostalgiaSailingTuning& tuning, bool manual_skipper,
                         bool bot, float dt);

}  // namespace naval
