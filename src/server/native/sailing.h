// Wind and yards: the original sail physics from the client's shared code
// (BaseMast) applied to each hull's extracted Masts list.
//
// Ship space follows Unity: +Z forward, +X starboard. Wind headings are the
// EnvironmentContent.Wind degrees; the client draws Euler(0, wind, 0) * forward,
// the direction the wind blows towards.

#pragma once

#include "design_data.h"

#include <vector>

namespace naval {

// Yard angles in degrees (BaseMast current angles) and whether the player
// holds the fore/aft yard groups manually (they stay manual until the
// Autoskipper command, as in the vanilla game).
struct YardState {
    float front = 0.0f;
    float rear = 0.0f;
    float spanker = 0.0f;
    bool front_manual = false;
    bool rear_manual = false;
};

// BaseMast.StaticCalcSailForcesFor accumulated exactly as ServerShip does.
// Values are normalised design forces, not Newtons: the NOSTALGIA controller
// turns them into target velocity, mast-assisted turning and heel.
struct SailForces {
    float forward = 0.0f;
    float front_mast_torque = 0.0f;
    float rear_mast_torque = 0.0f;
    float roll = 0.0f;
    float jib_drift = 0.0f;
    float jib_drift_side = 0.0f;  // jib drift projected onto ship starboard
    float overall_sails_weight = 0.0f;
};

// ShipInstance attributes used by sail refits/books.  They are additive
// bonuses (for example +0.05 is five per cent) applied to the force from the
// matching BaseMast type, not to a hull's cached maximum speed.
struct SailForceBonuses {
    float main = 0.0f;
    float spanker = 0.0f;
    float jib = 0.0f;
};

// BaseMast.StaticCalcShipWindAngle: 0 with the wind from astern, growing
// clockwise to 360, for a ship heading and a wind heading (degrees).
float ship_wind_angle(float ship_heading_deg, float wind_heading_deg);

// The auto-skipper's optimal angle for a mast at a ship-wind angle.
float auto_yard_angle(const SailMast& mast, float ship_wind_angle_deg);

// NOSTALGIA's full per-mast result.  `sail_level_percent` is the server's
// InputContent.vertical * 25 state; per-sail thresholds are used when present
// in the extracted catalog.  `depower_sails` furls only non-rotatable sails.
SailForces nostalgia_sail_forces(const ShipModel& model, float ship_wind_angle_deg,
                                 const YardState& yards, float sail_level_percent,
                                 bool depower_sails,
                                 const std::vector<float>* mast_health = nullptr,
                                 const SailForceBonuses& bonuses = {});

// ServerShipController's wind-shadow source coefficient. It uses the raised
// sail fraction and each mast's angle to the wind; the receiving ship applies
// the resulting value as a force/torque/heel multiplier.
float nostalgia_wind_shadow_coefficient(
    const ShipModel& model, float ship_wind_angle_deg, const YardState& yards,
    float sail_level_percent, bool depower_sails,
    const NostalgiaSailingTuning& tuning,
    const std::vector<float>* mast_health = nullptr);

// Check the retired server's downwind hull quadrilateral against the three
// probes of `target`. Returns its 0, 1/3, 2/3 or 1 coverage and writes the
// source-to-target centre distance when it intersects.
float nostalgia_wind_shadow_coverage(
    const ShipModel& source_model, const ShipMotion& source_motion,
    const ShipModel& target_model, const ShipMotion& target_motion,
    float wind_heading_deg, float shadow_length, float& distance);

// Sum over masts of weight x forward force for the given yard angles.
// `mast_health`, when given, scales each mast's force (index = model.masts).
float sail_forward_force(const ShipModel& model, float ship_wind_angle_deg,
                         const YardState& yards, const std::vector<float>* mast_health = nullptr,
                         const SailForceBonuses& bonuses = {});

// The hull's best forward force with auto-trimmed yards over all wind angles;
// sail power is measured against it.
float reference_sail_force(const ShipModel& model);

// Turns the yards for one step: manual groups by the player's commands at
// RHEA_TURN_SPEED within each group's limit; automatic groups and the spanker
// towards the auto-skipper angle (spanker at SPANKER_TURN_SPEED).
void step_yards(YardState& yards, const ShipModel& model, const ShipLoadout& loadout,
                float front_command, float rear_command, float ship_wind_angle_deg, float dt);
// The same with the two turn speeds given (a battle's crew-scaled values).
void step_yards(YardState& yards, const ShipModel& model, float rhea_turn_speed, float spanker_turn_speed,
                float front_command, float rear_command, float ship_wind_angle_deg, float dt);

// Sail power with every yard group auto-trimmed for this ship-wind angle:
// what a heading is worth before the yards get there.
float trimmed_sail_power(const ShipModel& model, float reference_force, float ship_wind_angle_deg,
                         const SailForceBonuses& bonuses = {});

// Forward force over the reference force, clamped to [-1, 1].
float sail_power(const ShipModel& model, float reference_force, float ship_wind_angle_deg,
                 const YardState& yards, const std::vector<float>* mast_health = nullptr,
                 const SailForceBonuses& bonuses = {});

}  // namespace naval
