// Loads a ship's battle loadout from the game's own design-model XML
// (Database/DesignModel), the way a Quake server reads its pak data: the
// files stay in the local game install and are never committed.
//
// From Presets/<name>.xml it takes the ship template and each slot's module
// and CurrentHp; from Modules/<template>.xml each module's MODULE_BASE_HP and
// the ship-level movement attributes; from Ships/<template>.xml the visual
// (prefab) name.

#pragma once

#include "ship_motion.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace naval {

// One design-model attribute (Naval.Model.Design.Attribute): its value (or
// curve) and how ShipInstance combines it. Relative attributes multiply,
// absolute ones add; IsLocal attributes only describe their own slot;
// non-permanent ones scale with the module's health (IsNegative inverts).
struct AttributeDef {
    bool relative = false;
    bool local = false;
    bool permanent = false;
    bool negative = false;
    float value = 0.0f;
    std::vector<CurveKey> curve;         // CurveAttribute value
    std::vector<CurveKey> effect_curve;  // optional EffectCurve over HP ratio
    bool is_curve = false;
};

// std::less<>: looked up by a name literal or a std::string_view without
// building a std::string (most attribute names are longer than its small
// buffer, so each lookup by literal was an allocation).
using AttributeMap = std::map<std::string, AttributeDef, std::less<>>;

struct ModuleSlot {
    std::int32_t slot_id;  // Naval.Protocol.SlotId
    std::string slot_name;
    std::string template_name;
    float base_hp;
    // What base_hp was before the ship's upgrades (materialize_external_base_hp;
    // 0: they do not change it). Other captains are shown their hit points
    // out of this, so the total does not give the upgrades away.
    float plain_base_hp = 0.0f;
    // Hit points for structural modules; for cannons the gun count, for crew
    // the crew count, for kits the uses, for skills the level.
    float current_hp;
    // DynamicShip (Database/Ships) decides whether a collision can damage
    // this slot and whether that impact can carry on to the crew.  A negative
    // value means this hull has no extracted DynamicShip record; it must not
    // borrow values from another hull.
    float hit_probability = -1.0f;
    float crew_hit_probability = -1.0f;
    // Source cannon characteristics used by the local firing path; zero for
    // non-cannon modules. Projectile type multipliers remain a later asset
    // extraction concern, so Ball starts with the module's base trajectory.
    float cannon_reload_seconds;
    float cannon_basic_damage;
    float cannon_firepower;
    float cannon_forward_fly_time;
    float cannon_forward_firepower_loss;
    float cannon_gravity_multiplier;
    // Horizontal and range-wise (CANNON_DISPERSION_VERTICAL_PER100M) spread
    // in metres per 100 m before projectile multipliers, the pitching term,
    // the ship-speed curve (keyed by UI knots), and bullets per gun shot.
    float cannon_dispersion_per100m = 0.0f;
    float cannon_dispersion_vertical_per100m = 0.0f;
    float cannon_dispersion_pitching_modifier = 0.0f;
    std::vector<CurveKey> cannon_dispersion_speed_curve;
    int cannon_bullets_per_shot = 0;
    // CANNON_BULLET_TYPE_1..6 as client BulletType indices (Ball 0, Chain 1,
    // Double 2, Canister 3, DoubleCharge 4): what this deck may load, the
    // first being what it loads at spawn. CANNON_TYPE picks the projectile
    // trajectory record (0 Default, 1 Short, 2 Long, 3 Carronade, ...).
    std::vector<int> bullet_types;
    int cannon_type = 0;
    // The module template's full attribute set and type (ModuleTemplate Type).
    std::shared_ptr<const AttributeMap> attributes;
    std::string module_type;
};

// Ship-level fire-zone characteristics (module sums, like movement).
struct FireZoneStats {
    float horizontal_width = 0.0f;       // FIREZONE_HORIZONTAL_WIDTH, metres
    float max_horizontal_angle = 0.0f;   // FIREZONE_MAX_HORIZONTAL_ANGLE, degrees
    float dispersion_per_degree = 0.0f;  // FIREZONE_DISPERSION_MODIFIER_PER_DEGREE
};

struct ShipLoadout {
    std::string preset_name;
    std::string ship_template;
    std::string visual_name;  // ClientX / UniversalX prefab suffix
    // The hull (STRUCTURE) module's MODULE_PREFAB_PATH visual. Variants whose
    // template visual has no client prefab (BasicLynx -> TradersLynx) sail
    // this one instead; see load_battle_ship.
    std::string hull_prefab_visual;
    std::vector<ModuleSlot> modules;
    ShipStats motion;
    WavePitchingStats wave;
    FireZoneStats fire_zone;
    // Yard and spanker turn rates, degrees per second (module sums).
    float rhea_turn_speed = 0.0f;     // RHEA_TURN_SPEED
    float spanker_turn_speed = 0.0f;  // SPANKER_TURN_SPEED
    // ShipInstance.slotAttributeModifiersDict: per-slot modifiers the client
    // applies on top of its own module templates (value x (1 + relative) +
    // absolute, ShipInstance.ApplySlotAttributeModifiers). Sent in the full
    // ShipInstance; the server folds the same change into `modules`.
    struct SlotModifier {
        std::int32_t slot_id = 0;
        std::int32_t attribute_id = 0;
        float absolute = 0.0f;
        float relative = 0.0f;
    };
    std::vector<SlotModifier> slot_modifiers;
    // ShipInstance.skinId: the index into the ship template's Skins that the
    // client paints (ClientShipController; 0 = the default look).
    std::int32_t skin_id = 0;
    // ship_attribute's index: for each attribute name, the modules that
    // define it, in module order. Built on first use and rebuilt when the
    // modules or their attribute maps change (`fingerprint`); a copied
    // loadout shares it until then. Profiling showed that searching every
    // module's map by name was ~29 % of a battle server's CPU.
    struct AttributeIndex {
        std::uintptr_t fingerprint = 0;
        std::size_t modules = 0;
        // Keys view the names in the indexed maps, which `owners` keeps.
        std::unordered_map<std::string_view, std::vector<std::pair<std::size_t, const AttributeDef*>>> by_name;
        // Per module: its MODULE_CALCULATION_INVERSION and
        // MODULE_CALCULATION_EFFECT_CURVE (nullptr when it has none), which
        // every non-permanent value's effect factor reads: found once here,
        // not by name in the module's map for each value of each lookup.
        std::vector<std::pair<const AttributeDef*, const AttributeDef*>> effect;
        // Holds every indexed map, so no address in the fingerprint can be
        // reused by another map while the pointers above are in use.
        std::vector<std::shared_ptr<const AttributeMap>> owners;
    };
    mutable std::shared_ptr<const AttributeIndex> attribute_index;
};

// One prefab cannon: its Locator in ship space (Unity axes, metres) and its
// WeaponManager.InitWeaponManager StructureSideCannonIndex, the bit it owns
// in ShipFireMessage.ShootedSideCannonsMask.
struct CannonLocator {
    float x, y, z;
    int side_index;
    float qx, qy, qz, qw;
};

// DeckStructure.decks in prefab order; the array index is StructureDeckIndex,
// which FIRE / FIRE_BULLET use to address decks.
struct DeckLayoutDeck {
    std::uint8_t side;  // SIDE: 0 front, 1 right, 2 left, 3 back, 4 central
    std::string slot_name;
    std::vector<CannonLocator> cannons;
    // FireZoneCameraAimingStatePositionShipSpace: anchors the fire zone.
    float aim_x = 0.0f, aim_y = 0.0f, aim_z = 0.0f;
};

// One BaseSail under a ClientShip mast.  RisingThreshold is evaluated against
// InputContent.vertical * 25 by BaseShip.SetSailLevel; DEPOWER leaves only
// rotatable sails set.  Older extracted catalogs have no records and retain
// the previous whole-mast behaviour.
struct MastSail {
    float rising_threshold = 0.0f;
    bool rotatable = false;
};

// One hull from the extracted ship catalog (tools/prefab_extract): the
// Client<visual> DeckStructure and the OpenWorld<visual> SimpleWavePitching.
// One ClientShip.ship.Masts entry (BaseMast): MAST_TYPE 0 main sail, 1 spanker,
// 2 jib, 3 flag; MAST_CONTROLL_TYPE 0 none, 1 front yards, 2 rear yards,
// 3 single; yard limit in degrees; sail and torque weights; the
// EWindToSailCurveType and its AnimationCurves.
struct SailMast {
    int type = 0;
    int control = 0;
    int max_angle = 0;
    float weight = 0.0f;
    float torque_weight = 0.0f;
    int curve_type = 0;
    bool use_ship_dir_curve = false;
    bool spanker_torque = false;
    std::vector<CurveKey> wind_curve;          // SailWindCurve
    std::vector<CurveKey> ship_dir_curve;      // SailToShipDirCurve
    std::vector<CurveKey> torque_curve;        // TorqueWindCurve
    std::vector<CurveKey> auto_force_curve;    // AutoSkipperForwardForceWindCurve
    std::vector<CurveKey> auto_angle_half0;    // AutoSkipperOptimalSailAngleWindCurveHalf0
    std::vector<CurveKey> auto_angle_half1;    // AutoSkipperOptimalSailAngleWindCurveHalf1
    std::vector<MastSail> sails;               // BaseSail thresholds / DEPOWER state
};

// Collider in ship space. Boxes are a centre plus three half-extent axes;
// convex meshes are triangle lists (9 floats each). Layer 16 hull/armour,
// 9 crew, 28 sails, 29 mast sections.
struct ColliderBox {
    std::string name;
    std::string parent;
    int layer = 0;
    std::array<float, 3> centre{};
    std::array<std::array<float, 3>, 3> axes{};
};

struct ColliderMesh {
    std::string name;
    std::string parent;
    int layer = 0;
    std::vector<std::array<float, 9>> triangles;
};

// ClientShip Masts[mast].Sails[sail] (SYNC_SAIL_HP indices) and its
// SailCollider, by name and ship-space centre (names repeat).
struct SailRef {
    int mast = 0;
    int sail = 0;
    std::string collider;
    std::array<float, 3> centre{};
};

// BaseShip RealMasts[mast].Sections[section] (SYNC_MAST_HP indices): its MAST
// module hit-point attribute and its MastCollider. destruction_id is the
// ClientMastDestructionVC section id (DestructionSettings.SortSections:
// Section_<mast>_<n> names ordered by mast, then n) and above the index in
// ShipModel::sections of the section that falls with it, or -1.
struct MastSectionRef {
    int mast = 0;
    int section = 0;
    std::string hp_attribute;
    std::string collider;
    std::array<float, 3> centre{};
    int destruction_id = -1;
    int above = -1;
};

struct ShipModel {
    std::string visual_name;
    // Open-world SimpleWavePitching ShipSize (beam, height, length) and
    // WaterLineOffset; about 2-2.7x the battle hull, kept for reference.
    float size_x = 0.0f, size_y = 0.0f, size_z = 0.0f;
    float water_line_offset = 0.0f;
    // Battle prefab BaseShipController: HullLength, HullWidth, HullHeight,
    // SurfaceHullHeight and shipSize (beam, length).
    bool sized = false;
    float hull_length = 0.0f, hull_width = 0.0f, hull_height = 0.0f;
    float surface_hull_height = 0.0f;
    float ship_size_x = 0.0f, ship_size_y = 0.0f;
    std::vector<SailMast> masts;
    std::vector<ColliderBox> boxes;
    std::vector<ColliderMesh> meshes;
    // SimpleWavePitching interpolation speeds before Start()'s length scaling.
    float roll_speed = 2.0f, pitch_speed = 2.0f, height_speed = 5.0f;
    float ascending_acceleration = 10.0f, descending_acceleration = 10.0f;
    std::vector<DeckLayoutDeck> decks;
    std::vector<SailRef> sails;
    std::vector<MastSectionRef> sections;
};

// Returns false and fills `error` when a file or required value is missing.
bool load_ship_loadout(
    const std::string& database_dir, const std::string& preset_name,
    ShipLoadout& loadout, std::string& error);

// Replace one already-addressed slot with another ModuleTemplate while
// preserving the slot id/name and its current HP.  Battle rosters use this
// for a captain's fitted cannon batteries; ships still use their preset for
// every non-cannon module.
bool replace_module_template(const std::string& database_dir, ModuleSlot& slot,
                             const std::string& template_name, std::string& error);

// Assets/Resources/Common/Prefabs/Ships/Universal<visual>.prefab; the client
// swaps Universal for Client when it loads the model.
std::string universal_prefab_path(const ShipLoadout& loadout);

// Reads <ship_dir>/<visual>.ship, written by
// tools/prefab_extract/extract_ships.py. Fails for hulls without a size.
bool load_ship_model(
    const std::string& ship_dir, const std::string& visual_name,
    ShipModel& model, std::string& error);

// The loadout's hull from the ship catalog: its template visual, else (for
// variants whose template visual has no client prefab, such as BasicLynx ->
// TradersLynx) the hull module's prefab visual, which then becomes the
// loadout's visual_name.
bool load_loadout_model(const std::string& ship_dir, ShipLoadout& loadout, ShipModel& model,
                        std::string& error);

// load_ship_loadout then load_loadout_model, parsed once per (Database
// directory, ship catalog directory, preset) and copied out on every later
// call: an admit, a /ship replace and every round's reset read and parsed
// the preset, ship and hit-chance XML and the .ship hull again. The files do
// not change while a server runs. A preset that fails to load is not kept
// (tried again); `error` is only set on a failure.
bool load_preset_ship(const std::string& database_dir, const std::string& ship_dir,
                      const std::string& preset, ShipLoadout& loadout, ShipModel& model,
                      std::string& error);

// SimpleWavePitching for the hull, with probes spaced by the battle prefab's
// shipSize. The open-world WaterLineOffset is not applied in battle.
WavePitchingStats wave_pitching_stats(const ShipModel& model);

// Database/DesignModel/GlobalVariables.xml as attributes (GLOBAL_*).
bool load_global_variables(const std::string& database_dir, AttributeMap& globals,
                           std::string& error);

// Naval.Protocol.SlotId value of a slot name, or -1 if unknown.
std::int32_t slot_id(const std::string& slot_name);

// Preset names under Database/DesignModel/Presets whose hull is in the ship
// catalog, sorted.
std::vector<std::string> spawnable_presets(
    const std::string& database_dir, const std::string& ship_dir);

// How high each deck's muzzles stand (tools/extract/extract_muzzles.py): the
// client measures a captain's range from there (ShipDeck.altitude), the
// prefab's own height raised to the muzzle of the cannon model fitted.
struct Muzzles {
    struct Deck { double altitude = 0.0; std::string models; };  // f, s, d or - for each gun
    std::map<std::pair<std::string, std::size_t>, Deck> decks;   // hull and deck
    std::map<std::pair<char, std::string>, std::array<float, 3>> guns;  // model and cannon module template
    double altitude(const std::string& visual, std::size_t deck, const DeckLayoutDeck& layout, const std::string& cannon) const;
};
// Read once per folder; nullptr with `error` when it is missing or damaged.
std::shared_ptr<const Muzzles> load_muzzles(const std::string& combat_dir, std::string& error);

}  // namespace naval
