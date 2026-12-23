#include "upgrades.h"

#include "xml.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <sstream>

namespace promod {

namespace {

const json kNull = nullptr;
const json kEmptyArray = json::array();
const json kEmptyObject = json::object();

std::vector<std::string> split_words(const std::string& line) {
    std::istringstream in(line);
    std::vector<std::string> words;
    for (std::string word; in >> word;) words.push_back(word);
    return words;
}

const std::set<std::string> kTutorial = {"RookieBrig", "RookieSnow", "IndiamanRookie", "TutorialCerberus",
                                         "TradersTutorialBrig", "TutorialBrig", "RookieBrig2_Exams"};
const std::set<std::string> kStarter = {"BasicBrig"};
const std::set<std::string> kManual = {"GunBoat", "YachtSilver"};
// The game names this one only "3rd Rate" (the client: ItemFixes.cs).
const std::map<std::string, std::string> kNames = {{"Bellona74", "Bellona 74"}};

std::optional<long long> reference_id(const json& value) {
    if (!value.is_object()) return std::nullopt;
    const json& reference = get(value, "TemplateReference", kNull);
    if (reference.is_object() && reference.contains("TemplateId") && !reference["TemplateId"].is_null())
        return py_int(reference["TemplateId"]);
    return std::nullopt;
}

std::set<long long> dlc_template_ids(const Economy& economy) {
    std::set<long long> ids;
    for (const json& redeemable : get_or(economy.design, "SteamRedeemableDescs", kEmptyArray))
        for (const json& reference : get_or(redeemable, "TemplateIds", kEmptyArray))
            if (const auto id = reference_id(reference)) ids.insert(*id);
    return ids;
}

fs::path design_file(const fs::path& database, const char* folder, const std::string& name) {
    return database / "DesignModel" / folder / fs::u8path(name + ".xml");
}

std::pair<std::string, bool> model_name(const fs::path& database, const std::string& preset) {
    const fs::path preset_path = design_file(database, "Presets", preset);
    if (!exact_file(preset_path)) return {"", false};
    try {
        const std::string template_ = xml::parse_file(preset_path)->get("Template");
        const auto ship = xml::parse_file(design_file(database, "Ships", template_));
        const std::string base = ship->get("BaseTemplate");
        return {base.empty() ? ship->get("Name") : base, !template_.empty()};
    } catch (const PromodError&) {
        return {"", false};
    }
}

std::string hull_prefab_model(const fs::path& database, const std::string& preset) {
    try {
        const auto root = xml::parse_file(design_file(database, "Presets", preset));
        const xml::Element* hull = nullptr;
        for (const xml::Element* pair : root->iter("Pair")) {
            if (trim(pair->findtext("Key").value_or("")) == "STRUCTURE") {
                hull = pair->find("Value");
                break;
            }
        }
        const std::string name = hull ? hull->get("Template") : "";
        if (name.empty()) return "";
        const auto module = xml::parse_file(design_file(database, "Modules", name));
        for (const xml::Element* pair : module->iter("Pair")) {
            if (trim(pair->findtext("Key").value_or("")) != "MODULE_PREFAB_PATH") continue;
            std::string model = trim(pair->findtext("Value/Value").value_or(""));
            const std::size_t slash = model.rfind('/');
            if (slash != std::string::npos) model = model.substr(slash + 1);
            const std::string suffix = ".prefab";
            if (model.size() >= suffix.size() && model.compare(model.size() - suffix.size(), suffix.size(), suffix) == 0)
                model.resize(model.size() - suffix.size());
            while (starts_with(model, "Universal")) model = model.substr(9);
            return model;
        }
    } catch (const PromodError&) {
    }
    return "";
}

bool model_is_sized(const fs::path& ship_data, const std::string& model) {
    const fs::path path = ship_data / fs::u8path(model + ".ship");
    if (model.empty() || !exact_file(path)) return false;
    std::ifstream in(path, std::ios::binary);
    std::string first, second;
    std::getline(in, first);  // "visual <name>"
    std::getline(in, second);
    const std::vector<std::string> fields = split_words(second);
    if (fields.size() < 4 || fields[0] != "size") return false;
    for (std::size_t i = 1; i < fields.size(); ++i) {
        try {
            if (py_float(json(fields[i])) > 0) return true;
        } catch (const PromodError&) {
            return false;  // float() raised before any positive size
        }
    }
    return false;
}

}  // namespace

Modifiers read_modifiers(const std::optional<fs::path>& path) {
    const std::string text = read_file(path ? *path : game("extracted/items/modules.txt"));
    Modifiers modifiers;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        const std::vector<std::string> fields = split_words(line);
        if (fields.empty()) continue;
        if (fields[0] == "module") {
            modifiers[parse_int(fields.at(1), "modules.txt")];
        } else if (fields[0] == "modifier") {
            if (fields.size() != 6) throw PromodError("modules.txt: a modifier row needs 6 fields");
            modifiers[parse_int(fields[1], "modules.txt")].push_back(
                {fields[2], fields[3], py_float(json(fields[4])), py_float(json(fields[5]))});
        }
    }
    return modifiers;
}

std::vector<std::pair<std::string, long long>> upgrade_counts(const Template& ship,
                                                              const std::optional<std::pair<long long, long long>>& caps) {
    long long modules = ship.field("PersistentModulesCount"), books = ship.field("UpgradeModulesCount");
    if (caps) {
        modules = std::min(modules, caps->first);
        books = std::min(books, caps->second);
    }
    return {{"modules", modules}, {"books", books}};
}

bool can_mount(const Template& ship, const Template& module) {
    // DesignDB.CanMountUpgrade and CanMountPermanent: (low, high), "none" = no limit.
    struct Band {
        bool none;
        long long low, high;
    };
    const auto level = [](long long value) -> Band {
        switch (value) {
            case 0: return {true, 0, 0};
            case 1: return {false, 6, 7};
            case 2: return {false, 4, 5};
            case 3: return {false, 1, 3};
            default: return {false, 0, -1};
        }
    };
    const auto limitation = [](long long value) -> Band {
        switch (value) {
            case 0: return {true, 0, 0};
            case 3: return {false, 6, 7};
            case 2: return {false, 4, 5};
            case 1: return {false, 1, 3};
            default: return {false, 0, -1};
        }
    };
    const long long ship_class = ship.field("Class");
    for (const Band& band : {level(module.field("ModuleLevel")), limitation(module.field("Limitation1_Value"))})
        if (!band.none && !(band.low <= ship_class && ship_class <= band.high)) return false;
    return true;
}

std::vector<const Template*> upgrade_choices(const Economy& economy, const std::set<long long>& battle_ids,
                                             const Template& ship, long long kind, long long index, bool any_size) {
    std::vector<const Template*> out;
    for (const Template& item : economy.templates()) {
        if (item.template_class != "ModuleTemplate" || !battle_ids.count(item.id) ||
            !truthy(get(item.raw, "ApiExport", json(1))) || item.field("ModuleType", -1) != kind)
            continue;
        if (economy.sized_upgrade_aliases.count(item.id) && !economy.restored_ids.count(item.id)) continue;
        if (any_size) {
            out.push_back(&item);
        } else if (kind == 0) {
            if (can_mount(ship, item)) out.push_back(&item);
        } else {
            const json& limits = get_or(ship.raw, "PermanentModulesLimit", kEmptyArray);
            const json bounds = index < static_cast<long long>(limits.size())
                                    ? get(limits[static_cast<std::size_t>(index)], "Limitation1", kEmptyObject)
                                    : kEmptyObject;
            const long long value = item.field("Limitation1_Value");
            if (value == py_int(get(bounds, "Min", json(-1))) || value == py_int(get(bounds, "Max", json(-1))))
                out.push_back(&item);
        }
    }
    return out;
}

std::optional<std::string> upgrade_conflict(const Economy& economy, const std::string& kind,
                                            const std::vector<long long>& ids) {
    std::vector<const Template*> mounted;
    for (long long id : ids)
        if (id) mounted.push_back(&economy.at(id));
    std::set<std::string> names;
    for (const Template* item : mounted) names.insert(item->name);
    if (names.size() != mounted.size()) return "an upgrade is already installed";
    if (kind == "modules" && !truthy(economy.value("GlobalIgnoreUpgradesGroup", json(false)))) {
        for (std::size_t i = 0; i < mounted.size(); ++i) {
            const long long family = mounted[i]->field("PermanentType");
            if (!family || truthy(get(mounted[i]->raw, "IgnoreUpgradesGroup", json(false)))) continue;
            for (std::size_t j = 0; j < i; ++j)
                if (mounted[j]->field("PermanentType") == family) return "conflicting permanent upgrades";
        }
    }
    return std::nullopt;
}

long long full_perk_budget(const Economy& economy) { return static_cast<long long>(economy.ranks.size()) - 1 + 1; }

std::optional<std::string> perk_conflict(const Economy& economy, const std::vector<long long>& perks, long long budget) {
    const auto& groups = economy.officer_perk_groups();
    if (std::set<long long>(perks.begin(), perks.end()).size() != perks.size()) return "a perk is chosen twice";
    const auto in = [](const std::vector<long long>& list, long long id) {
        return std::find(list.begin(), list.end(), id) != list.end();
    };
    for (long long perk : perks) {
        bool known = false;
        for (const auto& group : groups) known = known || in(group.second, perk);
        if (!known) return "not an officer perk";
    }
    for (const auto& [level_based, templates] : groups) {
        if (!level_based) continue;
        int count = 0;
        for (long long perk : perks) count += in(templates, perk);
        if (count > 1) return "one level per perk";
    }
    if (static_cast<long long>(perks.size()) > economy.officer_max_slots()) return "too many perks";
    if (economy.officer_perk_points_spent(perks) > budget) return "not enough perk points";
    return std::nullopt;
}

std::vector<Hull> load_hulls(const Economy& economy, const std::optional<fs::path>& database_,
                             const std::optional<fs::path>& ship_data_) {
    const fs::path database = database_ ? *database_ : game("Database");
    const fs::path ship_data = ship_data_ ? *ship_data_ : game("extracted/ships");
    const std::set<long long> dlc = dlc_template_ids(economy);
    std::vector<Hull> hulls;
    for (const Template& t : economy.templates()) {
        if (!t.is_ship()) continue;
        const json& name = get_or(t.raw, "ShipTemplateName", kEmptyObject);
        const json template_ = get(name, "Template", json(""));
        const std::string preset = template_.is_string() ? template_.get<std::string>() : template_.dump();
        const auto [model, valid] = model_name(database, preset);
        bool spawnable = valid && model_is_sized(ship_data, model);
        if (valid && !spawnable) spawnable = model_is_sized(ship_data, hull_prefab_model(database, preset));
        std::string policy;
        if (dlc.count(t.id)) policy = "dlc";
        else if (preset == "BasicLynx") policy = "projection-only";
        else if (kStarter.count(preset)) policy = "starter-only";
        else if (kTutorial.count(preset)) policy = "tutorial-only";
        else if (kManual.count(preset)) policy = "manual-review";
        else policy = spawnable ? "candidate" : "blocked";
        const auto renamed = kNames.find(preset);
        hulls.push_back({t.id, renamed == kNames.end() ? t.name : renamed->second, preset, t.field("Class"), py_float(get(t.raw, "BattleRating", json(0.0))), policy,
                         spawnable, t.field("ShipType") == 1});
    }
    return hulls;
}

bool complete_preset(const std::string& preset, const std::optional<fs::path>& database_) {
    const fs::path database = database_ ? *database_ : game("Database");
    const fs::path path = design_file(database, "Presets", preset);
    if (!exact_file(path)) return false;
    const auto root = xml::parse_file(path);
    if (!root->has("Template")) throw PromodError(path.string() + ": no Template");  // Python: KeyError
    std::vector<fs::path> designs{design_file(database, "Ships", root->get("Template"))};
    for (const xml::Element* value : root->findall("Modules/Pair/Value"))
        if (!value->get("Template").empty()) designs.push_back(design_file(database, "Modules", value->get("Template")));
    // The game comes from Windows: the Pandora's preset names her rudder and
    // sails in another case than their files. The battle server finds those
    // too (design_data.cpp, module_path).
    const auto lower = [](std::string name) {
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return name;
    };
    for (const fs::path& design : designs) {
        if (exact_file(design)) continue;
        bool found = false;
        std::error_code error;
        for (const auto& entry : fs::directory_iterator(design.parent_path(), error))
            found = found || (lower(entry.path().filename().u8string()) == lower(design.filename().u8string()) &&
                              entry.is_regular_file(error));
        if (!found) return false;
    }
    return true;
}

}  // namespace promod
