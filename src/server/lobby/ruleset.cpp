#include "ruleset.h"

#include "sys.h"

#include <algorithm>
#include <regex>
#include <set>

namespace promod {

const char* const kRuleFiles[4] = {"class_rules.json", "draft_rules.json", "gun_families.json",
                                   "nostalgia_sailing.tsv"};

namespace {

constexpr std::size_t kMaxChanged = 16;

struct Spec {
    const char* section;
    const char* key;
    const char* kind;  // int, float, bool, model, banner, banOrder, daylight
    double low = 0, high = 0;
    bool exclusive = false;
    const char* low_text = "";
    const char* high_text = "";
    bool optional = false;  // left out: the rule files' own value
};

// The battle listener's own limits (ruleset.py SCHEMA).
const Spec kSchema[] = {
    {"format", "minPerTeam", "int", 1, 25, false, "1", "25"},
    {"format", "readyUp", "bool"},
    {"format", "autoGrow", "bool", 0, 0, false, "", "", true},
    {"format", "roundMinutes", "float", 1, 60, false, "1", "60"},
    {"format", "intermission", "float", 3, 300, false, "3", "300"},
    {"format", "voteSeconds", "float", 0, 120, false, "0", "120", true},
    {"format", "banSeconds", "float", 5, 300, false, "5", "300", true},
    {"format", "pickSeconds", "float", 5, 300, false, "5", "300", true},
    {"format", "claimSeconds", "float", 5, 300, false, "5", "300", true},
    {"format", "loadoutSeconds", "float", 30, 900, false, "30", "900", true},
    {"format", "freePickSeconds", "float", 5, 900, false, "5", "900", true},
    {"format", "hiddenBans", "bool", 0, 0, false, "", "", true},
    {"format", "banner", "banner", 0, 0, false, "", "", true},
    {"format", "banOrder", "banOrder", 0, 0, false, "", "", true},
    {"sailing", "model", "model"},
    {"sailing", "heelScale", "float", 0, 10, true, "0", "10"},
    {"sailing", "sailRateScale", "float", 0, 10, true, "0", "10"},
    {"battle", "floodingScale", "float", 0, 10, true, "0", "10"},
    {"battle", "cannonFlightScale", "float", 0, 5, true, "0", "5"},
    {"battle", "cannonDispersionScale", "float", 0, 2, true, "0", "2"},
    {"battle", "fireChanceScale", "float", 0, 10, false, "0", "10"},
    {"battle", "repairUses", "int", 0, 100, false, "0", "100"},
    {"battle", "leakRepairScale", "float", 0, 100, true, "0", "100", true},
    {"battle", "leakRepairStopped", "float", 1, 20, false, "1", "20", true},
    {"battle", "engageSeconds", "int", 0, 1800, false, "0", "1800", true},
    {"battle", "engageGrace", "int", 0, 1800, false, "0", "1800", true},
    {"battle", "engageDamage", "int", 0, 20, false, "0", "20", true},
    {"battle", "mercy", "int", 0, 5, false, "0", "5", true},
    // How a Promod round stays in daylight and where its ships start (left
    // out: sweep, random spawns at the defaults in config.cpp apply_ruleset).
    {"battle", "daylight", "daylight", 0, 0, false, "", "", true},
    {"battle", "spawnRandom", "bool", 0, 0, false, "", "", true},
    {"battle", "spawnDistanceMin", "float", 100, 5000, false, "100", "5000", true},
    {"battle", "spawnDistanceMax", "float", 100, 5000, false, "100", "5000", true},
    {"battle", "spawnGapMin", "float", 1.5, 10, false, "1.5", "10", true},
    {"battle", "spawnGapMax", "float", 1.5, 10, false, "1.5", "10", true},
    {"battle", "spawnAngle", "float", 0, 90, false, "0", "90", true},
    // How bots play when [server] bots = fill (left out: the defaults in
    // config.cpp apply_ruleset).
    {"battle", "botSkill", "float", 0, 1, false, "0", "1", true},
    {"battle", "botSkillSpread", "float", 0, 0.5, false, "0", "0.5", true},
    {"battle", "botMaxOnPlayer", "int", 0, 25, false, "0", "25", true},
    {"battle", "botRepairs", "bool", 0, 0, false, "", "", true},
    {"battle", "botMatchAim", "bool", 0, 0, false, "", "", true},
    {"battle", "botMaxMiss", "float", 0, 0.2, false, "0", "0.2", true},
};

// One battle set's values ("sets": {"<set>": {...}}).
const Spec kSetSchema[] = {
    {"sets", "teamCap", "float", 1, 10000, false, "1", "10000", true},
    {"sets", "brSpread", "float", 1, 10000, false, "1", "10000", true},
    {"sets", "bansPerTeam", "int", 0, 6, false, "0", "6", true},
    {"sets", "teamSize", "int", 1, 25, false, "1", "25", true},
    {"sets", "shipsPerRate", "rates", 0, 0, false, "", "", true},
    {"sets", "copiesPerShip", "int", 1, 25, false, "1", "25", true},
    {"sets", "pickMode", "pickMode", 0, 0, false, "", "", true},
    {"sets", "guns", "guns", 0, 0, false, "", "", true},
    {"sets", "upgradeSlots", "int", 0, 3, false, "0", "3", true},
    {"sets", "bookSlots", "int", 0, 5, false, "0", "5", true},
    {"sets", "perkSlots", "int", 0, 5, false, "0", "5", true},
};
constexpr double kMaxItemFactor = 3;
constexpr std::size_t kMaxItems = 200;
const char* const kSections[] = {"format", "sailing", "battle"};

fs::path& ruleset_dir() {
    static fs::path folder;
    return folder;
}

json check(const Spec& spec, const json& value, const std::string& prefix = "") {
    const std::string where = (prefix.empty() ? std::string(spec.section) : prefix) + "." + spec.key;
    const std::string kind = spec.kind;
    if (kind == "bool") {
        if (!value.is_boolean()) throw PromodError(where + " must be true or false");
        return value;
    }
    if (kind == "banner") {
        if (!(value.is_string() && (value == "captain" || value == "rotating")))
            throw PromodError(where + " must be 'captain' or 'rotating'");
        return value;
    }
    if (kind == "banOrder") {
        if (!(value.is_string() && (value == "first" || value == "interleaved")))
            throw PromodError(where + " must be 'first' or 'interleaved'");
        return value;
    }
    if (kind == "pickMode") {
        if (!(value.is_string() && (value == "draft" || value == "free")))
            throw PromodError(where + " must be 'draft' or 'free'");
        return value;
    }
    if (kind == "guns") {
        // Which families there are, and which rates the set has, is checked at start.
        if (!value.is_object() || value.empty())
            throw PromodError(where + " must name a gun family per rate: {\"1\": \"navy\", \"3\": \"long\"}");
        for (const auto& [rate, family] : value.items()) {
            if (rate != "fallback" && (rate.size() != 1 || rate[0] < '1' || rate[0] > '7'))
                throw PromodError(where + ": '" + rate + "' is not a rate, 1 to 7, or 'fallback'");
            if (!family.is_string() || family.get<std::string>().empty()) throw PromodError(where + "." + rate + " must name a gun family");
        }
        return value;
    }
    if (kind == "rates") {
        long long total = 0;
        if (!value.is_object() || value.empty())
            throw PromodError(where + " must name ships per rate: {\"1\": 2, \"2\": 2, \"3\": 4}");
        for (const auto& [rate, count] : value.items()) {
            if (rate.size() != 1 || rate[0] < '1' || rate[0] > '7')
                throw PromodError(where + ": '" + rate + "' is not a rate, 1 to 7");
            if (!count.is_number_integer() || count.get<double>() < 1 || count.get<double>() > 25)
                throw PromodError(where + "." + rate + " must be 1-25 ships");
            total += count.get<long long>();
        }
        if (total > 25) throw PromodError(where + " has " + std::to_string(total) + " ships; a team has at most 25");
        return value;
    }
    if (kind == "daylight") {
        if (!(value.is_string() && (value == "sweep" || value == "hold")))
            throw PromodError(where + " must be 'sweep' or 'hold'");
        return value;
    }
    if (kind == "model") {
        if (!(value.is_string() && (value == "nostalgia" || value == "legacy")))
            throw PromodError(where + " must be 'nostalgia' or 'legacy'");
        return value;
    }
    if (kind == "int" && !value.is_number_integer()) throw PromodError(where + " must be a whole number");
    if (kind == "float" && !value.is_number()) throw PromodError(where + " must be a number");
    const double number = value.get<double>();
    if (!(spec.exclusive ? number > spec.low : number >= spec.low) || !(number <= spec.high))
        throw PromodError(spec.exclusive ? where + " must be above " + spec.low_text + " and at most " + spec.high_text
                                         : where + " must be " + spec.low_text + "-" + spec.high_text);
    return value;
}

// A set's battle size: what the host wrote must fit together. Returns the
// ships per team.
long long check_size(json& kept, const std::string& where) {
    const bool free = get(kept, "pickMode", json("draft")) == json("free");
    long long per_rate = 0;
    if (kept.contains("shipsPerRate"))
        for (const auto& [rate, count] : kept["shipsPerRate"].items()) per_rate += count.get<long long>();
    const long long size = kept.contains("teamSize") ? kept["teamSize"].get<long long>() : per_rate ? per_rate : 5;
    if (per_rate && per_rate != size)
        throw PromodError(where + ".shipsPerRate has " + std::to_string(per_rate) + " ships, but teamSize is " + std::to_string(size));
    if (!per_rate && size != 5 && !free)
        throw PromodError(where + ": a draft of " + std::to_string(size) + " ships needs shipsPerRate (which rates, and how many of each)");
    if (free && get(kept, "bansPerTeam", json(0)).get<long long>() > 0)
        throw PromodError(where + ": pickMode 'free' has no bans; leave out bansPerTeam or use 'draft'");
    if (per_rate || size != 5 || free) kept["teamSize"] = size;
    return size;
}

// JSON equality: numbers by value, true is not 1 (ruleset.py same).
bool same(const json& a, const json& b) { return a.is_boolean() == b.is_boolean() && a == b; }

struct Parsed {
    std::string label;
    json values, sets = json::object(), items = json::object();
};

// "items": {"<template id>": {"<ATTRIBUTE>" or "*": factor}}: each factor
// scales that effect of the item (both its absolute and its percentage
// part), 0 to 3. Which item has which effect is checked at start, against
// the game data.
json parse_items(const json& given, const std::string& where, json& values, std::size_t& count) {
    if (!given.is_object()) throw PromodError(where + " must be an object");
    static const std::regex id("[1-9][0-9]{0,9}"), attribute("[A-Z0-9_]{1,64}|\\*");
    json out = json::object();
    for (const auto& [item, effects] : given.items()) {
        if (!std::regex_match(item, id)) throw PromodError(where + ": '" + item + "' is not an item id");
        if (!effects.is_object() || effects.empty())
            throw PromodError(where + "." + item + " must name effects: {\"ATTRIBUTE\" or \"*\": factor}, or {\"offered\": false}");
        for (const auto& [name, factor] : effects.items()) {
            const std::string at = where + "." + item + "." + name;
            if (name == "offered") {  // false: nobody may fit it; true, in a set: this set has it again
                if (!factor.is_boolean()) throw PromodError(at + " must be true or false");
                out[item][name] = factor;
                values[at] = factor;
                continue;
            }
            if (!std::regex_match(name, attribute)) throw PromodError(at + ": not an effect name (upper case, or *)");
            if (!factor.is_number() || factor.is_boolean() || factor.get<double>() < 0 || factor.get<double>() > kMaxItemFactor)
                throw PromodError(at + " must be a factor 0-3");
            if (++count > kMaxItems) throw PromodError("at most 200 item values in a ruleset");
            out[item][name] = factor;
            values[at] = factor;
        }
    }
    return out;
}

Parsed parse(const json& document, const std::set<std::string>& set_ids) {
    if (!document.is_object()) throw PromodError("a ruleset must be a JSON object");
    const json version = get(document, "schemaVersion", json());
    if (!(version.is_number() && !version.is_boolean() && version.get<double>() == 1))
        throw PromodError("schemaVersion must be 1");
    const json label = get(document, "label", json());
    const std::string text = label.is_string() ? trim(label.get<std::string>()) : "";
    if (!label.is_string() || utf8_length(text) < 1 || utf8_length(text) > 48)
        throw PromodError("label must be text, 1-48 characters");
    // Python sorts the unknown keys; json's object keys are already sorted.
    for (const auto& item : document.items()) {
        const std::string& key = item.key();
        if (key != "schemaVersion" && key != "label" && key != "note" && key != "format" && key != "sailing" &&
            key != "battle" && key != "sets" && key != "items")
            throw PromodError("unknown key '" + key + "'");
    }
    json values = json::object();
    for (const char* section : kSections) {
        const json given = get(document, section, json());
        if (!given.is_object()) throw PromodError(std::string(section) + " must be an object");
        for (const auto& item : given.items()) {
            bool known = false;
            for (const Spec& spec : kSchema) known = known || (spec.section == std::string(section) && item.key() == spec.key);
            if (!known) throw PromodError("unknown key " + std::string(section) + "." + item.key());
        }
        for (const Spec& spec : kSchema) {
            if (spec.section != std::string(section)) continue;
            if (!given.contains(spec.key)) {
                if (spec.optional) continue;
                throw PromodError(std::string(section) + "." + spec.key + " is missing");
            }
            values[std::string(section) + "." + spec.key] = check(spec, given.at(spec.key));
        }
    }
    const auto pair_ordered = [&](const char* low, const char* high) {
        const double a = values.contains(low) ? values.at(low).get<double>() : -1;
        const double b = values.contains(high) ? values.at(high).get<double>() : -1;
        if (a >= 0 && b >= 0 && a > b) throw PromodError(std::string(low) + " must not be above " + high);
    };
    pair_ordered("battle.spawnDistanceMin", "battle.spawnDistanceMax");
    pair_ordered("battle.spawnGapMin", "battle.spawnGapMax");
    Parsed out{text, values};
    std::size_t items = 0;
    std::map<std::string, long long> sizes;
    for (const std::string& id : set_ids) sizes[id] = 5;
    const json sets = get(document, "sets", json::object());
    if (!sets.is_object()) throw PromodError("sets must be an object");
    for (const auto& [set, given] : sets.items()) {
        if (!set_ids.count(set)) {
            std::string known;
            for (const std::string& id : set_ids) known += (known.empty() ? "" : ", ") + id;
            throw PromodError("sets." + set + ": no such battle set (" + known + ")");
        }
        if (!given.is_object()) throw PromodError("sets." + set + " must be an object");
        json kept = json::object();
        for (const auto& [key, value] : given.items()) {
            const std::string where = "sets." + set;
            if (key == "items") {
                kept["items"] = parse_items(value, where + ".items", out.values, items);
                continue;
            }
            const Spec* spec = nullptr;
            for (const Spec& each : kSetSchema)
                if (key == each.key) spec = &each;
            if (!spec)
                throw PromodError("unknown key " + where + "." + key +
                                  " (teamSize, shipsPerRate, copiesPerShip, pickMode, teamCap, brSpread, bansPerTeam, guns, "
                                  "upgradeSlots, bookSlots, perkSlots, items)");
            kept[key] = check(*spec, value, where);
            out.values[where + "." + key] = value;
        }
        sizes[set] = check_size(kept, "sets." + set);
        out.sets[set] = kept;
    }
    long long largest = 0;
    for (const auto& [set, size] : sizes) largest = std::max(largest, size);
    if (values.at("format.minPerTeam").get<long long>() > largest)
        throw PromodError("format.minPerTeam must be 1-" + std::to_string(largest) + ", the largest team of this ruleset");
    if (document.contains("items")) out.items = parse_items(document.at("items"), "items", out.values, items);
    return out;
}

std::string combined(const std::map<std::string, std::string>& digests) {
    std::string text;
    for (const auto& [name, digest] : digests) text += name + std::string(1, '\0') + digest + "\n";
    return sha256_hex(text);
}

void compare(Ruleset& ruleset, const fs::path& official_path) {
    json official;
    try {
        official = json::parse(read_file(official_path));
    } catch (const std::exception&) {
        official = json::object();
    }
    const json entry = official.is_object() ? get(official, ruleset.id, json()) : json();
    if (!entry.is_object()) {
        ruleset.modified = true;
        ruleset.changed.clear();
        return;
    }
    ruleset.modified = get(entry, "hash", json()) != json(ruleset.hash);
    std::vector<std::string> changed;
    const json shipped = get(entry, "values", json::object());
    for (const auto& item : ruleset.values.items()) {
        const bool known = shipped.is_object() && shipped.contains(item.key());
        if (!known || !same(shipped.at(item.key()), item.value())) {
            const std::string before = known ? shipped.at(item.key()).dump() : "-";
            changed.push_back(item.key() + " " + before + "\xE2\x86\x92" + item.value().dump());
        }
    }
    const json digests = get(entry, "files", json::object());
    for (const char* name : kRuleFiles)
        if (get(digests, name, json()) != json(ruleset.digests.at(name))) changed.push_back(std::string("file ") + name);
    if (changed.size() > kMaxChanged) changed.resize(kMaxChanged);
    ruleset.changed = changed;
}

}  // namespace

json Ruleset::info() const {
    return json{{"id", id}, {"label", label}, {"hash", hash}, {"modified", modified}, {"changed", changed}};
}

fs::path ruleset_root() { return server_root() / "rulesets"; }

std::vector<std::string> available_rulesets(const fs::path& root, const std::optional<fs::path>& extra) {
    std::set<std::string> found;
    for (const std::optional<fs::path>& folder : {extra, std::optional<fs::path>(root)}) {
        std::error_code error;
        if (!folder || !fs::is_directory(*folder, error)) continue;
        for (const auto& entry : fs::directory_iterator(*folder, error))
            if (fs::is_regular_file(entry.path() / "ruleset.json")) found.insert(entry.path().filename().u8string());
    }
    return {found.begin(), found.end()};
}

std::string rule_digest(const fs::path& path) {
    const std::string bytes = read_file(path);
    std::string folded;
    folded.reserve(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i)
        if (!(bytes[i] == '\r' && i + 1 < bytes.size() && bytes[i + 1] == '\n')) folded += bytes[i];
    return sha256_hex(folded);
}

Ruleset load_ruleset(const std::string& id, const fs::path& root, const std::optional<fs::path>& data,
                     const std::optional<fs::path>& extra) {
    static const std::regex valid("[a-z0-9_-]{1,32}");
    if (!std::regex_match(id, valid))
        throw PromodError("ruleset '" + id + "': use lower-case letters, digits, - and _ (at most 32)");
    fs::path folder = root / id;
    if (extra && fs::is_regular_file(*extra / id / "ruleset.json")) folder = *extra / id;
    const fs::path source = folder / "ruleset.json";
    if (!fs::is_regular_file(source)) {
        std::string found;
        for (const std::string& name : available_rulesets(root, extra)) found += (found.empty() ? "" : ", ") + name;
        const std::string where = extra ? extra->u8string() + " or " + root.u8string() : root.u8string();
        throw PromodError("ruleset '" + id + "' not found in " + where + " (found: " + (found.empty() ? "none" : found) +
                          ")");
    }
    json document;
    try {
        document = json::parse(read_file(source));
    } catch (const std::exception& error) {
        throw PromodError(source.u8string() + ": " + error.what());
    }
    const fs::path shared = data ? *data : data_dir();
    // Promod's books, perks, upgrades, guns, draft and sailing table are the
    // same on every server: a ruleset changes values only.
    for (const char* name : kRuleFiles)
        if (fs::exists(folder / name))
            throw PromodError("ruleset '" + id + "': " + (folder / name).u8string() +
                              ": rule files can't be replaced; Promod's items, guns and draft are the same on every "
                              "server. Change values in ruleset.json instead (see docs/hosts/Hosting a server.md)");
    std::set<std::string> set_ids;
    try {
        const json draft = read_json(shared / "draft_rules.json");
        for (const auto& [set, spec] : draft.at("sets").items()) set_ids.insert(set);
    } catch (const std::exception& error) {
        throw PromodError("ruleset '" + id + "': " + (shared / "draft_rules.json").u8string() + ": " + error.what());
    }
    Ruleset ruleset;
    try {
        Parsed parsed = parse(document, set_ids);
        ruleset.label = parsed.label;
        ruleset.values = parsed.values;
        ruleset.sets = parsed.sets;
        ruleset.items = parsed.items;
    } catch (const PromodError& error) {
        throw PromodError(source.u8string() + ": " + error.what());
    }
    ruleset.id = id;
    ruleset.folder = folder;
    for (const char* name : kRuleFiles) {
        const fs::path path = shared / name;
        if (!fs::is_regular_file(path)) throw PromodError("ruleset '" + id + "': " + path.u8string() + " missing");
        ruleset.files[name] = path;
    }
    ruleset.digests["ruleset.json"] = rule_digest(source);
    for (const auto& [name, path] : ruleset.files) ruleset.digests[name] = rule_digest(path);
    ruleset.hash = combined(ruleset.digests);
    compare(ruleset, root / "official.json");
    return ruleset;
}

json draft_with_values(json rules, const Ruleset& ruleset) {
    const auto value = [&](const char* key) -> const json* {
        const auto found = ruleset.values.find(key);
        return found == ruleset.values.end() ? nullptr : &*found;
    };
    const std::pair<const char*, const char*> phases[] = {
        {"format.banSeconds", "bans"}, {"format.pickSeconds", "pick"}, {"format.claimSeconds", "claim"},
        {"format.loadoutSeconds", "loadout"}, {"format.freePickSeconds", "freePick"}};
    for (const auto& [key, phase] : phases)
        if (const json* given = value(key)) rules["phaseSeconds"][phase] = *given;
    if (const json* given = value("format.hiddenBans")) rules["hiddenBans"] = *given;
    if (const json* given = value("format.banner")) rules["banner"] = *given;
    if (const json* given = value("format.banOrder")) rules["banOrder"] = *given;
    const std::pair<const char*, const char*> engagement[] = {
        {"battle.engageSeconds", "seconds"}, {"battle.engageGrace", "grace"}, {"battle.engageDamage", "damage"},
        {"battle.mercy", "mercy"}};
    for (const auto& [key, field] : engagement)
        if (const json* given = value(key)) rules["engagement"][field] = *given;
    for (const auto& [set, given] : ruleset.sets.items()) {
        json& spec = rules["sets"][set];
        for (const char* key : {"teamCap", "brSpread", "teamSize", "copiesPerShip", "pickMode", "guns"})
            if (given.contains(key)) spec[key] = given.at(key);
        // A size of the host's own with no limit named: the limits are worked out (fitting_limits).
        if (given.contains("teamSize") && !given.contains("teamCap")) {
            spec["autoCap"] = true;
            if (given.contains("brSpread")) spec["ownSpread"] = true;
        }
        if (given.contains("shipsPerRate")) {
            // The set's own three rates still say which guns and slots a ship gets.
            spec["places"] = spec.at("rates");
            spec["shipsPerRate"] = given.at("shipsPerRate");
            spec["rates"] = json::array();
            for (const auto& [rate, count] : given.at("shipsPerRate").items()) spec["rates"].push_back(std::stoll(rate));
        } else if (get(spec, "pickMode", json("draft")) == json("free")) {
            spec["anyRate"] = given.at("teamSize");
        }
        if (given.contains("bansPerTeam")) {
            const long long per = given.at("bansPerTeam").get<long long>();
            if (!spec.contains("bans") || spec["bans"].is_null()) spec["bans"] = json::object();
            spec["bans"]["perTeam"] = per;
        }
    }
    return rules;
}

json class_rules_with_values(json document, const Ruleset& ruleset) {
    const std::pair<const char*, std::pair<const char*, const char*>> slots[] = {
        {"upgradeSlots", {"modules", "maxSlots"}}, {"bookSlots", {"books", "maxSlots"}}, {"perkSlots", {"perks", "maxPerks"}}};
    for (const auto& [set, given] : ruleset.sets.items())
        for (const char* place : {"largest", "middle", "smallest"})
            for (const auto& [key, field] : slots)
                if (given.contains(key)) document["sets"][set][place][field.first][field.second] = given.at(key);
    // Items the host turned off, by set: the ruleset's own, then the set's over them.
    const json draft = read_json(rule_file("draft_rules.json"));
    for (const auto& [set, spec] : draft.at("sets").items()) {
        std::map<long long, bool> offered;
        const auto take = [&](const json& items) {
            for (const auto& [item, effects] : items.items())
                if (effects.contains("offered")) offered[std::stoll(item)] = effects.at("offered").get<bool>();
        };
        take(ruleset.items);
        const auto found = ruleset.sets.find(set);
        if (found != ruleset.sets.end() && found->contains("items")) take(found->at("items"));
        for (const auto& [item, on] : offered)
            if (!on)
                for (const char* place : {"largest", "middle", "smallest"})
                    for (const char* kind : {"modules", "books", "perks"}) document["sets"][set][place][kind]["off"].push_back(item);
    }
    return document;
}

ItemScales item_scales(const Ruleset& ruleset, const std::string& set) {
    ItemScales out;
    const auto take = [&](const json& items) {
        for (const auto& [item, effects] : items.items())
            for (const auto& [name, factor] : effects.items())
                if (name != "offered") out[std::stoll(item)][name] = factor.get<double>();
    };
    take(ruleset.items);
    const auto found = ruleset.sets.find(set);
    if (found != ruleset.sets.end() && found->contains("items")) take(found->at("items"));
    return out;
}

void set_ruleset_dir(const fs::path& folder) { ruleset_dir() = folder; }

fs::path rule_file(const std::string& name) {
    const fs::path& folder = ruleset_dir();
    if (!folder.empty() && fs::is_regular_file(folder / name)) return folder / name;
    return data_dir() / name;
}

}  // namespace promod
