#include "nostalgia_table.h"

#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <sstream>

namespace naval {
namespace {

constexpr const char* kFormat = "nostalgia-sailing\t1";

using FloatField = float ShipStats::*;
using CurveField = std::vector<CurveKey> ShipStats::*;
using MastCurve = std::vector<CurveKey> SailMast::*;

const std::vector<std::pair<const char*, FloatField>>& float_fields() {
    static const std::vector<std::pair<const char*, FloatField>> fields = {
        {"max_speed_mps", &ShipStats::max_speed_mps},
        {"acceleration", &ShipStats::acceleration},
        {"deceleration_multiplier", &ShipStats::deceleration_multiplier},
        {"turning_speed_deg", &ShipStats::turning_speed_deg},
        {"rudder_time", &ShipStats::rudder_time},
        {"rudder_return_modifier", &ShipStats::rudder_return_modifier},
        {"rudder_flip_modifier", &ShipStats::rudder_flip_modifier},
        {"physics_acc_extra_force_mps", &ShipStats::physics_acc_extra_force_mps},
        {"physics_acc_extra_force_b_mps", &ShipStats::physics_acc_extra_force_b_mps},
        {"physics_dec_extra_force_mps", &ShipStats::physics_dec_extra_force_mps},
        {"physics_dec_extra_force_b_mps", &ShipStats::physics_dec_extra_force_b_mps},
        {"physics_acc_coef", &ShipStats::physics_acc_coef},
        {"physics_dec_coef", &ShipStats::physics_dec_coef},
        {"turning_speed_rheas_deg", &ShipStats::turning_speed_rheas_deg},
        {"turning_acceleration_rheas", &ShipStats::turning_acceleration_rheas},
        {"rudder_half_turn_time", &ShipStats::rudder_half_turn_time},
        {"sail_rising_speed", &ShipStats::sail_rising_speed},
        {"sail_decreasing_speed", &ShipStats::sail_decreasing_speed},
        {"max_roll_angle", &ShipStats::max_roll_angle},
        {"staysails_drift", &ShipStats::staysails_drift},
        {"speed_yard_power_modifier", &ShipStats::speed_yard_power_modifier},
    };
    return fields;
}

const std::vector<std::pair<const char*, CurveField>>& curve_fields() {
    static const std::vector<std::pair<const char*, CurveField>> fields = {
        {"sail_acceleration_curve", &ShipStats::sail_acceleration_curve},
        {"physics_acc_coef_curve", &ShipStats::physics_acc_coef_curve},
        {"physics_dec_coef_curve", &ShipStats::physics_dec_coef_curve},
        {"turning_curve", &ShipStats::turning_curve},
        {"turning_speed_influence_curve", &ShipStats::turning_speed_influence_curve},
        {"turning_speed_influence_effect_curve", &ShipStats::turning_speed_influence_effect_curve},
        {"rolling_curve", &ShipStats::rolling_curve},
    };
    return fields;
}

const std::vector<std::pair<const char*, MastCurve>>& mast_curves() {
    static const std::vector<std::pair<const char*, MastCurve>> fields = {
        {"wind", &SailMast::wind_curve},
        {"ship_dir", &SailMast::ship_dir_curve},
        {"torque", &SailMast::torque_curve},
        {"auto_force", &SailMast::auto_force_curve},
        {"auto_angle_half0", &SailMast::auto_angle_half0},
        {"auto_angle_half1", &SailMast::auto_angle_half1},
    };
    return fields;
}

std::string number(float value) {
    char text[32];
    std::snprintf(text, sizeof text, "%.9g", static_cast<double>(value));
    return text;
}

std::string curve_text(const std::vector<CurveKey>& curve) {
    std::string text = std::to_string(curve.size());
    for (const CurveKey& key : curve) {
        text += '\t' + number(key.time) + '\t' + number(key.value) + '\t' + number(key.in_tangent) +
                '\t' + number(key.out_tangent);
    }
    return text;
}

// Splits on tabs; the table never holds an empty field.
std::vector<std::string> fields_of(const std::string& line) {
    std::vector<std::string> fields;
    std::istringstream input(line);
    std::string field;
    while (std::getline(input, field, '\t')) fields.push_back(field);
    return fields;
}

struct Reader {
    const std::vector<std::string>& fields;
    std::size_t at;
    bool ok = true;

    const std::string& text() {
        static const std::string empty;
        if (at >= fields.size()) {
            ok = false;
            return empty;
        }
        return fields[at++];
    }
    float real() {
        const std::string& value = text();
        char* end = nullptr;
        const float parsed = std::strtof(value.c_str(), &end);
        if (value.empty() || *end != '\0') ok = false;
        return parsed;
    }
    long integer() {
        const std::string& value = text();
        char* end = nullptr;
        const long parsed = std::strtol(value.c_str(), &end, 10);
        if (value.empty() || *end != '\0') ok = false;
        return parsed;
    }
    std::vector<CurveKey> curve() {
        const long count = integer();
        std::vector<CurveKey> keys;
        if (!ok || count < 0 || count > 4096) {
            ok = false;
            return keys;
        }
        for (long i = 0; i < count && ok; ++i) {
            CurveKey key{};
            key.time = real();
            key.value = real();
            key.in_tangent = real();
            key.out_tangent = real();
            keys.push_back(key);
        }
        return keys;
    }
};

std::vector<std::string> preset_names(const std::string& database_dir) {
    std::vector<std::string> names;
    if (DIR* directory = opendir((database_dir + "/DesignModel/Presets").c_str())) {
        while (const dirent* entry = readdir(directory)) {
            const std::string name = entry->d_name;
            if (name.size() > 4 && name.compare(name.size() - 4, 4, ".xml") == 0) {
                names.push_back(name.substr(0, name.size() - 4));
            }
        }
        closedir(directory);
    }
    return names;
}

}  // namespace

const std::vector<std::string>& nostalgia_global_names() {
    static const std::vector<std::string> names = {
        "GLOBAL_SAILS_AREA_TO_SPEED_CURVE",
        "GLOBAL_BATTLESAILS_SHIP_TURNING_SPEED_BONUS",
        "GLOBAL_BATTLESAILS_SHIP_TURNING_SPEED_RHEAS_BONUS",
        "GLOBAL_SHIP_SPEED_YARD_POWER_CURVE",
        "GLOBAL_WIND_SHADOW_MAIN_SAIL_CURVE",
        "GLOBAL_WIND_SHADOW_JIB_SAIL_CURVE",
        "GLOBAL_WIND_SHADOW_DISTANCE_TO_STRENGTH_CURVE",
        "GLOBAL_WIND_SHADOW_RATIO_DIFF_CURVE",
        "GLOBAL_WIND_SHADOW_HULL_RATIO_DIFF_CURVE",
        "GLOBAL_RUDDER_TARGET_FORCE_MODIFIER",
        "GLOBAL_WIND_SHADOW_LENGTH_MULTIPLIER",
        "GLOBAL_WIND_SHADOW_LENGTH_HULL_MULTIPLIER",
    };
    return names;
}

bool build_nostalgia_table(const std::string& database_dir, const std::string& ship_dir,
                           NostalgiaTable& table, std::string& error) {
    table = NostalgiaTable{};
    AttributeMap globals;
    if (!load_global_variables(database_dir, globals, error)) return false;
    for (const std::string& name : nostalgia_global_names()) {
        const auto found = globals.find(name);
        if (found != globals.end()) table.globals[name] = found->second;
    }
    for (const std::string& preset : preset_names(database_dir)) {
        ShipLoadout loadout;
        std::string ignored;
        if (!load_ship_loadout(database_dir, preset, loadout, ignored)) continue;
        RetiredHull hull;
        ShipModel model;
        // load_loadout_model may swap the visual to the hull prefab's.
        hull.has_model = load_loadout_model(ship_dir, loadout, model, ignored);
        hull.visual_name = loadout.visual_name;
        hull.motion = loadout.motion;
        hull.rhea_turn_speed = loadout.rhea_turn_speed;
        hull.spanker_turn_speed = loadout.spanker_turn_speed;
        if (hull.has_model) hull.masts = model.masts;
        table.hulls[preset] = std::move(hull);
    }
    if (table.hulls.empty()) {
        error = database_dir + ": no retired presets";
        return false;
    }
    std::ifstream donors(ship_dir + "/donors.tsv");
    std::string line;
    while (std::getline(donors, line)) {
        const std::vector<std::string> fields = fields_of(line);
        if (fields.size() >= 2 && !fields[0].empty() && !table.donors.count(fields[0])) {
            table.donors[fields[0]] = fields[1];
        }
    }
    return true;
}

bool write_nostalgia_table(const std::string& path, const NostalgiaTable& table, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    out << "# NOSTALGIA sailing values (promod-battle --write-nostalgia-table). Game-derived numbers.\n"
        << kFormat << "\n";
    for (const auto& [name, value] : table.globals) {
        if (value.is_curve) {
            out << "global\t" << name << "\tcurve\t" << curve_text(value.curve) << "\n";
        } else {
            out << "global\t" << name << "\tvalue\t" << number(value.value) << "\n";
        }
    }
    for (const auto& [preset, hull] : table.hulls) {
        out << "hull\t" << preset << "\t" << hull.visual_name << "\t" << number(hull.rhea_turn_speed) << "\t"
            << number(hull.spanker_turn_speed) << "\t" << (hull.motion.use_new_inertia ? 1 : 0) << "\t"
            << (hull.has_model ? 1 : 0) << "\n";
        for (const auto& [name, field] : float_fields()) {
            out << "stat\t" << preset << "\t" << name << "\t" << number(hull.motion.*field) << "\n";
        }
        for (const auto& [name, field] : curve_fields()) {
            out << "curve\t" << preset << "\t" << name << "\t" << curve_text(hull.motion.*field) << "\n";
        }
        for (std::size_t index = 0; index < hull.masts.size(); ++index) {
            const SailMast& mast = hull.masts[index];
            out << "mast\t" << preset << "\t" << index << "\t" << mast.type << "\t" << mast.control << "\t"
                << mast.max_angle << "\t" << number(mast.weight) << "\t" << number(mast.torque_weight) << "\t"
                << mast.curve_type << "\t" << (mast.use_ship_dir_curve ? 1 : 0) << "\t"
                << (mast.spanker_torque ? 1 : 0) << "\n";
            for (const auto& [name, field] : mast_curves()) {
                out << "mastcurve\t" << preset << "\t" << index << "\t" << name << "\t"
                    << curve_text(mast.*field) << "\n";
            }
            for (const MastSail& sail : mast.sails) {
                out << "sail\t" << preset << "\t" << index << "\t" << number(sail.rising_threshold) << "\t"
                    << (sail.rotatable ? 1 : 0) << "\n";
            }
        }
    }
    for (const auto& [live, retired] : table.donors) {
        out << "donor\t" << live << "\t" << retired << "\n";
    }
    out.flush();
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    return true;
}

bool read_nostalgia_table(const std::string& path, NostalgiaTable& table, std::string& error) {
    table = NostalgiaTable{};
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot read " + path;
        return false;
    }
    std::string line;
    std::size_t number_of_line = 0;
    bool format_seen = false;
    const auto fail = [&](const std::string& why) {
        error = path + ":" + std::to_string(number_of_line) + ": " + why;
        return false;
    };
    while (std::getline(in, line)) {
        ++number_of_line;
        if (line.empty() || line[0] == '#') continue;
        if (!format_seen) {
            if (line != kFormat) return fail("not a NOSTALGIA sailing table (format 1)");
            format_seen = true;
            continue;
        }
        const std::vector<std::string> fields = fields_of(line);
        Reader read{fields, 1};
        const std::string& kind = fields[0];
        if (kind == "global") {
            const std::string name = read.text();
            const std::string type = read.text();
            AttributeDef value;
            if (type == "curve") {
                value.is_curve = true;
                value.curve = read.curve();
            } else if (type == "value") {
                value.value = read.real();
            } else {
                return fail("unknown global type");
            }
            table.globals[name] = value;
        } else if (kind == "hull") {
            const std::string preset = read.text();
            RetiredHull hull;
            hull.visual_name = read.text();
            hull.rhea_turn_speed = read.real();
            hull.spanker_turn_speed = read.real();
            hull.motion.use_new_inertia = read.integer() != 0;
            hull.has_model = read.integer() != 0;
            table.hulls[preset] = std::move(hull);
        } else if (kind == "donor") {
            const std::string live = read.text();
            table.donors[live] = read.text();
        } else {
            const auto hull = table.hulls.find(read.text());
            if (hull == table.hulls.end()) return fail("values for a hull not declared above");
            RetiredHull& target = hull->second;
            if (kind == "stat" || kind == "curve") {
                const std::string name = read.text();
                bool known = false;
                if (kind == "stat") {
                    for (const auto& [field_name, field] : float_fields()) {
                        if (name == field_name) target.motion.*field = read.real(), known = true;
                    }
                } else {
                    for (const auto& [field_name, field] : curve_fields()) {
                        if (name == field_name) target.motion.*field = read.curve(), known = true;
                    }
                }
                if (!known) return fail("unknown field " + name);
            } else {
                const long index = read.integer();
                if (kind == "mast") {
                    if (index != static_cast<long>(target.masts.size())) return fail("masts out of order");
                    SailMast mast;
                    mast.type = static_cast<int>(read.integer());
                    mast.control = static_cast<int>(read.integer());
                    mast.max_angle = static_cast<int>(read.integer());
                    mast.weight = read.real();
                    mast.torque_weight = read.real();
                    mast.curve_type = static_cast<int>(read.integer());
                    mast.use_ship_dir_curve = read.integer() != 0;
                    mast.spanker_torque = read.integer() != 0;
                    target.masts.push_back(std::move(mast));
                } else if (index < 0 || index >= static_cast<long>(target.masts.size())) {
                    return fail("unknown mast");
                } else if (kind == "mastcurve") {
                    const std::string name = read.text();
                    bool known = false;
                    for (const auto& [field_name, field] : mast_curves()) {
                        if (name == field_name) target.masts[index].*field = read.curve(), known = true;
                    }
                    if (!known) return fail("unknown mast curve " + name);
                } else if (kind == "sail") {
                    MastSail sail;
                    sail.rising_threshold = read.real();
                    sail.rotatable = read.integer() != 0;
                    target.masts[index].sails.push_back(sail);
                } else {
                    return fail("unknown record " + kind);
                }
            }
        }
        if (!read.ok || read.at != fields.size()) return fail("malformed " + kind + " record");
    }
    if (!format_seen || table.hulls.empty()) {
        error = path + ": empty NOSTALGIA sailing table";
        return false;
    }
    return true;
}

std::string describe_navigation(const ShipStats& motion, const std::vector<SailMast>& masts,
                                float rhea_turn_speed, float spanker_turn_speed) {
    std::string text = number(rhea_turn_speed) + " " + number(spanker_turn_speed) + " " +
                       (motion.use_new_inertia ? "1" : "0");
    for (const auto& [name, field] : float_fields()) text += std::string(" ") + name + "=" + number(motion.*field);
    for (const auto& [name, field] : curve_fields()) text += std::string(" ") + name + "=" + curve_text(motion.*field);
    for (const SailMast& mast : masts) {
        text += " mast " + std::to_string(mast.type) + " " + std::to_string(mast.control) + " " +
                std::to_string(mast.max_angle) + " " + number(mast.weight) + " " + number(mast.torque_weight) +
                " " + std::to_string(mast.curve_type) + (mast.use_ship_dir_curve ? " 1" : " 0") +
                (mast.spanker_torque ? " 1" : " 0");
        for (const auto& [name, field] : mast_curves()) text += std::string(" ") + name + "=" + curve_text(mast.*field);
        for (const MastSail& sail : mast.sails) text += " sail " + number(sail.rising_threshold) + (sail.rotatable ? "r" : "");
    }
    return text;
}

}  // namespace naval
