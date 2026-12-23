// Fires and magazine explosions.
//
// The client draws a fire as a sphere in hull space (BaseShipFireManager):
// INIT_FIRE gives its centre, UPDATE_SPHERES_RADIUS the radius it grows or
// shrinks towards (ClientShipFireManager moves 0.5..3 m/s), and what lies
// inside burns on screen. It also counts the powder room's mesh vertices
// inside the sphere. The retired server decided everything else. This
// rebuilds it from the design-model values the client carries; every rule is
// a hypothesis:
//
// - a penetrating ball starts a fire with its gun's FIRE_PROBABILITY x
//   GLOBAL_SHIP_FIRE_PROBABILITY(struck armour's HP ratio) x the side's
//   GLOBAL_SHIP_FIRE_*_ARMOR_PROBABILITY_MULTIPLIER;
// - the fire's radius grows at the hull's FIRE_INCREASE_RATE (m/s) up to its
//   FIRE_SPREAD_DISTANCE, and SHIP_FIRE_GROWTH_FROM_HIT more for each further
//   penetration; after GLOBAL_EXTINGUISH_FIRE_THRESHOLD seconds the crew beat
//   it back at CREW_FIRE x their strength, plus the Survival focus's
//   FIRE_DECREASE_RATE; at radius 0 it is out;
// - while it burns, the struck armour board and the structure lose
//   GLOBAL_{ARMOR,STRUCTURE}_FIRE_DAMAGE_PER_SECOND of their base HP a second
//   and the sails GLOBAL_SAIL_FIRE_DAMAGE_PER_SECOND HP, all times radius /
//   spread distance;
// - from half its FIRE_SPREAD_DISTANCE the fire is out of hand: fire shock
//   (CRITICALS fire 2: no reloading, no sail changes);
// - each second the magazine explodes with GLOBAL_SHIP_EXPLOSION_MODIFIER(share
//   of the POWDER mesh's vertices inside the fire) — nothing below 20 %.
//
// Spread and blast use Promod values: mast sections
// and sails inside the fire burn on their own; a fire reaching another hull
// can set it alight; a magazine blast hits every hull within 2.5 of its
// lengths, by each module's EXPLOSION_DAMAGE_ABSORB_MULTIPLIER.
#pragma once
#include "design_data.h"
#include "ship_attributes.h"
#include <array>
#include <random>
#include <vector>

namespace naval {

struct FireParams {
    float increase_rate = 0.0f;     // FIRE_INCREASE_RATE, m/s
    float spread_distance = 0.0f;   // FIRE_SPREAD_DISTANCE, the largest radius
    float growth_from_hit = 0.0f;   // SHIP_FIRE_GROWTH_FROM_HIT, m per penetration
    float armor_damage_per_second = 0.0f;      // share of base HP
    float structure_damage_per_second = 0.0f;  // share of base HP
    float sail_damage_per_second = 0.0f;       // HP
    float fight_delay = 0.0f;       // GLOBAL_EXTINGUISH_FIRE_THRESHOLD, seconds before the crew reach it
    float shock_radius = 0.0f;      // half the spread distance
    std::vector<CurveKey> ignition_curve;   // GLOBAL_SHIP_FIRE_PROBABILITY
    std::vector<CurveKey> explosion_curve;  // GLOBAL_SHIP_EXPLOSION_MODIFIER
    std::array<float, 4> board_multiplier{1.0f, 1.0f, 1.0f, 1.0f};  // front, back, left, right
    // The POWDER mesh's vertices in ship space (set by the listener).
    std::vector<std::array<float, 3>> powder;
    std::array<float, 3> powder_centre{};
};

struct FireState {
    bool burning = false;
    bool exploded = false;
    std::array<float, 3> centre{};  // ship space
    float radius = 0.0f;
    float age = 0.0f;               // seconds burning
    int board = 2;                  // the armour board it burns through
    int attacker = -1;              // who started it
    float sync_in = 0.0f;           // seconds to the next UPDATE_SPHERES_RADIUS
};

FireParams fire_params(const ShipLoadout& ship, const ShipModifiers& modifiers, const AttributeMap& globals);

// The chance that one penetrating ball starts a fire.
float fire_ignition_chance(const FireParams& params, float cannon_fire_probability, float armor_ratio, int board);

// Starts a fire (or feeds a burning one) at `centre`, ship space.
void ignite(FireState& state, const FireParams& params, const std::array<float, 3>& centre, int board,
            int attacker);

// The share of the powder room inside the fire (0..1).
float powder_coverage(const FireState& state, const FireParams& params);

// The CRITICALS fire byte: 0 none, 1 burning, 2 fire shock.
unsigned char fire_critical(const FireState& state, const FireParams& params);

// The smoke sphere drawn around the fire.
float smoke_radius(const FireState& state, const FireParams& params);

struct FireStep {
    bool went_out = false;
    bool explode = false;
};

// One step: growth against `extinguish_per_second`, then the explosion roll
// (times `explosion_scale`).
FireStep step_fire(FireState& state, const FireParams& params, float extinguish_per_second, float dt,
                   float explosion_scale, std::mt19937& random);

// A ship-space point against a hull's box (|x| <= width/2, |z| <= length/2,
// y from surface - height to surface): the nearest point on it, the distance
// (0 inside) and the armour board it faces (0 front, 1 back, 2 left, 3 right).
struct HullContact {
    std::array<float, 3> point{};
    float distance = 0.0f;
    int board = 2;
};
HullContact nearest_hull_point(const std::array<float, 3>& local, float hull_length, float hull_width,
                               float hull_height, float surface_height);

// Per-second chance that a fire of `radius` sets alight a hull `distance`
// away (0 beyond the radius).
float fire_spread_chance(float distance, float radius);

// Blast falloff: (1 - distance / reach)^2, 0 beyond the reach.
float blast_falloff(float distance, float reach);

}  // namespace naval
