#include "design_data.h"

#include <cctype>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <tuple>

namespace naval {
namespace {

// Minimal DOM for the design model's .NET XmlSerializer output: elements,
// attributes, and text. No DTDs, namespaces are kept as plain prefixes.
struct XmlNode {
    std::string name;
    std::map<std::string, std::string> attributes;
    std::string text;
    std::vector<std::unique_ptr<XmlNode>> children;

    const XmlNode* child(const std::string& child_name) const {
        for (const auto& node : children) {
            if (node->name == child_name) {
                return node.get();
            }
        }
        return nullptr;
    }

    std::string attribute(const std::string& key) const {
        const auto found = attributes.find(key);
        return found == attributes.end() ? std::string() : found->second;
    }
};

std::string decode_entities(const std::string& input) {
    std::string output;
    output.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] != '&') {
            output += input[i];
            continue;
        }
        const std::size_t end = input.find(';', i);
        const std::string entity = input.substr(i + 1, end - i - 1);
        if (entity == "amp") output += '&';
        else if (entity == "lt") output += '<';
        else if (entity == "gt") output += '>';
        else if (entity == "quot") output += '"';
        else if (entity == "apos") output += '\'';
        else output += input.substr(i, end - i + 1);
        i = end;
    }
    return output;
}

class XmlParser {
public:
    explicit XmlParser(const std::string& text) : text_(text) {}

    std::unique_ptr<XmlNode> parse() {
        skip_prolog();
        return parse_element();
    }

private:
    const std::string& text_;
    std::size_t pos_ = 0;

    void skip_space() {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_]))) {
            ++pos_;
        }
    }

    void skip_prolog() {
        if (text_.compare(0, 3, "\xEF\xBB\xBF") == 0) {
            pos_ = 3;
        }
        while (true) {
            skip_space();
            if (text_.compare(pos_, 2, "<?") == 0) {
                pos_ = text_.find("?>", pos_) + 2;
            } else if (text_.compare(pos_, 4, "<!--") == 0) {
                pos_ = text_.find("-->", pos_) + 3;
            } else {
                return;
            }
        }
    }

    std::string read_name() {
        const std::size_t start = pos_;
        while (pos_ < text_.size() &&
               !std::isspace(static_cast<unsigned char>(text_[pos_])) &&
               text_[pos_] != '>' && text_[pos_] != '/' && text_[pos_] != '=') {
            ++pos_;
        }
        return text_.substr(start, pos_ - start);
    }

    std::unique_ptr<XmlNode> parse_element() {
        if (pos_ >= text_.size() || text_[pos_] != '<') {
            return nullptr;
        }
        ++pos_;
        auto node = std::make_unique<XmlNode>();
        node->name = read_name();
        while (true) {
            skip_space();
            if (text_.compare(pos_, 2, "/>") == 0) {
                pos_ += 2;
                return node;
            }
            if (text_[pos_] == '>') {
                ++pos_;
                break;
            }
            const std::string key = read_name();
            skip_space();
            ++pos_;  // '='
            skip_space();
            const char quote = text_[pos_++];
            const std::size_t end = text_.find(quote, pos_);
            node->attributes[key] = decode_entities(text_.substr(pos_, end - pos_));
            pos_ = end + 1;
        }
        while (pos_ < text_.size()) {
            if (text_.compare(pos_, 2, "</") == 0) {
                pos_ = text_.find('>', pos_) + 1;
                return node;
            }
            if (text_.compare(pos_, 4, "<!--") == 0) {
                pos_ = text_.find("-->", pos_) + 3;
                continue;
            }
            if (text_[pos_] == '<') {
                node->children.push_back(parse_element());
                continue;
            }
            const std::size_t end = text_.find('<', pos_);
            node->text += decode_entities(text_.substr(pos_, end - pos_));
            pos_ = end;
        }
        return node;
    }
};

std::unique_ptr<XmlNode> load_xml(const std::string& path, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open " + path;
        return nullptr;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    const std::string text = buffer.str();
    auto root = XmlParser(text).parse();
    if (!root) {
        error = "cannot parse " + path;
    }
    return root;
}

std::string trimmed(const std::string& value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return std::string();
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

float to_float(const std::string& value) {
    return std::strtof(trimmed(value).c_str(), nullptr);
}

// DesignDB ships on Windows and has inconsistent filename casing (for example
// Pandora Rudder -> Pandora RUDDER.xml).  Module template names are semantic,
// so resolve the one matching file case-insensitively on the Linux server.
std::string case_fold(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::string module_path(const std::string& database_dir, const std::string& name) {
    const std::filesystem::path modules =
        std::filesystem::path(database_dir) / "DesignModel" / "Modules";
    const std::filesystem::path exact = modules / (name + ".xml");
    std::error_code error;
    if (std::filesystem::is_regular_file(exact, error)) return exact.string();
    // The failed exact lookup can set error on some libstdc++ filesystems.
    // It must not suppress the independent directory scan below.
    error.clear();
    const std::string wanted = case_fold(name + ".xml");
    for (const auto& entry : std::filesystem::directory_iterator(modules, error)) {
        if (!error && entry.is_regular_file(error) &&
            case_fold(entry.path().filename().string()) == wanted) {
            return entry.path().string();
        }
    }
    return exact.string();  // Preserve the conventional missing-file error.
}

// Naval.Protocol.SlotId, the numbering ShipInstance serializes.
const std::map<std::string, std::int32_t>& slot_ids() {
    static const std::map<std::string, std::int32_t> ids = {
        {"STRUCTURE", 0}, {"POWDER", 1}, {"RUDDER", 2}, {"SAIL", 3}, {"MAST", 4},
        {"ARMOR_FRONT", 5}, {"ARMOR_LEFT", 6}, {"ARMOR_RIGHT", 7}, {"ARMOR_BACK", 8},
        {"DECK_1_LEFT", 9}, {"DECK_2_LEFT", 10}, {"DECK_3_LEFT", 11},
        {"DECK_4_LEFT", 12}, {"DECK_1_RIGHT", 13}, {"DECK_2_RIGHT", 14},
        {"DECK_3_RIGHT", 15}, {"DECK_4_RIGHT", 16}, {"DECK_FRONT", 17},
        {"DECK_2_FRONT", 18}, {"DECK_3_FRONT", 19}, {"DECK_4_FRONT", 20},
        {"DECK_BACK", 21}, {"DECK_2_BACK", 22}, {"DECK_3_BACK", 23},
        {"DECK_4_BACK", 24}, {"DECK_CENTRAL", 25}, {"OFFICER_1", 26},
        {"OFFICER_2", 27}, {"OFFICER_3", 28}, {"OFFICER_4", 29}, {"REPAIR_ARMOR", 30},
        {"REPAIR_CANNON", 31}, {"REPAIR_SAIL", 32}, {"REPAIR_CREW", 33},
        {"REPAIR_GENERIC", 34}, {"CREW_SKILL_1", 35}, {"CREW_SKILL_2", 36},
        {"CREW_SKILL_3", 37}, {"CREW_SKILL_4", 38}, {"CREW_SKILL_5", 39},
        {"CREW_SKILL_6", 40}, {"WATER_PUMP", 41}, {"CREW_1_LEFT", 42},
        {"CREW_2_LEFT", 43}, {"CREW_3_LEFT", 44}, {"CREW_4_LEFT", 45},
        {"CREW_1_RIGHT", 46}, {"CREW_2_RIGHT", 47}, {"CREW_3_RIGHT", 48},
        {"CREW_4_RIGHT", 49}, {"CREW_BACK", 50}, {"CREW_FRONT", 51}, {"CREW", 52},
        {"OPEN_WORLD", 53}, {"TOWER_ARMOR_BOTTOM", 54}, {"TOWER_ARMOR_TOP", 55},
        {"TOWER_CREW", 56}, {"DECK_1", 57}, {"DECK_2", 58}, {"DECK_3", 59},
        {"DECK_4", 60}, {"DECK_ALL", 61}, {"ARMOR_DECK", 62}, {"ARMOR_BALCONY", 63},
        {"ARMOR_ALL_SIDES", 64}, {"INTERNAL_STRUCTURE", 65}, {"NONE", 66},
        {"WATER_IN", 67}, {"WATER_OUT", 68},
    };
    return ids;
}

// Presets store hit-point modules damaged (for example De Ruyter's rudder at
// 2/209); a battle spawn starts them repaired. Other slots keep CurrentHp,
// which counts guns, crew, kit uses, or skill levels.
bool spawns_repaired(const std::string& slot_name) {
    return slot_name == "STRUCTURE" || slot_name == "RUDDER" || slot_name == "SAIL" ||
        slot_name == "ARMOR_FRONT" || slot_name == "ARMOR_LEFT" ||
        slot_name == "ARMOR_RIGHT" || slot_name == "ARMOR_BACK" ||
        slot_name == "INTERNAL_STRUCTURE" || slot_name == "WATER_PUMP" || slot_name == "POWDER";
}

std::vector<CurveKey> read_keys(const XmlNode* keys) {
    std::vector<CurveKey> curve;
    if (keys == nullptr) {
        return curve;
    }
    for (const auto& frame : keys->children) {
        const XmlNode* time = frame->child("Time");
        const XmlNode* frame_value = frame->child("Value");
        const XmlNode* in = frame->child("TangentIn");
        const XmlNode* out = frame->child("TangentOut");
        if (time && frame_value && in && out) {
            curve.push_back({to_float(time->text), to_float(frame_value->text),
                             to_float(in->text), to_float(out->text)});
        }
    }
    return curve;
}

// <Attributes><Pair><Key/><Value xsi:type=... Action IsLocal IsPermanent
// IsNegative>[<EffectCurve/>]<Value/></Value></Pair>, as in module templates
// and GlobalVariables.xml.
AttributeMap read_attributes(const XmlNode* attributes) {
    AttributeMap map;
    if (attributes == nullptr) {
        return map;
    }
    for (const auto& pair : attributes->children) {
        const XmlNode* key = pair->child("Key");
        const XmlNode* value = pair->child("Value");
        if (key == nullptr || value == nullptr) {
            continue;
        }
        AttributeDef def;
        def.relative = value->attribute("Action") == "Relative";
        def.local = value->attribute("IsLocal") == "true";
        def.permanent = value->attribute("IsPermanent") == "true";
        def.negative = value->attribute("IsNegative") == "true";
        def.effect_curve = read_keys(value->child("EffectCurve"));
        const std::string type = value->attribute("xsi:type");
        if (type == "CurveAttribute") {
            def.is_curve = true;
            // The curve node itself holds the key frames (<Value><Time/>...).
            def.curve = read_keys(value);
        } else if (type == "StringAttribute") {
            continue;
        } else if (const XmlNode* number = value->child("Value")) {
            const std::string text = trimmed(number->text);
            def.value = text == "true" ? 1.0f : text == "false" ? 0.0f : to_float(text);
        }
        map[trimmed(key->text)] = std::move(def);
    }
    return map;
}

// One module template: its full attribute map plus quick float/curve views.
struct ModuleTemplate {
    std::string type;
    std::shared_ptr<AttributeMap> attributes;
    std::map<std::string, float> floats;
    std::map<std::string, std::vector<CurveKey>> curves;
    std::map<std::string, std::string> strings;
};

bool parse_module(
    const std::string& database_dir, const std::string& name,
    ModuleTemplate& module, std::string& error) {
    const auto root = load_xml(module_path(database_dir, name), error);
    if (!root) {
        return false;
    }
    module.type = root->attribute("Type");
    module.attributes = std::make_shared<AttributeMap>(read_attributes(root->child("Attributes")));
    if (const XmlNode* attributes = root->child("Attributes")) {
        for (const auto& pair : attributes->children) {
            const XmlNode* key = pair->child("Key");
            const XmlNode* value = pair->child("Value");
            if (key != nullptr && value != nullptr &&
                value->attribute("xsi:type") == "StringAttribute") {
                const XmlNode* text = value->child("Value");
                module.strings[trimmed(key->text)] = text != nullptr ? trimmed(text->text) : "";
            }
        }
    }
    for (const auto& [attribute, def] : *module.attributes) {
        if (def.is_curve) {
            module.curves[attribute] = def.curve;
        } else {
            module.floats[attribute] = def.value;
        }
    }
    return true;
}

// A module template by Database directory and name, parsed once: admitting
// a captain or replacing a ship (on the battle thread) read and parsed every
// module's XML from disk again. Templates do not change while a server
// runs, and their attribute maps are never written after parsing, so ships
// share them. A template that fails to load is not kept (tried again).
std::shared_ptr<const ModuleTemplate> load_module(
    const std::string& database_dir, const std::string& name, std::string& error) {
    static std::mutex mutex;
    static std::map<std::pair<std::string, std::string>, std::shared_ptr<const ModuleTemplate>> parsed;
    auto key = std::make_pair(database_dir, name);
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto found = parsed.find(key);
        if (found != parsed.end()) return found->second;
    }
    auto module = std::make_shared<ModuleTemplate>();
    if (!parse_module(database_dir, name, *module, error)) return nullptr;
    const std::lock_guard<std::mutex> lock(mutex);
    return parsed.emplace(std::move(key), std::move(module)).first->second;
}

void load_dynamic_slot_probabilities(const std::string& database_dir, ShipLoadout& loadout) {
    // DynamicShip is a per-hull save format, not a slot-type table.  Missing
    // snapshots deliberately leave the values unknown rather than copying a
    // different hull's chance.
    std::string ignored;
    const auto dynamic = load_xml(database_dir + "/Ships/" + loadout.visual_name + ".xml", ignored);
    if (!dynamic) return;
    const XmlNode* slots = dynamic->child("slots");
    if (slots == nullptr) return;
    for (const auto& node : slots->children) {
        const XmlNode* slot_type = node->child("slotType");
        const XmlNode* hit = node->child("hitProbability");
        const XmlNode* crew_hit = node->child("crewHitProbablity");
        if (slot_type == nullptr) continue;
        for (ModuleSlot& module : loadout.modules) {
            if (module.slot_name != trimmed(slot_type->text)) continue;
            if (hit != nullptr) module.hit_probability = std::clamp(to_float(hit->text), 0.0f, 1.0f);
            if (crew_hit != nullptr) {
                module.crew_hit_probability = std::clamp(to_float(crew_hit->text), 0.0f, 1.0f);
            }
            break;
        }
    }
}

}  // namespace

bool replace_module_template(const std::string& database_dir, ModuleSlot& slot,
                             const std::string& template_name, std::string& error) {
    const auto loaded = load_module(database_dir, template_name, error);
    if (!loaded) {
        return false;
    }
    const ModuleTemplate& module = *loaded;
    const float current_hp = slot.current_hp;
    slot.template_name = template_name;
    slot.attributes = module.attributes;
    slot.module_type = module.type;
    const auto module_float = [&](const char* attribute) {
        const auto found = module.floats.find(attribute);
        return found == module.floats.end() ? 0.0f : found->second;
    };
    slot.base_hp = module_float("MODULE_BASE_HP");
    // A deck module's CurrentHp is its standing barrels (one side of a
    // battery), not a ratio of the cannon template's generic BaseHp.
    slot.current_hp = current_hp;
    slot.cannon_reload_seconds = module_float("CANNON_RELOAD_TIME");
    slot.cannon_basic_damage = module_float("CANNON_BASIC_DAMAGE");
    slot.cannon_firepower = module_float("CANNON_FIREPOWER");
    slot.cannon_forward_fly_time = module_float("CANNON_FORWARD_FLY_TIME");
    slot.cannon_forward_firepower_loss = module_float("CANNON_FORWARD_FIREPOWER_LOSS");
    slot.cannon_gravity_multiplier = module_float("CANNON_GRAVITY_MULTIPLIER");
    slot.cannon_dispersion_per100m = module_float("CANNON_DISPERSION_PER100M");
    slot.cannon_dispersion_vertical_per100m = module_float("CANNON_DISPERSION_VERTICAL_PER100M");
    slot.cannon_dispersion_pitching_modifier = module_float("CANNON_DISPERSION_SHIP_PITCHING_MODIFIER");
    slot.cannon_bullets_per_shot = static_cast<int>(module_float("CANNON_BULLETS_PER_SHOT"));
    slot.cannon_type = static_cast<int>(module_float("CANNON_TYPE"));
    slot.bullet_types.clear();
    static const char* const kBulletTypeNames[] = {"Ball", "Chain", "Double", "Canister",
                                                    "DoubleCharge", "MortarBase", "MortarExplosion"};
    for (int index = 1; index <= 6; ++index) {
        const auto found = module.strings.find("CANNON_BULLET_TYPE_" + std::to_string(index));
        if (found == module.strings.end()) continue;
        for (int type = 0; type < 7; ++type) {
            if (found->second == kBulletTypeNames[type]) slot.bullet_types.push_back(type);
        }
    }
    slot.cannon_dispersion_speed_curve.clear();
    if (const auto found = module.curves.find("CANNON_DISPERSION_SHIP_SPEED_MODIFIER");
        found != module.curves.end()) {
        slot.cannon_dispersion_speed_curve = found->second;
    }
    return true;
}

bool load_ship_loadout(
    const std::string& database_dir, const std::string& preset_name,
    ShipLoadout& loadout, std::string& error) {
    const auto preset = load_xml(
        database_dir + "/DesignModel/Presets/" + preset_name + ".xml", error);
    if (!preset) {
        return false;
    }
    loadout = ShipLoadout{};
    loadout.preset_name = preset_name;
    loadout.ship_template = preset->attribute("Template");

    const auto ship = load_xml(
        database_dir + "/DesignModel/Ships/" + loadout.ship_template + ".xml", error);
    if (!ship) {
        return false;
    }
    // Variants such as BasicCutter reuse their base template's model.
    loadout.visual_name = ship->attribute("BaseTemplate").empty()
        ? ship->attribute("Name")
        : ship->attribute("BaseTemplate");

    const XmlNode* modules = preset->child("Modules");
    if (modules == nullptr) {
        error = "preset has no Modules: " + preset_name;
        return false;
    }
    std::map<std::string, float> ship_attributes;
    std::vector<CurveKey> sail_acceleration_curve;
    for (const auto& pair : modules->children) {
        const XmlNode* key = pair->child("Key");
        const XmlNode* value = pair->child("Value");
        if (key == nullptr || value == nullptr || value->attribute("Template").empty()) {
            continue;
        }
        const std::string slot_name = trimmed(key->text);
        const auto slot = slot_ids().find(slot_name);
        if (slot == slot_ids().end()) {
            error = "unknown slot " + slot_name + " in " + preset_name;
            return false;
        }
        const std::string template_name = value->attribute("Template");
        const auto loaded = load_module(database_dir, template_name, error);
        if (!loaded) {
            return false;
        }
        const ModuleTemplate& module = *loaded;
        ModuleSlot entry;
        entry.slot_id = slot->second;
        entry.slot_name = slot_name;
        entry.template_name = template_name;
        entry.attributes = module.attributes;
        entry.module_type = module.type;
        const auto base_hp = module.floats.find("MODULE_BASE_HP");
        entry.base_hp = base_hp == module.floats.end() ? 0.0f : base_hp->second;
        entry.current_hp = to_float(value->attribute("CurrentHp"));
        auto module_float = [&](const char* attribute) {
            const auto found = module.floats.find(attribute);
            return found == module.floats.end() ? 0.0f : found->second;
        };
        entry.cannon_reload_seconds = module_float("CANNON_RELOAD_TIME");
        entry.cannon_basic_damage = module_float("CANNON_BASIC_DAMAGE");
        entry.cannon_firepower = module_float("CANNON_FIREPOWER");
        entry.cannon_forward_fly_time = module_float("CANNON_FORWARD_FLY_TIME");
        entry.cannon_forward_firepower_loss =
            module_float("CANNON_FORWARD_FIREPOWER_LOSS");
        entry.cannon_gravity_multiplier =
            module_float("CANNON_GRAVITY_MULTIPLIER");
        entry.cannon_dispersion_per100m = module_float("CANNON_DISPERSION_PER100M");
        entry.cannon_dispersion_vertical_per100m =
            module_float("CANNON_DISPERSION_VERTICAL_PER100M");
        entry.cannon_dispersion_pitching_modifier =
            module_float("CANNON_DISPERSION_SHIP_PITCHING_MODIFIER");
        entry.cannon_bullets_per_shot =
            static_cast<int>(module_float("CANNON_BULLETS_PER_SHOT"));
        entry.cannon_type = static_cast<int>(module_float("CANNON_TYPE"));
        // WeaponManager.GetBulletTypeFromAttribute: Enum.Parse(BulletType).
        static const char* const kBulletTypeNames[] = {"Ball", "Chain", "Double", "Canister",
                                                       "DoubleCharge", "MortarBase",
                                                       "MortarExplosion"};
        for (int index = 1; index <= 6; ++index) {
            const auto found = module.strings.find("CANNON_BULLET_TYPE_" + std::to_string(index));
            if (found == module.strings.end()) continue;
            for (int type = 0; type < 7; ++type) {
                if (found->second == kBulletTypeNames[type]) entry.bullet_types.push_back(type);
            }
        }
        const auto speed_curve = module.curves.find("CANNON_DISPERSION_SHIP_SPEED_MODIFIER");
        if (speed_curve != module.curves.end()) {
            entry.cannon_dispersion_speed_curve = speed_curve->second;
        }
        if (slot_name == "STRUCTURE") {
            // The hull module names the prefab the client actually loads:
            // .../Universal<visual>.prefab (some paths repeat "Universal").
            const auto prefab = module.strings.find("MODULE_PREFAB_PATH");
            if (prefab != module.strings.end()) {
                std::string visual = prefab->second.substr(prefab->second.find_last_of('/') + 1);
                if (visual.size() > 7 && visual.compare(visual.size() - 7, 7, ".prefab") == 0) {
                    visual.resize(visual.size() - 7);
                }
                while (visual.rfind("Universal", 0) == 0) {
                    visual.erase(0, 9);
                }
                loadout.hull_prefab_visual = visual;
            }
        }
        if (spawns_repaired(slot_name) && entry.base_hp > 0.0f) {
            entry.current_hp = entry.base_hp;
        }
        loadout.modules.push_back(entry);

        // Ship-level movement characteristics are module sums (all Absolute).
        for (const char* attribute :
             {"SHIP_MAX_SPEED", "SHIP_ACCELERATION", "SHIP_DEACCELERATION_MULTIPLIER",
              "SHIP_TURNING_SPEED", "SHIP_TURNING_ACCELERATION_TIME",
              "SHIP_RUDDER_RETURN_TO_NEUTRAL_ACC_MODIFIER",
              "SHIP_RUDDER_FLIP_TO_OPPOSITE_SIDE_ACC_MODIFIER",
              "FIREZONE_HORIZONTAL_WIDTH", "FIREZONE_MAX_HORIZONTAL_ANGLE",
              "FIREZONE_DISPERSION_MODIFIER_PER_DEGREE", "RHEA_TURN_SPEED",
              "SPANKER_TURN_SPEED", "SHIP_TURNING_SPEED_RHEAS",
              "SHIP_TURNING_ACCELERATION_TIME_RHEAS", "RUDDER_HALFTURN_TIME",
              "SAIL_RISING_SPEED", "SAIL_DECREASING_SPEED", "SHIP_MAX_ROLL_ANGLE",
              "SHIP_STAYSAILS_DRIFT", "SHIP_SPEED_YARD_POWER_MODIFIER",
              "SHIP_PHYSICS_USE_NEW_INERTIA", "SHIP_PHYSICS_ACC_EXTRA_FORCE_KNOTS",
              "SHIP_PHYSICS_ACC_EXTRA_FORCE_B_KNOTS", "SHIP_PHYSICS_DEC_EXTRA_FORCE_KNOTS",
              "SHIP_PHYSICS_DEC_EXTRA_FORCE_B_KNOTS", "SHIP_PHYSICS_ACC_COEF",
              "SHIP_PHYSICS_DEC_COEF"}) {
            const auto found = module.floats.find(attribute);
            if (found != module.floats.end()) {
                ship_attributes[attribute] += found->second;
            }
        }
        if (slot_name == "SAIL") {
            const auto curve = module.curves.find("SAIL_ACCELERATION_CURVE");
            if (curve != module.curves.end()) {
                sail_acceleration_curve = curve->second;
            }
        }
    }

    load_dynamic_slot_probabilities(database_dir, loadout);

    loadout.motion = ship_stats_from_attributes(
        ship_attributes["SHIP_MAX_SPEED"], ship_attributes["SHIP_ACCELERATION"],
        ship_attributes["SHIP_DEACCELERATION_MULTIPLIER"],
        ship_attributes["SHIP_TURNING_SPEED"], ship_attributes["SHIP_TURNING_ACCELERATION_TIME"],
        ship_attributes["SHIP_RUDDER_RETURN_TO_NEUTRAL_ACC_MODIFIER"],
        ship_attributes["SHIP_RUDDER_FLIP_TO_OPPOSITE_SIDE_ACC_MODIFIER"],
        sail_acceleration_curve);

    // ServerShip.Init reads handling curves from the SAIL and STRUCTURE
    // modules directly. Preserve them beside the legacy scalar model so the
    // isolated NOSTALGIA profile can evaluate the same hull data.
    const auto local_curve = [&](const char* slot_name, const char* attribute) {
        for (const ModuleSlot& module : loadout.modules) {
            if (module.slot_name != slot_name || !module.attributes) continue;
            const auto found = module.attributes->find(attribute);
            if (found != module.attributes->end() && found->second.is_curve) {
                return found->second.curve;
            }
        }
        return std::vector<CurveKey>{};
    };
    loadout.motion.physics_acc_coef_curve =
        local_curve("STRUCTURE", "SHIP_PHYSICS_ACC_COEF_CURVE");
    loadout.motion.physics_dec_coef_curve =
        local_curve("STRUCTURE", "SHIP_PHYSICS_DEC_COEF_CURVE");
    loadout.motion.turning_curve = local_curve("STRUCTURE", "SHIP_TURNING_CURVE");
    loadout.motion.turning_speed_influence_curve =
        local_curve("STRUCTURE", "SHIP_TURNING_SPEED_INFLUENCE_CURVE");
    loadout.motion.turning_speed_influence_effect_curve =
        local_curve("STRUCTURE", "SHIP_TURNING_SPEED_INFLUENCE_EFFECT_CURVE");
    loadout.motion.rolling_curve = local_curve("STRUCTURE", "SHIP_ROLLING_CURVE");
    loadout.motion.use_new_inertia = ship_attributes["SHIP_PHYSICS_USE_NEW_INERTIA"] > 0.001f;
    constexpr float knot_to_mps = 0.62f;
    loadout.motion.physics_acc_extra_force_mps =
        ship_attributes["SHIP_PHYSICS_ACC_EXTRA_FORCE_KNOTS"] * knot_to_mps;
    loadout.motion.physics_acc_extra_force_b_mps =
        ship_attributes["SHIP_PHYSICS_ACC_EXTRA_FORCE_B_KNOTS"] * knot_to_mps;
    loadout.motion.physics_dec_extra_force_mps =
        ship_attributes["SHIP_PHYSICS_DEC_EXTRA_FORCE_KNOTS"] * knot_to_mps;
    loadout.motion.physics_dec_extra_force_b_mps =
        ship_attributes["SHIP_PHYSICS_DEC_EXTRA_FORCE_B_KNOTS"] * knot_to_mps;
    loadout.motion.physics_acc_coef = ship_attributes["SHIP_PHYSICS_ACC_COEF"];
    loadout.motion.physics_dec_coef = ship_attributes["SHIP_PHYSICS_DEC_COEF"];
    loadout.motion.turning_speed_rheas_deg = ship_attributes["SHIP_TURNING_SPEED_RHEAS"];
    loadout.motion.turning_acceleration_rheas =
        ship_attributes["SHIP_TURNING_ACCELERATION_TIME_RHEAS"];
    loadout.motion.rudder_half_turn_time = ship_attributes["RUDDER_HALFTURN_TIME"];
    if (loadout.motion.rudder_half_turn_time <= 0.0001f) {
        loadout.motion.rudder_half_turn_time = 1.0f;
    }
    loadout.motion.sail_rising_speed = ship_attributes["SAIL_RISING_SPEED"];
    loadout.motion.sail_decreasing_speed = ship_attributes["SAIL_DECREASING_SPEED"];
    loadout.motion.max_roll_angle = ship_attributes["SHIP_MAX_ROLL_ANGLE"];
    loadout.motion.staysails_drift = ship_attributes["SHIP_STAYSAILS_DRIFT"];
    loadout.motion.speed_yard_power_modifier =
        ship_attributes["SHIP_SPEED_YARD_POWER_MODIFIER"];
    if (loadout.motion.speed_yard_power_modifier == 0.0f) {
        loadout.motion.speed_yard_power_modifier = 1.0f;
    }

    loadout.rhea_turn_speed = ship_attributes["RHEA_TURN_SPEED"];
    loadout.spanker_turn_speed = ship_attributes["SPANKER_TURN_SPEED"];
    loadout.fire_zone.horizontal_width = ship_attributes["FIREZONE_HORIZONTAL_WIDTH"];
    loadout.fire_zone.max_horizontal_angle = ship_attributes["FIREZONE_MAX_HORIZONTAL_ANGLE"];
    loadout.fire_zone.dispersion_per_degree =
        ship_attributes["FIREZONE_DISPERSION_MODIFIER_PER_DEGREE"];

    return true;
}

std::string universal_prefab_path(const ShipLoadout& loadout) {
    return "Assets/Resources/Common/Prefabs/Ships/Universal" + loadout.visual_name + ".prefab";
}

bool load_ship_model(
    const std::string& ship_dir, const std::string& visual_name,
    ShipModel& layout, std::string& error) {
    const std::string path = ship_dir + "/" + visual_name + ".ship";
    std::ifstream input(path);
    if (!input) {
        error = path + " is missing; run tools/prepare.py";
        return false;
    }
    layout = ShipModel{};
    std::vector<std::size_t> declared_cannons;
    std::size_t aims = 0;
    std::string line;
    int line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        std::istringstream fields(line);
        std::string record;
        if (!(fields >> record)) {
            continue;
        }
        bool parsed = true;
        if (record == "visual") {
            parsed = static_cast<bool>(fields >> layout.visual_name);
        } else if (record == "size") {
            parsed = static_cast<bool>(fields >> layout.size_x >> layout.size_y >>
                                       layout.size_z >> layout.water_line_offset);
        } else if (record == "hull") {
            parsed = static_cast<bool>(fields >> layout.hull_length >> layout.hull_width >>
                                       layout.hull_height >> layout.surface_hull_height >>
                                       layout.ship_size_x >> layout.ship_size_y) &&
                layout.ship_size_x > 0.0f && layout.ship_size_y > 0.0f;
            layout.sized = parsed;
        } else if (record == "mast") {
            std::size_t index = 0;
            SailMast mast;
            int use_dir = 0;
            int spanker = 0;
            parsed = static_cast<bool>(fields >> index >> mast.type >> mast.control >>
                                       mast.max_angle >> mast.weight >> mast.torque_weight >>
                                       mast.curve_type >> use_dir >> spanker) &&
                index == layout.masts.size();
            mast.use_ship_dir_curve = use_dir != 0;
            mast.spanker_torque = spanker != 0;
            layout.masts.push_back(std::move(mast));
        } else if (record == "curve") {
            std::size_t index = 0;
            std::string name;
            std::size_t count = 0;
            parsed = static_cast<bool>(fields >> index >> name >> count) &&
                index < layout.masts.size();
            std::vector<CurveKey> keys(parsed ? count : 0);
            for (auto& key : keys) {
                parsed = parsed && static_cast<bool>(fields >> key.time >> key.value >>
                                                     key.in_tangent >> key.out_tangent);
            }
            if (parsed) {
                SailMast& mast = layout.masts[index];
                if (name == "SailWindCurve") mast.wind_curve = std::move(keys);
                else if (name == "SailToShipDirCurve") mast.ship_dir_curve = std::move(keys);
                else if (name == "TorqueWindCurve") mast.torque_curve = std::move(keys);
                else if (name == "AutoSkipperForwardForceWindCurve") mast.auto_force_curve = std::move(keys);
                else if (name == "AutoSkipperOptimalSailAngleWindCurveHalf0") mast.auto_angle_half0 = std::move(keys);
                else if (name == "AutoSkipperOptimalSailAngleWindCurveHalf1") mast.auto_angle_half1 = std::move(keys);
            }
        } else if (record == "sailstate") {
            std::size_t mast_index = 0;
            std::size_t sail_index = 0;
            MastSail sail;
            int rotatable = 0;
            parsed = static_cast<bool>(fields >> mast_index >> sail_index >>
                                       sail.rising_threshold >> rotatable) &&
                mast_index < layout.masts.size();
            if (parsed) {
                auto& sails = layout.masts[mast_index].sails;
                if (sail_index >= sails.size()) sails.resize(sail_index + 1);
                sail.rotatable = rotatable != 0;
                sails[sail_index] = sail;
            }
        } else if (record == "sail") {
            SailRef sail;
            parsed = static_cast<bool>(fields >> sail.mast >> sail.sail >> sail.collider >>
                                       sail.centre[0] >> sail.centre[1] >> sail.centre[2]);
            if (parsed) layout.sails.push_back(std::move(sail));
        } else if (record == "section") {
            MastSectionRef section;
            parsed = static_cast<bool>(fields >> section.mast >> section.section >>
                                       section.hp_attribute >> section.collider >>
                                       section.centre[0] >> section.centre[1] >> section.centre[2]);
            if (parsed) layout.sections.push_back(std::move(section));
        } else if (record == "box") {
            ColliderBox box;
            parsed = static_cast<bool>(fields >> box.name >> box.layer >> box.parent);
            for (auto& value : box.centre) parsed = parsed && static_cast<bool>(fields >> value);
            for (auto& axis : box.axes) {
                for (auto& value : axis) parsed = parsed && static_cast<bool>(fields >> value);
            }
            if (parsed) layout.boxes.push_back(std::move(box));
        } else if (record == "mesh") {
            ColliderMesh mesh;
            std::size_t triangles = 0;
            parsed = static_cast<bool>(fields >> mesh.name >> mesh.layer >> mesh.parent >>
                                       triangles);
            mesh.triangles.reserve(triangles);
            if (parsed) layout.meshes.push_back(std::move(mesh));
        } else if (record == "tri") {
            std::array<float, 9> triangle{};
            parsed = !layout.meshes.empty();
            for (auto& value : triangle) parsed = parsed && static_cast<bool>(fields >> value);
            if (parsed) layout.meshes.back().triangles.push_back(triangle);
        } else if (record == "wave") {
            parsed = static_cast<bool>(fields >> layout.roll_speed >> layout.pitch_speed >>
                                       layout.height_speed >> layout.ascending_acceleration >>
                                       layout.descending_acceleration);
        } else if (record == "deck") {
            std::size_t index = 0;
            int side = 0;
            DeckLayoutDeck deck;
            std::size_t cannons = 0;
            parsed = static_cast<bool>(fields >> index >> side >> deck.slot_name >> cannons) &&
                index == layout.decks.size() && side >= 0 && side <= 4;
            deck.side = static_cast<std::uint8_t>(side);
            layout.decks.push_back(std::move(deck));
            declared_cannons.push_back(cannons);
        } else if (record == "aim") {
            std::size_t deck = 0;
            parsed = static_cast<bool>(fields >> deck) && deck < layout.decks.size() &&
                static_cast<bool>(fields >> layout.decks[deck].aim_x >>
                                  layout.decks[deck].aim_y >> layout.decks[deck].aim_z);
            if (parsed) {
                ++aims;
            }
        } else if (record == "cannon") {
            std::size_t deck = 0;
            std::size_t index = 0;
            CannonLocator cannon{};
            parsed = static_cast<bool>(fields >> deck >> index >> cannon.x >> cannon.y >>
                                       cannon.z >> cannon.qx >> cannon.qy >> cannon.qz >> cannon.qw) &&
                deck < layout.decks.size() && index == layout.decks[deck].cannons.size();
            if (parsed) {
                layout.decks[deck].cannons.push_back(cannon);
            }
        }
        if (!parsed) {
            error = path + ":" + std::to_string(line_number) + ": malformed record";
            return false;
        }
    }
    if (layout.visual_name != visual_name || layout.decks.empty() || !layout.sized) {
        error = path + " does not describe a sized, armed " + visual_name + " hull";
        return false;
    }
    if (aims != layout.decks.size()) {
        error = path + " lacks deck aim records; re-run tools/prepare.py";
        return false;
    }
    // Destruction ids: Section_<mast>_<n> ordered by mast number, then n
    // (DestructionSettings.SortSections); the section above shares the mast
    // number with the next n.
    const auto section_key = [](const std::string& name, int& mast, int& level) {
        return std::sscanf(name.c_str(), "Section_%d_%d", &mast, &level) == 2;
    };
    std::vector<std::pair<std::pair<int, int>, std::size_t>> order;
    for (std::size_t index = 0; index < layout.sections.size(); ++index) {
        int mast = 0, level = 0;
        if (section_key(layout.sections[index].collider, mast, level)) {
            order.push_back({{mast, level}, index});
        }
    }
    std::sort(order.begin(), order.end());
    for (std::size_t id = 0; id < order.size(); ++id) {
        layout.sections[order[id].second].destruction_id = static_cast<int>(id);
        if (id + 1 < order.size() && order[id + 1].first.first == order[id].first.first) {
            layout.sections[order[id].second].above = static_cast<int>(order[id + 1].second);
        }
    }
    // StructureSideCannonIndex counts cannons per side across decks in
    // DeckStructure order (WeaponManager.InitWeaponManager).
    int side_counts[5] = {};
    for (std::size_t index = 0; index < layout.decks.size(); ++index) {
        auto& deck = layout.decks[index];
        if (deck.cannons.size() != declared_cannons[index]) {
            error = path + ": deck " + std::to_string(index) + " cannon count mismatch";
            return false;
        }
        for (auto& cannon : deck.cannons) {
            cannon.side_index = side_counts[deck.side]++;
        }
    }
    return true;
}

bool load_global_variables(const std::string& database_dir, AttributeMap& globals,
                           std::string& error) {
    const auto root = load_xml(database_dir + "/DesignModel/GlobalVariables.xml", error);
    if (!root) {
        return false;
    }
    globals = read_attributes(root->child("Attributes"));
    return true;
}

std::int32_t slot_id(const std::string& slot_name) {
    const auto found = slot_ids().find(slot_name);
    return found == slot_ids().end() ? -1 : found->second;
}

WavePitchingStats wave_pitching_stats(const ShipModel& model) {
    return wave_pitching_stats(model.ship_size_x, model.ship_size_y, 0.0f, model.roll_speed,
                               model.pitch_speed, model.height_speed,
                               model.ascending_acceleration, model.descending_acceleration);
}

bool load_loadout_model(const std::string& ship_dir, ShipLoadout& loadout, ShipModel& model,
                        std::string& error) {
    if (load_ship_model(ship_dir, loadout.visual_name, model, error)) {
        return true;
    }
    std::string hull_error;
    if (loadout.hull_prefab_visual.empty() || loadout.hull_prefab_visual == loadout.visual_name ||
        !load_ship_model(ship_dir, loadout.hull_prefab_visual, model, hull_error)) {
        return false;
    }
    loadout.visual_name = loadout.hull_prefab_visual;
    error.clear();
    return true;
}

bool load_preset_ship(const std::string& database_dir, const std::string& ship_dir,
                      const std::string& preset, ShipLoadout& loadout, ShipModel& model,
                      std::string& error) {
    struct Parsed {
        ShipLoadout loadout;
        ShipModel model;
    };
    static std::mutex mutex;
    static std::map<std::tuple<std::string, std::string, std::string>, std::shared_ptr<const Parsed>> parsed;
    auto key = std::make_tuple(database_dir, ship_dir, preset);
    std::shared_ptr<const Parsed> found;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto at = parsed.find(key);
        if (at != parsed.end()) found = at->second;
    }
    if (!found) {
        auto ship = std::make_shared<Parsed>();
        if (!load_ship_loadout(database_dir, preset, ship->loadout, error) ||
            !load_loadout_model(ship_dir, ship->loadout, ship->model, error)) {
            return false;
        }
        const std::lock_guard<std::mutex> lock(mutex);
        found = parsed.emplace(std::move(key), std::move(ship)).first->second;
    }
    loadout = found->loadout;
    model = found->model;
    return true;
}

std::vector<std::string> spawnable_presets(
    const std::string& database_dir, const std::string& ship_dir) {
    std::vector<std::string> presets;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator(
             database_dir + "/DesignModel/Presets", ignored)) {
        if (entry.path().extension() != ".xml") {
            continue;
        }
        const std::string preset = entry.path().stem().string();
        ShipLoadout loadout;
        ShipModel model;
        std::string error;
        if (load_ship_loadout(database_dir, preset, loadout, error) &&
            load_loadout_model(ship_dir, loadout, model, error)) {
            presets.push_back(preset);
        }
    }
    std::sort(presets.begin(), presets.end());
    return presets;
}

double Muzzles::altitude(const std::string& visual, std::size_t deck, const DeckLayoutDeck& layout, const std::string& cannon) const {
    double highest = 0.0;
    std::string models;
    if (const auto at = decks.find({visual, deck}); at != decks.end()) {
        highest = at->second.altitude;
        models = at->second.models;
    } else {
        for (const auto& gun : layout.cannons) highest = std::max<double>(highest, gun.y);
    }
    for (std::size_t n = 0; n < layout.cannons.size() && n < models.size(); ++n) {
        const auto model = guns.find({models[n], cannon});
        if (model == guns.end()) continue;
        // The model's muzzle, turned with the gun's locator: only its height.
        const auto& gun = layout.cannons[n];
        const auto& [x, y, z] = model->second;
        const double up = 2.0 * (gun.qx * gun.qy + gun.qw * gun.qz) * x + (1.0 - 2.0 * (gun.qx * gun.qx + gun.qz * gun.qz)) * y +
                          2.0 * (gun.qy * gun.qz - gun.qw * gun.qx) * z;
        highest = std::max(highest, gun.y + up);
    }
    return highest;
}

std::shared_ptr<const Muzzles> load_muzzles(const std::string& combat_dir, std::string& error) {
    static std::mutex mutex;
    static std::map<std::string, std::shared_ptr<const Muzzles>> read;
    const std::lock_guard<std::mutex> lock(mutex);
    if (const auto at = read.find(combat_dir); at != read.end()) return at->second;
    const std::string path = combat_dir + "/muzzles.txt";
    std::ifstream file(path);
    if (!file) {
        error = "cannot open " + path + " (tools/extract/extract_muzzles.py)";
        return nullptr;
    }
    auto muzzles = std::make_shared<Muzzles>();
    std::string line;
    for (int number = 1; std::getline(file, line); ++number) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream fields(line);
        std::string record;
        if (!(fields >> record)) continue;
        bool parsed = false;
        if (record == "deck") {
            std::string visual;
            std::size_t deck = 0;
            Muzzles::Deck value;
            parsed = static_cast<bool>(fields >> visual >> deck >> value.altitude >> value.models);
            if (parsed) muzzles->decks[{visual, deck}] = std::move(value);
        } else if (record == "gun") {
            char model = 0;
            std::array<float, 3> at{};
            std::string cannon;
            parsed = static_cast<bool>(fields >> model >> at[0] >> at[1] >> at[2] >> std::ws) && std::getline(fields, cannon) && !cannon.empty();
            if (parsed) muzzles->guns[{model, cannon}] = at;
        }
        if (!parsed) {
            error = path + ":" + std::to_string(number) + ": bad record '" + line + "'";
            return nullptr;
        }
    }
    if (muzzles->decks.empty() || muzzles->guns.empty()) {
        error = path + ": no decks or no guns";
        return nullptr;
    }
    read[combat_dir] = muzzles;
    return muzzles;
}

}  // namespace naval
