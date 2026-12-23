// What a cannonball does to a ship: penetration against armour, then the
// damage it deals to armour, structure, crew, guns, sails and masts.
//
// Inputs are the client's own combat tables (tools/prefab_extract/
// extract_combat_data.py: DamageSystemSettings and the Database's
// AvailableProjectiles) and the design-model attributes of the cannon and the
// hit modules. The penetration test is a port of the client's ricochet check
// (ClientDamageSystem.ProcessDamage). The damage split after it ran on the
// retired server and is not in the client; it is rebuilt from the same
// tables and attributes and every rebuilt rule is marked "hypothesis" below.

#pragma once

#include "design_data.h"
#include "ship_attributes.h"

#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace naval {

// DamageSystemSettings (the fields the server uses).
struct DamageSettings {
    int width = 3;   // cannon classes per armour class row
    int height = 1;  // armour class rows
    std::vector<float> penetration_from_color;
    std::vector<float> damage_from_color;
    std::vector<std::vector<CurveKey>> armor_thickness_degradation;  // by SHIP_MATERIAL
    std::vector<CurveKey> hit_angle_to_thickness;
    float armor_angle_modifier = 1.0f;
    std::vector<CurveKey> armor_structure_damage;      // side HP ratio -> structure share
    std::vector<CurveKey> not_penetrated_damage;       // penetration/thickness -> damage share
    std::vector<CurveKey> splinter_by_side_state;      // side HP ratio -> splinter multiplier
    std::vector<CurveKey> damage_multiplier_by_side_hp;
    std::vector<CurveKey> splinter_bow_raking;         // raking angle -> splinter multiplier
    std::vector<CurveKey> splinter_stern_raking;
    std::vector<CurveKey> canister_base_damage;
    std::vector<CurveKey> canister_penetration_health_bonus;
    std::vector<CurveKey> canister_distance_degradation;
    std::vector<CurveKey> canister_bow_raking;
    std::vector<CurveKey> canister_stern_raking;
    std::vector<CurveKey> front_armor_impact_dot;      // raking angle -> 1 when raking
    std::vector<CurveKey> back_armor_impact_dot;
    std::vector<CurveKey> front_back_structure_multiplier;  // side HP ratio -> multiplier
    float max_chain_damage_fraction = 0.1f;            // MaxChainDamage.x
    float single_shot_damage = 1.0f;
    float single_shot_penetration = 1.0f;
};

// One ProjectileData trajectory record: which CANNON_TYPEs it applies to
// (-1 = any) and its multipliers on the cannon's own values.
struct ProjectileTrajectory {
    std::vector<int> cannon_types;
    float firepower = 1.0f;
    float fly_time = 1.0f;
    float firepower_loss = 1.0f;
    float gravity = 1.0f;
};

// ProjectileData. damage_type is DamageHitType (1 Ball, 2 Double shot,
// 3 Chain, 4 Canister, 5 Double charge); hold_type the ShipHold object type.
struct ProjectileType {
    int index = 0;
    std::string name;
    int damage_type = 0;
    int hold_type = 0;
    float reload = 1.0f;
    float dispersion = 1.0f;
    float damage = 1.0f;
    float speed = 1.0f;
    float penetration = 1.0f;
    float density = 0.0f;
    float crew_min = 0.0f;
    float crew_max = 9999.0f;
    float sail_visual = 1.0f;
    std::vector<CurveKey> degradation;  // distance in metres -> effect
    std::vector<ProjectileTrajectory> trajectories;
    const ProjectileTrajectory* trajectory_for(int cannon_type) const;
};

struct BulletSwitch {
    int from = 0;
    int to = 0;
    float reload_multiplier = 1.0f;
};

struct CombatTables {
    DamageSettings settings;
    std::vector<ProjectileType> projectiles;
    std::vector<BulletSwitch> switches;
    const ProjectileType* by_hold_type(int hold_type) const;
    const ProjectileType* by_damage_type(int damage_type) const;
};

constexpr int kDamageBall = 1;
constexpr int kDamageDoubleShot = 2;
constexpr int kDamageChain = 3;
constexpr int kDamageCanister = 4;
constexpr int kDamageDoubleCharge = 5;

// Reads <dir>/damage_settings.txt and <dir>/projectiles.txt.
bool load_combat_tables(const std::string& dir, CombatTables& tables, std::string& error);

// Reads <dir>/internal/<template>.txt: the ship's internal colliders (decks,
// crew quarters, powder room, pump, rudder) as meshes in ship space. Read
// once per (dir, template) and copied out on later calls (each ship load,
// every round reset); a file that is missing is looked for again.
bool load_internal_colliders(const std::string& dir, const std::string& ship_template,
                             std::vector<ColliderMesh>& meshes, std::string& error);

// The shot as it reaches the target.
struct Shot {
    const ModuleSlot* cannon = nullptr;  // firing deck's cannon module
    // The firing ship's external upgrades/books/perks.  Target modifiers are
    // passed separately to resolve_hit; a cannon modifier belongs to shooter.
    const ShipLoadout* cannon_ship = nullptr;
    const ShipModifiers* cannon_modifiers = nullptr;
    const ProjectileType* projectile = nullptr;
    float distance_m = 0.0f;             // muzzle to impact
    bool single_shot = false;
};

// Where it struck. impact_angle_deg is the angle between the ball's path and
// the struck face's normal (0 = square on); rake_angle_deg the angle between
// the path and the target's fore-aft line (0 = straight down its length).
struct Impact {
    std::string slot;  // ARMOR_*, SAIL, MAST, CREW, INTERNAL_STRUCTURE
    float impact_angle_deg = 0.0f;
    float rake_angle_deg = 90.0f;
    bool from_bow = false;  // the ball travels from the bow towards the stern
};

struct SlotDamage {
    std::int32_t slot_id = 0;
    float damage = 0.0f;
};

struct HitResult {
    bool penetrated = false;
    float penetration = 0.0f;
    float thickness = 0.0f;        // armour thickness before angle and wear
    float final_thickness = 0.0f;  // after angle and wear
    std::vector<SlotDamage> damage;  // what each slot lost (crew in sailors)
    float total_damage() const;
};

// Penetration of this shot at its distance (port of ClientDamageSystem).
float shot_penetration(const CombatTables& tables, const Shot& shot);

// Effective thickness of an armour slot for an impact angle (port of
// ClientDamageSystem): slot ARMOR_THICKNESS + ARMOR_BONUS_THICKNESS + the
// module's thickness x HitAngleToThicknessModifier(angle), worn by
// ArmorThicknessDegradatation[SHIP_MATERIAL](armour HP ratio).
void armour_thickness(const CombatTables& tables, const ShipLoadout& target,
                      const ShipModifiers& modifiers, const std::string& slot,
                      float impact_angle_deg, float& base, float& final_thickness);

// Resolves a hull, sail or mast impact and applies the damage to `target`.
HitResult resolve_hit(const CombatTables& tables, ShipLoadout& target,
                      const ShipModifiers& modifiers, const Shot& shot, const Impact& impact,
                      bool crew_hit = true);

// A penetrating ball crossing a gun's box inside a deck (the internal
// DECK_* colliders are one box per gun). Hypothesis: the gun is lost with
// the hull's SHIP_CANNON_DESTROY_PROBABILITY x GLOBAL_SHIP_CANNON_DESTROY_
// CURVE_PROBABILITY at the struck side's HP share (`side_ratio`): vanilla's
// curve is 0.25 up to a quarter of the side, then falls to 0 at half, so
// guns behind a sound side are never lost. An empty curve leaves the hull
// probability alone. The box crossing stands for the module's
// HIT_PROBABILITY roll of the old module-picking damage system.
bool resolve_gun_hit(const ShipLoadout& target, const ShipModifiers& modifiers,
                     const std::vector<CurveKey>& destroy_curve, float side_ratio,
                     std::mt19937& random);

// Adds `damage` to a module's lost hit points (clamped at zero) and returns
// what is left. Crew modules count sailors.
// The slot by std::string_view: a name longer than std::string's small
// buffer ("INTERNAL_STRUCTURE", looked up each step for every hull) built a
// std::string on the heap for each call.
float damage_module(ShipLoadout& target, std::string_view slot, float damage);
ModuleSlot* find_module(ShipLoadout& target, std::string_view slot);
const ModuleSlot* find_module(const ShipLoadout& target, std::string_view slot);
float module_ratio(const ShipLoadout& target, std::string_view slot);

}  // namespace naval
