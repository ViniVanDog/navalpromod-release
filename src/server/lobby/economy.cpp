#include "economy.h"

#include "log.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace promod {

namespace {

const json kNull = nullptr;
const json kEmptyArray = json::array();
const json kEmptyObject = json::object();

std::string collapse_spaces(const std::string& text) {
    std::string out, word;
    for (char c : text) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!word.empty()) out += (out.empty() ? "" : " ") + word;
            word.clear();
        } else {
            word += c;
        }
    }
    if (!word.empty()) out += (out.empty() ? "" : " ") + word;
    return out;
}

// _redirect: every {"TemplateId": <removed>} under value points at the kept id.
void redirect(json& value, const std::map<long long, long long>& aliases) {
    if (value.is_object()) {
        const auto found = value.find("TemplateId");
        if (found != value.end() && found->is_number_integer()) {
            const auto alias = aliases.find(found->get<long long>());
            if (alias != aliases.end()) *found = alias->second;
        }
        for (auto& [key, child] : value.items()) redirect(child, aliases);
    } else if (value.is_array()) {
        for (json& child : value) redirect(child, aliases);
    }
}

long long reference_id(const json& value) {
    return py_int(value.at("TemplateReference").at("TemplateId"));
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t tab = line.find('\t', start);
        fields.push_back(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
        if (tab == std::string::npos) break;
        start = tab + 1;
    }
    return fields;
}

long long to_int(const std::string& text) { return parse_int(text, "nostalgia_items.tsv"); }
double to_float(const std::string& text) { return py_float(json(text)); }
std::string dash_empty(const std::string& value) { return value == "-" ? "" : value; }

void need(const std::vector<std::string>& fields, std::size_t count) {
    if (fields.size() != count)
        throw PromodError("nostalgia_items.tsv: a '" + fields[0] + "' row needs " + std::to_string(count) +
                          " fields, has " + std::to_string(fields.size()));
}

json modifier(const std::vector<std::string>& f) {
    need(f, 8);
    json mappings = json::array();
    std::size_t start = 0;
    const std::string& list = f[7];
    while (start <= list.size()) {
        const std::size_t comma = list.find(',', start);
        const std::string mapping = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!mapping.empty()) {
            const std::size_t colon = mapping.rfind(':');
            if (colon == std::string::npos) throw PromodError("nostalgia_items.tsv: bad mapping " + mapping);
            mappings.push_back({{"Value", mapping.substr(0, colon)}, {"DoNotDraw", to_int(mapping.substr(colon + 1))}});
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return json{{"Slot", {{"Value", f[2]}, {"DoNotDraw", to_int(f[3])}}},
                {"MappingIds", mappings},
                {"Absolute", to_float(f[5])},
                {"Percentage", to_float(f[6])},
                {"Multiplication", to_int(f[4])}};
}

// "SLT_OWWar-<d>_<digits>" -> d
std::optional<int> war_table(const std::string& name) {
    const std::string prefix = "SLT_OWWar-";
    if (!starts_with(name, prefix) || name.size() < prefix.size() + 3) return std::nullopt;
    const char digit = name[prefix.size()];
    if (!std::isdigit(static_cast<unsigned char>(digit)) || name[prefix.size() + 1] != '_') return std::nullopt;
    for (std::size_t i = prefix.size() + 2; i < name.size(); ++i)
        if (!std::isdigit(static_cast<unsigned char>(name[i]))) return std::nullopt;
    return digit - '0';
}

}  // namespace

long long Template::field(const char* key, long long fallback) const {
    const auto found = raw.find(key);
    return found == raw.end() ? fallback : py_int(*found);
}

long long Template::first_persistent_module_slot() const {
    return field("HiddenModulesCount") + field("PortBonusModulesCount");
}

long long Template::first_upgrade_module_slot() const {
    return first_persistent_module_slot() + field("PersistentModulesCount");
}

long long Template::first_officer_slot() const {
    return first_persistent_module_slot() + field("PersistentModulesCount") + field("UpgradeModulesCount");
}

long long Template::first_deck_slot() const { return first_officer_slot() + field("OfficerSlots"); }

std::optional<Template::CannonSlot> Template::cannon_slot(long long slot) const {
    struct Group {
        long long count;
        const char* limits;
        long long gun_index;
        bool mortar;
    };
    const Group groups[] = {{field("Decks"), "DeckClassLimit", 0, false},
                            {field("FrontDecks"), "FrontDeckClassLimit", 4, false},
                            {field("BackDecks"), "BackDeckClassLimit", 5, false},
                            {field("MortarDecks"), "MortarDeckClassLimit", 6, true}};
    long long start = first_deck_slot();
    const json& guns_per_deck = get_or(raw, "GunsPerDeck", kEmptyArray);
    for (const Group& group : groups) {
        if (start <= slot && slot < start + group.count) {
            const long long index = slot - start;
            const json& limits = get_or(raw, group.limits, kEmptyArray);
            const json limit = index < static_cast<long long>(limits.size()) ? limits[static_cast<std::size_t>(index)]
                                                                              : json::object();
            const long long at = group.gun_index + index;
            const long long guns = at < static_cast<long long>(guns_per_deck.size())
                                       ? py_int(guns_per_deck[static_cast<std::size_t>(at)])
                                       : 0;
            return CannonSlot{guns, limit, group.mortar};
        }
        start += group.count;
    }
    return std::nullopt;
}

std::optional<std::pair<std::string, char>> sized_name(const std::string& name) {
    // ^(?P<base>.*?)\s*-\s*(?P<size>[SML])\s*$
    std::size_t end = name.size();
    while (end > 0 && std::isspace(static_cast<unsigned char>(name[end - 1]))) --end;
    if (end == 0) return std::nullopt;
    const char size = name[end - 1];
    if (size != 'S' && size != 'M' && size != 'L') return std::nullopt;
    std::size_t dash = end - 1;
    while (dash > 0 && std::isspace(static_cast<unsigned char>(name[dash - 1]))) --dash;
    if (dash == 0 || name[dash - 1] != '-') return std::nullopt;
    return std::make_pair(collapse_spaces(name.substr(0, dash - 1)), size);
}

const Template& Economy::at(long long id) const {
    const auto found = index_.find(id);
    if (found == index_.end()) throw PromodError("unknown item template " + std::to_string(id));
    return list_[found->second];
}

Template& Economy::at(long long id) {
    return const_cast<Template&>(static_cast<const Economy&>(*this).at(id));
}

void Economy::add(Template template_) {
    const auto found = index_.find(template_.id);
    if (found != index_.end()) {
        list_[found->second] = std::move(template_);  // a dict keeps the key's place
        return;
    }
    index_[template_.id] = list_.size();
    list_.push_back(std::move(template_));
}

const json& Economy::value(const std::string& key, const json& fallback) const { return get(design, key, fallback); }

long long Economy::officer_max_slots() const {
    return py_int(design.at("OfficersDescription").at("OfficerMaxSlots"));
}

std::vector<long long> Economy::officer_rank_xp() const {
    std::vector<long long> out;
    for (const json& value : design.at("OfficersDescription").at("OfficerRanksXPRequirements"))
        out.push_back(py_int(value));
    return out;
}

const Economy::PerkGroups& Economy::officer_perk_groups() const {
    std::lock_guard<std::mutex> guard(perk_groups_lock_);
    if (!perk_groups_) {
        auto groups = std::make_unique<PerkGroups>();
        for (const json& group : design.at("OfficerPerksGroups")) {
            std::vector<long long> templates;
            for (const json& reference : group.at("PerkItemTemplates")) templates.push_back(reference_id(reference));
            groups->emplace_back(truthy(group.at("IsLevelBased")), std::move(templates));
        }
        perk_groups_ = std::move(groups);
    }
    return *perk_groups_;
}

long long Economy::officer_perk_points_spent(const std::vector<long long>& perks) const {
    long long spent = 0;
    for (const auto& [level_based, templates] : officer_perk_groups()) {
        std::vector<long long> installed;
        for (long long perk : perks)
            if (std::find(templates.begin(), templates.end(), perk) != templates.end()) installed.push_back(perk);
        if (level_based) {
            if (installed.empty()) continue;
            std::size_t highest = 0;
            for (long long perk : installed)
                highest = std::max(highest, static_cast<std::size_t>(
                                                std::find(templates.begin(), templates.end(), perk) - templates.begin()));
            for (std::size_t i = 0; i <= highest; ++i) spent += std::max(0LL, at(templates[i]).base_price);
        } else {
            for (long long perk : installed) spent += std::max(0LL, at(perk).base_price);
        }
    }
    return spent;
}

std::shared_ptr<Economy> Economy::load(const std::optional<fs::path>& root_) {
    const fs::path root = root_ ? *root_ : game("extracted/economy");
    for (const char* name : {"item_templates.json", "design.json", "ranks.json", "port_shop.json", "specialty.json"})
        if (!fs::is_regular_file(root / name))
            throw PromodError((root / name).string() + " is missing; the game data is incomplete");
    auto economy = std::make_shared<Economy>();
    const json items = read_json(root / "item_templates.json");
    economy->design = read_json(root / "design.json");
    economy->ranks = read_json(root / "ranks.json").at("Ranks");
    for (const json& raw : items) {
        Template t;
        t.id = py_int(raw.at("Id"));
        t.template_class = raw.at("__class").get<std::string>();
        const json& item_type = get_or(raw, "ItemType", kNull);
        t.item_type = item_type.is_null() ? "Item" : item_type.get<std::string>();
        t.name = get(raw, "Name", json("")).get<std::string>();
        t.max_stack = std::max(1LL, py_int(get(raw, "MaxStack", json(1))));
        t.base_price = py_int(get(raw, "BasePrice", json(-1)));
        t.weight = py_float(get(raw, "ItemWeight", json(0.0)));
        t.raw = raw;
        economy->add(std::move(t));
    }
    install_sized_upgrades(*economy);
    install_elite_cannons(*economy);
    install_nostalgia_items(*economy, root);
    return economy;
}

std::vector<SizedFamily> sized_families(const Economy& economy) {
    std::map<std::string, std::map<char, std::vector<long long>>> grouped;
    for (const Template& t : economy.templates()) {
        if (t.template_class != "ModuleTemplate" || truthy(get(t.raw, "NotUsed", kNull))) continue;
        const auto sized = sized_name(t.name);
        if (!sized) continue;
        grouped[sized->first][sized->second].push_back(t.id);
    }
    std::vector<SizedFamily> out;
    for (const auto& [name, sizes] : grouped) {
        if (sizes.size() != 3 || !sizes.count('S') || !sizes.count('M') || !sizes.count('L')) continue;
        bool single = true;
        for (const auto& [size, ids] : sizes) single = single && ids.size() == 1;
        if (!single) continue;
        out.push_back({name, sizes.at('M')[0], {sizes.at('S')[0], sizes.at('L')[0]}});
    }
    return out;
}

void install_sized_upgrades(Economy& economy) {
    std::map<long long, long long> aliases;
    for (const SizedFamily& family : sized_families(economy)) {
        Template& kept = economy.at(family.kept);
        kept.raw["ModuleLevel"] = 0;  // Universal
        kept.raw["Name"] = family.name;
        kept.name = family.name;
        for (long long removed : family.removed) {
            Template& gone = economy.at(removed);
            gone.raw["NotUsed"] = 1;
            gone.raw["Hided"] = 1;
            aliases[removed] = family.kept;
        }
    }
    for (const Template& t : economy.templates()) redirect(economy.at(t.id).raw, aliases);
    economy.sized_upgrade_aliases = aliases;
}

void install_elite_cannons(Economy& economy) {
    static const std::string suffix = " Elite";
    const auto elite = [](const std::string& name) {
        return name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    std::vector<const Template*> cannons;
    std::map<std::string, std::vector<long long>> regular;
    for (const Template& t : economy.templates()) {
        if (t.template_class != "CannonTemplate") continue;
        cannons.push_back(&t);
        if (!elite(t.name) && !truthy(get(t.raw, "NotUsed", kNull))) regular[t.name].push_back(t.id);
    }
    std::stable_sort(cannons.begin(), cannons.end(), [](const Template* a, const Template* b) { return a->name < b->name; });
    std::vector<std::pair<long long, long long>> pairs;  // kept, removed
    for (const Template* t : cannons) {
        if (!elite(t->name)) continue;
        const auto found = regular.find(t->name.substr(0, t->name.size() - suffix.size()));
        if (found != regular.end() && found->second.size() == 1) pairs.emplace_back(found->second[0], t->id);
    }
    std::map<long long, long long> aliases;
    for (const auto& [kept_id, removed_id] : pairs) {
        Template& kept = economy.at(kept_id);
        Template& gone = economy.at(removed_id);
        for (const char* key : {"Template", "Weight", "ItemWeight", "BasicDamage", "ReloadTime", "ShipModifiers"})
            if (gone.raw.contains(key)) kept.raw[key] = gone.raw[key];
        if (kept.raw.contains("ItemWeight")) kept.weight = py_float(kept.raw["ItemWeight"]);
        gone.raw["NotUsed"] = 1;
        gone.raw["Hided"] = 1;
        aliases[removed_id] = kept_id;
    }
    for (const Template& t : economy.templates()) redirect(economy.at(t.id).raw, aliases);
    economy.elite_cannon_aliases = aliases;
}

namespace {

void install_admiralty(Economy& economy, long long recipe_id, long long item_id, long long group, long long currency,
                       long long amount, const std::string& name) {
    Template& t = economy.at(recipe_id);
    if (t.template_class != "RecipeTemplate" || !truthy(get(t.raw, "NotUsed", kNull)))
        throw PromodError("Admiralty recipe " + std::to_string(recipe_id) + " is not an unused Vanilla recipe");
    const json cost = json::array({{{"Amount", amount},
                                    {"BreakUpDropChance", 1.0},
                                    {"Chance", 1.0},
                                    {"Template", {{"TemplateReference", {{"TemplateId", currency}}}}}}});
    const json update = {
        {"Name", name}, {"CraftGroup", group}, {"ShowInRecipeList", 1}, {"AccessibleByLevel", 1}, {"IsAdmiralty", 1},
        {"ServerType", -1}, {"NationAvailability", json::array()}, {"RequiresLevel", 0}, {"GoldRequirements", 0},
        {"BuildingRequirements", json::array()}, {"Requirements", cost}, {"FullRequirements", cost},
        {"Results", json::array({{{"Amount", 1},
                                  {"BreakUpDropChance", 1.0},
                                  {"Chance", 1.0},
                                  {"Template", {{"TemplateReference", {{"TemplateId", item_id}}}}}}})},
        {"NotUsed", 0}, {"Hided", 0}};
    t.raw.update(update);
    t.name = name;
    economy.admiralty_recipes[recipe_id] = item_id;
}

std::string item_class(const Economy& economy, const json& entry) {
    const json& reference = get_or(get_or(entry, "Template", kEmptyObject), "TemplateReference", kEmptyObject);
    const long long template_id = py_int(get_or(reference, "TemplateId", json(0)));
    return economy.has(template_id) ? economy.at(template_id).template_class : "";
}

std::size_t add_loot(const Economy& economy, json& raw, const std::vector<std::pair<long long, double>>& items,
                     double average_share) {
    json entries = get_or(raw, "Items", kEmptyArray);
    std::vector<const json*> upgrades;
    for (const json& entry : entries) {
        const std::string kind = item_class(economy, entry);
        if (kind == "ModuleTemplate" || kind == "ShipUpgradeBookItemTemplate") upgrades.push_back(&entry);
    }
    if (items.empty() || upgrades.empty() || average_share <= 0) return 0;
    // Counter(...).most_common(1): the most frequent group, the first seen on a tie.
    std::vector<std::pair<long long, int>> counts;
    for (const json* entry : upgrades) {
        const long long group = py_int(get(*entry, "Group", json(0)));
        auto found = std::find_if(counts.begin(), counts.end(), [&](const auto& c) { return c.first == group; });
        if (found == counts.end()) counts.emplace_back(group, 1);
        else ++found->second;
    }
    long long group = counts[0].first;
    int best = counts[0].second;
    for (const auto& [candidate, count] : counts)
        if (count > best) group = candidate, best = count;
    double total = 0;
    int number = 0;
    for (const json* entry : upgrades)
        if (py_int(get(*entry, "Group", json(0))) == group) total += py_float(get(*entry, "Chance", json(0.0))), ++number;
    const double average_chance = total / number;
    for (const auto& [template_id, share] : items)
        entries.push_back({{"Chance", std::min(1.0, share / average_share * average_chance)},
                           {"Group", group},
                           {"Stack", {{"Min", 1}, {"Max", 1}}},
                           {"StackIsPercOfAmount", 0},
                           {"Template", {{"TemplateReference", {{"TemplateId", template_id}}}}},
                           {"Unique", 0}});
    raw["Items"] = entries;
    return items.size();
}

}  // namespace

void install_nostalgia_items(Economy& economy, const fs::path& root) {
    economy.restored_ids.clear();
    economy.admiralty_recipes.clear();
    const fs::path path = root / "nostalgia_items.tsv";
    const std::string source = "promod_server.game.nostalgia_items";
    if (!fs::is_regular_file(path)) {
        log_warning(path.string() + " is missing: NOSTALGIA books and upgrades are not restored (run tools/prepare.py)",
                    source);
        return;
    }
    std::vector<std::vector<std::string>> rows;
    {
        const std::string text = read_file(path);
        std::size_t start = 0;
        while (start < text.size()) {
            std::size_t end = text.find_first_of("\r\n", start);
            std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            start = end == std::string::npos ? text.size() : end + 1;
            if (end != std::string::npos && text[end] == '\r' && start < text.size() && text[start] == '\n') ++start;
            if (!line.empty() && line[0] != '#') rows.push_back(split_tabs(line));
        }
    }
    std::map<long long, json> modifiers;
    for (const auto& f : rows)
        if (f[0] == "modifier") {
            json& list = modifiers[to_int(f.at(1))];
            if (list.is_null()) list = json::array();
            list.push_back(modifier(f));
        }
    for (const auto& f : rows) {
        if (f[0] == "module") {
            need(f, 15);
            const long long id = to_int(f[1]);
            Template& t = economy.at(id);
            if (t.template_class != "ModuleTemplate" || !truthy(get(t.raw, "NotUsed", kNull)))
                throw PromodError("restored module " + f[1] + " is not an unused Vanilla module");
            const auto found = modifiers.find(id);
            t.raw.update(json{{"Name", f[13]}, {"Description", dash_empty(f[14])}, {"ModuleType", to_int(f[3])},
                              {"PermanentType", to_int(f[4])}, {"ModuleLevel", to_int(f[5])},
                              {"Limitation1_Value", to_int(f[6])}, {"UpgradeGroup", to_int(f[7])},
                              {"BasePrice", to_int(f[8])}, {"MaxStack", to_int(f[9])},
                              {"NotTradeable", to_int(f[10])}, {"NotUsed", 0}, {"Hided", to_int(f[11])},
                              {"SortingGroup", dash_empty(f[12])},
                              {"Modifiers", found == modifiers.end() ? json::array() : found->second}});
            t.name = f[13];
            t.base_price = to_int(f[8]);
            t.max_stack = std::max(1LL, to_int(f[9]));
            if (!to_int(f[11])) economy.restored_ids[id] = f[13];
        } else if (f[0] == "book") {
            need(f, 7);
            const long long id = to_int(f[1]);
            Template& t = economy.at(id);
            if (t.template_class != "ShipUpgradeBookItemTemplate" || !truthy(get(t.raw, "NotUsed", kNull)))
                throw PromodError("restored book " + f[1] + " is not an unused Vanilla book");
            t.raw.update(json{{"Name", f[6]}, {"BasePrice", to_int(f[3])}, {"NotTradeable", to_int(f[4])},
                              {"SortingGroup", dash_empty(f[5])}, {"NotUsed", 0}, {"Hided", 0},
                              {"Upgrade", {{"TemplateReference", {{"TemplateId", to_int(f[2])}}}}}});
            t.name = f[6];
            t.base_price = to_int(f[3]);
            economy.restored_ids[id] = f[6];
        } else if (f[0] == "admiralty") {
            need(f, 7);
            install_admiralty(economy, to_int(f[1]), to_int(f[2]), to_int(f[3]), to_int(f[4]), to_int(f[5]), f[6]);
        }
    }
    std::map<long long, double> averages;
    std::map<long long, std::vector<std::pair<long long, double>>> loot;
    for (const auto& f : rows) {
        if (f[0] == "lootclass") averages[to_int(f.at(1))] = to_float(f.at(2));
        else if (f[0] == "loot") loot[to_int(f.at(2))].emplace_back(to_int(f.at(1)), to_float(f.at(3)));
    }
    std::size_t added = 0;
    for (const Template& table : economy.templates()) {
        const auto ship_class = war_table(table.name);
        if (table.template_class != "ShipLootTableItemTemplate" || !ship_class ||
            truthy(get(table.raw, "NotUsed", kNull)) || !truthy(get(table.raw, "isDefault", kNull)))
            continue;
        const auto items = loot.find(*ship_class);
        const auto average = averages.find(*ship_class);
        added += add_loot(economy, economy.at(table.id).raw,
                          items == loot.end() ? std::vector<std::pair<long long, double>>{} : items->second,
                          average == averages.end() ? 0.0 : average->second);
    }
    log_info("restored " + std::to_string(economy.restored_ids.size()) + " NOSTALGIA books and upgrades; " +
                 std::to_string(economy.admiralty_recipes.size()) + " sold in the Admiralty; " +
                 std::to_string(added) + " NPC loot rows",
             source);
}

}  // namespace promod
