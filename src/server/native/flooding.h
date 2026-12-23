// Leaks, flooding and sinking.
//
// The client ships only a stub CommonShipFloodingManager; the retired server
// ran the model. This rebuilds it from the design-model values the client
// does carry (GlobalVariables GLOBAL_*BOARD_WATER_FLOW, GLOBAL_INCOME_WATER_
// SPEED_CURVE, GLOBAL_SINKING_SPEED_*, GLOBAL_SHIP_FLOODING_YARD_POWER_CURVE,
// GLOBAL_FLOODING_SHIP_SPEED_MODIFIER; the hull's SHIP_SPAWN_HOLE_PROBABILITY,
// SHIP_HOLE_INPUT_RATE, SHIP_TOTAL_LEAKS_SIZE_LIMIT, SHIP_STRUCTURE_LEAKS_PER_
// SECOND, SINKING_MAX_PROBES_OFFSET; the structure's STRUCTURE_FLOODING_CURVE;
// the pump's WATER_PUMP_BAILING). Every rule here is a hypothesis.
//
// Water is a fraction of what sinks the ship (0..1). Each leak lets in its
// size x its side's board water flow per second, scaled by the income curve
// over the water already in; a failing structure leaks
// SHIP_STRUCTURE_LEAKS_PER_SECOND x STRUCTURE_FLOODING_CURVE(structure HP)
// at the side-board flow; the pump bails WATER_PUMP_BAILING at the side-board
// flow, by its health. Water settles the hull up to SINKING_MAX_PROBES_OFFSET
// deeper; at 1, or with the structure gone, the ship sinks. A wreck goes
// down at GLOBAL_SINKING_SPEED_UPPER until its hull is at the inspect depth
// (0.9 x SurfaceHullHeight, where the client's ShipWavePhysicsPitching pauses
// sinking), stays there for the client's sinkingCooldown (1,800 s), then goes
// to the bottom at GLOBAL_SINKING_SPEED_LOWER.

#pragma once

#include "design_data.h"
#include "ship_attributes.h"

#include <array>
#include <cstdint>
#include <random>
#include <string_view>
#include <vector>

namespace naval {

// ShipInfo hole arrays: 0 front, 1 back, 2 left, 3 right.
constexpr int kBoardFront = 0;
constexpr int kBoardBack = 1;
constexpr int kBoardLeft = 2;
constexpr int kBoardRight = 3;

// Board index of an armour slot, or -1.
int board_of_slot(std::string_view slot);

struct Leak {
    int board = kBoardLeft;
    float size = 0.0f;
    bool ram = false;  // opened by a collision; patched at RAM_DECREASE_RATE
};

struct FloodingParams {
    std::array<float, 4> board_flow{};  // front, back, side, side
    std::vector<CurveKey> income_curve;
    std::vector<CurveKey> yard_power_curve;
    std::vector<CurveKey> structure_curve;
    float speed_modifier = 0.0f;
    float structure_leaks_per_second = 0.0f;
    float hole_probability = 0.0f;
    float hole_size = 0.0f;
    float leaks_limit = 0.0f;
    float pump_bailing = 0.0f;
    float ram_hole_size = 0.0f;   // SHIP_RAM_HOLE_DAMAGE
    float ram_input_rate = 1.0f;  // GLOBAL_RAM_INPUT_RATE
    float ram_min_knots = 0.0f;   // GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS
    float max_draft = 0.0f;       // SINKING_MAX_PROBES_OFFSET
    float waterline_height = 0.0f;  // the hull's SHIP_WATERLINE_HEIGHT
    std::vector<CurveKey> heel_leak_curve;  // GLOBAL_LEAK_CHANCE_BY_HEEL
    float sinking_speed = 0.0f;   // GLOBAL_SINKING_SPEED_LOWER
    float sinking_speed_upper = 0.0f;  // GLOBAL_SINKING_SPEED_UPPER
    // Total draft at which a wreck pauses: 0.9 x the prefab's
    // SurfaceHullHeight, set by the listener (0: no pause, straight down at
    // the lower speed). Hold for ShipWavePhysicsPitching.sinkingCooldown.
    float hold_depth = 0.0f;
    float hold_seconds = 1800.0f;
    // Tuning trim (--flooding-scale): scales water in and pump out alike, so
    // the leaks a pump holds stay vanilla while the time to sink stretches.
    // The board flows' units are unknown; at 1, five leaks sink a frigate
    // with a working pump in about 35 s, which is too fast.
    float flow_scale = 1.0f;
};

// A shot hole above the water, at its ship-space point: it lets the sea in
// once the hull settles, heels or rolls it under (flood_dry_hole).
struct DryHole {
    int board = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};
constexpr std::size_t kMaxDryHoles = 64;

struct FloodingState {
    std::vector<Leak> leaks;
    std::vector<DryHole> dry_holes;
    std::array<std::uint8_t, 4> board_holes{};      // above the waterline
    std::array<std::uint8_t, 4> underwater_holes{};
    float water = 0.0f;
    float inflow = 0.0f;   // last step's net change per second
    bool sunk = false;
    float sunk_for = 0.0f;  // seconds since sinking began
    float sink_depth = 0.0f;   // metres sunk below the flooded draft
    bool reached_hold = false;
    float held_for = 0.0f;
    bool hold_forever = false;  // set when the battle ends: no time limit
};

FloodingParams flooding_params(const ShipLoadout& ship, const ShipModifiers& modifiers,
                               const AttributeMap& globals);

// SHIP_SINKING carries the underwater hole counts: whether they differ from
// `sent`, the ones last sent for this hull, which then become them.
inline bool take_hole_counts(const FloodingState& state, std::array<std::uint8_t, 4>& sent) {
    if (state.underwater_holes == sent) return false;
    sent = state.underwater_holes;
    return true;
}

// A penetrating hit on a board at ship-space height `y` (the waterline is
// y = 0 plus the current draft). Below it, a leak opens with
// SHIP_SPAWN_HOLE_PROBABILITY; above it the hole is only counted. Returns
// whether the hole counts changed.
bool open_hole(FloodingState& state, const FloodingParams& params, int board, float y,
               float draft, std::mt19937& random);

// Keeps an above-water hole (open_hole counted it) to flood later; at most
// kMaxDryHoles a ship, the rest stay counted only.
void note_dry_hole(FloodingState& state, int board, float x, float y, float z);

// The dry hole at `index` is under the sea now: it is no longer counted
// above the water, and it leaks with SHIP_SPAWN_HOLE_PROBABILITY as a hit
// below the water does (once: a hole that does not leak is let go).
// Returns whether a leak opened.
bool flood_dry_hole(FloodingState& state, const FloodingParams& params, std::size_t index,
                    std::mt19937& random);

// A collision closing at `knots` against `board`. Hypothesis: from
// GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS it opens a waterline leak of
// SHIP_RAM_HOLE_DAMAGE, letting in GLOBAL_RAM_INPUT_RATE of the board's flow.
// Returns whether a leak opened.
bool open_ram_hole(FloodingState& state, const FloodingParams& params, int board, float knots);
// Water over a broadside whose deck is under (the listener's deck-flooding
// mask): GLOBAL_LEAK_CHANCE_BY_HEEL(heel degrees) per second, times `scale`,
// opens a SHIP_HOLE_INPUT_RATE leak on that board. Hypothesis: the curve's
// input is the heel in degrees (0 to 4.25, 0.5 from 5). Returns whether a
// leak opened.
bool roll_heel_leak(FloodingState& state, const FloodingParams& params, int board, float heel_deg,
                    float dt, float scale, std::mt19937& random);

// How much faster than the data's HOLE_DECREASE_RATE the Survival crew closes
// leaks: `scale` at full speed, rising evenly to `scale * stopped` dead in the
// water (ahead or astern alike).
float leak_repair_factor(float speed_mps, float max_speed_mps, float scale, float stopped);

// One step. `hole_repair_per_second` and `ram_repair_per_second` (the ship's
// HOLE_DECREASE_RATE and RAM_DECREASE_RATE, which the Survival crew skill
// provides) shrink shot and ram leaks; a closed leak leaves the underwater
// hole count and sets `holes_changed`. Returns true on the step the ship sinks.
// `pump_crew_share` is how much of PUMP_REQUIRED_CREW mans the pump (0..1).
bool step_flooding(FloodingState& state, const FloodingParams& params, const ShipLoadout& ship,
                   float dt, float hole_repair_per_second = 0.0f, bool* holes_changed = nullptr,
                   float ram_repair_per_second = 0.0f, float pump_crew_share = 1.0f);

// How much deeper the flooded (and sinking) hull sits, metres.
float flooding_draft(const FloodingState& state, const FloodingParams& params);

// Sail force left with this much water (GLOBAL_SHIP_FLOODING_YARD_POWER_CURVE).
float flooding_yard_power(const FloodingState& state, const FloodingParams& params);

// Max speed left with this much water (1 - GLOBAL_FLOODING_SHIP_SPEED_MODIFIER x water).
float flooding_speed_factor(const FloodingState& state, const FloodingParams& params);

// Which gun decks are flooded is decided in world space by the listener
// (local_battle.cpp flooded_decks_in_world, the retired CheckDecksFlooding).

// SEND_FLOODING_INFO byte (ClientShipController.Watter_in, shown by the
// health panel): 0 no water coming in, 1 critical, 2 leaking. Hypothesis:
// critical once water is rising past half.
std::uint8_t flooding_info(const FloodingState& state);

}  // namespace naval
