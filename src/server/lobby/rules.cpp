#include "rules.h"
#include "ruleset.h"

#include "numbers.h"

#include <algorithm>
#include <sstream>

namespace promod {

namespace {

constexpr int kPlaces = 9;  // billionths
const char* const kPlaces3[] = {"largest", "middle", "smallest"};

std::vector<std::string> words(const char* text) {
    std::istringstream in(text);
    std::vector<std::string> out;
    for (std::string word; in >> word;) out.push_back(word);
    return out;
}

// Naval.Model.Design.SlotIdSplitter (native ship_attributes.cpp split_slot).
const std::map<std::string, std::vector<std::string>>& splits() {
    static const auto table = [] {
        std::map<std::string, std::vector<std::string>> out;
        out["ARMOR_ALL_SIDES"] = {"ARMOR_FRONT", "ARMOR_LEFT", "ARMOR_RIGHT", "ARMOR_BACK"};
        for (int n = 1; n <= 4; ++n)
            out["DECK_" + std::to_string(n)] = {"DECK_" + std::to_string(n) + "_LEFT", "DECK_" + std::to_string(n) + "_RIGHT"};
        std::vector<std::string> all;
        for (const char* side : {"LEFT", "RIGHT"})
            for (int n = 1; n <= 4; ++n) all.push_back("DECK_" + std::to_string(n) + "_" + side);
        for (const char* name : {"DECK_FRONT", "DECK_2_FRONT", "DECK_3_FRONT", "DECK_4_FRONT", "DECK_BACK", "DECK_2_BACK",
                                 "DECK_3_BACK", "DECK_4_BACK", "DECK_CENTRAL"})
            all.push_back(name);
        out["DECK_ALL"] = all;
        return out;
    }();
    return table;
}

const std::map<std::string, int>& directions() {
    static const auto table = [] {
        std::map<std::string, int> out;
        for (const auto& name : words(
                 "ARMOR_THICKNESS CANNON_BASIC_DAMAGE CANNON_BASIC_PENETRATION CANNON_DISPERSION_REDUCTION_SPEED "
                 "CANNON_MAX_ANGLE CANNON_MIN_ANGLE CREW_DAMAGE_RECEIVED_DECREASE_PERCENT CREW_TRANSFER_SPEED "
                 "FIREZONE_HORIZONTAL_ROTATION_SPEED FIREZONE_MAX_HORIZONTAL_ANGLE FIRE_DECREASE_RATE "
                 "HOLE_DECREASE_RATE MAST_BOTTOM_SECTION_HP MAST_MIDDLE_SECTION_HP MAST_TOP_SECTION_HP "
                 "MAST_PHYSICS_JIB_SAIL_FORCE_BONUS MAST_PHYSICS_MAIN_SAIL_FORCE_BONUS "
                 "MAST_PHYSICS_SPANKER_SAIL_FORCE_BONUS MAST_THICKNESS MODULE_BASE_HP RAM_DECREASE_RATE "
                 "REPAIR_PERCENT RHEA_TURN_SPEED SAIL_DECREASING_SPEED SHIP_ACCELERATION_MODIFIER "
                 "SHIP_MAX_SPEED SHIP_PHYSICS_ACC_COEF SHIP_TURNING_SPEED SHIP_TURNING_SPEED_RHEAS "
                 "WATER_PUMP_BAILING PERK_PUMP_WATER_BAILING_MODIFIER PERK_START_ALL_GUNS_LOADED"))
            out[name] = 1;
        for (const auto& name : words(
                 "CANNON_CREW_REQUIRED CANNON_DISPERSION_PER100M CANNON_DISPERSION_VERTICAL_PER100M "
                 "CANNON_RELOAD_TIME REPAIR_MODULE_TIME RUDDER_HALFTURN_TIME SAILING_CREW_REQUIRED "
                 "SHIP_MAX_ROLL_ANGLE SHIP_REPAIR_ARMOR_CREW_REQUIREMENT SHIP_REPAIR_SAIL_CREW_REQUIREMENT "
                 "SHIP_STRUCTURE_LEAKS_PER_SECOND MAST_DAMAGE_MODIFIER PERK_SAIL_DAMAGE_MODIFIER "
                 "PERK_HEEL_DEGREES_MODIFIER PERK_EMERGENCY_REPAIR_COOLDOWN_MODIFIER "
                 "PERK_MORTAR_RELOAD_TIME_MODIFIER PERK_MORTAR_DISPERSION_MODIFIER "
                 "PERK_CARRONADE_DISPERSION_MODIFIER PERK_REPAIR_REDUCE_TIMER_ARMOR "
                 "PERK_REPAIR_REDUCE_TIMER_SAILS PERK_REPAIR_REDUCE_TIMER_CREW"))
            out[name] = -1;
        return out;
    }();
    return table;
}

const std::set<std::string> kContextual = {"FIRE_PROBABILITY", "FIRE_INCREASE_RATE", "POWDER_RADIUS",
                                           "SHIP_DECELERATION_MODIFIER", "SHIP_PHYSICS_DEC_COEF"};

bool ends_with(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

long long value_of(const EffectVector& vector, const EffectKey& key) {
    const auto found = vector.find(key);
    return found == vector.end() ? 0 : found->second;
}

EffectVector penalties(const EffectVector& vector) {
    EffectVector out;
    for (const auto& [key, value] : vector)
        if (value < 0 && key.extreme.empty()) out[key] = value;
    return out;
}

// (no worse everywhere, better somewhere) for a against b, plus extra pairs.
std::pair<bool, bool> compare(const EffectVector& a, const EffectVector& b,
                              const std::vector<std::pair<long long, long long>>& extra = {}) {
    bool no_worse = true, better = false;
    const auto pair = [&](long long x, long long y) {
        no_worse = no_worse && x >= y;
        better = better || x > y;
    };
    for (const auto& [key, value] : a) pair(value, value_of(b, key));
    for (const auto& [key, value] : b)
        if (!a.count(key)) pair(0, value);
    for (const auto& [x, y] : extra) pair(x, y);
    return {no_worse, better};
}

bool outclassed(long long item, long long other, const std::map<long long, EffectVector>& vecs,
                const std::vector<std::pair<long long, long long>>& extra = {}) {
    const auto [no_worse, better] = compare(vecs.at(other), vecs.at(item), extra);
    return no_worse && (better || other < item);
}

}  // namespace

bool inert_attribute(const std::string& attribute) {
    if (directions().count(attribute)) return false;
    for (const char* prefix : {"AXES_", "BARRICADES_", "BOARDING_", "DECK_GUNS_", "GRENADES_", "GROG_", "HANDBOOK_",
                               "LADDERS_", "MARINES_", "MUSKETS_", "PREPARATION_BONUS", "SHIP_BOARDING_", "PERK_"})
        if (starts_with(attribute, prefix)) return true;
    return ends_with(attribute, "_OW");
}

Vectors effect_vectors(const std::vector<long long>& ids, const Modifiers& modifiers) {
    Vectors out;
    const std::set<long long> unique(ids.begin(), ids.end());
    for (long long item : unique) {
        EffectVector vector;
        std::set<std::string> reasons;
        const auto rows = modifiers.find(item);
        if (rows != modifiers.end()) {
            for (const ModifierRow& row : rows->second) {
                if ((!row.absolute && !row.percentage) || inert_attribute(row.attribute)) continue;
                const auto direction = directions().find(row.attribute);
                const bool contextual = kContextual.count(row.attribute) != 0;
                if (direction == directions().end() && !contextual) {
                    reasons.insert(row.attribute + ": unclassified effect");
                    continue;
                }
                const auto split = splits().find(row.slot);
                const std::vector<std::string> parts = split == splits().end() ? std::vector<std::string>{row.slot} : split->second;
                for (const std::string& part : parts) {
                    for (const auto& [unit, value] : {std::pair<const char*, double>{"absolute", row.absolute},
                                                      std::pair<const char*, double>{"percent", row.percentage}}) {
                        if (!value) continue;
                        const long long amount = scaled_float(value, kPlaces);
                        if (contextual) {
                            vector[{part, row.attribute, unit, "most"}] += amount;
                            vector[{part, row.attribute, unit, "least"}] -= amount;
                        } else {
                            vector[{part, row.attribute, unit, ""}] += amount * direction->second;
                        }
                    }
                }
            }
        }
        EffectVector nonzero;
        for (const auto& [key, value] : vector)
            if (value) nonzero[key] = value;
        out.vectors[item] = std::move(nonzero);
        if (!reasons.empty()) out.held[item] = std::vector<std::string>(reasons.begin(), reasons.end());
    }
    return out;
}

LeadersResult leaders(const std::vector<long long>& ids, const Modifiers& modifiers) {
    const Vectors v = effect_vectors(ids, modifiers);
    const auto& vecs = v.vectors;
    const auto& held = v.held;
    std::map<EffectKey, long long> best;
    for (const auto& [item, vector] : vecs)
        for (const auto& [key, value] : vector)
            if (value > value_of(best, key)) best[key] = value;
    std::map<EffectKey, std::vector<long long>> groups;
    for (const auto& [key, value] : best) {
        std::vector<long long> group;
        for (const auto& [item, vector] : vecs)
            if (vector.count(key) && vector.at(key) == value) group.push_back(item);
        groups[key] = group;
    }
    for (auto& [key, group] : groups) {
        const std::vector<long long> original = group;
        std::vector<long long> kept;
        for (long long item : original) {
            bool out = false;
            for (long long other : original) {
                if (other == item || held.count(other) || held.count(item)) continue;
                // Tied for the best: the worse penalties go.
                const auto [no_worse, better] = compare(penalties(vecs.at(other)), penalties(vecs.at(item)));
                if ((no_worse && better) || outclassed(item, other, vecs)) {
                    out = true;
                    break;
                }
            }
            if (!out) kept.push_back(item);
        }
        group = kept;
    }
    std::set<long long> keep;
    for (const auto& [item, reasons] : held) keep.insert(item);
    for (const auto& [key, group] : groups) keep.insert(group.begin(), group.end());
    LeadersResult result;
    result.keep.assign(keep.begin(), keep.end());
    for (long long item : result.keep) {
        auto& list = result.wins[item];
        for (const auto& [key, group] : groups)
            if (std::find(group.begin(), group.end(), item) != group.end()) list.push_back(key);
    }
    result.held = held;
    return result;
}

std::vector<long long> undominated(const std::vector<long long>& ids, const Modifiers& modifiers,
                                   const std::map<long long, long long>& cost, long long budget) {
    const Vectors v = effect_vectors(ids, modifiers);
    std::vector<long long> pool;
    for (const auto& [item, vector] : v.vectors)
        if ((!vector.empty() || v.held.count(item)) && cost.at(item) <= budget) pool.push_back(item);
    std::vector<long long> keep;
    for (long long item : pool) {
        if (v.held.count(item)) {
            keep.push_back(item);
            continue;
        }
        bool beaten = false;
        for (long long other : pool) {
            if (other == item || v.held.count(other)) continue;
            if (outclassed(item, other, v.vectors, {{-cost.at(other), -cost.at(item)}})) {
                beaten = true;
                break;
            }
        }
        if (!beaten) keep.push_back(item);
    }
    std::sort(keep.begin(), keep.end());
    return keep;
}

// -- class rules -------------------------------------------------------

const char* place(const std::vector<long long>& rates, long long rate) {
    const auto found = std::find(rates.begin(), rates.end(), rate);
    return found == rates.end() ? nullptr : kPlaces3[std::min<std::ptrdiff_t>(found - rates.begin(), 2)];
}

std::pair<long long, long long> ClassPolicy::caps() const {
    return {py_int(rule.at("modules").at("maxSlots")), py_int(rule.at("books").at("maxSlots"))};
}

long long ClassPolicy::perk_points() const { return py_int(rule.at("perks").at("points")); }
long long ClassPolicy::max_perks() const { return py_int(rule.at("perks").at("maxPerks")); }

std::optional<long long> ClassPolicy::perk_level() const {
    const json& level = get(rule.at("perks"), "level", json());
    if (level.is_null()) return std::nullopt;
    return py_int(level);
}

static bool in_list(const json& list, long long id) {
    if (!list.is_array()) return false;
    for (const json& value : list)
        if (value.is_number_integer() && value.get<long long>() == id) return true;
    return false;
}

bool ClassPolicy::off(const std::string& kind, long long item_id) const {
    return in_list(get(rule.at(kind), "off", json()), item_id);
}

std::string ClassPolicy::rejection(const std::string& kind, long long item_id) const {
    return off(kind, item_id) ? "turned off on this server" : class_rejection(kind, item_id);
}

std::string ClassPolicy::class_rejection(const std::string& kind, long long item_id) const {
    const json& spec = rule.at(kind);
    if (in_list(spec.at("deny"), item_id)) return "excluded for this class";
    if (!spec.at("allow").is_null() && !in_list(spec.at("allow"), item_id)) return "outside this class allowlist";
    std::vector<std::string> blocked;
    const auto& effects = rules->effects(item_id);
    for (const json& group : spec.at("blockedEffects"))
        if (effects.count(group.get<std::string>())) blocked.push_back(group.get<std::string>());
    std::sort(blocked.begin(), blocked.end());
    blocked.erase(std::unique(blocked.begin(), blocked.end()), blocked.end());
    if (!blocked.empty()) {
        std::string text = "forbidden bonus for this class: ";
        for (std::size_t i = 0; i < blocked.size(); ++i) text += (i ? ", " : "") + blocked[i];
        return text;
    }
    if (kind == "perks" && perks_kept && !perks_kept->count(item_id))
        return "not offered to this class: another level, no battle effect, beyond its points or outclassed for its cost";
    return "";
}

ClientText ClassPolicy::rejection_text(const std::string& why) {
    const std::string blocked = "forbidden bonus for this class: ";
    if (why == "turned off on this server") return client_text("item_off");
    if (why == "excluded for this class") return client_text("class_excluded");
    if (why == "outside this class allowlist") return client_text("class_allowlist");
    if (why.rfind(blocked, 0) == 0) return client_text("class_blocked_bonus", {why.substr(blocked.size())});
    if (why.rfind("not offered to this class: ", 0) == 0) return client_text("class_perk_not_offered");
    return {};
}

std::vector<const Template*> ClassPolicy::narrow(const std::string& kind, const std::vector<const Template*>& items) const {
    std::vector<const Template*> allowed;
    for (const Template* item : items)
        if (class_rejection(kind, item->id).empty()) allowed.push_back(item);
    const auto on = [&](std::vector<const Template*> items_) {
        items_.erase(std::remove_if(items_.begin(), items_.end(), [&](const Template* item) { return off(kind, item->id); }), items_.end());
        return items_;
    };
    if (!truthy(get(rule.at(kind), "cut", json(false)))) return on(allowed);
    std::vector<long long> ids;
    ids.reserve(allowed.size());
    for (const Template* item : allowed) ids.push_back(item->id);
    std::sort(ids.begin(), ids.end());
    const auto& keep = rules->cut(ids);
    std::vector<const Template*> out;
    for (const Template* item : allowed)
        if (keep.count(item->id)) out.push_back(item);
    return on(out);
}

std::optional<std::string> ClassPolicy::perk_conflict(const Economy& economy, const json& perks) const {
    if (static_cast<long long>(perks.size()) > max_perks())
        return "this class allows " + std::to_string(max_perks()) + " perks";
    std::vector<long long> ids;
    for (const json& perk : perks) {
        const std::string reason = perk.is_number_integer() ? rejection("perks", perk.get<long long>()) : "invalid officer perks";
        if (!reason.empty()) {
            std::string name = python_str(perk);
            if (perk.is_number_integer() && economy.has(perk.get<long long>())) {
                name = economy.at(perk.get<long long>()).name;
                if (starts_with(name, "Default ")) name = name.substr(8);
            }
            return name + ": " + reason;
        }
        ids.push_back(perk.get<long long>());
    }
    return promod::perk_conflict(economy, ids, perk_level() ? 1000000 : perk_points());
}

ClassRules::ClassRules(std::shared_ptr<const Economy> economy_, const std::optional<json>& document_,
                       const std::optional<fs::path>& modules)
    : economy(std::move(economy_)) {
    document = document_ ? *document_ : read_json(rule_file("class_rules.json"));
    if (document.value("schemaVersion", json()) != 1) throw PromodError("unsupported class rules");
    modifiers = read_modifiers(modules);
    check();
}

const std::set<std::string>& ClassRules::effects(long long item_id) const {
    const auto cached = effects_.find(item_id);
    if (cached != effects_.end()) return cached->second;
    std::set<std::string> found;
    const auto rows = modifiers.find(item_id);
    if (rows != modifiers.end())
        for (const ModifierRow& row : rows->second)
            for (const auto& [name, attributes] : document.at("effectGroups").items()) {
                const json& direction = get(attributes, row.attribute, json());
                if ((direction == "increase" && (row.absolute > 0 || row.percentage > 0)) ||
                    (direction == "decrease" && (row.absolute < 0 || row.percentage < 0)))
                    found.insert(name);
            }
    return effects_.emplace(item_id, std::move(found)).first->second;
}

json ClassRules::rule(const std::optional<std::string>& mode, const std::string& name) const {
    json rule = document.at("classes").at(name);
    if (mode) {
        const json overlay = get(get(get(document, "sets", json::object()), *mode, json::object()), name, json::object());
        for (const auto& [kind, spec] : overlay.items())
            for (const auto& [key, value] : spec.items()) rule[kind][key] = value;
    }
    return rule;
}

std::shared_ptr<const ClassPolicy> ClassRules::policy(const std::optional<std::string>& mode, const std::string& name) const {
    const auto key = std::make_pair(mode, name);
    {
        std::lock_guard<std::mutex> guard(policies_lock_);
        const auto found = policies_.find(key);
        if (found != policies_.end()) return found->second;
    }
    auto made = make_policy(mode, name);
    std::lock_guard<std::mutex> guard(policies_lock_);
    return policies_.emplace(key, std::move(made)).first->second;
}

std::shared_ptr<const ClassPolicy> ClassRules::make_policy(const std::optional<std::string>& mode, const std::string& name) const {
    auto policy = std::make_shared<ClassPolicy>();
    policy->name = name;
    policy->rule = rule(mode, name);
    policy->key = name + "\t" + policy->rule.dump();
    policy->rules = this;
    const json& perks = policy->rule.at("perks");
    const std::optional<long long> level = policy->perk_level();
    const bool cut_perks = truthy(get(perks, "cut", json(false)));
    if (!cut_perks && !level) return policy;
    const std::string key = perks.dump();
    auto cached = perk_cuts_.find(key);
    if (cached == perk_cuts_.end()) {
        std::vector<long long> pool;
        for (const auto& [level_based, templates] : economy->officer_perk_groups())
            for (std::size_t index = 0; index < templates.size(); ++index)
                if ((!level || !level_based ||
                     static_cast<long long>(index) == std::min<long long>(*level, static_cast<long long>(templates.size())) - 1) &&
                    policy->class_rejection("perks", templates[index]).empty())
                    pool.push_back(templates[index]);
        std::map<long long, long long> cost;
        for (long long perk : pool) cost[perk] = level ? 0 : economy->officer_perk_points_spent({perk});
        const std::vector<long long> kept =
            cut_perks ? undominated(pool, modifiers, cost, py_int(perks.at("points"))) : pool;
        cached = perk_cuts_.emplace(key, std::set<long long>(kept.begin(), kept.end())).first;
    }
    policy->perks_kept = cached->second;
    return policy;
}

const std::set<long long>& ClassRules::cut(const std::vector<long long>& sorted_ids) const {
    auto cached = cuts_.find(sorted_ids);
    if (cached == cuts_.end()) {
        const LeadersResult result = leaders(sorted_ids, modifiers);
        cached = cuts_.emplace(sorted_ids, std::set<long long>(result.keep.begin(), result.keep.end())).first;
    }
    return cached->second;
}

void ClassRules::check() const {
    const json& groups = document.at("effectGroups");
    for (const auto& [name, group] : groups.items()) {
        bool ok = group.is_object() && !group.empty();
        for (const auto& [attribute, direction] : group.items()) ok = ok && (direction == "increase" || direction == "decrease");
        if (!ok) throw PromodError("invalid class-rule effect direction");
    }
    const json& classes = document.at("classes");
    if (classes.size() != 3 || !classes.contains("largest") || !classes.contains("middle") || !classes.contains("smallest"))
        throw PromodError("class rules need largest, middle and smallest");
    const json sets = get(document, "sets", json::object());
    for (const auto& [mode, by_class] : sets.items())
        for (const auto& [name, kinds] : by_class.items()) {
            bool ok = name == "largest" || name == "middle" || name == "smallest";
            for (const auto& [kind, spec] : kinds.items()) ok = ok && (kind == "modules" || kind == "books" || kind == "perks");
            if (!ok) throw PromodError(mode + ": unknown class or kind in class rules");
        }
    std::set<long long> perks;
    for (const auto& [level, templates] : economy->officer_perk_groups()) perks.insert(templates.begin(), templates.end());
    for (const auto& [mode, by_class] : sets.items())
        for (const auto& [name, kinds] : by_class.items())
            for (const auto& [kind, spec] : kinds.items())
                for (const json& id : get(spec, "off", json::array())) {
                    const long long item = id.get<long long>();
                    const long long type = economy->has(item) && economy->at(item).template_class == "ModuleTemplate"
                                               ? economy->at(item).field("ModuleType", -1) : -1;
                    if (!perks.count(item) && type != 0 && type != 1)
                        throw PromodError("ruleset items." + std::to_string(item) + ".offered: not a book, upgrade or officer perk");
                }
    std::vector<std::optional<std::string>> modes{std::nullopt};
    for (const auto& [mode, value] : sets.items()) modes.push_back(mode);
    for (const auto& mode : modes) {
        for (const char* name : kPlaces3) {
            const json rule = this->rule(mode, name);
            for (const char* kind : {"modules", "books", "perks"}) {
                const json& spec = rule.at(kind);
                for (const json& effect : spec.at("blockedEffects"))
                    if (!groups.contains(effect.get<std::string>())) throw PromodError("unknown blocked effect in class rules");
                if (!get(spec, "cut", json(false)).is_boolean() || !get(spec, "anySize", json(false)).is_boolean())
                    throw PromodError("class rules: cut and anySize are true or false");
                if (std::string(kind) == "perks") {
                    const json& level = get(spec, "level", json());
                    if (!level.is_null() &&
                        (!level.is_number_integer() || level.get<long long>() < 1 || level.get<long long>() > 5))
                        throw PromodError("class rules: perk level is 1-5");
                }
                for (const char* list : {"allow", "deny"}) {
                    const json& ids = spec.at(list);
                    if (ids.is_null()) continue;
                    std::set<std::string> seen;
                    if (!ids.is_array()) throw PromodError("invalid class-rule item list");
                    for (const json& id : ids)
                        if (!seen.insert(id.dump()).second) throw PromodError("invalid class-rule item list");
                    for (const json& id : ids) {
                        bool ok = id.is_number_integer();
                        if (ok) {
                            const long long item = id.get<long long>();
                            ok = std::string(kind) == "perks"
                                     ? perks.count(item) != 0
                                     : economy->has(item) && economy->at(item).template_class == "ModuleTemplate" &&
                                           economy->at(item).field("ModuleType", -1) == (std::string(kind) == "modules" ? 1 : 0);
                        }
                        if (!ok)
                            throw PromodError("class rules: " + python_str(id) + " is not a " +
                                              std::string(kind).substr(0, std::string(kind).size() - 1));
                    }
                }
            }
            const json& modules = rule.at("modules").at("maxSlots");
            const json& books = rule.at("books").at("maxSlots");
            if (!modules.is_number_integer() || modules.get<long long>() < 0 || modules.get<long long>() > 3 ||
                !books.is_number_integer() || books.get<long long>() < 0 || books.get<long long>() > 5)
                throw PromodError("class rules: slot caps are 0-3 modules and 0-5 books");
            const json& points = rule.at("perks").at("points");
            const json& slots = rule.at("perks").at("maxPerks");
            if (!points.is_number_integer() || points.get<long long>() < 0 ||
                points.get<long long>() > full_perk_budget(*economy) || !slots.is_number_integer() ||
                slots.get<long long>() < 0 || slots.get<long long>() > economy->officer_max_slots())
                throw PromodError("class rules: perk points or slots beyond a full captain");
        }
    }
}

}  // namespace promod
