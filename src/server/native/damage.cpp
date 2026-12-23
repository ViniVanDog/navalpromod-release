#include "damage.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>

namespace naval {

namespace {

std::vector<CurveKey> read_curve(std::istringstream& fields) {
    int count = 0;
    fields >> count;
    std::vector<CurveKey> keys;
    for (int i = 0; i < count; ++i) {
        CurveKey key{};
        std::string in, out;
        fields >> key.time >> key.value >> in >> out;
        // Unity writes infinite tangents for stepped keys.
        key.in_tangent = in == "inf" || in == "-inf" ? 0.0f : std::stof(in);
        key.out_tangent = out == "inf" || out == "-inf" ? 0.0f : std::stof(out);
        keys.push_back(key);
    }
    return keys;
}

std::vector<float> read_array(std::istringstream& fields) {
    int count = 0;
    fields >> count;
    std::vector<float> values(static_cast<std::size_t>(std::max(count, 0)));
    for (auto& value : values) {
        fields >> value;
    }
    return values;
}

float eval(const std::vector<CurveKey>& curve, float x, float fallback = 1.0f) {
    return curve.empty() ? fallback : evaluate_curve(curve.data(), curve.size(), x);
}

const AttributeDef* module_attribute(const ModuleSlot* module, std::string_view name) {
    if (module == nullptr || !module->attributes) {
        return nullptr;
    }
    const auto found = module->attributes->find(name);
    return found == module->attributes->end() ? nullptr : &found->second;
}

float module_value(const ModuleSlot* module, std::string_view name, float fallback) {
    const AttributeDef* def = module_attribute(module, name);
    return def == nullptr || def->is_curve ? fallback : def->value;
}

float module_curve(const ModuleSlot* module, std::string_view name, float x, float fallback) {
    const AttributeDef* def = module_attribute(module, name);
    return def == nullptr || !def->is_curve ? fallback : eval(def->curve, x, fallback);
}

float shot_value(const Shot& shot, std::string_view name, float fallback) {
    if (shot.cannon != nullptr && shot.cannon_ship != nullptr && shot.cannon_modifiers != nullptr) {
        return slot_attribute_or(*shot.cannon_ship, *shot.cannon_modifiers,
                                 shot.cannon->slot_id, name, fallback);
    }
    return module_value(shot.cannon, name, fallback);
}

// A ship characteristic that may sit on one module as a local attribute
// (MAST_THICKNESS is local to the SAIL module), which ShipInstance's ship
// sum skips.
float ship_or_module(const ShipLoadout& target, const ShipModifiers& modifiers,
                     const std::string& attribute, const char* slot, float fallback) {
    float value = 0.0f;
    if (ship_attribute(target, modifiers, attribute, value) && value != 0.0f) {
        return value;
    }
    for (const auto& module : target.modules) {
        if (module.slot_name == slot) {
            return module_value(&module, attribute.c_str(), fallback);
        }
    }
    return fallback;
}

bool is_armour(const std::string& slot) {
    return slot.rfind("ARMOR_", 0) == 0;
}

bool is_bow_or_stern(const std::string& slot) {
    return slot == "ARMOR_FRONT" || slot == "ARMOR_BACK" || slot == "ARMOR_BALCONY";
}

const ProjectileType& projectile_of(const CombatTables& tables, const Shot& shot) {
    static const ProjectileType ball{};
    if (shot.projectile != nullptr) {
        return *shot.projectile;
    }
    const ProjectileType* found = tables.by_damage_type(kDamageBall);
    return found != nullptr ? *found : ball;
}

void add_damage(HitResult& result, ShipLoadout& target, const std::string& slot, float damage) {
    if (!(damage > 0.0f)) {
        return;
    }
    const ModuleSlot* module = find_module(target, slot);
    if (module == nullptr) {
        return;
    }
    const float before = module->current_hp;
    damage_module(target, slot, damage);
    const float dealt = before - find_module(target, slot)->current_hp;
    if (dealt > 0.0f) {
        result.damage.push_back({module->slot_id, dealt});
    }
}

// Raking: a ball arriving within ~30 degrees of the fore-aft line through
// the bow or stern (DamageSystemSettings *RakingDamageMultiplierByAngle).
float raking(const std::vector<CurveKey>& bow, const std::vector<CurveKey>& stern,
             const Impact& impact) {
    if (!is_bow_or_stern(impact.slot)) {
        return 1.0f;
    }
    return eval(impact.from_bow ? bow : stern, impact.rake_angle_deg);
}

}  // namespace

const ProjectileTrajectory* ProjectileType::trajectory_for(int cannon_type) const {
    for (const auto& trajectory : trajectories) {
        for (int type : trajectory.cannon_types) {
            if (type == -1 || type == cannon_type) {
                return &trajectory;
            }
        }
    }
    return nullptr;
}

const ProjectileType* CombatTables::by_hold_type(int hold_type) const {
    for (const auto& projectile : projectiles) {
        if (projectile.hold_type == hold_type) return &projectile;
    }
    return nullptr;
}

const ProjectileType* CombatTables::by_damage_type(int damage_type) const {
    for (const auto& projectile : projectiles) {
        if (projectile.damage_type == damage_type) return &projectile;
    }
    return nullptr;
}

float HitResult::total_damage() const {
    float total = 0.0f;
    for (const auto& entry : damage) total += entry.damage;
    return total;
}

bool load_combat_tables(const std::string& dir, CombatTables& tables, std::string& error) {
    tables = CombatTables{};
    {
        std::ifstream input(dir + "/damage_settings.txt");
        if (!input) {
            error = dir + "/damage_settings.txt is missing; run tools/prepare.py";
            return false;
        }
        DamageSettings& s = tables.settings;
        std::string line;
        while (std::getline(input, line)) {
            std::istringstream fields(line);
            std::string kind, name;
            fields >> kind >> name;
            if (kind == "value") {
                float value = 0.0f;
                fields >> value;
                if (name == "Width") s.width = static_cast<int>(value);
                else if (name == "Height") s.height = static_cast<int>(value);
                else if (name == "ArmorAngleModifier") s.armor_angle_modifier = value;
                else if (name == "SingleShotDamageModifier") s.single_shot_damage = value;
                else if (name == "SingleShotPenetrationModifier") s.single_shot_penetration = value;
            } else if (kind == "vector") {
                float x = 0.0f, y = 0.0f;
                fields >> x >> y;
                if (name == "MaxChainDamage") s.max_chain_damage_fraction = x;
            } else if (kind == "array") {
                const auto values = read_array(fields);
                if (name == "PenetrationFromColor") s.penetration_from_color = values;
                else if (name == "DamageFromColor") s.damage_from_color = values;
            } else if (kind == "curve") {
                const auto keys = read_curve(fields);
                const auto bracket = name.find('[');
                if (bracket != std::string::npos &&
                    name.compare(0, bracket, "ArmorThicknessDegradatation") == 0) {
                    const std::size_t index = std::stoul(name.substr(bracket + 1));
                    if (s.armor_thickness_degradation.size() <= index) {
                        s.armor_thickness_degradation.resize(index + 1);
                    }
                    s.armor_thickness_degradation[index] = keys;
                }
                else if (name == "HitAngleToThicknessModifier") s.hit_angle_to_thickness = keys;
                else if (name == "ArmorStructureDamageCurve") s.armor_structure_damage = keys;
                else if (name == "NotPenetratedDamage") s.not_penetrated_damage = keys;
                else if (name == "SplinterDamageBySideStateCurve") s.splinter_by_side_state = keys;
                else if (name == "DamageMultiplierBySideHP") s.damage_multiplier_by_side_hp = keys;
                else if (name == "SplinterBowRakingDamageMultiplierByAngle") s.splinter_bow_raking = keys;
                else if (name == "SplinterSternRakingDamageMultiplierByAngle") s.splinter_stern_raking = keys;
                else if (name == "CanisterBaseDamageCurve") s.canister_base_damage = keys;
                else if (name == "CanisterPenetrationHealthBonusCurve") s.canister_penetration_health_bonus = keys;
                else if (name == "CanisterDistanceDegradationCurve") s.canister_distance_degradation = keys;
                else if (name == "CanisterBowRakingDamageMultiplierByAngle") s.canister_bow_raking = keys;
                else if (name == "CanisterSternRakingDamageMultiplierByAngle") s.canister_stern_raking = keys;
                else if (name == "FrontArmorOnInternalStructureImpactDotThreshold") s.front_armor_impact_dot = keys;
                else if (name == "BackArmorOnInternalStructureImpactDotThreshold") s.back_armor_impact_dot = keys;
                else if (name == "FrontBackArmorOnInternalStructureMultiplierCurve") s.front_back_structure_multiplier = keys;
            }
        }
        if (s.hit_angle_to_thickness.empty() || s.armor_thickness_degradation.empty() ||
            s.armor_structure_damage.empty()) {
            error = dir + "/damage_settings.txt lacks the armour curves";
            return false;
        }
    }
    std::ifstream input(dir + "/projectiles.txt");
    if (!input) {
        error = dir + "/projectiles.txt is missing; run tools/prepare.py";
        return false;
    }
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        std::string kind;
        fields >> kind;
        if (kind == "projectile") {
            ProjectileType p;
            fields >> p.index >> p.name >> p.damage_type >> p.hold_type >> p.reload >> p.dispersion >>
                p.damage >> p.speed >> p.penetration >> p.density >> p.crew_min >> p.crew_max >>
                p.sail_visual;
            tables.projectiles.push_back(std::move(p));
        } else if (kind == "pcurve" || kind == "trajectory") {
            int index = -1;
            fields >> index;
            auto found = std::find_if(tables.projectiles.begin(), tables.projectiles.end(),
                                      [&](const ProjectileType& p) { return p.index == index; });
            if (found == tables.projectiles.end()) {
                continue;
            }
            if (kind == "pcurve") {
                std::string name;
                fields >> name;
                if (name == "degradationCurve") found->degradation = read_curve(fields);
            } else {
                ProjectileTrajectory trajectory;
                int count = 0;
                fields >> count;
                trajectory.cannon_types.resize(static_cast<std::size_t>(std::max(count, 0)));
                for (auto& type : trajectory.cannon_types) fields >> type;
                fields >> trajectory.firepower >> trajectory.fly_time >> trajectory.firepower_loss >>
                    trajectory.gravity;
                found->trajectories.push_back(std::move(trajectory));
            }
        } else if (kind == "switch") {
            BulletSwitch change;
            fields >> change.from >> change.to >> change.reload_multiplier;
            tables.switches.push_back(change);
        }
    }
    if (tables.by_damage_type(kDamageBall) == nullptr) {
        error = dir + "/projectiles.txt has no Ball projectile";
        return false;
    }
    return true;
}

namespace {

bool read_internal_colliders(const std::string& dir, const std::string& ship_template,
                             std::vector<ColliderMesh>& meshes, std::string& error) {
    meshes.clear();
    std::ifstream input(dir + "/internal/" + ship_template + ".txt");
    if (!input) {
        error = dir + "/internal/" + ship_template + ".txt is missing";
        return false;
    }
    std::string line;
    ColliderMesh* current = nullptr;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        std::string kind;
        fields >> kind;
        if (kind == "mesh") {
            meshes.emplace_back();
            current = &meshes.back();
            fields >> current->name >> current->layer >> current->parent;
        } else if (kind == "tri" && current != nullptr) {
            std::array<float, 9> triangle{};
            for (float& value : triangle) fields >> value;
            current->triangles.push_back(triangle);
        } else if (kind != "template" && !kind.empty()) {
            current = nullptr;  // other collider records are not used yet
        }
    }
    return true;
}

}  // namespace

bool load_internal_colliders(const std::string& dir, const std::string& ship_template,
                             std::vector<ColliderMesh>& meshes, std::string& error) {
    static std::mutex mutex;
    static std::map<std::pair<std::string, std::string>, std::shared_ptr<const std::vector<ColliderMesh>>> read;
    auto key = std::make_pair(dir, ship_template);
    std::shared_ptr<const std::vector<ColliderMesh>> found;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto at = read.find(key);
        if (at != read.end()) found = at->second;
    }
    if (!found) {
        auto loaded = std::make_shared<std::vector<ColliderMesh>>();
        if (!read_internal_colliders(dir, ship_template, *loaded, error)) {
            meshes.clear();
            return false;
        }
        const std::lock_guard<std::mutex> lock(mutex);
        found = read.emplace(std::move(key), std::move(loaded)).first->second;
    }
    meshes = *found;
    return true;
}

ModuleSlot* find_module(ShipLoadout& target, std::string_view slot) {
    for (auto& module : target.modules) {
        if (module.slot_name == slot && !module.template_name.empty()) return &module;
    }
    return nullptr;
}

const ModuleSlot* find_module(const ShipLoadout& target, std::string_view slot) {
    for (const auto& module : target.modules) {
        if (module.slot_name == slot && !module.template_name.empty()) return &module;
    }
    return nullptr;
}

float module_ratio(const ShipLoadout& target, std::string_view slot) {
    const ModuleSlot* module = find_module(target, slot);
    if (module == nullptr || module->base_hp <= 0.0f) {
        return 1.0f;
    }
    return std::clamp(module->current_hp / module->base_hp, 0.0f, 1.0f);
}

float damage_module(ShipLoadout& target, std::string_view slot, float damage) {
    ModuleSlot* module = find_module(target, slot);
    if (module == nullptr) {
        return 0.0f;
    }
    module->current_hp = std::max(0.0f, module->current_hp - std::max(damage, 0.0f));
    return module->current_hp;
}

float shot_penetration(const CombatTables& tables, const Shot& shot) {
    const ProjectileType& projectile = projectile_of(tables, shot);
    const float basic = shot_value(shot, "CANNON_BASIC_PENETRATION", 0.0f);
    const float distance = module_curve(shot.cannon, "CANNON_PENETRATION_DEGRADATION",
                                        std::clamp(shot.distance_m / 1000.0f, 0.0f, 1.5f), 1.0f);
    return basic * distance * projectile.penetration *
        (shot.single_shot ? tables.settings.single_shot_penetration : 1.0f);
}

void armour_thickness(const CombatTables& tables, const ShipLoadout& target,
                      const ShipModifiers& modifiers, const std::string& slot,
                      float impact_angle_deg, float& base, float& final_thickness) {
    const DamageSettings& s = tables.settings;
    const ModuleSlot* module = find_module(target, slot);
    const std::int32_t id = naval::slot_id(slot);
    float slot_thickness = 0.0f;
    float bonus = 0.0f;
    if (!slot_attribute(target, modifiers, id, "ARMOR_THICKNESS", slot_thickness)) {
        slot_thickness = module_value(module, "ARMOR_THICKNESS", 0.0f);
    }
    if (!slot_attribute(target, modifiers, id, "ARMOR_BONUS_THICKNESS", bonus)) {
        bonus = module_value(module, "ARMOR_BONUS_THICKNESS", 0.0f);
    }
    const float template_thickness = module_value(module, "ARMOR_THICKNESS", 0.0f);
    base = slot_thickness + bonus;
    const float angled = base + template_thickness *
        eval(s.hit_angle_to_thickness, std::max(impact_angle_deg, 0.0f), 0.0f) *
        s.armor_angle_modifier;
    const int material = std::clamp(
        static_cast<int>(ship_attribute_or(target, modifiers, "SHIP_MATERIAL", 0.0f)), 0,
        static_cast<int>(s.armor_thickness_degradation.size()) - 1);
    final_thickness = angled * eval(s.armor_thickness_degradation[material],
                                    module_ratio(target, slot), 1.0f);
}

HitResult resolve_hit(const CombatTables& tables, ShipLoadout& target,
                      const ShipModifiers& modifiers, const Shot& shot, const Impact& impact,
                      bool crew_hit) {
    const DamageSettings& s = tables.settings;
    const ProjectileType& projectile = projectile_of(tables, shot);
    HitResult result;
    const float basic = shot_value(shot, "CANNON_BASIC_DAMAGE", 0.0f);
    // Hypothesis: the projectile's degradationCurve (metres) scales both
    // damage and penetration: canister fades out by 400 m, double shot
    // halves beyond 300-500 m, chain stops at 2-3 km.
    const float fade = eval(projectile.degradation, shot.distance_m);
    const float single = shot.single_shot ? s.single_shot_damage : 1.0f;
    const float base = basic * projectile.damage * fade * single;
    const bool canister = projectile.damage_type == kDamageCanister;
    const bool chain = projectile.damage_type == kDamageChain;
    result.penetration = shot_penetration(tables, shot) * fade;

    // Crew lost to one ball (hypothesis): splinters per ball
    // (CANNON_BALL_ARMOR_SPLINTERS_DAMAGE_FOR_CREW) grow as the side weakens
    // (SplinterDamageBySideStateCurve) and on raking hits; canister uses
    // CanisterBaseDamageCurve over the cannon's damage, fading with
    // distance. Both clamp to the projectile's crewDamageRange.
    const auto crew_loss = [&](float side_ratio) {
        float crew;
        if (canister) {
            crew = eval(s.canister_base_damage, basic, basic) / 10.0f *
                eval(s.canister_distance_degradation, shot.distance_m) *
                raking(s.canister_bow_raking, s.canister_stern_raking, impact);
        } else {
            crew = shot_value(shot, "CANNON_BALL_ARMOR_SPLINTERS_DAMAGE_FOR_CREW", 0.0f) *
                eval(s.splinter_by_side_state, side_ratio) * projectile.damage *
                raking(s.splinter_bow_raking, s.splinter_stern_raking, impact);
        }
        crew *= shot_value(shot, "CANNON_CREW_DAMAGE_MODIFIER", 1.0f) * fade;
        // crewDamageRange bounds a ball that reaches crew; a spent one kills none.
        crew = crew > 0.0f ? std::clamp(crew, projectile.crew_min, projectile.crew_max) : 0.0f;
        const float resisted = ship_attribute_or(target, modifiers, "CREW_DAMAGE_RECEIVED_DECREASE_PERCENT", 0.0f);
        return crew * std::clamp(1.0f - resisted, 0.0f, 1.0f);
    };

    if (impact.slot == "SAIL") {
        // Hypothesis: a ball tears its sail by its damage x the cannon's
        // sail modifier x the projectile's sail hole size; chain also by
        // CANNON_CHAIN_DAMAGE_DEGRADATION over km, capped at MaxChainDamage.x
        // of the sail module per hit.
        float damage = base * shot_value(shot, "CANNON_SAILS_DAMAGE_MODIFIER", 1.0f) *
            projectile.sail_visual;
        damage *= std::max(0.0f, 1.0f +
            ship_attribute_or(target, modifiers, "PERK_SAIL_DAMAGE_MODIFIER", 0.0f));
        if (chain) {
            damage *= module_curve(shot.cannon, "CANNON_CHAIN_DAMAGE_DEGRADATION",
                                   shot.distance_m / 1000.0f, 1.0f);
        }
        if (const ModuleSlot* sail = find_module(target, "SAIL")) {
            damage = std::min(damage, s.max_chain_damage_fraction * sail->base_hp);
        }
        result.penetrated = true;
        add_damage(result, target, "SAIL", damage);
        return result;
    }
    if (impact.slot == "MAST") {
        // Hypothesis: a mast section is penetrated when the shot beats the
        // ship's MAST_THICKNESS; the caller applies the damage to the hit
        // section (MAST_*_SECTION_HP), so it is only reported here.
        const float thickness = ship_or_module(target, modifiers, "MAST_THICKNESS", "SAIL", 0.0f);
        result.thickness = result.final_thickness = thickness;
        result.penetrated = result.penetration >= thickness;
        float damage = base * shot_value(shot, "CANNON_MAST_DAMAGE_MODIFIER", 1.0f);
        damage *= std::max(0.0f, 1.0f +
            ship_attribute_or(target, modifiers, "MAST_DAMAGE_MODIFIER", 0.0f));
        if (!result.penetrated) {
            damage *= eval(s.not_penetrated_damage,
                           thickness > 0.0f ? result.penetration / thickness : 1.0f, 0.0f);
        }
        if (damage > 0.0f) {
            result.damage.push_back({naval::slot_id("MAST"), damage});
        }
        return result;
    }
    if (impact.slot == "CREW") {
        // The open-deck crew zone: nothing to penetrate.
        result.penetrated = true;
        if (crew_hit) add_damage(result, target, "CREW", crew_loss(0.0f));
        return result;
    }
    if (!is_armour(impact.slot)) {
        // The hull behind no armour zone: straight to the structure.
        result.penetrated = true;
        add_damage(result, target, "INTERNAL_STRUCTURE",
                   canister ? 0.0f
                            : base * shot_value(shot, "CANNON_STRUCTURE_DAMAGE_MODIFIER", 1.0f));
        return result;
    }

    // Armour: the client's ricochet test decides penetration.
    armour_thickness(tables, target, modifiers, impact.slot, impact.impact_angle_deg,
                     result.thickness, result.final_thickness);
    const float side_ratio = module_ratio(target, impact.slot);
    result.penetrated = result.penetration >= result.final_thickness;
    if (canister) {
        // Grape goes through a side once its armour is broken
        // (CanisterPenetrationHealthBonusCurve: 1 up to 25 % HP, 0 above 30 %).
        result.penetrated = result.penetrated ||
            eval(s.canister_penetration_health_bonus, side_ratio, 0.0f) >= 0.5f;
    }
    const ModuleSlot* armour = find_module(target, impact.slot);
    const float armour_modifier = shot_value(shot, "CANNON_ARMOR_DAMAGE_MODIFIER", 1.0f) *
        module_value(armour, "DAMAGE_MULTIPLIER", 1.0f) *
        eval(s.damage_multiplier_by_side_hp, side_ratio);
    if (!result.penetrated) {
        // Hypothesis: a bounced ball still dents the armour by
        // NotPenetratedDamage(penetration / thickness).
        if (!canister) {
            add_damage(result, target, impact.slot,
                       base * armour_modifier *
                           eval(s.not_penetrated_damage,
                                result.final_thickness > 0.0f
                                    ? result.penetration / result.final_thickness
                                    : 1.0f,
                                0.0f));
        }
        return result;
    }
    if (!canister) {
        // DamageFromColor by armour class row and cannon class column.
        float color = 1.0f;
        if (!s.damage_from_color.empty()) {
            const int armour_type = std::clamp(static_cast<int>(module_value(armour, "ARMOR_TYPE", 1.0f)), 1, 10);
            const int armour_class = std::max(1, static_cast<int>(ship_attribute_or(
                target, modifiers, "ARMOR_TYPE_CLASS_" + std::to_string(armour_type), 1.0f)));
            const int row = std::min(armour_class, s.height);
            const int cannon_class = static_cast<int>(shot_value(shot, "CANNON_CLASS", 1.0f));
            const int index = std::clamp((row - 1) * s.width + cannon_class - 1, 0,
                                         static_cast<int>(s.damage_from_color.size()) - 1);
            color = s.damage_from_color[static_cast<std::size_t>(index)];
        }
        // Hypothesis: the structure behind a side takes damage as the side
        // fails (ArmorStructureDamageCurve: all of it at 0 % side HP, none
        // above 20 %); a raking ball through the bow or stern reaches it
        // regardless (Front/BackArmorOnInternalStructureImpactDotThreshold x
        // FrontBackArmorOnInternalStructureMultiplierCurve).
        float structure_share = eval(s.armor_structure_damage, side_ratio, 0.0f);
        if (is_bow_or_stern(impact.slot)) {
            const auto& dot = impact.from_bow ? s.front_armor_impact_dot : s.back_armor_impact_dot;
            structure_share = std::max(structure_share,
                                       eval(dot, impact.rake_angle_deg, 0.0f) *
                                           eval(s.front_back_structure_multiplier, side_ratio, 1.0f));
        }
        add_damage(result, target, impact.slot, base * armour_modifier * color);
        add_damage(result, target, "INTERNAL_STRUCTURE",
                   base * shot_value(shot, "CANNON_STRUCTURE_DAMAGE_MODIFIER", 1.0f) *
                       structure_share);
    }
    if (crew_hit) add_damage(result, target, "CREW", crew_loss(side_ratio));
    return result;
}

bool resolve_gun_hit(const ShipLoadout& target, const ShipModifiers& modifiers,
                     const std::vector<CurveKey>& destroy_curve, float side_ratio,
                     std::mt19937& random) {
    const float lost = std::clamp(
        ship_or_module(target, modifiers, "SHIP_CANNON_DESTROY_PROBABILITY", "STRUCTURE", 0.0f) *
            eval(destroy_curve, std::clamp(side_ratio, 0.0f, 1.0f), 1.0f),
        0.0f, 1.0f);
    return std::uniform_real_distribution<float>(0.0f, 1.0f)(random) < lost;
}

}  // namespace naval
