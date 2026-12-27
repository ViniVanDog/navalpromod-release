#include "service.h"

#include "log.h"
#include "numbers.h"

#include <algorithm>
#include <tuple>

namespace promod {

namespace {

const char* const kSource = "promod_server.service";

// Both teams sail as the game's Neutral nation: maps carry no nations, and a
// captain flies the flag he picked (FlagController shows Neutral's for 0).
constexpr long long kTeamNation = 0;

bool contains(const json& list, const json& value) {
    if (!list.is_array()) return false;
    return std::find(list.begin(), list.end(), value) != list.end();
}

std::string hull_text(const json& hull) { return hull.is_string() ? hull.get<std::string>() : python_str(hull); }

const json* row_at(const json& rows, const json& slot) {
    for (const json& row : rows)
        if (row.at("slot") == slot) return &row;
    return nullptr;
}

json slot_of(const std::map<std::string, long long>& assignments, const std::string& account) {
    const auto found = assignments.find(account);
    return found == assignments.end() ? json(nullptr) : json(found->second);
}

}  // namespace

bool Pace::take(double now, double rate, double burst) {
    if (tokens < 0) tokens = burst, at = now;
    tokens = std::min(burst, tokens + std::max(0.0, now - at) * rate);
    at = now;
    if (tokens < 1) return false;
    tokens -= 1;
    return true;
}

std::string perk_name(std::string name, std::optional<long long> level) {
    if (starts_with(name, "Default ")) name = name.substr(8);
    if (level && *level) {
        const std::string suffix = " " + std::to_string(*level);
        if (name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
            name.resize(name.size() - suffix.size());
    }
    return name;
}

namespace {

// A list of template ids, or nothing (the wrong shape).
template <class Json>
std::optional<json> id_list(const Json& value, std::size_t limit) {
    if (!value.is_array() || value.size() > limit) return std::nullopt;
    json out = json::array();
    for (const auto& id : value) {
        if (!id.is_number_integer()) return std::nullopt;
        // As json::parse reads the numbers back: unsigned when not negative.
        if (id.is_number_unsigned() || id.template get<std::int64_t>() >= 0) out.push_back(id.template get<std::uint64_t>());
        else out.push_back(id.template get<std::int64_t>());
    }
    return out;
}

}  // namespace

SetLoadout Player::loadout(const std::string& set, const std::string& preset) const {
    if (!per_ship) return kit_of(set);
    SetLoadout out;
    const auto found = fittings.find(preset);
    if (found == fittings.end() || !found->second.is_object()) return out;
    const json& fitting = found->second;
    if (fitting.contains("perks"))
        if (const auto ids = id_list(fitting.at("perks"), kProfilePerks)) out.perks = *ids;
    if (fitting.contains("books"))
        if (const auto ids = id_list(fitting.at("books"), kProfileBooks)) out.books = *ids;
    return out;
}

Loadout loadout_profile(const ordered_json& value) {
    Loadout out;
    if (!value.is_object()) return out;
    const auto per_ship = value.find("perShip");
    out.per_ship = per_ship != value.end() && per_ship->is_boolean() && per_ship->get<bool>();
    const auto given = value.find("fittings");
    if (given != value.end() && given->is_object()) {
        std::size_t n = 0;
        for (const auto& [preset, fitting] : given->items()) {
            if (n++ >= kProfileHulls) break;
            // json(): the same values as a round trip through dump() and parse(), keys sorted.
            if (!preset.empty() && utf8_length(preset) <= 64 && fitting.is_object()) out.fittings[preset] = json(fitting);
        }
    }
    if (out.per_ship) return out;   // its "sets" are for servers older than perShip
    const auto sets = value.find("sets");
    if (sets != value.end() && sets->is_object()) {
        std::size_t n = 0;
        for (const auto& [name, kit] : sets->items()) {
            if (n++ >= kProfileSets) break;
            if (name.empty() || utf8_length(name) > 32 || !kit.is_object()) continue;
            SetLoadout loadout;
            if (kit.contains("perks"))
                if (const auto ids = id_list(kit.at("perks"), kProfilePerks)) loadout.perks = *ids;
            if (kit.contains("books"))
                if (const auto ids = id_list(kit.at("books"), kProfileBooks)) loadout.books = *ids;
            out.sets[name] = loadout;
        }
    }
    // Before 0.2: perks per ship class and books in each fitting, one list
    // for every set.
    const auto chosen = value.find("perks");
    if (chosen != value.end() && chosen->is_object()) {
        for (const auto& [name, ids] : chosen->items()) {
            const auto list = id_list(ids, kProfilePerks);
            if (list && !list->empty()) {
                out.fallback.perks = *list;
                break;
            }
        }
    }
    if (given != value.end() && given->is_object()) {
        for (const auto& [preset, fitting] : given->items()) {
            if (!fitting.is_object() || !fitting.contains("books")) continue;
            const auto list = id_list(fitting.at("books"), kProfileBooks);
            if (!list) continue;
            bool any = false;
            for (const json& id : *list) any = any || id.get<long long>() != 0;
            if (any) {
                out.fallback.books = *list;
                break;
            }
        }
    }
    return out;
}

json loadout_pool(std::shared_ptr<const Economy> economy) {
    const json rules = load_rules();
    const Fittings fittings(economy);
    const ClassRules classes(economy);
    const std::vector<Hull> all = load_hulls(*economy);
    // Lists of choices, each written once: most ships share theirs.
    std::vector<std::vector<long long>> pools;
    const auto pool = [&](std::vector<long long> ids) {
        std::sort(ids.begin(), ids.end());
        const auto found = std::find(pools.begin(), pools.end(), ids);
        if (found != pools.end()) return static_cast<long long>(found - pools.begin());
        pools.push_back(ids);
        return static_cast<long long>(pools.size()) - 1;
    };
    std::map<std::string, std::set<long long>> offered;   // by kind, on any ship
    json sets = json::object();
    for (const auto& [mode, set] : rules.at("sets").items()) {
        std::vector<long long> rates;
        for (const json& rate : set.at("rates")) rates.push_back(py_int(rate));
        std::vector<std::pair<const Hull*, std::string>> drafted;   // with its class in the set
        for (const Hull& hull : all) {
            // The hulls a lobby drafts (Promod's constructor).
            if (!hull.battle_spawnable || hull.trader ||
                !(hull.policy == "candidate" || hull.policy == "dlc" || hull.policy == "custom"))
                continue;
            const char* name = place(rates, hull.rate);
            if (!name || !complete_preset(hull.preset) || excluded_preset(rules, mode, hull.preset)) continue;
            drafted.emplace_back(&hull, name);
        }
        // By rate, the strongest first in each.
        std::sort(drafted.begin(), drafted.end(), [](const auto& left, const auto& right) {
            const Hull *a = left.first, *b = right.first;
            return std::tie(a->rate, b->battle_rating, a->template_id) < std::tie(b->rate, a->battle_rating, b->template_id);
        });
        std::set<std::optional<long long>> levels;
        json ships = json::array();
        for (const auto& [hull, name] : drafted) {
            const auto policy = classes.policy(mode, name);
            levels.insert(policy->perk_level());
            json ship = {{"rate", hull->rate}, {"templateId", hull->template_id}, {"name", hull->name}, {"preset", hull->preset},
                         {"modules", json::array()}, {"books", json::array()}, {"perkSlots", policy->max_perks()}};
            // The batteries a lobby of this set offers (Promod::gun_families).
            const Template& design = economy->at(hull->template_id);
            const json& by_rate = rules.at("gunFamilies").at("byRate");
            const auto at = static_cast<std::size_t>(std::find(rates.begin(), rates.end(), hull->rate) - rates.begin());
            std::vector<std::string> families{by_rate.at(at).get<std::string>()};
            const std::string fallback = rules.at("gunFamilies").at("fallback");
            if (fallback != families[0]) families.push_back(fallback);
            const json batteries = fittings.cannon_modes(design, families);
            ship["guns"] = json::array();
            for (const char* battery : Fittings::kCannonModes) ship["guns"].push_back(batteries.at(battery));
            ship["gunFamily"] = fittings.families.at(families[0]).at("label");
            ship["decks"] = json::array();
            for (const Deck& deck : fittings.decks(design)) ship["decks"].push_back(Fittings::deck_place(design, deck));
            const Fittings::SlotList slots = fittings.slots(design, policy.get());
            for (const Slot& slot : *slots) {
                if (slot.kind == "cannons") continue;
                std::vector<long long> ids;
                for (const Template* item : slot.choices) ids.push_back(item->id);
                offered[slot.kind].insert(ids.begin(), ids.end());
                ship[slot.kind].push_back(pool(ids));
            }
            std::vector<long long> perks;
            for (const auto& [level_based, templates] : economy->officer_perk_groups())
                for (long long perk : templates)
                    if (policy->allows("perks", perk)) perks.push_back(perk);
            offered["perks"].insert(perks.begin(), perks.end());
            ship["perks"] = pool(perks);
            ships.push_back(ship);
        }
        // The perk level when the whole set fixes one.
        const json level = levels.size() == 1 && *levels.begin() ? json(**levels.begin()) : json(nullptr);
        sets[mode] = {{"label", set.value("label", mode)}, {"perkLevel", level}, {"ships", ships}};
    }
    // Item -> the items it cannot be fitted with, by the rules a fitting is checked with.
    std::map<long long, std::set<long long>> clashes;
    for (const auto& [kind, ids] : offered)
        for (long long a : ids)
            for (long long b : ids) {
                if (a == b) continue;
                const bool clash = kind == "perks" ? perk_conflict(*economy, {a, b}, full_perk_budget(*economy) + 1000000).has_value()
                                                   : upgrade_conflict(*economy, kind, {a, b}).has_value();
                if (clash) {
                    clashes[a].insert(b);
                    clashes[b].insert(a);
                }
            }
    json clash = json::object();
    for (const auto& [item, others] : clashes) clash[std::to_string(item)] = std::vector<long long>(others.begin(), others.end());
    return {{"schemaVersion", 2},
            {"about", "The official Promod set: for each battle set its ships, and for each ship what the official rules offer in its "
                      "module and book slots and as officer perks (numbers: lists in pools), and its guns (default, upper-deck "
                      "carronades, carronades only; a gun per deck, decks: where each stands "
                      "in the port's gun panel). clashes: items that cannot be fitted "
                      "together. Made by promod-server loadout-pool --write; do not edit."},
            {"order", rules.at("modeCycle")},
            {"pools", pools},
            {"clashes", clash},
            {"woods", rules.at("woodBuilds")},
            {"woodDefault", kDefaultWood},
            {"sets", sets}};
}

Engagement engagement_rules(const json& rules) {
    const auto block = rules.find("engagement");
    if (block == rules.end() || !block->is_object()) throw PromodError("draft rules have no engagement block");
    Engagement out;
    const std::pair<const char*, long long*> fields[] = {
        {"seconds", &out.seconds}, {"grace", &out.grace}, {"damage", &out.damage}, {"mercy", &out.mercy}};
    for (const auto& [key, field] : fields) {
        const auto value = block->find(key);
        if (value == block->end() || !value->is_number_integer() || value->get<long long>() < 0)
            throw PromodError(std::string("draft rules engagement.") + key + " must be a whole number >= 0");
        *field = value->get<long long>();
    }
    return out;
}

Promod::Promod(PromodOptions o) {
    rules = o.rules ? *o.rules : load_rules();
    maps = json::array();
    for (const json& m : load_maps(o.catalogue, o.allow_preview, &rules.at("sets")))
        if (truthy(get(m, "enabled", json()))) maps.push_back(m);
    if (!o.only_maps.empty()) {
        // [server] maps: a host (or an A/B test) keeps only these arenas.
        std::set<std::string> wanted(o.only_maps.begin(), o.only_maps.end()), known;
        for (const json& m : maps) known.insert(m.at("id").get<std::string>());
        std::string unknown;
        for (const std::string& id : wanted)
            if (!known.count(id)) unknown += (unknown.empty() ? "" : ", ") + id;
        if (!unknown.empty()) throw PromodError("[server] maps names no enabled map: " + unknown);
        json kept = json::array();
        for (const json& m : maps)
            if (wanted.count(m.at("id").get<std::string>())) kept.push_back(m);
        maps = kept;
    }
    if (maps.empty()) throw PromodError("no enabled, authored Promod maps; supply --promod-catalogue");
    // A warship arena: tutorial/starter projections, traders and presets
    // missing native designs must not become draft picks.
    const auto ready = o.preset_ready ? o.preset_ready : [](const std::string& preset) { return complete_preset(preset); };
    for (const Hull& hull : o.hulls)
        if (hull.battle_spawnable && !hull.trader &&
            (hull.policy == "candidate" || hull.policy == "dlc" || hull.policy == "custom") && ready(hull.preset))
            hulls[hull.preset] = hull;
    for (const json& name : rules.at("modeCycle"))
        for (const json& m : maps)
            if (contains(m.at("modes"), name)) {
                modes.push_back(name.get<std::string>());
                break;
            }
    if (modes.empty()) throw PromodError("no enabled map runs a battle set from the mode cycle");
    for (const json& m : maps)
        for (const json& name : m.at("modes")) check_draft(name.get<std::string>(), m);  // refuse a pool that cannot draft
    directory = o.directory;
    fs::create_directories(directory);
    ledger = std::make_unique<Ledger>(directory / "promod.sqlite3");
    fittings = std::make_unique<Fittings>(o.economy ? o.economy : Economy::load());
    class_rules = std::make_unique<ClassRules>(fittings->economy, o.class_rules);
    // Rulesets tune what the woods do (itemScales), not which there are.
    wood_builds = read_json(data_dir() / "draft_rules.json").at("woodBuilds");
    if (rules.contains("woodBuilds") && rules.at("woodBuilds") != wood_builds)
        throw PromodError("wood builds are fixed; tune their item effects instead");
    if (!wood_builds.contains(kDefaultWood)) throw PromodError("draft_rules.json has no default wood build");
    for (const auto& [key, pair] : wood_builds.items()) {
        if (!pair.is_array() || pair.size() != 2) throw PromodError("wood build " + key + " is not a frame and a planking");
        for (const auto& id : pair)
            if (!id.is_number_integer() || !class_rules->modifiers.count(id.get<long long>()))
                throw PromodError("wood build " + key + " names an unknown module " + id.dump());
    }
    // The ruleset's item values: each names an item of the game and an
    // effect it has ("*": all of them).
    for (const auto& [set, scales] : o.item_scales)
        for (const auto& [item, effects] : scales) {
            const auto rows = class_rules->modifiers.find(item);
            if (rows == class_rules->modifiers.end())
                throw PromodError("ruleset items." + std::to_string(item) + ": not an item with effects in this game");
            for (const auto& [effect, factor] : effects) {
                bool has = effect == "*";
                for (const ModifierRow& row : rows->second) has = has || row.attribute == effect;
                if (!has)
                    throw PromodError("ruleset items." + std::to_string(item) + "." + effect + ": " +
                                      fittings->economy->at(item).name + " has no such effect");
            }
        }
    item_scales = o.item_scales;
    const json guns = get(rules, "gunFamilies", json());
    if (truthy(guns)) {
        json names = guns.at("byRate");
        names.push_back(guns.at("fallback"));
        for (const json& name : names)
            if (!fittings->families.contains(name.get<std::string>())) throw PromodError("gunFamilies names an unknown gun family");
        // A host's own default guns (ruleset sets.<set>.guns).
        for (const auto& [set, spec] : rules.at("sets").items()) {
            if (!spec.contains("guns")) continue;
            for (const auto& [rate, family] : spec.at("guns").items()) {
                const std::string where = "sets." + set + ".guns." + rate;
                if (!fittings->families.contains(family.get<std::string>())) {
                    std::string known;
                    for (const auto& item : fittings->families.items()) known += (known.empty() ? "" : ", ") + item.key();
                    throw PromodError(where + ": no gun family '" + family.get<std::string>() + "' (" + known + ")");
                }
                if (rate != "fallback" && !contains(spec.at("rates"), std::stoll(rate)))
                    throw PromodError(where + ": the set has no ships of rate " + rate);
            }
        }
    }
    arena_ready = o.arena_ready;
    min_per_team = std::max<long long>(1, std::min<long long>(kMaxTeamSize, o.min_per_team));
    ready_up = o.ready_up;
    auto_grow = o.auto_grow;
    max_players = o.max_players;
    own_sets_ = rules.at("sets");
    ready_up_timeout = std::max(0.0, o.ready_up_timeout);
    visitors_watch = o.visitors_watch;
    demos = o.demos;
    bots = o.bots;
    bot_settings = o.bot_settings;
    daylight_hold = o.daylight_hold;
    spawn_settings = o.spawn_settings;
    roster = directory / "active.roster";
    command = o.command;
    host = o.host;
    port = o.port;
    intermission = o.intermission;
    vote_seconds = o.vote_seconds;
    round_minutes = o.round_minutes;
    engagement = o.engagement ? *o.engagement : engagement_rules(rules);
    instance_id = o.instance_id;
    sailing_model = o.sailing_model;
    mode = modes[0];
}

Promod::~Promod() {
    try {
        close();
    } catch (...) {
    }
}

// -- battle size ------------------------------------------------------------

long long Promod::team_size(const std::optional<std::string>& mode_) const {
    return py_int(get(rules.at("sets").at(mode_ ? *mode_ : mode), "teamSize", json(kTeamSize)));
}

long long Promod::most_ships(const std::string& mode_) const {
    const long long own = py_int(get(own_sets_.at(mode_), "teamSize", json(kTeamSize)));
    return auto_grow ? std::max(own, std::min(kMaxTeamSize, max_players / 2)) : own;
}

long long Promod::wanted_ships() const {
    std::array<long long, 2> seated{0, 0};
    for (const auto& [account, team] : present()) ++seated[static_cast<std::size_t>(team)];
    // Seats may be uneven after captains left: nobody seated loses their place.
    return std::max({(static_cast<long long>(sessions.size()) + 1) / 2, seated[0], seated[1]});
}

long long Promod::seats_open() const {
    // A captain who sits down now sails in the next round, which grows for them.
    if (!auto_grow || (phase != "waiting" && phase != "results")) return team_size();
    return std::max(team_size(), std::min(most_ships(mode), wanted_ships()));
}

// The set at that size on that arena. Throws, and changes nothing, when the
// arena has no legal team of it.
std::shared_ptr<const Promod::PoolEntry> Promod::resize(const std::string& mode_, const json& arena_, long long size) {
    const json& own = own_sets_.at(mode_);
    json before = rules["sets"][mode_];
    if (size == py_int(get(own, "teamSize", json(kTeamSize)))) {
        rules["sets"][mode_] = own;
        return pool_entry(mode_, arena_);
    }
    rules["sets"][mode_] = grown_set(own, mode_, size);
    try {
        try {
            return pool_entry(mode_, arena_);
        } catch (const PromodError&) {
            // Not with the host's copiesPerShip: as many as the size needs, then.
            if (!own.contains("copiesPerShip")) throw;
            rules["sets"][mode_].erase("copiesPerShip");
            return pool_entry(mode_, arena_);
        }
    } catch (const PromodError&) {
        rules["sets"][mode_] = std::move(before);
        throw;
    }
}

void Promod::grow() {
    if (!auto_grow) return;
    const long long own = py_int(get(own_sets_.at(mode), "teamSize", json(kTeamSize)));
    const long long size = std::max(own, std::min(most_ships(mode), wanted_ships()));
    const long long had = team_size();
    const std::string map_ = arena().at("id");
    for (long long ships = size; ships >= own; --ships) {
        if (no_team_.count({mode, map_, ships})) continue;
        try {
            if (ships == had) {
                pool_entry(mode, arena());  // the rotation may have come to another arena
                return;
            }
            resize(mode, arena(), ships);
            log_info("Promod: " + std::to_string(sessions.size()) + " here, the next battle is " + std::to_string(ships) + "v" +
                         std::to_string(ships), kSource);
            return;
        } catch (const PromodError& error) {
            if (ships == own) throw;
            no_team_.insert({mode, map_, ships});
            log_warning("Promod: no " + std::to_string(ships) + "v" + std::to_string(ships) + " on this map: " + error.what(), kSource);
        }
    }
}

long long Promod::captains_needed() const { return std::min(min_per_team, team_size()); }

long long Promod::most_captains_needed() const {
    long long most = 1;
    for (const std::string& name : modes) most = std::max(most, std::min(min_per_team, team_size(name)));
    return most;
}

bool Promod::standard_battles() {
    if (auto_grow) return false;
    for (const std::string& name : modes)
        if (team_size(name) != kTeamSize || get(rules.at("sets").at(name), "pickMode", json("draft")) != json("draft")) return false;
    // Not only as the host wrote it: a mix of rates may need a ship twice (set_validator).
    for (const json& arena_ : maps)
        for (const json& name : arena_.at("modes"))
            if (validator(name.get<std::string>(), arena_)->copies != 1) return false;
    return true;
}

void Promod::check_draft(const std::string& mode_, const json& arena_) {
    const auto made = validator(mode_, arena_);
    const json& spec = rules.at("sets").at(mode_);
    const bool free = get(spec, "pickMode", json("draft")) == json("free");
    const RoundDraft trial(made, rules, {}, "check", 0, mode_);  // throws when its bans have no ship to ban
    // The host changed the size: say when the draft is hardly one. The standard teams are known.
    if (!spec.contains("teamSize") || free || made->copies > 1 || !judged_.insert({mode_, made.get()}).second) return;
    const DraftStrength strength = draft_strength(*made, rules, mode_);
    // A little over today's Line (0.70 and 0.21), the least of a choice Promod ships.
    if (strength.sameness <= 0.72 && strength.blocked <= 0.25) return;
    const auto percent = [](double share) { return std::to_string(std::lround(share * 100)) + "%"; };
    log_warning("Promod: " + mode_ + " has a weak draft at " + std::to_string(made->team_size()) + " ships a team: after the bans two "
                "teams share about " + percent(strength.sameness) + " of their ships" +
                    (strength.blocked > 0 ? ", and " + percent(strength.blocked) + " of ban rounds leave no legal team" : "") +
                    ". Fewer bans, more rates, copiesPerShip or pickMode 'free' help",
                kSource);
}

// What each battle set comes to, for the client's Offline / LAN page.
json Promod::outcome() {
    json out = json::object();
    for (const json& arena_ : maps)
        for (const json& name_ : arena_.at("modes")) {
            const std::string name = name_;
            const auto made = validator(name, arena_);
            const RoundDraft trial(made, rules, {}, "check", 0, name);
            json one = {{"teamSize", made->team_size()}, {"copies", made->copies}, {"cap", made->cap.to_double()},
                        {"floor", static_cast<double>(made->floor) / 1e6}, {"bans", trial.ban_rounds}};
            if (auto_grow && most_ships(name) > team_size(name)) {  // and with every slot taken
                const json own = rules["sets"][name];
                for (long long size = most_ships(name); size > made->team_size(); --size) try {
                        const auto grown = resize(name, arena_, size)->validator;
                        const RoundDraft last(grown, rules, {}, "check", 0, name);
                        one["grown"] = {{"teamSize", size}, {"copies", grown->copies}, {"cap", grown->cap.to_double()},
                                        {"bans", last.ban_rounds}, {"ships", get(rules["sets"][name], "shipsPerRate", json())}};
                        break;
                    } catch (const PromodError&) {}
                rules["sets"][name] = own;
            }
            // Maps may differ in their ships: the least of them.
            if (!out.contains(name) || one["bans"] < out[name]["bans"]) out[name] = one;
        }
    return out;
}

// -- catalogue ------------------------------------------------------------

json Promod::pool(const std::string& mode_, const json& arena_) const {
    const json& rates = rules.at("sets").at(mode_).at("rates");
    std::vector<const Hull*> sorted;
    sorted.reserve(hulls.size());
    for (const auto& [preset, hull] : hulls) sorted.push_back(&hull);
    std::sort(sorted.begin(), sorted.end(), [](const Hull* a, const Hull* b) {
        return a->battle_rating != b->battle_rating ? a->battle_rating > b->battle_rating : a->preset < b->preset;
    });
    json out = json::array();
    for (const Hull* h : sorted)
        if (contains(rates, h->rate) && !excluded_preset(rules, mode_, h->preset) &&
            (!arena_.contains("allowedPresets") || contains(arena_.at("allowedPresets"), h->preset)))
            out.push_back({{"preset", h->preset}, {"name", h->name}, {"rate", h->rate}, {"br", h->battle_rating},
                           {"templateId", h->template_id}});
    return out;
}

std::shared_ptr<const Promod::PoolEntry> Promod::pool_entry(const std::string& mode_, const json& arena_) {
    const json id = get(arena_, "id", json());
    const auto key = std::make_tuple(mode_, id.is_string() ? id.get<std::string>() : std::string(), team_size(mode_));
    if (id.is_string())
        if (const auto found = pools_.find(key); found != pools_.end()) return found->second;
    auto entry = std::make_shared<PoolEntry>();
    entry->pool = pool(mode_, arena_);
    std::vector<std::string> presets;
    for (const json& h : entry->pool) presets.push_back(h.at("preset"));
    entry->presets = presets;
    const auto validator_key = std::make_tuple(mode_, team_size(mode_), presets);
    auto found = validators_.find(validator_key);
    if (found == validators_.end()) {
        try {
            found = validators_.emplace(validator_key, set_validator(rules, mode_, entry->pool)).first;
        } catch (const PromodError& error) {
            throw PromodError(arena_.at("id").get<std::string>() + ": " + error.what());
        }
    }
    entry->validator = found->second;
    if (id.is_string()) pools_[key] = entry;  // an arena's pool is fixed: the hulls and rules are
    return entry;
}

std::shared_ptr<const DraftValidator> Promod::validator(const std::string& mode_, const json& arena_) {
    return pool_entry(mode_, arena_)->validator;
}

void Promod::validate_ship(const json& preset) {
    if (!preset.is_string() || !current_validator()->ships.count(preset.get<std::string>()))
        throw PromodError("ship is outside this round's battle set", client_text("ship_outside_round"));
}

// The sets, the one after the last round's first.
std::vector<std::string> Promod::sets_next(const json& rotation) const {
    const auto last = std::find(modes.begin(), modes.end(), get(rotation, "mode", json()));
    std::vector<std::string> out = modes;
    if (last != modes.end()) std::rotate(out.begin(), out.begin() + (last - modes.begin() + 1) % static_cast<std::ptrdiff_t>(modes.size()), out.end());
    return out;
}

// A set's arenas in the catalogue's order, the one after the set's last arena
// first; only those whose land is here, unless `any`.
std::vector<std::size_t> Promod::arenas_next(const json& rotation, const std::string& set, bool any) const {
    const json previous = get(get(rotation, "maps", json::object()), set, json());
    std::vector<std::size_t> out;
    std::size_t first = 0;
    for (std::size_t i = 0; i < maps.size(); ++i) {
        if (contains(maps[i].at("modes"), set) && (any || land_here(maps[i]))) out.push_back(i);
        if (previous == maps[i].at("id")) first = out.size();
    }
    if (first < out.size()) std::rotate(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(first), out.end());
    return out;
}

constexpr std::size_t kVoteChoices = 12;  // maps in a vote

void Promod::go_to(const std::string& set, std::size_t arena_) {
    json state = ledger->rotation();
    if (!state.contains("maps") || !state["maps"].is_object()) state["maps"] = json::object();
    mode = set;
    index = arena_;
    state["mode"] = set;
    state["maps"][set] = maps.at(arena_).at("id");
    ledger->save_rotation(state);
}

void Promod::advance() {
    vote.reset();
    vote_due = false;
    const json rotation = ledger->rotation();
    for (const bool any : {false, true})  // no arena has its land: as if all did
        for (const std::string& set : sets_next(rotation)) {
            const auto next = arenas_next(rotation, set, any);
            if (!next.empty()) return go_to(set, next.front());
        }
    throw PromodError("no arena to sail");
}

// A set's arenas a vote may offer: those whose land is here, without the
// battle just fought while the set has another. The rotation's next first.
std::vector<std::size_t> Promod::arenas_to_vote(const std::string& set) const {
    auto out = arenas_next(ledger->rotation(), set, false);
    if (set == mode && out.size() > 1) out.erase(std::remove(out.begin(), out.end(), index), out.end());
    return out;
}

// The first vote after a round: which set. False when there is nothing to choose.
bool Promod::vote_on_set(double now) {
    vote.reset();
    if (vote_seconds <= 0 || present().empty()) return false;
    NextVote made;
    for (const std::string& set : sets_next(ledger->rotation()))
        if (!arenas_to_vote(set).empty()) made.choices.push_back({set, std::nullopt, ""});
    if (made.choices.empty()) return false;
    if (made.choices.size() == 1) return vote_on_map(made.choices.front().set, now);
    vote = std::move(made);
    phase_deadline = now + vote_seconds;
    return true;
}

// The second: up to twelve maps of that set, by turns a favourite of this
// server's captains and one drawn at random (the least played would often be
// the worst). False when it has only one, which is then next.
bool Promod::vote_on_map(const std::string& set, double now) {
    vote.reset();
    auto left = arenas_to_vote(set);
    if (left.size() == 1 || present().empty()) {
        go_to(set, left.front());
        return false;
    }
    const auto history = ledger->arena_history();
    const auto past = [&](std::size_t arena_) {
        const auto found = history.find({set, maps[arena_].at("id").get<std::string>()});
        return found == history.end() ? Ledger::ArenaPast{} : found->second;
    };
    NextVote made;
    while (made.choices.size() < kVoteChoices && !left.empty()) {
        const bool favourite = made.choices.size() % 2 == 0;
        // A favourite: its share of the votes cast when it was on offer. One never
        // offered counts as an even share, so it goes before those passed over.
        const auto score = [&](std::size_t arena_) {
            const Ledger::ArenaPast was = past(arena_);
            return favourite ? (static_cast<double>(was.votes) + 1) / (static_cast<double>(was.ballots) + kVoteChoices) : 0;
        };
        double best = score(left.front());
        for (const std::size_t arena_ : left) best = std::max(best, score(arena_));
        std::vector<std::size_t> equal;  // drawn by lot
        for (const std::size_t arena_ : left)
            if (score(arena_) == best) equal.push_back(arena_);
        const std::size_t chosen = equal[static_cast<std::size_t>(std::stoull(hex_token(4), nullptr, 16) % equal.size())];
        made.choices.push_back({set, chosen, !favourite ? "random" : past(chosen).votes > 0 ? "favourite" : ""});
        left.erase(std::remove(left.begin(), left.end(), chosen), left.end());
    }
    vote = std::move(made);
    phase_deadline = now + vote_seconds;
    return true;
}

// At the end of the results, and of each vote: the next vote, or false once the
// next battle is known. The most votes win, a tie the one listed first. No votes:
// the rotation's set, and that set's next arena.
bool Promod::next_vote(double now) {
    if (!vote) {
        const bool due = vote_due;
        vote_due = false;
        if (!due) {
            advance();
            return false;
        }
        const std::string before = mode;
        const std::size_t last = index;
        if (vote_on_set(now)) return true;
        if (mode == before && index == last) advance();  // no vote, and none needed
        return false;
    }
    const auto counts_ = vote_counts();
    const std::size_t won = static_cast<std::size_t>(std::max_element(counts_.begin(), counts_.end()) - counts_.begin());
    const NextVote done = *vote;
    const std::string set = done.choices[won].set;
    if (!done.on_map()) return vote_on_map(set, now);
    vote.reset();
    long long ballots = 0;
    for (const long long count : counts_) ballots += count;
    if (ballots == 0) {
        go_to(set, arenas_to_vote(set).front());
        return false;
    }
    for (std::size_t i = 0; i < counts_.size(); ++i)
        ledger->add_history(set, maps[*done.choices[i].arena].at("id"), {counts_[i], ballots});
    go_to(set, *done.choices[won].arena);
    log_info("Promod: the captains voted for " + mode + " at " + arena().at("name").get<std::string>(), kSource);
    return false;
}

// Votes per choice, of the captains still here and seated.
std::vector<long long> Promod::vote_counts() const {
    std::vector<long long> out(vote->choices.size(), 0);
    const auto here = present();
    for (const auto& [account, choice] : vote->cast) out[choice] += here.count(account) ? 1 : 0;
    return out;
}

// The set in the first vote, the map in the second.
void Promod::cast_vote(const std::string& account, const json& set, const json& map_) {
    if (phase != "results" || !vote) throw PromodError("the vote is over", client_text("vote_over"));
    if (!present().count(account)) throw PromodError("choose a team first", client_text("choose_team"));
    for (std::size_t i = 0; i < vote->choices.size(); ++i) {
        const NextVote::Choice& choice = vote->choices[i];
        if (choice.arena ? map_ == maps[*choice.arena].at("id") : map_.is_null() && set == choice.set) {
            vote->cast[account] = i;
            return;
        }
    }
    throw PromodError("that is not in this vote", client_text("vote_over"));
}

json Promod::vote_view(const std::string& account) const {
    if (phase != "results" || !vote) return nullptr;
    const auto counts_ = vote_counts();
    const auto here = present();
    const auto own = vote->cast.find(account);
    json choices = json::array();
    long long voted = 0;
    for (std::size_t i = 0; i < counts_.size(); ++i) {
        const auto& choice = vote->choices[i];
        const json& spec = rules.at("sets").at(choice.set);
        voted += counts_[i];
        json shown{{"set", choice.set}, {"setLabel", get(spec, "label", json(choice.set))},
                   {"votes", counts_[i]}, {"yours", own != vote->cast.end() && own->second == i}};
        if (choice.arena) {
            shown["map"] = maps[*choice.arena].at("id");
            shown["name"] = maps[*choice.arena].at("name");
            shown["why"] = choice.why;
        } else {
            shown["rates"] = spec.at("rates");
        }
        choices.push_back(std::move(shown));
    }
    return {{"on", vote->on_map() ? "map" : "set"}, {"choices", std::move(choices)}, {"voted", voted},
            {"voters", static_cast<long long>(here.size())}, {"canVote", here.count(account) != 0}};
}

bool Promod::find_land() {
    const bool here = land_here(arena());
    if (!here && std::none_of(maps.begin(), maps.end(), [this](const json& m) { return land_here(m); })) {
        failure = "waiting for the first player's game to send the arenas' land";
        failure_text = client_text("waiting_for_land");
        return false;
    }
    if (failure_text.id == "waiting_for_land") {
        failure.clear();
        failure_text = {};
    }
    if (!here) advance();
    return true;
}

bool Promod::resume_rotation() {
    const json state = ledger->rotation();
    const json last = get(state, "mode", json());
    if (!last.is_string() || std::find(modes.begin(), modes.end(), last.get<std::string>()) == modes.end()) return false;
    const json maps_ = get(state, "maps", json());
    const json map_id = maps_.is_object() ? get(maps_, last.get<std::string>(), json()) : json();
    for (std::size_t i = 0; i < maps.size(); ++i)
        if (maps[i].at("id") == map_id && contains(maps[i].at("modes"), last)) {
            mode = last.get<std::string>();
            index = i;
            return true;
        }
    return false;
}

// -- fittings -------------------------------------------------------------

const Template& Promod::ship(const std::string& preset) const { return fittings->economy->at(hulls.at(preset).template_id); }

std::vector<std::string> Promod::gun_families(const std::string& preset, const std::optional<std::string>& mode_) const {
    const json guns = get(rules, "gunFamilies", json());
    const json& rates = rules.at("sets").at(mode_ ? *mode_ : mode).at("rates");
    const long long rate = hulls.at(preset).rate;
    if (!truthy(guns) || !contains(rates, rate)) return {};
    const std::size_t at = place_index(rules.at("sets").at(mode_ ? *mode_ : mode), rate);
    const json own = get(rules.at("sets").at(mode_ ? *mode_ : mode), "guns", json::object());
    std::vector<std::string> out{get(own, std::to_string(rate), guns.at("byRate").at(at)).get<std::string>()};
    const std::string fallback = get(own, "fallback", guns.at("fallback"));
    if (fallback != out[0]) out.push_back(fallback);
    return out;
}

const char* Promod::ship_class(const std::string& preset, const std::optional<std::string>& mode_) const {
    static const std::vector<long long> kPlaces{0, 1, 2};
    const json& spec = rules.at("sets").at(mode_ ? *mode_ : mode);
    const long long rate = hulls.at(preset).rate;
    if (!contains(spec.at("rates"), rate)) return nullptr;
    return place(kPlaces, static_cast<long long>(place_index(spec, rate)));
}

std::shared_ptr<const ClassPolicy> Promod::policy(const std::string& preset) const {
    const char* name = ship_class(preset);
    return name ? class_rules->policy(mode, name) : nullptr;
}

Player* Promod::session_of(const std::string& account) {
    for (auto& [token, player] : sessions)
        if (player.account == account) return &player;
    return nullptr;
}

std::string Promod::wood(const std::string& account, const std::string& preset) {
    // At sea: what the ship sailed with, also after rejoining with another profile.
    if (locked(account)) {
        const auto index = static_cast<std::size_t>(assignments.at(account));
        if (index < entries.size() && entries[index].preset == preset) {
            const auto sailed = round_woods.find(entries[index].name);
            if (sailed != round_woods.end()) return sailed->second;
        }
    }
    if (Player* player = session_of(account)) {
        const auto saved = player->fittings.find(preset);
        if (saved != player->fittings.end() && saved->second.is_object()) {
            const json key = get(saved->second, "wood", json());
            if (key.is_string() && wood_builds.contains(key.get<std::string>())) return key.get<std::string>();
        }
    }
    return kDefaultWood;
}

namespace {

// Whether validate() takes the fitting.
bool can_sail(const Fittings& fittings, const Template& hull, const json& value, Fittings::Policy policy) {
    try {
        fittings.validate(hull, value, policy);
        return true;
    } catch (const PromodError&) {
        return false;
    }
}

}  // namespace

json Promod::fitting(const std::string& account, const std::string& preset) {
    const Template& hull = ship(preset);
    const auto families = gun_families(preset);
    const auto rules_ = policy(preset);
    Player* player = session_of(account);
    json value;
    if (player) {
        const auto saved = player->fittings.find(preset);
        if (saved != player->fittings.end() && truthy(saved->second)) {
            try {  // the player's own file: anything malformed sails with the default
                value = fittings->conform(hull, saved->second, rules_.get());
            } catch (const std::exception&) {
                value = nullptr;
            }
        }
    }
    if (value.is_null()) value = fittings->default_value(hull, families, rules_.get());
    json cannons = get(value, "cannons", json());
    if (!cannons.is_array()) cannons = nullptr;  // a saved fitting without a battery takes the default one
    if (cannons.is_null() || fittings->cannon_mode(hull, cannons, families).is_null()) {
        std::string chosen = "default";
        if (!cannons.is_null()) {
            std::vector<std::vector<std::string>> earlier{families, {}};
            for (const auto& [name, set] : rules.at("sets").items()) earlier.push_back(gun_families(preset, name));
            // Saved on a server with other default guns: the same choice of battery here.
            for (const auto& item : fittings->families.items()) earlier.push_back({item.key(), "medium"});
            for (const auto& family : earlier) {
                const json found = fittings->cannon_mode(hull, cannons, family);
                if (truthy(found)) {
                    chosen = found.get<std::string>();
                    break;
                }
            }
        }
        value["cannons"] = fittings->cannon_modes(hull, families).at(chosen);
    }
    // Modules that clash (the player's own file can say anything) come off:
    // in slot order, each stays unless it clashes with one kept before it.
    if (rules_ && value.contains("modules")) {
        std::vector<long long> kept;
        for (json& id : value["modules"]) {
            if (id == json(0)) continue;
            kept.push_back(id.get<long long>());
            if (upgrade_conflict(*fittings->economy, "modules", kept)) {
                kept.pop_back();
                id = 0;
            }
        }
    }
    if (player) {
        // The player's books for this ship (from an older client: for this
        // set, whatever the hull): book slot i takes book i when the hull
        // has that slot and the rules allow the book there.
        const json own = {{"modules", json::array()}, {"books", player->loadout(mode, preset).books}};
        try {
            value["books"] = fittings->conform(hull, own, rules_.get()).at("books");
            if (!can_sail(*fittings, hull, value, rules_.get())) {
                // Books that clash (unique books, one of a kind) come off: in
                // slot order, each stays unless the ship cannot sail with it
                // and the ones kept before it.
                const json wanted = value["books"];
                json& books = value["books"];
                for (json& book : books) book = 0;
                if (!can_sail(*fittings, hull, value, rules_.get())) throw PromodError("the fitting cannot sail without books either");
                for (std::size_t i = 0; i < wanted.size(); ++i) {
                    if (wanted[i] == json(0)) continue;
                    books[i] = wanted[i];
                    if (!can_sail(*fittings, hull, value, rules_.get())) books[i] = 0;
                }
            }
        } catch (const std::exception&) {
            value["books"] = fittings->default_value(hull, families, rules_.get()).at("books");
        }
    }
    return value;
}

void Promod::keep_books(Player& player, const json& shown, const json& chosen) {
    json books = player.kit_of(mode).books;
    for (std::size_t i = 0; i < chosen.size(); ++i) {
        if (i < shown.size() && chosen[i] == shown[i]) continue;  // kept, or a book these rules hide
        while (books.size() <= i) books.push_back(0);
        books[i] = chosen[i];
    }
    while (!books.empty() && books.back() == json(0)) books.erase(books.size() - 1);
    std::vector<long long> ids;
    for (const json& id : books) ids.push_back(id.get<long long>());
    if (const auto conflict = upgrade_conflict(*fittings->economy, "books", ids)) throw PromodError(*conflict);
    player.kit(mode).books = books;
}

void Promod::keep_ship(Player& player, const std::string& preset, const json& shown, const json& checked) {
    json kept = checked;
    const auto saved = player.fittings.find(preset);
    const json own = saved != player.fittings.end() && saved->second.is_object() ? saved->second : json::object();
    const Economy& economy = *fittings->economy;
    for (const char* kind : {"modules", "books"}) {
        const std::size_t limit = std::string(kind) == "modules" ? kProfileModules : kProfileBooks;
        const auto had = own.contains(kind) ? id_list(own.at(kind), limit) : std::nullopt;
        json list = had ? *had : json::array();
        const json &before = shown.at(kind), &after = checked.at(kind);
        for (std::size_t i = 0; i < after.size(); ++i) {
            if (i < before.size() && after[i] == before[i]) continue;  // left alone, or an item these rules hide
            while (list.size() <= i) list.push_back(0);
            list[i] = after[i];
        }
        // What the slots show now was checked to sail together; the rest
        // are items these rules hide.
        std::vector<long long> ids;
        for (std::size_t i = 0; i < list.size(); ++i)
            if (i < after.size() && list[i] == after[i] && list[i] != json(0)) ids.push_back(list[i].get<long long>());
        // A hidden item stays unless it is no item of this game or clashes
        // with one kept: item by item, in slot order.
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (list[i] == json(0) || (i < after.size() && list[i] == after[i])) continue;
            const long long id = list[i].get<long long>();
            ids.push_back(id);
            if (!economy.has(id) || upgrade_conflict(economy, kind, ids)) {
                ids.pop_back();
                list[i] = 0;
            }
        }
        kept[kind] = list;
    }
    kept["perks"] = player.loadout(mode, preset).perks;
    player.fittings[preset] = kept;
}

json Promod::left_off(const std::string& account, const std::string& preset, const json* sails_given) {
    json left = json::array();
    Player* player = session_of(account);
    if (!player) return left;
    const Economy& economy = *fittings->economy;
    const auto rules_ = policy(preset);
    const SetLoadout kit = player->loadout(mode, preset);
    const auto name = [&](long long id) { return economy.has(id) ? economy.at(id).name : std::to_string(id); };
    const auto reason = [&](const std::string& kind, long long id) -> std::string {
        if (!economy.has(id)) return "not an item of this game";
        const std::string why = rules_ ? rules_->rejection(kind, id) : std::string();
        return why;
    };
    // reasonId/reasonArgs: the client's text for the reason, beside its English.
    const auto entry = [](const std::string& kind, long long id, const std::string& item, const std::string& why,
                          ClientText text) {
        if (text.id.empty()) text = why == "not an item of this game" ? client_text("not_an_item") : ClassPolicy::rejection_text(why);
        json out = {{"kind", kind}, {"id", id}, {"name", item}, {"reason", why}};
        if (!text.id.empty()) {
            out["reasonId"] = text.id;
            if (!text.args.empty()) out["reasonArgs"] = text.args;
        }
        return out;
    };
    const json kept_perks = class_perks(account, preset);
    // The economy keeps it: group_of hands out pointers into it.
    const auto& perk_groups = economy.officer_perk_groups();
    const auto group_of = [&](long long id) -> const std::vector<long long>* {
        for (const auto& [level_based, templates] : perk_groups)
            if (level_based && std::find(templates.begin(), templates.end(), id) != templates.end()) return &templates;
        return nullptr;
    };
    const std::optional<long long> level = rules_ ? rules_->perk_level() : std::nullopt;
    for (const json& perk : kit.perks) {
        if (!perk.is_number_integer() || contains(kept_perks, perk)) continue;
        const long long id = perk.get<long long>();
        if (level) {
            const auto* group = group_of(id);
            bool sailed = false;
            if (group)
                for (long long other : *group) sailed = sailed || contains(kept_perks, json(other));
            if (sailed) continue;  // sails at this server's level
        }
        std::string why = level && group_of(id) ? std::string() : reason("perks", id);
        ClientText text;
        if (why.empty()) {
            why = "over this ship class's officer points or perk slots";
            text = client_text("over_perk_points");
        }
        left.push_back(entry("perks", id, perk_name(name(id)), why, text));
    }
    std::optional<json> own_sails;
    if (!sails_given) own_sails = fitting(account, preset);
    const json& sails = sails_given ? *sails_given : *own_sails;
    if (player->per_ship) {
        const json& fitted = sails.at("modules");
        const auto saved = player->fittings.find(preset);
        const auto own = saved != player->fittings.end() && saved->second.is_object() && saved->second.contains("modules")
                             ? id_list(saved->second.at("modules"), kProfileModules) : std::nullopt;
        for (std::size_t i = 0; own && i < own->size(); ++i) {
            const long long id = (*own)[i].get<long long>();
            if (id == 0 || (i < fitted.size() && fitted[i] == (*own)[i])) continue;
            std::string why = reason("modules", id);
            ClientText text;
            if (why.empty() && i >= fitted.size()) {
                why = "this ship has " + std::to_string(fitted.size()) + (fitted.size() == 1 ? " module slot" : " module slots");
                text = fitted.size() == 1 ? client_text("module_slot", {"1"}) : client_text("module_slots", {std::to_string(fitted.size())});
            } else if (why.empty()) {
                why = "not offered in module slot " + std::to_string(i + 1) + " of this ship, or it clashes with another of your modules";
                text = client_text("module_not_offered", {std::to_string(i + 1)});
            }
            left.push_back(entry("modules", id, name(id), why, text));
        }
    }
    const json& shown = sails.at("books");
    for (std::size_t i = 0; i < kit.books.size(); ++i) {
        const json& book = kit.books[i];
        if (!book.is_number_integer() || book.get<long long>() == 0) continue;
        if (i < shown.size() && shown[i] == book) continue;
        const long long id = book.get<long long>();
        std::string why = reason("books", id);
        ClientText text;
        if (why.empty() && i >= shown.size()) {
            why = "this ship has " + std::to_string(shown.size()) + (shown.size() == 1 ? " book slot" : " book slots");
            text = shown.size() == 1 ? client_text("book_slot", {"1"}) : client_text("book_slots", {std::to_string(shown.size())});
        } else if (why.empty()) {
            why = "not offered in book slot " + std::to_string(i + 1) + " of this ship, or it clashes with another of your books";
            text = client_text("book_not_offered", {std::to_string(i + 1)});
        }
        left.push_back(entry("books", id, name(id), why, text));
    }
    return left;
}

RosterEntry Promod::equipped(const std::string& account, const std::string& preset, RosterEntry entry) {
    const Template& hull = ship(preset);
    const auto rules_ = policy(preset);
    Fittings::Battle battle;
    try {
        battle = fittings->battle(hull, fitting(account, preset), rules_.get());
    } catch (const std::exception& error) {
        // One player's saved loadout must never stop the round for everyone:
        // they sail this hull's default fitting.
        log_warning("Promod: " + account + "'s fitting for " + preset + " cannot sail (" + error.what() +
                        "); using the default",
                    kSource);
        battle = fittings->battle(hull, fittings->default_value(hull, gun_families(preset), rules_.get()), rules_.get());
    }
    entry.modules = battle.modules;
    try {
        for (const json& perk : class_perks(account, preset)) entry.modules.push_back(perk.get<long long>());
    for (const json& id : wood_builds.at(wood(account, preset))) entry.modules.push_back(id.get<long long>());
    } catch (const std::exception& error) {
        log_warning("Promod: " + account + "'s officer perks for " + preset + " cannot sail (" + error.what() + ")", kSource);
        entry.modules = battle.modules;
    }
    entry.cannons = battle.cannons;
    return entry;
}

json Promod::class_perks(const std::string& account, const std::string& preset) {
    const auto rules_ = policy(preset);
    Player* player = session_of(account);
    // Not const, so returning it moves it.
    json perks = player ? player->loadout(mode, preset).perks : json::array();
    if (!rules_) return perks;
    // The player's perks, whatever the ship: those the class allows, the
    // last ones left out when they no longer fit its points or slots. Where
    // the rules fix every levelled perk at one level, a perk of any level
    // in its group counts as that level.
    const std::optional<long long> level = rules_->perk_level();
    json kept = json::array();
    for (const json& perk : perks) {
        if (!perk.is_number_integer()) continue;
        long long id = perk.get<long long>();
        if (level)
            for (const auto& [level_based, templates] : fittings->economy->officer_perk_groups()) {
                const auto at = std::find(templates.begin(), templates.end(), id);
                if (!level_based || at == templates.end()) continue;
                id = templates[static_cast<std::size_t>(std::min<long long>(*level, static_cast<long long>(templates.size())) - 1)];
                break;
            }
        if (rules_->allows("perks", id) && !contains(kept, json(id))) kept.push_back(id);
    }
    while (!kept.empty() && rules_->perk_conflict(*fittings->economy, kept)) kept.erase(kept.size() - 1);
    return kept;
}

json Promod::perk_choices(const std::string& account, const std::string& preset) {
    const Economy& economy = *fittings->economy;
    const auto rules_ = policy(preset);
    const json selected = class_perks(account, preset);
    const std::optional<long long> level = rules_ ? rules_->perk_level() : std::nullopt;
    json groups = json::array();
    for (const auto& [level_based, templates] : economy.officer_perk_groups()) {
        json choices = json::array();
        for (long long perk : templates)
            if (!rules_ || rules_->allows("perks", perk)) {
                const Template& item = economy.at(perk);
                choices.push_back({{"id", perk}, {"name", perk_name(item.name, level)}, {"cost", std::max<long long>(0, item.base_price)}});
            }
        if (!choices.empty()) groups.push_back({{"levelBased", level_based}, {"choices", choices}});
    }
    return json{{"groups", groups},
                {"selected", selected},
                {"spent", economy.officer_perk_points_spent(selected.get<std::vector<long long>>())},
                {"shipClass", rules_ ? json(rules_->name) : json(nullptr)},
                {"level", level ? json(*level) : json(nullptr)},
                {"budget", rules_ ? rules_->perk_points() : full_perk_budget(economy)},
                {"maxPerks", rules_ ? rules_->max_perks() : economy.officer_max_slots()}};
}

void Promod::save_perks(const std::string& account, const std::string& preset, const json& perks) {
    if (locked(account)) throw PromodError("equipment is locked for this round", client_text("equipment_locked"));
    bool ok = perks.is_array();
    if (ok)
        for (const json& perk : perks) ok = ok && perk.is_number_integer();
    if (!ok) throw PromodError("invalid officer perks", client_text("invalid_perks"));
    const auto rules_ = policy(preset);
    const auto conflict = rules_ ? rules_->perk_conflict(*fittings->economy, perks)
                                 : perk_conflict(*fittings->economy, perks.get<std::vector<long long>>(),
                                                 full_perk_budget(*fittings->economy));
    if (conflict) throw PromodError(*conflict);
    Player* player = session_of(account);
    if (!player) return;
    // Perks this class does not offer stay the player's, for other ships.
    // (A levelled perk counted at this server's level is the one he just
    // chose or removed: not kept.)
    json kept = perks;
    const bool levelled = rules_ && rules_->perk_level();
    const auto in_levelled_group = [&](long long id) {
        for (const auto& [level_based, templates] : fittings->economy->officer_perk_groups())
            if (level_based && std::find(templates.begin(), templates.end(), id) != templates.end()) return true;
        return false;
    };
    if (rules_)
        for (const json& perk : player->loadout(mode, preset).perks)
            if (perk.is_number_integer() && !rules_->allows("perks", perk.get<long long>()) && !contains(kept, perk) &&
                !(levelled && in_levelled_group(perk.get<long long>())) && kept.size() < kProfilePerks)
                kept.push_back(perk);
    if (!player->per_ship) {
        player->kit(mode).perks = kept;
        return;
    }
    json& fitting = player->fittings[preset];
    if (!fitting.is_object()) fitting = json::object();
    fitting["perks"] = kept;
}

bool Promod::locked(const std::string& account) const {
    return (phase == "active" || phase == "loading") && assignments.count(account);
}

// -- roster and careers ----------------------------------------------------

void Promod::write_entries() {
    std::map<std::string, std::string> address;
    for (const auto& [token, player] : sessions) address[player.account] = player.address;
    RosterHead head;
    const json centre = battle_centre();
    head.terrain_centre = std::make_pair(centre.at(0), centre.at(1));
    head.generation = generation;
    head.campaign = campaign;
    if (demos) head.luck = demos->luck(generation);
    if (seat_key.empty()) seat_key = hex_token(16);   // a round begun before this lobby kept one (tests)
    for (const auto& [account, slot] : assignments) {
        if (address.count(account)) head.addresses[slot] = address[account];
        if (slot >= 0 && static_cast<std::size_t>(slot) < entries.size() && !entries[static_cast<std::size_t>(slot)].bot)
            head.tokens[slot] = seat_token(seat_key, generation, slot);
    }
    // Only this round's captains and its spectators may open a battle
    // connection (lobby/battle.h RosterHead::allow); a spectator's address is
    // added when their watch is granted (watched()).
    std::set<std::string> allow;
    for (const auto& [token, player] : sessions)
        if (!player.address.empty() && (assignments.count(player.account) || watching.count(player.account)))
            allow.insert(player.address);
    head.allow.assign(allow.begin(), allow.end());
    for (std::size_t i = 0; i < entries.size(); ++i)
        if (!entries[i].bot)  // a bot shows its skill's rank (the battle server's own)
            head.cosmetic_ranks[static_cast<long long>(i)] = career_for_name(entries[i].name).at("rank").get<long long>();
    const auto scales = item_scales.find(mode);
    if (scales != item_scales.end()) head.item_scales = scales->second;
    if (bots) head.bots = bot_settings;
    head.daylight_hold = daylight_hold;
    head.spawn = spawn_settings;
    write_roster(roster, entries, head);
}

json Promod::item_scales_json() const {
    // Made once per set: item_scales is the ruleset's, fixed at start.
    const auto kept = item_scales_json_.find(mode);
    if (kept != item_scales_json_.end()) return kept->second;
    json out = json::object();
    const auto scales = item_scales.find(mode);
    if (scales != item_scales.end())
        for (const auto& [item, effects] : scales->second)
            for (const auto& [effect, factor] : effects) out[std::to_string(item)][effect] = factor;
    return item_scales_json_.emplace(mode, out).first->second;
}

json Promod::career_for_name(const std::string& name) {
    std::string key;
    const auto known = names.find(name);
    if (known != names.end()) {
        key = known->second;
    } else {
        key = "unknown:" + name;
        for (const auto& [token, player] : sessions)
            if (player.name == name) {
                key = "human:" + player.account;
                break;
            }
    }
    // A bot ("[BOT] <hull>", a name no player can join with) gets an empty
    // career card, without the ledger: only captains' careers are credited
    // (career_awards), so its row would never hold more.
    if (starts_with(key, "unknown:[BOT]")) return Ledger::blank(key, name, fittings->economy->ranks);
    if (starts_with(key, "unknown:")) ledger->identity(key, name);
    return career_profile(key);
}

json Promod::career_profile(const std::string& key) {
    json profile = ledger->profile(key, fittings->economy->ranks);
    if (starts_with(key, "human:")) profile["id"] = "human:" + sha256_hex(key);
    return profile;
}

// -- sessions ---------------------------------------------------------------

std::pair<std::string, Player*> Promod::connect(const std::string& account, std::string name, long long flag,
                                                const std::string& address, std::optional<double> now,
                                                const ordered_json& profile) {
    return connect(account, std::move(name), flag, address, now, loadout_profile(profile));
}

std::pair<std::string, Player*> Promod::connect(const std::string& account, std::string name, long long flag,
                                                const std::string& address, std::optional<double> now, Loadout loadout) {
    const double at = now ? *now : clock();
    std::lock_guard<std::recursive_mutex> guard(lock);
    for (auto it = sessions.begin(); it != sessions.end();) {
        if (it->second.account != account) { ++it; continue; }
        kept_paces[account] = KeptPaces{it->second.kit_pace, it->second.watch_pace, it->second.seat_pace, at};
        it = sessions.erase(it);
    }
    for (auto it = kept_paces.begin(); it != kept_paces.end();)
        it = at - it->second.at > kPacesKeptSeconds ? kept_paces.erase(it) : std::next(it);
    std::set<std::string> taken;
    for (const auto& [token, player] : sessions) taken.insert(casefold(player.name));
    const std::string base = name;
    if (starts_with(name, "[BOT]")) throw PromodError("that nickname is not allowed", client_text("name_not_allowed"));
    for (long long n = 1; taken.count(casefold(name));) {
        ++n;
        name = utf8_prefix(base, 21) + "#" + std::to_string(n);
    }
    Player player;
    player.account = account;
    player.name = name;
    player.flag = flag;
    player.address = address;
    player.seen = at;
    player.joined = ++joins;
    player.fittings = std::move(loadout.fittings);
    player.per_ship = loadout.per_ship;
    player.sets = std::move(loadout.sets);
    player.fallback = std::move(loadout.fallback);
    // Back while their battle still runs: a hand-off like any other. Its number
    // must be above 0, or the game never enters it.
    if (assignments.count(account) || watching.count(account)) handoff(player);
    // A rejoin keeps the account's paces.
    if (const auto kept = kept_paces.find(account); kept != kept_paces.end()) {
        player.kit_pace = kept->second.kit;
        player.watch_pace = kept->second.watch;
        player.seat_pace = kept->second.seat;
    }
    std::string token = url_token(24);
    Player& stored = sessions[token] = std::move(player);
    // Their address may be a new one (a router restarted): the battle server
    // lets a captain in only from the address the lobby lists for the seat.
    if (const auto slot = assignments.find(account); slot != assignments.end() && (phase == "loading" || phase == "active")) {
        // A captain keeps their team to the round's end: the seat went with
        // the lost session (disconnect).
        if (slot->second >= 0 && static_cast<std::size_t>(slot->second) < entries.size())
            seats[account] = entries[static_cast<std::size_t>(slot->second)].team;
        try {
            write_entries();
        } catch (const std::exception& error) {
            log_warning(std::string("Promod: cannot tell the battle a captain's address: ") + error.what(), kSource);
        }
    }
    ledger->identity("human:" + account, name);
    return {token, &stored};
}

void Promod::disconnect(const std::string& token) {
    std::lock_guard<std::recursive_mutex> guard(lock);
    if (const auto gone = sessions.find(token); gone != sessions.end()) {
        const Player& player = gone->second;
        kept_paces[player.account] = KeptPaces{player.kit_pace, player.watch_pace, player.seat_pace, clock()};
        sessions.erase(gone);
    }
    std::set<std::string> online;
    for (const auto& [t, player] : sessions) online.insert(player.account);
    for (auto it = seats.begin(); it != seats.end();) it = online.count(it->first) ? std::next(it) : seats.erase(it);
}

void Promod::expire(double now) {
    std::vector<std::string> gone;
    for (const auto& [token, player] : sessions)
        if (now - player.seen > kSessionIdleSeconds) {
            log_info("Promod: " + player.name + " timed out", kSource);
            gone.push_back(token);
        }
    for (const std::string& token : gone) disconnect(token);
}

Player* Promod::player(const std::string& token, const std::optional<std::string>& address) {
    std::lock_guard<std::recursive_mutex> guard(lock);
    const auto found = sessions.find(token);
    if (found == sessions.end() || (address && *address != found->second.address)) return nullptr;
    return &found->second;
}

std::map<std::string, int> Promod::present() const {
    std::set<std::string> online;
    for (const auto& [token, player] : sessions) online.insert(player.account);
    std::map<std::string, int> out;
    for (const auto& [account, team] : seats)
        if (online.count(account)) out[account] = team;
    return out;
}

std::map<std::string, std::string> Promod::display_names() const {
    std::map<std::string, std::string> out;
    for (const auto& [token, player] : sessions) out[player.account] = player.name;
    return out;
}

std::pair<long long, std::array<int, 2>> Promod::counts() const {
    std::array<int, 2> seated{0, 0};
    for (const auto& [account, team] : present()) ++seated[static_cast<std::size_t>(team)];
    return {static_cast<long long>(sessions.size()), seated};
}

// -- battle server IPC ------------------------------------------------------

Promod::FileStamp Promod::file_stamp(const fs::path& path) {
    std::error_code error;
    const auto time = fs::last_write_time(path, error);
    if (error) return std::nullopt;
    const auto size = fs::file_size(path, error);
    if (error) return std::nullopt;
    return std::make_pair(time, size);
}

const std::optional<json>& Promod::snapshot() {
    // Stamped before it is read: a change in between is read again next time.
    const FileStamp stamp = file_stamp(directory / "active.roster.state");
    const double at = monotonic();
    if (state_read_ && state_read_->generation == generation && state_read_->stamp == stamp &&
        at - state_read_->at < kFileReadSeconds)
        return state_read_->value;
    state_read_ = StateRead{generation, stamp, at, read_state(generation)};
    return state_read_->value;
}

std::optional<json> Promod::read_state(const std::string& generation) const {
    try {
        const std::string text = read_file(directory / "active.roster.state");
        std::vector<std::string> lines;
        std::size_t start = 0;
        while (start < text.size()) {
            const std::size_t end = text.find_first_of("\r\n", start);
            lines.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos) break;
            start = end + ((text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n') ? 2 : 1);
        }
        const auto split = [](const std::string& line) {
            std::vector<std::string> out;
            std::size_t from = 0;
            while (true) {
                const std::size_t tab = line.find('\t', from);
                out.push_back(line.substr(from, tab == std::string::npos ? std::string::npos : tab - from));
                if (tab == std::string::npos) return out;
                from = tab + 1;
            }
        };
        const auto head = split(lines.at(0));
        if (head.at(0) != generation) return std::nullopt;
        json rows = json::array();
        for (std::size_t i = 1; i < lines.size(); ++i) {
            const auto f = split(lines[i]);
            if (f.size() < 7) return std::nullopt;
            rows.push_back({{"slot", parse_int(f[0], "state")},
                            {"team", parse_int(f[1], "state")},
                            {"bot", f[2] == "1"},
                            {"alive", f[3] == "1"},
                            {"name", f[4]},
                            {"preset", f[5]},
                            {"controller", f[6]},
                            {"nativeRank", f.size() > 7 && !f[7].empty() ? json(parse_int(f[7], "state")) : json(nullptr)},
                            {"engageLeft", f.size() > 8 && !f[8].empty() ? json(py_float(json(f[8]))) : json(nullptr)}});
            // The sunk captain who steers this bot's ship now (take).
            if (f.size() > 9 && !f[9].empty()) rows.back()["commander"] = f[9];
        }
        json state = {{"ack", parse_int(head.at(1), "state")}, {"error", head.size() > 2 ? head[2] : ""}, {"rows", rows}};
        if (head.size() >= 8) {
            const auto positive = [](const std::string& text) {
                const double value = py_float(json(text));
                return value > 0 ? json(value) : json(0);  // Python's max(0, value)
            };
            state["secondsLeft"] = positive(head[3]);
            state["lastExtension"] = positive(head[4]);
            state["extensionAge"] = positive(head[5]);
            state["sinkCount"] = parse_int(head[6], "state");
            state["over"] = head[7] == "1";
        }
        return state;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

long long Promod::send_command(const std::string& action_, const std::string& name_, const json& slot_,
                               const std::string& preset_, std::unique_lock<std::recursive_mutex>* guard) {
    // Copied first: the caller may pass a session's own fields, and the
    // session can go while the lock is let go below.
    const std::string action = action_, name = name_, preset = preset_;
    const json slot = slot_;
    // The lock is held. The command file holds one command: one still
    // waiting for its ack (native_released) is waited for, with the lock let
    // go meanwhile when there is a guard. Only a holder of the lock sets
    // command_busy_, so the check and the set below cannot interleave.
    const double until = monotonic() + 4;
    while (command_busy_) {
        if (monotonic() >= until) throw PromodError("battle command timed out; refresh before retrying", client_text("battle_timed_out"));
        if (guard) guard->unlock();
        const bool stopping = stop.wait(.01);
        if (guard) guard->lock();
        if (stopping) throw PromodError("battle command timed out; refresh before retrying", client_text("battle_timed_out"));
    }
    command_busy_ = true;
    const long long number = ++seq;
    try {
        write_file_atomic(directory / "active.roster.command",
                          generation + "\t" + std::to_string(number) + "\t" + action + "\t" + name + "\t" +
                              python_str(slot) + "\t" + preset + "\n");
    } catch (...) {
        command_busy_ = false;
        throw;
    }
    return number;
}

void Promod::await_ack(const std::string& generation_, long long number) {
    // Needs no lock: the battle server's state file for that generation.
    struct Free {
        std::atomic<bool>& busy;
        ~Free() { busy = false; }
    } free_{command_busy_};
    const double until = monotonic() + 4;
    while (monotonic() < until) {
        const auto state = read_state(generation_);
        if (state && state->at("ack") == number) {
            if (!state->at("error").get<std::string>().empty()) throw PromodError(state->at("error").get<std::string>());
            return;
        }
        if (stop.wait(.025)) break;
    }
    throw PromodError("battle command timed out; refresh before retrying", client_text("battle_timed_out"));
}

void Promod::native(const std::string& action, const std::string& name, const json& slot, const std::string& preset) {
    const long long number = send_command(action, name, slot, preset);
    await_ack(generation, number);
}

void Promod::native_released(std::unique_lock<std::recursive_mutex>& guard, const std::string& action,
                             const std::string& name, const json& slot, const std::string& preset) {
    const long long number = send_command(action, name, slot, preset, &guard);
    const std::string sent_for = generation;
    // The battle server takes 50-125 ms (up to 4 s): every other request
    // and the round loop go on meanwhile.
    guard.unlock();
    try {
        await_ack(sent_for, number);
    } catch (...) {
        guard.lock();
        throw;
    }
    guard.lock();
}

// The battle knows a captain by the name the round began with; they may have
// joined again under another nickname.
std::string Promod::battle_name(const Player& player) const {
    const auto seat = assignments.find(player.account);
    const bool seated = seat != assignments.end() && seat->second >= 0 && static_cast<std::size_t>(seat->second) < entries.size();
    return seated ? entries[static_cast<std::size_t>(seat->second)].name : player.name;
}

void Promod::battle_command(std::unique_lock<std::recursive_mutex>* guard, const std::string& action, const std::string& name,
                            const json& slot, const std::string& preset) {
    if (guard) native_released(*guard, action, name, slot, preset);
    else native(action, name, slot, preset);
}

// Where in the arena this round begins: one of the places its pack lists, by
// the round's own random name, so that every message and a lobby started
// again in the middle of the round give the same one.
json Promod::battle_centre() const {
    const json& profile = arena().at("battleProfile");
    if (!profile.contains("starts")) return profile.at("terrainCentre");
    const json& starts = profile.at("starts");
    return starts.at(static_cast<std::size_t>(Rng("start " + generation).below(starts.size())));
}

json Promod::battle_params(const Player& player) const {
    const json& profile = arena().at("battleProfile");
    return json{{"host", player.battle_host.empty() ? host : player.battle_host},
                {"port", port},
                {"instanceId", instance_id},
                {"campaignId", campaign},
                {"scene", profile.at("scene")},
                {"name", battle_name(player)},
                {"generation", generation},
                {"terrainCentre", battle_centre()},
                {"seq", player.battle_seq},
                {"joinToken", join_token(player)}};
}

// The join token of the player's seat this round (seat_token); null for one
// without a seat (a spectator).
json Promod::join_token(const Player& player) const {
    const auto seat = assignments.find(player.account);
    if (seat == assignments.end() || seat->second < 0 || static_cast<std::size_t>(seat->second) >= entries.size() ||
        entries[static_cast<std::size_t>(seat->second)].bot || seat_key.empty())
        return nullptr;
    return seat_token(seat_key, generation, seat->second);
}

std::optional<BattleResult> Promod::result() { return result_in_place(); }

const std::optional<BattleResult>& Promod::result_in_place() {
    const fs::path path = result_path(roster);
    const FileStamp stamp = file_stamp(path);
    const double at = monotonic();
    if (!result_read_ || result_read_->generation != generation || result_read_->stamp != stamp ||
        at - result_read_->at >= kFileReadSeconds) {
        std::optional<BattleResult> parsed;
        std::optional<std::string> body;
        try {
            body = read_file(path);
        } catch (const PromodError&) {
        }
        if (result_read_ && result_read_->generation == generation && result_read_->body == body) {
            // The same words: the same result, and what was built from it stays.
            result_read_->stamp = stamp;
            result_read_->at = at;
        } else {
            if (body && body->substr(0, body->find('\n')) == "generation\t" + generation) parsed = parse_result(*body);
            result_read_ = ResultRead{generation, stamp, at, std::move(parsed), ++result_reads_, std::move(body)};
        }
    }
    const auto& parsed = result_read_->value;
    result_refused_ = parsed && !result_matches_roster(*parsed, entries);
    if (result_refused_) {
        // Not this round's captains: a broken file. The round
        // still ends when it says so, as a draw that pays no career.
        if (refused_result_ != generation) {
            refused_result_ = generation;
            log_error("Promod: the battle result does not match this round's roster; nobody is credited", kSource);
        }
        BattleResult void_result;
        void_result.over = parsed->over;
        void_result.seconds = parsed->seconds;
        void_result_ = std::move(void_result);
        return void_result_;
    }
    return parsed;
}

void Promod::handoff(Player& player) {
    player.in_battle = true;
    ++player.battle_seq;
}

// -- state reply parts --------------------------------------------------------

namespace {

std::atomic<long long> reply_part_serializations_{0};

// The bytes the web layer sends for a value (web.cpp reply_body()).
std::string serialized(const json& value) {
    ++reply_part_serializations_;
    return value.dump(-1, ' ', true);
}

// A key as dump() writes it, then the colon.
void append_key(std::string& out, const std::string& key) {
    const bool plain = std::all_of(key.begin(), key.end(),
                                   [](unsigned char c) { return c >= 0x20 && c < 0x7f && c != '"' && c != '\\'; });
    if (plain) {
        out += '"';
        out += key;
        out += '"';
    } else {
        out += json(key).dump(-1, ' ', true);
    }
    out += ':';
}

}  // namespace

ReplyPart::ReplyPart(json value_) : value(std::move(value_)), text(serialized(value)) {}

SharedReply::SharedReply(json value_) : value(std::move(value_)) {
    ++reply_part_serializations_;
    fields.reserve(value.size());
    for (const auto& [key, field] : value.items()) {
        std::string text;
        append_key(text, key);
        text += field.dump(-1, ' ', true);
        fields.emplace_back(key, std::move(text));
    }
}

long long Promod::reply_part_serializations() { return reply_part_serializations_.load(); }

namespace {

using Spliced = std::vector<std::pair<std::vector<std::string>, std::shared_ptr<const ReplyPart>>>;

// node as dump(-1, ' ', true) writes it, with each part of `parts` (the
// ones whose path runs through node, `depth` keys down) as serialized.
void write_spliced(std::string& out, const json& node, const std::vector<const Spliced::value_type*>& parts,
                   std::size_t depth) {
    for (const auto* part : parts)
        if (part->first.size() == depth) {
            out += part->second->text;
            return;
        }
    if (!node.is_object()) throw std::logic_error("a spliced reply part under a value that is not an object");
    out += '{';
    bool first = true;
    std::vector<const Spliced::value_type*> below;
    for (const auto& [key, field] : node.items()) {
        if (!first) out += ',';
        first = false;
        append_key(out, key);
        below.clear();
        for (const auto* part : parts)
            if (part->first[depth] == key) below.push_back(part);
        if (below.empty()) out += field.dump(-1, ' ', true);
        else write_spliced(out, field, below, depth + 1);
    }
    out += '}';
}

}  // namespace

json Answer::value() const {
    if (!shared) {
        if (spliced.empty()) return plain;
        json out = plain;
        for (const auto& [path, part] : spliced) {
            json* at = &out;
            for (const std::string& key : path) at = &at->at(key);
            *at = part->value;
        }
        return out;
    }
    json out = shared->value;
    out["teams"] = teams->value;
    out["slots"] = slots->value;
    out["roundResult"] = round_result ? round_result->value : json(nullptr);
    for (const auto& [key, field] : own.items()) out[key] = field;
    return out;
}

std::string Answer::text() const {
    if (!shared) {
        if (spliced.empty()) return plain.dump(-1, ' ', true);
        std::vector<const Spliced::value_type*> parts;
        std::size_t size = 256;
        for (const auto& part : spliced) {
            // Each key must be there (holding null), or the bytes would differ from value()'s.
            const json* at = &plain;
            for (const std::string& key : part.first) at = &at->at(key);
            parts.push_back(&part);
            size += part.second->text.size();
        }
        std::string out;
        out.reserve(size);
        write_spliced(out, plain, parts, 0);
        return out;
    }
    // The object's fields in key order (json's std::map order), as dump()
    // writes them: shared ones as they were serialized, the rest now.
    static const std::string kTeams = "teams", kSlots = "slots", kRoundResult = "roundResult";
    static const std::string kNull = "null";
    struct Field {
        const std::string* key;
        const std::string* text;  // serialized: with its key when keyed, else the value alone
        const json* value;        // the client's own, serialized here
        bool keyed;
    };
    std::vector<Field> fields;
    fields.reserve(shared->fields.size() + own.size() + 3);
    std::size_t size = 2;
    for (const auto& [key, text] : shared->fields) {
        fields.push_back({&key, &text, nullptr, true});
        size += text.size() + 1;
    }
    fields.push_back({&kTeams, &teams->text, nullptr, false});
    fields.push_back({&kSlots, &slots->text, nullptr, false});
    fields.push_back({&kRoundResult, round_result ? &round_result->text : &kNull, nullptr, false});
    for (auto field = own.begin(); field != own.end(); ++field) fields.push_back({&field.key(), nullptr, &field.value(), false});
    std::sort(fields.begin(), fields.end(), [](const Field& a, const Field& b) { return *a.key < *b.key; });
    for (std::size_t i = 1; i < fields.size(); ++i)
        if (*fields[i - 1].key == *fields[i].key) throw std::logic_error("a state reply field twice: " + *fields[i].key);
    std::string out;
    out.reserve(size + teams->text.size() + slots->text.size() + (round_result ? round_result->text.size() : 4) + 64 * own.size());
    out += '{';
    bool first = true;
    for (const Field& field : fields) {
        if (!first) out += ',';
        first = false;
        if (!field.keyed) append_key(out, *field.key);
        if (field.value) out += field.value->dump(-1, ' ', true);
        else out += *field.text;
    }
    out += '}';
    return out;
}

// -- requests ---------------------------------------------------------------

json Promod::request(const std::string& token, const json& data, const std::optional<std::string>& address) {
    return answer(token, data, address).value();
}

std::string Promod::request_text(const std::string& token, const json& data, const std::optional<std::string>& address) {
    const Answer made = answer(token, data, address);  // the lock is let go here
    return made.text();
}

Answer Promod::answer(const std::string& token, const json& data, const std::optional<std::string>& address) {
    std::unique_lock<std::recursive_mutex> guard(lock);
    Player* found = player(token, address);
    if (!found) throw PromodError("join the server first", client_text("join_first"));
    Player& me = *found;
    const std::string account = me.account;
    if (!data.is_object()) throw PromodError("expected an object");
    const json action = data.contains("action") ? data.at("action") : json("state");
    const double now = clock();
    me.seen = now;
    const json held = get(data, "careers", json());
    me.careers = held.is_string() ? std::optional<std::string>(held.get<std::string>()) : std::nullopt;
    // Only who sails or watches this round, or did until just now, has a demo of it.
    if (demos && data.contains("demo") && demo_names.count(account)) {
        if (assignments.count(account) || watching.count(account)) demo_names[account] = battle_name(me);
        json ship;
        if (const auto seat = assignments.find(account); seat != assignments.end() && seat->second >= 0 &&
                                                         seat->second < static_cast<long long>(entries.size()))
            ship = {{"slot", seat->second}, {"line", entries[static_cast<std::size_t>(seat->second)].line()}};
        me.demo_seals = demos->seal(account, demo_names.at(account), data.at("demo"), ship);
    }
    if (action == "equipment" || action == "fit" || action == "perks") {
        if (!me.kit_pace.take(now, kKitRate, kKitBurst)) throw TooFast("too many equipment requests; wait a moment", client_text("too_many_equipment"));
        const json preset_value = get(data, "preset", json());
        validate_ship(preset_value);
        const std::string preset = preset_value;
        const Template& hull = ship(preset);
        const auto rules_ = policy(preset);
        const auto families = gun_families(preset);
        if (action == "perks") save_perks(account, preset, get(data, "perks", json()));
        if (action == "fit") {
            if (locked(account)) throw PromodError("equipment is locked for this round", client_text("equipment_locked"));
            json value = fitting(account, preset);
            const json shown = value;
            if (data.contains("values")) {
                const json& given = data.at("values");
                if (!given.is_object()) throw PromodError("invalid ship fittings");
                value["modules"] = get(given, "modules", json());
                value["books"] = get(given, "books", json());
            }
            if (data.contains("cannonMode")) {
                const json modes_ = fittings->cannon_modes(hull, families);
                const json& wanted = data.at("cannonMode");
                if (!wanted.is_string() || !modes_.contains(wanted.get<std::string>())) throw PromodError("unknown cannon mode");
                value["cannons"] = modes_.at(wanted.get<std::string>());
            }
            json wanted_wood;
            if (data.contains("wood")) {
                wanted_wood = data.at("wood");
                if (!wanted_wood.is_string() || !wood_builds.contains(wanted_wood.get<std::string>())) throw PromodError("unknown wood build");
            } else if (me.fittings.count(preset) && me.fittings.at(preset).is_object()) {
                wanted_wood = get(me.fittings.at(preset), "wood", json());
            }
            const json checked = fittings->validate(hull, value, rules_.get());
            if (me.per_ship) {
                keep_ship(me, preset, shown, checked);
            } else {
                keep_books(me, shown.at("books"), checked.at("books"));
                me.fittings[preset] = checked;
            }
            // Only for a client that knows it: an older one keeps no fitting with a key it doesn't know.
            if (!wanted_wood.is_null()) me.fittings[preset]["wood"] = wanted_wood;
        }
        // What the ship sails with now, worked out once for the whole reply.
        const json sails = fitting(account, preset);
        Fittings::Described described = fittings->describe(hull, sails, families, rules_.get());
        json reply_ = {{"ok", true},
                       {"equipmentPreset", preset},
                       {"equipment", std::move(described.value)},
                       {"equipmentLocked", locked(account)},
                       {"perks", perk_choices(account, preset)},
                       {"loadout", {{"set", mode},
                                    {"setLabel", rules.at("sets").at(mode).value("label", mode)},
                                    {"leftOff", left_off(account, preset, &sails)}}}};
        if (me.per_ship) reply_["loadout"]["perShip"] = true;
        reply_["equipment"]["wood"] = wood(account, preset);
        reply_["equipment"]["woodBuilds"] = wood_builds;
        if (action == "fit" || action == "perks") {
            // What the client keeps in its profile.json for next time.
            const auto fitted = me.fittings.find(preset);
            const SetLoadout kit = me.loadout(mode, preset);
            reply_["saved"] = {{"preset", preset},
                               {"fitting", fitted == me.fittings.end() ? json(nullptr) : fitted->second},
                               {"shipClass", rules_ ? rules_->name : "*"},
                               {"set", mode},
                               {"perks", kit.perks},
                               {"books", kit.books}};
        }
        Answer made;
        made.plain = std::move(reply_);
        made.spliced.push_back({{"equipment", "slots"}, std::move(described.slots)});
        return made;
    }
    // Only these look at the battle (a poll reads it in reply(), once).
    std::optional<json> state;
    if (action == "unseat" || action == "resume" || action == "watch" || action == "take" || action == "concede") state = snapshot();
    const json rows = state ? state->at("rows") : json::array();
    if (action == "seat") {
        seat(me, get(data, "team", json()), now);
    } else if (action == "unseat") {
        // A captain of the running round keeps their place (and team) to
        // its end: once sunk they may spectate their teammates (watch).
        if ((phase == "active" || phase == "loading") && assignments.count(account))
            throw PromodError("you sail in this round; after sinking, spectate a teammate instead", client_text("sail_then_spectate"));
        if (seats.count(account) && !me.seat_pace.take(now, kSeatRate, kSeatBurst))
            throw TooFast("too many seat changes; wait a moment", client_text("too_many_seat_changes"));
        bool any_alive = false;
        for (const json& row : rows) any_alive = any_alive || row.at("alive").get<bool>();
        if (seats.erase(account)) lobby_ready.erase(account);
        resting.erase(account);
        assignments.erase(account);
        for (auto& votes : concede_votes) votes.erase(account);
        if (draft) draft->release(account);
        if (visitors_watch && phase == "active" && state && any_alive && failure.empty() && !watching.count(account) &&
            me.watch_pace.take(now, kWatchRate, kWatchBurst)) {
            // A visitor of this round: they spectate any ship, as before.
            const std::string sent_for = generation;
            try {
                const json slot = watch_target(me, rows, nullptr);
                native_released(guard, "watch", battle_name(me), slot, me.address);
                watched(token, address, sent_for);
            } catch (const PromodError& error) {
                log_info(std::string("Promod: spectating after leaving a seat failed: ") + error.what(), kSource);
            }
            Player* again = player(token, address);
            if (!again) throw PromodError("join the server first", client_text("join_first"));
            return state_reply(*again, clock());
        }
    } else if (action == "ready" && phase == "waiting") {
        if (!ready_up) throw PromodError("this ruleset starts rounds without a ready-up", client_text("no_ready_up"));
        if (!present().count(account)) throw PromodError("choose a team first", client_text("choose_team"));
        const json ready = get(data, "ready", json(true));
        if (ready.is_boolean() && !ready.get<bool>()) lobby_ready.erase(account);
        else lobby_ready.insert(account);
    } else if (action == "ban" || action == "pick" || action == "claim" || action == "ready") {
        if (phase != "draft" || !draft) throw PromodError("the draft is not running", client_text("draft_not_running"));
        const auto team = seats.find(account);
        if (team == seats.end()) throw PromodError("choose a team first", client_text("choose_team"));
        relieve();
        if (resting.count(account)) throw PromodError("you sit this round out: it has fewer ships than captains", client_text("sits_out"));
        const std::string hull = hull_text(get(data, "hull", json()));
        draft->tick(now, drafting());  // whose turn it is right now
        if (action == "ban") draft->nominate(team->second, account, hull, now);
        else if (action == "pick") draft->pick(team->second, account, hull, now);
        else if (action == "claim") draft->claim(team->second, account, hull, now);
        else draft->mark_ready(account);
        draft->tick(now, drafting());
    } else if (action == "resume") {
        if (!state || phase != "active" || !failure.empty()) throw PromodError("battle is changing maps; try again shortly", client_text("changing_maps"));
        if (!assignments.count(account) && !watching.count(account)) throw PromodError("join or spectate the battle first", client_text("join_or_spectate"));
        handoff(me);
    } else if (action == "left") {
        // The client left the battle scene (Leave, round end or lost connection).
        // The last round's scene often ends just after the next round's hand-off:
        // seq says which battle was left, and that one is not this one.
        const json left = get(data, "seq", json());
        if (!left.is_number_integer() || left.get<long long>() <= 0 || left.get<long long>() >= me.battle_seq) me.in_battle = false;
    } else if (action == "watch") {
        if (!state || phase != "active" || !failure.empty()) throw PromodError("battle is changing maps; try again shortly", client_text("changing_maps"));
        if (!me.watch_pace.take(now, kWatchRate, kWatchBurst)) throw TooFast("too many watch requests; wait a moment", client_text("too_many_watch"));
        const json slot = watch_target(me, rows, get(data, "slot", json()));
        const std::string sent_for = generation;
        native_released(guard, "watch", battle_name(me), slot, me.address);
        watched(token, address, sent_for);  // the lock was released: look the session up again
        Player* again = player(token, address);
        if (!again) throw PromodError("join the server first", client_text("join_first"));
        return state_reply(*again, clock());
    } else if (action == "take") {
        // A sunk captain takes over a living bot's ship of their own team.
        if (!state || phase != "active" || !failure.empty()) throw PromodError("battle is changing maps; try again shortly", client_text("changing_maps"));
        if (!me.watch_pace.take(now, kWatchRate, kWatchBurst)) throw TooFast("too many watch requests; wait a moment", client_text("too_many_watch"));
        if (!assignments.count(account)) {
            // Joined after the round began: they take a living bot's ship, not a seat for later.
            if (state->value("over", false)) throw PromodError("that ship cannot be taken over", client_text("cannot_take_over"));
            late_join(guard, token, address, rows, get(data, "slot", json()));
            Player* again = player(token, address);
            if (!again) throw PromodError("join the server first", client_text("join_first"));
            return state_reply(*again, clock());
        }
        const json slot = take_target(me, rows, get(data, "slot", json()));
        const std::string sent_for = generation;
        native_released(guard, "take", battle_name(me), slot);
        Player* again = player(token, address);  // the lock was released: look the session up again
        if (!again) throw PromodError("join the server first", client_text("join_first"));
        // From the lobby screen: into the battle, where the ship waits.
        if (generation == sent_for && phase == "active" && !again->in_battle) handoff(*again);
        return state_reply(*again, clock());
    } else if (action == "concede") {
        concede(account, data.contains("vote") ? data.at("vote") : json(true), state, guard);
        Player* again = player(token, address);  // the lock may have been released: look the session up again
        if (!again) throw PromodError("join the server first", client_text("join_first"));
        return state_reply(*again, clock());
    } else if (action == "vote") {
        cast_vote(account, get(data, "set", json()), get(data, "map", json()));
    } else if (action == "join") {
        throw PromodError("choose a team; ships are drafted before each round", client_text("choose_team_drafted"));
    } else if (action != "state") {
        throw PromodError("unknown Promod operation");
    }
    return state_reply(me, now);
}

void Promod::seat(Player& me, const json& team, double now) {
    const std::string& account = me.account;
    // Python's "seats.get(account) == team": no seat equals null, and
    // true/1.0 equal the seat 1.
    const auto current = seats.find(account);
    if (current == seats.end() ? team.is_null()
                               : (team.is_boolean() ? (team.get<bool>() ? 1 : 0) == current->second
                                                    : team.is_number() && team.get<double>() == current->second))
        return;
    // While a round loads or runs its teams are its captains': a seat
    // taken now would count as one of them (concede, mercy rule).
    if (phase == "loading" || phase == "active") throw PromodError("seats change between rounds; wait for this one to end", client_text("seats_between_rounds"));
    std::array<int, 2> counts_{0, 0};
    for (const auto& [a, t] : present())
        if (a != account) ++counts_[static_cast<std::size_t>(t)];
    if (!team_allowed(counts_, team, seats_open())) throw PromodError("that team would unbalance the humans", client_text("team_unbalanced"));
    if (!me.seat_pace.take(now, kSeatRate, kSeatBurst)) throw TooFast("too many seat changes; wait a moment", client_text("too_many_seat_changes"));
    seats[account] = static_cast<int>(team.get<long long>());
    resting.erase(account);
    lobby_ready.erase(account);  // the others stay ready: one player's moves cannot hold the draft
    if (draft) draft->release(account);
}

json Promod::watch_target(const Player& me, const json& rows, const json& slot) const {
    // A captain of this round spectates their own team only, after sinking
    // (the team they were drafted on, not a seat taken since).
    // A visitor (not drafted this round) watches only where the server
    // allows it.
    if (!assignments.count(me.account) && !visitors_watch)
        throw PromodError("this server does not let visitors watch a round", client_text("no_visitors"));
    const json* own = nullptr;
    if (assignments.count(me.account)) {
        own = row_at(rows, assignments.at(me.account));
        if (!own) throw PromodError("no surviving ship to watch", client_text("nothing_to_watch"));
        if (own->at("alive").get<bool>()) throw PromodError("cannot abandon a surviving ship to spectate", client_text("ship_still_afloat"));
    }
    const json* target = nullptr;
    for (const json& row : rows)
        if (row.at("alive").get<bool>() && (slot.is_null() || row.at("slot") == slot) &&
            (!own || !slot.is_null() || row.at("team") == own->at("team"))) {
            target = &row;
            break;
        }
    if (!target) throw PromodError("no surviving ship to watch", client_text("nothing_to_watch"));
    if (own && target->at("team") != own->at("team")) throw PromodError("spectate a teammate after sinking", client_text("spectate_teammate"));
    return target->at("slot");
}

json Promod::take_target(const Player& me, const json& rows, const json& slot) const {
    const json* own = assignments.count(me.account) ? row_at(rows, assignments.at(me.account)) : nullptr;
    if (!own || own->at("alive").get<bool>())
        throw PromodError("only a captain whose ship is lost can take over a bot", client_text("take_after_sinking"));
    for (const json& row : rows) {
        if (slot.is_null() || row.at("slot") != slot) continue;
        if (!row.at("bot").get<bool>() || !row.at("alive").get<bool>() || row.at("team") != own->at("team")) break;
        if (row.contains("commander") && row.at("commander") != battle_name(me))
            throw PromodError("another captain already commands that ship", client_text("ship_already_commanded"));
        return row.at("slot");
    }
    throw PromodError("that ship cannot be taken over", client_text("cannot_take_over"));
}

// The round's bot in that slot gives way to a player who joined after the
// round began: the roster lists them there (with their fitting of that hull,
// their address and their join token), the battle server admits them into the
// bot's place ("admit": a ship of their own fitting where the bot sailed), and
// they are handed the battle. The teams' humans stay within one of each other,
// as seating has them. If the battle server refuses, the roster is put back.
void Promod::late_join(std::unique_lock<std::recursive_mutex>& guard, const std::string& token,
                       const std::optional<std::string>& address, const json& rows, const json& slot) {
    Player* me = player(token, address);
    if (!me) throw PromodError("join the server first", client_text("join_first"));
    const json* row = slot.is_null() ? nullptr : row_at(rows, slot);
    if (!row || !row->at("bot").get<bool>() || !row->at("alive").get<bool>() || row->contains("commander"))
        throw PromodError("that ship cannot be taken over", client_text("cannot_take_over"));
    const long long at = slot.get<long long>();
    if (at < 0 || static_cast<std::size_t>(at) >= entries.size() || !entries[static_cast<std::size_t>(at)].bot ||
        entries[static_cast<std::size_t>(at)].preset != row->at("preset").get<std::string>())
        throw PromodError("that ship cannot be taken over", client_text("cannot_take_over"));
    const int team = entries[static_cast<std::size_t>(at)].team;
    std::array<int, 2> humans{0, 0};
    for (const auto& [account, seat] : assignments)
        if (seat >= 0 && static_cast<std::size_t>(seat) < entries.size()) ++humans[static_cast<std::size_t>(entries[static_cast<std::size_t>(seat)].team)];
    if (!team_allowed(humans, json(team), team_size())) throw PromodError("that team would unbalance the humans", client_text("team_unbalanced"));
    const std::string name = me->name;
    for (const RosterEntry& entry : entries)
        if (entry.name == name) throw PromodError("that ship cannot be taken over", client_text("cannot_take_over"));
    const std::string account = me->account, sent_for = generation;
    RosterEntry entry;
    entry.team = team;
    entry.nation = kTeamNation;
    entry.preset = entries[static_cast<std::size_t>(at)].preset;
    entry.name = name;
    entry.flag = me->flag;
    try {
        entry = equipped(account, entry.preset, entry);
    } catch (const std::exception& error) {
        log_warning("Promod: " + entry.preset + " sails unfitted (" + error.what() + ")", kSource);
    }
    const RosterEntry bot = entries[static_cast<std::size_t>(at)];
    entries[static_cast<std::size_t>(at)] = entry;
    assignments[account] = at;
    demo_names[account] = name;
    const bool sat_out = resting.erase(account);  // they sail after all
    names[name] = "human:" + account;
    round_woods[name] = wood(account, entry.preset);
    const auto put_back = [&] {
        if (generation != sent_for) return;  // a new round has its own roster
        if (static_cast<std::size_t>(at) < entries.size() && entries[static_cast<std::size_t>(at)].name == name)
            entries[static_cast<std::size_t>(at)] = bot;
        if (assignments.count(account) && assignments.at(account) == at) assignments.erase(account);
        if (sat_out) resting.insert(account);
        names.erase(name);
        round_woods.erase(name);
        try {
            write_entries();
        } catch (const std::exception& error) {
            log_warning(std::string("Promod: cannot put the roster back after a refused late join: ") + error.what(), kSource);
        }
    };
    try {
        write_entries();  // before the admit: the battle server checks its row there
        native_released(guard, "admit", name, slot, entry.preset);
    } catch (...) {
        put_back();
        throw;
    }
    if (generation != sent_for || phase != "active") return;
    seats[account] = team;  // and on that team for the next round
    if (const auto times = times_rested_.find(account); sat_out && times != times_rested_.end()) --times->second;
    if (Player* again = player(token, address)) handoff(*again);
}

void Promod::watched(const std::string& token, const std::optional<std::string>& address, const std::string& sent_for) {
    // The battle server took the watch; the lock is held again.
    Player* me = player(token, address);
    if (!me || generation != sent_for || phase != "active") return;
    const bool first = !watching.count(me->account) && !assignments.count(me->account);
    const bool listed = assignments.count(me->account) || watching.count(me->account);
    watching.insert(me->account);
    demo_names[me->account] = battle_name(*me);
    if (!listed) {
        // Their address joins the battle server's allow-list before they are
        // handed the battle endpoint.
        try {
            write_entries();
        } catch (const std::exception& error) {
            log_warning(std::string("Promod: cannot add a spectator to the battle allow-list: ") + error.what(), kSource);
        }
    }
    if (first) handoff(*me);
}

std::optional<int> Promod::team_of(const std::string& account, const json& rows) const {
    const auto slot = assignments.find(account);
    if (slot != assignments.end()) {
        if (const json* row = row_at(rows, slot->second)) return row->at("team").get<int>();
        if (slot->second >= 0 && slot->second < static_cast<long long>(entries.size()))
            return entries[static_cast<std::size_t>(slot->second)].team;
    }
    const auto seated = present();
    const auto found = seated.find(account);
    return found == seated.end() ? std::nullopt : std::optional<int>(found->second);
}

std::set<std::string> Promod::captains(int team, const json& rows) const {
    // The connected accounts drafted on that team this round: a spectator,
    // or a player seated after the draft, is never one.
    std::set<std::string> out;
    for (const auto& [token, player] : sessions) {
        const std::string& account = player.account;
        if (assignments.count(account) && team_of(account, rows) == team) out.insert(account);
    }
    return out;
}

void Promod::concede(const std::string& account, const json& vote, const std::optional<json>& state,
                     std::unique_lock<std::recursive_mutex>& guard) {
    if (phase != "active" || !state || !failure.empty()) throw PromodError("there is no round to give up", client_text("no_round_to_give_up"));
    const json& rows = state->at("rows");
    const auto team = team_of(account, rows);
    if (!team || !captains(*team, rows).count(account)) throw PromodError("only a captain of this round can give it up", client_text("captains_give_up"));
    auto& votes = concede_votes[static_cast<std::size_t>(*team)];
    if (truthy(vote)) votes.insert(account);
    else votes.erase(account);
    const auto team_captains = captains(*team, rows);
    if (!conceded && std::includes(votes.begin(), votes.end(), team_captains.begin(), team_captains.end())) {
        log_info("Promod: team " + std::to_string(*team) + " concedes the round", kSource);
        // Set first: the lock is released while the battle server acks, and
        // nobody else may concede meanwhile.
        conceded = true;
        const std::string sent_for = generation;
        try {
            native_released(guard, "concede", "-", *team);
        } catch (...) {
            if (generation == sent_for) conceded = false;
            throw;
        }
    }
}

void Promod::mercy(const std::optional<json>& state, std::unique_lock<std::recursive_mutex>* guard) {
    const long long afloat = engagement.mercy;
    if (conceded || !afloat || !state || truthy(get(*state, "over", json()))) return;
    const json& rows = state->at("rows");
    std::array<long long, 2> standing{0, 0};
    for (const json& row : rows)
        if (row.at("alive").get<bool>()) ++standing[static_cast<std::size_t>(row.at("team").get<int>())];
    for (int team = 0; team < 2; ++team)
        if (standing[static_cast<std::size_t>(team)] == 1 && standing[static_cast<std::size_t>(1 - team)] >= afloat &&
            captains(team, rows).empty()) {
            log_info("Promod: captainless team " + std::to_string(team) + " down to its last ship; round over", kSource);
            conceded = true;  // first: the lock may be released while the battle server acks
            const std::string sent_for = generation;
            try {
                battle_command(guard, "concede", "-", team);
            } catch (...) {
                if (generation == sent_for) conceded = false;
                throw;
            }
            return;
        }
}

void Promod::touch() {
    ++touched_;
    pools_.clear();
    validators_.clear();
    item_scales_json_.clear();
    ship_names_.reset();
    round_summaries_.clear();
    reply_base_.reset();
}

bool Promod::reply_base_current(const ReplyBase& base, const std::optional<json>& state, long long result_serial,
                                const std::string& phase_name) const {
    if (base.touched != touched_ || base.phase != phase || base.phase_name != phase_name || base.mode != mode ||
        base.index != index || base.generation != generation || base.failure != failure ||
        base.failure_id != failure_text.id || base.failure_args != failure_text.args || base.result_serial != result_serial ||
        (result_serial >= 0 && base.result_refused != result_refused_) || base.ledger != ledger.get() ||
        base.ledger_revision != ledger->revision() || base.min_per_team != min_per_team || base.team_size != team_size() ||
        base.engage_seconds != engagement.seconds || base.ready_up != ready_up || base.sailing_model != sailing_model ||
        base.seats != seats || base.names != names || base.round_woods != round_woods || base.state != state ||
        base.sessions.size() != sessions.size())
        return false;
    auto kept = base.sessions.begin();
    for (const auto& [token, player] : sessions) {
        if (kept->first != player.account || kept->second != player.name) return false;
        ++kept;
    }
    return true;
}

Promod::ReplyBase& Promod::reply_base(const std::optional<json>& state, const std::optional<BattleResult>& result_,
                                      long long result_serial, const std::string& phase_name) {
    if (reply_base_ && reply_base_current(*reply_base_, state, result_serial, phase_name)) return *reply_base_;
    ++reply_base_builds_;
    auto base = std::make_unique<ReplyBase>();
    base->touched = touched_;
    base->phase = phase;
    base->phase_name = phase_name;
    base->mode = mode;
    base->index = index;
    base->generation = generation;
    base->failure = failure;
    base->failure_id = failure_text.id;
    base->failure_args = failure_text.args;
    base->result_serial = result_serial;
    base->result_refused = result_refused_;
    base->ledger = ledger.get();
    for (const auto& [token, player] : sessions) base->sessions.emplace_back(player.account, player.name);
    base->seats = seats;
    base->names = names;
    base->round_woods = round_woods;
    base->min_per_team = min_per_team;
    base->team_size = team_size();
    base->engage_seconds = engagement.seconds;
    base->ready_up = ready_up;
    base->sailing_model = sailing_model;

    json rows = state ? state->at("rows") : json::array();
    for (json& row : rows) {
        const auto build = round_woods.find(row.at("name").get<std::string>());
        if (build != round_woods.end()) row["wood"] = build->second;
        row["career"] = career_for_name(row.at("name"));
        row["xp"] = row["career"].at("xp");
        const auto hull = hulls.find(row.at("preset").get<std::string>());
        row["br"] = hull != hulls.end() ? json(hull->second.battle_rating) : json(0);
        row["rate"] = hull != hulls.end() ? json(hull->second.rate) : json(nullptr);
    }
    json careers = json::object();
    for (const json& row : rows) careers[row.at("name").get<std::string>()] = row.at("career");
    if (careers != careers_ || !careers_serial_) careers_ = std::move(careers), ++careers_serial_;
    base->careers_key = generation + ":" + std::to_string(careers_serial_);
    // After the careers: an unknown name's first identity() write is in them.
    base->ledger_revision = ledger->revision();
    const json& arena_ = arena();
    const auto pool_ = pool_entry(mode, arena_);
    const auto& validator_ = pool_->validator;
    const json& spec = rules.at("sets").at(mode);
    const auto seated_map = present();
    const auto display = display_names();
    std::array<int, 2>& seated = base->seated;
    for (const auto& [a, t] : seated_map) ++seated[static_cast<std::size_t>(t)];
    // The seated players' names, for the team lists (sorted, as the panel shows them).
    std::array<std::vector<std::string>, 2> team_names;
    {
        for (const auto& [a, t] : seated_map) {
            const auto found = display.find(a);
            if (found != display.end()) team_names[static_cast<std::size_t>(t)].push_back(found->second);
        }
        for (auto& list : team_names) std::sort(list.begin(), list.end());
    }
    json teams = json::array();
    for (int t = 0; t < 2; ++t) {
        double br = 0, alive_br = 0;
        long long humans = 0, alive = 0;
        for (const json& row : rows)
            if (row.at("team") == t) {
                br += row.at("br").get<double>();
                humans += !row.at("controller").get<std::string>().empty();
                if (row.at("alive").get<bool>()) {
                    alive_br += row.at("br").get<double>();
                    ++alive;
                }
            }
        // canSeat is the player's own: reply() adds it.
        teams.push_back({{"team", t},
                         {"nation", kTeamNation},
                         {"br", br},
                         {"aliveBR", alive_br},
                         {"maxBR", static_cast<double>(validator_->cap.micros) / 1e6},
                         {"minBR", static_cast<double>(validator_->floor) / 1e6},
                         {"seated", seated[static_cast<std::size_t>(t)]},
                         {"captains", std::move(team_names[static_cast<std::size_t>(t)])},
                         {"humans", humans},
                         {"alive", alive}});
    }
    const bool over = phase != "active" || (result_ && result_->over);
    // Read in place (a ?: with json::object() would copy the whole snapshot).
    const json no_state = json::object();
    const json& st = state ? *state : no_state;
    json shared = {{"ok", true},
                   {"map", arena_.at("name")},
                   {"generation", generation},
                   {"mapPreview", arena_.at("tier").at("status") == "preview"},
                   {"mode", mode},
                   {"modeLabel", spec.contains("label") ? spec.at("label") : json(mode)},
                   {"brRule", spec.at("mode")},
                   {"rates", spec.at("rates")},
                   {"ships", pool_->presets},
                   {"shipChoices", pool_->pool},
                   {"teamNations", json::array({kTeamNation, kTeamNation})},
                   {"mapId", arena_.at("id")},
                   {"waterProfile", get(arena_, "waterProfile", json("preview"))},
                   {"friendlyFire", false},
                   {"sailingModel", sailing_model},
                   {"phase", phase_name},
                   {"secondsLeft", over ? json(0) : get(st, "secondsLeft", json(0))},
                   {"lastExtension", get(st, "lastExtension", json(0))},
                   {"extensionAge", get(st, "extensionAge", json(0))},
                   {"sinkCount", get(st, "sinkCount", json(0))},
                   {"timerRule", "half-sink-interval"},
                   {"engageSeconds", engagement.seconds},
                   {"minPerTeam", captains_needed()},
                   {"teamSize", validator_->team_size()},
                   {"readyUp", ready_up},
                   {"intermission", phase != "active"},
                   {"error", failure}};
    if (!failure.empty() && !failure_text.id.empty()) {
        shared["errorId"] = failure_text.id;
        shared["errorArgs"] = failure_text.args;
    }
    // The ruleset's item values for this round's set, when it has some:
    // clients show these numbers; the battle server applies them.
    json scales = item_scales_json();
    if (!scales.empty()) shared["itemScales"] = std::move(scales);
    base->shared = std::make_shared<const SharedReply>(std::move(shared));
    base->teams = std::move(teams);
    base->rows = std::move(rows);
    base->state = state;  // kept to compare with (a copy once per lobby state, not per poll)
    reply_base_ = std::move(base);
    return *reply_base_;
}

Answer Promod::state_reply(Player& me, double now) {
    const std::string account = me.account, name = me.name;
    // Both read in place: neither is read again before this reply is made.
    static const std::optional<json> no_state;
    static const std::optional<BattleResult> no_result;
    const std::optional<json>* state = &no_state;
    if (phase == "active" || phase == "loading" || phase == "results") state = &snapshot();
    // The result file matters only while a round runs and in its results.
    const std::optional<BattleResult>* read_result = &no_result;
    long long result_serial = -1;
    if (phase == "active" || phase == "results") {
        read_result = &result_in_place();
        result_serial = result_read_ ? result_read_->serial : -1;
    }
    const auto seat_ = seats.find(account);
    const json my_seat = seat_ == seats.end() ? json(nullptr) : json(seat_->second);
    const std::optional<int> my_team_seat = seat_ == seats.end() ? std::nullopt : std::optional<int>(seat_->second);
    std::string phase_name;
    double phase_left = 0;
    if (phase == "draft") {
        phase_name = draft->phase == "bans" ? "draft-bans" : draft->phase == "picks" ? "draft-picks" : "loadout";
        phase_left = draft->seconds_left(now, my_team_seat, account);
    } else {
        phase_name = phase == "results" ? "intermission" : phase;
        phase_left = phase == "results" ? std::max(0.0, phase_deadline.value() - now) : 0;
    }
    // Everything below this line is the player's own (or their team's).
    const std::optional<BattleResult>& result_ = *read_result;
    ReplyBase& base = reply_base(*state, result_, result_serial, phase_name);
    const json& rows = base.rows;
    std::shared_ptr<const ReplyPart> round_result;  // none: null
    if (phase == "results" && result_ && result_->over) {
        std::optional<int> own_team;
        for (const ResultShip& ship_ : result_->ships) {
            const auto key = names.find(ship_.name);
            if (key != names.end() && key->second == "human:" + account) {
                own_team = ship_.team;
                break;
            }
        }
        if (!own_team)
            for (const json& row : rows)
                if (row.at("controller") == name) {
                    own_team = row.at("team").get<int>();
                    break;
                }
        auto shown = base.round_results.find(own_team);
        if (shown == base.round_results.end()) {
            if (!ship_names_) {
                ship_names_.emplace();
                for (const auto& [preset, hull] : hulls) (*ship_names_)[preset] = hull.name;
            }
            // The same for every poll of this result by this team.
            const auto key = std::make_tuple(result_read_ ? result_read_->serial : -1, generation, own_team);
            auto summary = round_summaries_.find(key);
            if (summary == round_summaries_.end()) {
                if (round_summaries_.size() > 16) round_summaries_.clear();
                summary = round_summaries_.emplace(key, round_summary(result_, generation, own_team, *ship_names_)).first;
            }
            json made = summary->second;
            for (json& row : made.at("rows")) {
                const auto build = round_woods.find(row.at("name").get<std::string>());
                if (build != round_woods.end()) row["wood"] = build->second;
            }
            shown = base.round_results.emplace(own_team, std::make_shared<const ReplyPart>(std::move(made))).first;
        }
        round_result = shown->second;
    }
    const std::optional<int> my_team = phase == "active" && !rows.empty() ? team_of(account, rows) : std::nullopt;
    const std::set<std::string> team_captains = my_team ? captains(*my_team, rows) : std::set<std::string>();
    // Each ship's idle-penalty timer goes to its own team only: an
    // enemy's timer tells when it must close in. The results show them all.
    // The careers change once a round and are most of the slots: a client that
    // says it holds these ("careers", the key it was last sent) gets them left out.
    const bool holds_careers = me.careers && *me.careers == base.careers_key;
    const int seen_by = phase == "results" ? 2 : my_team.value_or(-1);
    auto shown_rows = base.slots.find({seen_by, holds_careers});
    if (shown_rows == base.slots.end()) {
        json made = rows;
        for (json& row : made) {
            if (seen_by != 2 && row.at("team") != seen_by) row["engageLeft"] = nullptr;
            if (holds_careers) row.erase("career");
        }
        shown_rows = base.slots.emplace(std::make_pair(seen_by, holds_careers), std::make_shared<const ReplyPart>(std::move(made))).first;
    }
    std::shared_ptr<const ReplyPart> slots = shown_rows->second;
    const json own_slot = slot_of(assignments, account);
    const json* own = row_at(slots->value, own_slot);
    long long votes = 0;
    if (my_team)
        for (const std::string& a : concede_votes[static_cast<std::size_t>(*my_team)]) votes += team_captains.count(a);
    Answer reply_;
    reply_.shared = base.shared;
    reply_.slots = std::move(slots);
    reply_.round_result = std::move(round_result);
    {
        std::array<int, 2> after = base.seated;
        if (seat_ != seats.end()) after[static_cast<std::size_t>(seat_->second)] -= 1;
        const bool open = phase != "loading" && phase != "active";  // as seat() has it
        const std::pair<bool, bool> can_seat{open && my_seat != 0 && team_allowed(after, 0, seats_open()), open && my_seat != 1 && team_allowed(after, 1, seats_open())};
        auto teams = base.team_lists.find(can_seat);
        if (teams == base.team_lists.end()) {
            json made = base.teams;
            made[0]["canSeat"] = can_seat.first;
            made[1]["canSeat"] = can_seat.second;
            teams = base.team_lists.emplace(can_seat, std::make_shared<const ReplyPart>(std::move(made))).first;
        }
        reply_.teams = teams->second;
    }
    // The client's own fields, in the order they were always worked out
    // (some write the ledger the first time).
    json& mine = reply_.own;
    mine["seat"] = my_seat;
    mine["phaseSecondsLeft"] = py_round(phase_left, 1);
    const bool sits_out = phase != "waiting" && phase != "results" && seat_ != seats.end() && resting.count(account);
    if (sits_out) mine["sitsOut"] = true;  // seated, without a ship this round: they see the draft as a visitor does
    if (me.careers) mine["careers"] = base.careers_key;
    mine["draft"] = draft && phase == "draft" ? draft->public_view(account, sits_out ? std::nullopt : my_team_seat, display_names(), now) : json(nullptr);
    mine["engageLeft"] = own && own->at("alive").get<bool>() ? own->at("engageLeft") : json(nullptr);
    mine["ownSlot"] = own_slot;
    mine["watching"] = watching.count(account) != 0;
    mine["inBattle"] = me.in_battle;
    mine["battle"] = me.in_battle && phase == "active" ? battle_params(me) : json(nullptr);
    mine["lobbyReady"] = lobby_readiness(account);
    if (json view = vote_view(account); !view.is_null()) mine["vote"] = std::move(view);
    mine["name"] = name;
    mine["flag"] = me.flag;
    if (!me.demo_seals.is_null()) mine["demoSeals"] = std::exchange(me.demo_seals, nullptr);
    mine["equipmentLocked"] = locked(account);
    mine["concede"] = {{"available", team_captains.count(account) && !conceded},
                       {"yours", my_team ? concede_votes[static_cast<std::size_t>(*my_team)].count(account) != 0 : false},
                       {"votes", votes},
                       {"needed", team_captains.size()}};
    mine["xp"] = ledger->identity("human:" + account, name);
    mine["career"] = career_profile("human:" + account);
    // Both teams and spectators see each claimed ship's wood, so the host
    // knows nothing the captains don't.
    if (draft && phase == "draft") {
        for (const auto& [who, claim] : draft->claims)
            mine["draft"]["teams"][static_cast<std::size_t>(claim.first)]["woods"][claim.second] = wood(who, claim.second);
        for (std::size_t t = 0; t < 2; ++t) {
            // Beside the picks: a team may bring a ship twice, each in its own wood.
            json woods = json::array();
            const auto sailing = draft->captains(static_cast<int>(t));
            for (std::size_t i = 0; i < sailing.size(); ++i)
                woods.push_back(sailing[i] ? json(wood(*sailing[i], draft->picks[t][i])) : json(nullptr));
            mine["draft"]["teams"][t]["pickWoods"] = woods;
        }
    }
    return reply_;
}

// -- round lifecycle ----------------------------------------------------------

std::map<std::string, int> Promod::drafting() const {
    std::map<std::string, int> out = present();
    for (const std::string& account : resting) out.erase(account);
    return out;
}

// A team's seated players, the first to sail first.
std::vector<std::string> Promod::by_turn_to_sail(int team) const {
    std::map<std::string, long long> joined;
    for (const auto& [token, player] : sessions) joined[player.account] = player.joined;
    const auto turn = [&](const std::string& account) {
        const auto times = times_rested_.find(account);
        return std::make_pair(times == times_rested_.end() ? 0 : -times->second, joined.at(account));
    };
    std::vector<std::string> out;
    for (const auto& [account, seat_] : present())
        if (seat_ == team) out.push_back(account);
    std::sort(out.begin(), out.end(), [&](const std::string& a, const std::string& b) { return turn(a) < turn(b); });
    return out;
}

void Promod::choose_resting() {
    resting.clear();
    for (auto it = times_rested_.begin(); it != times_rested_.end();) it = session_of(it->first) ? std::next(it) : times_rested_.erase(it);
    const auto size = static_cast<std::size_t>(team_size());
    for (int team = 0; team < 2; ++team) {
        const std::vector<std::string> seated = by_turn_to_sail(team);
        for (std::size_t i = size; i < seated.size(); ++i) resting.insert(seated[i]);
    }
    for (const std::string& account : resting) ++times_rested_[account];
    if (!resting.empty())
        log_info("Promod: " + std::to_string(resting.size()) + " seated captains sit out this " + std::to_string(size) + "v" + std::to_string(size), kSource);
}

void Promod::relieve() {
    if (resting.empty()) return;
    const auto size = static_cast<std::size_t>(team_size());
    for (int team = 0; team < 2; ++team) {
        std::size_t sailing = 0;
        for (const auto& [account, seat_] : drafting()) sailing += seat_ == team;
        for (const std::string& account : by_turn_to_sail(team)) {
            if (sailing >= size) break;
            if (resting.erase(account)) --times_rested_[account], ++sailing;
        }
    }
}

void Promod::start_draft(double now) {
    lobby_ready.clear();
    ready_since.reset();
    choose_resting();
    draft = std::make_unique<RoundDraft>(current_validator(), rules, drafting(), hex_token(8), now, mode);
    phase = "draft";
    phase_deadline.reset();
}

// A bot captain for a drafted hull nobody claimed: the hull's default fitting
// and a "[BOT]" name no player can join with, numbered when the hull repeats.
RosterEntry Promod::bot_entry(int team, const std::string& preset, const std::vector<RosterEntry>& rows) {
    RosterEntry entry;
    entry.bot = true;
    entry.team = team;
    entry.nation = kTeamNation;
    entry.preset = preset;
    const auto hull = hulls.find(preset);
    const std::string base = "[BOT] " + utf8_prefix(hull != hulls.end() && !hull->second.name.empty() ? hull->second.name : preset, 40);
    entry.name = base;
    for (int n = 2; std::any_of(rows.begin(), rows.end(), [&](const RosterEntry& row) { return row.name == entry.name; }); ++n)
        entry.name = base + " " + std::to_string(n);
    try {
        const Template& ship_ = ship(preset);
        const auto rules_ = policy(preset);
        const Fittings::Battle battle =
            fittings->battle(ship_, fittings->default_value(ship_, gun_families(preset), rules_.get()), rules_.get());
        entry.modules = battle.modules;
        entry.cannons = battle.cannons;
        for (const json& id : wood_builds.at(kDefaultWood)) entry.modules.push_back(id.get<long long>());
    } catch (const std::exception& error) {
        log_warning("Promod: bot " + preset + " sails unfitted (" + error.what() + ")", kSource);
    }
    return entry;
}

void Promod::begin() {
    generation = hex_token(12);
    campaign = hex_token(12);
    seat_key = hex_token(16);
    seq = 0;
    names.clear();
    round_woods.clear();
    assignments.clear();
    demo_names.clear();
    concede_votes = {};
    conceded = false;
    const auto display = display_names();
    const auto seated = drafting();
    // Each drafted ship's captain: who claimed it, else a seated one without a ship.
    std::array<std::vector<std::optional<std::string>>, 2> sailing;
    for (int team = 0; team < 2; ++team) {
        auto& captains_ = sailing[static_cast<std::size_t>(team)] = draft->captains(team, seated);
        std::set<std::string> claimers;
        for (const auto& who : captains_)
            if (who) claimers.insert(*who);
        std::vector<std::string> waiting;  // sorted: the map is
        for (const auto& [account, t] : seated)
            if (t == team && !claimers.count(account)) waiting.push_back(account);
        std::size_t next = 0;
        for (auto& who : captains_)
            if (next < waiting.size() && !who) who = waiting[next++];
    }
    std::map<std::string, long long> flags;
    for (const auto& [token, player] : sessions) flags[player.account] = player.flag;
    std::vector<RosterEntry> rows;
    for (int t = 0; t < 2; ++t)
        for (std::size_t i = 0; i < draft->picks[static_cast<std::size_t>(t)].size(); ++i) {  // slots in roster order, team by team
            const std::string preset = draft->picks[static_cast<std::size_t>(t)][i];
            const auto& account = sailing[static_cast<std::size_t>(t)][i];
            if (!account) {
                if (bots) {
                    rows.push_back(bot_entry(t, preset, rows));
                    round_woods[rows.back().name] = kDefaultWood;
                }
                continue;
            }
            RosterEntry entry;
            entry.team = t;
            entry.nation = kTeamNation;
            entry.preset = preset;
            entry.name = display.at(*account);
            entry.flag = flags.count(*account) ? flags.at(*account) : 0;
            try {
                rows.push_back(equipped(*account, preset, entry));
                round_woods[entry.name] = wood(*account, preset);
            } catch (const std::exception& error) {
                // Not even the default fitting: the hull's own, as the battle server has it.
                log_warning("Promod: " + preset + " sails unfitted (" + error.what() + ")", kSource);
                rows.push_back(entry);
            }
            names[entry.name] = "human:" + *account;
            assignments[*account] = static_cast<long long>(rows.size()) - 1;
            demo_names[*account] = entry.name;
        }
    entries = rows;
    if (demos) {
        const json centre = battle_centre();
        const json& spec = rules.at("sets").at(mode);
        demos->begin(generation, {{"map", arena().at("name")}, {"mapId", arena().at("id")}, {"mode", mode},
                                  {"modeLabel", spec.contains("label") ? spec.at("label") : json(mode)},
                                  {"teamSize", team_size(mode)}, {"itemScales", item_scales_json()},
                                  {"scene", arena().at("battleProfile").at("scene")}, {"campaignId", campaign},
                                  {"centreX", centre.at(0)}, {"centreZ", centre.at(1)}});
    }
    write_entries();
    phase = "loading";
}

void Promod::start() {
    {
        // The HTTP servers already answer (App::info reads the phase, mode and
        // arena under this lock), so the first round is set under it too.
        std::lock_guard<std::recursive_mutex> guard(lock);
        // A restart keeps the set and map the rotation was on: it was not sailed yet,
        // or its round was cut short.
        if (!resume_rotation()) advance();
        phase = "waiting";
    }
    thread = std::thread([this] { run(); });
}

bool Promod::teams_full() const {
    const auto seated = counts().second;
    // With bots, they make up the sides: one captain on either starts a round.
    if (bots) return seated[0] + seated[1] >= 1;
    return std::min(seated[0], seated[1]) >= captains_needed();
}

bool Promod::teams_playable() const {
    const auto seated = counts().second;
    if (bots) return seated[0] + seated[1] >= 1;
    return std::min(seated[0], seated[1]) >= 1;
}

bool Promod::ready_to_draft() const {
    if (!teams_full()) return false;
    if (!ready_up) return true;
    for (const auto& [account, team] : present())
        if (!lobby_ready.count(account)) return false;
    return true;
}

bool Promod::ready_timed_out(double now) {
    // Ready-up must not wait forever on one captain who never presses Ready
    // (or keeps changing seats): with the teams full and at least half
    // ready, the draft starts ready_up_timeout seconds later.
    if (!ready_up || ready_up_timeout <= 0 || phase != "waiting" || !teams_full()) {
        ready_since.reset();
        return false;
    }
    const auto here = present();
    std::size_t count = 0;
    for (const auto& [a, team] : here) count += lobby_ready.count(a);
    if (here.empty() || 2 * count < here.size()) {
        ready_since.reset();
        return false;
    }
    if (!ready_since) ready_since = now;
    if (now < *ready_since + ready_up_timeout) return false;
    log_info("Promod: ready-up timed out with " + std::to_string(count) + " of " + std::to_string(here.size()) +
                 " captains ready; the draft starts",
             kSource);
    return true;
}

json Promod::lobby_readiness(const std::string& account) const {
    // Ready-up before the draft (ruleset format.readyUp), else null.
    if (!ready_up || phase != "waiting") return nullptr;
    const auto here = present();
    long long count = 0;
    for (const auto& [a, team] : here) count += lobby_ready.count(a) ? 1 : 0;
    // secondsLeft: the ready-up timeout running (null: it is not).
    const json left = ready_since && ready_up_timeout > 0
                          ? json(py_round(std::max(0.0, *ready_since + ready_up_timeout - clock()), 1))
                          : json(nullptr);
    return json{{"ready", lobby_ready.count(account) != 0},
                {"count", count},
                {"needed", static_cast<long long>(here.size())},
                {"teamsFull", teams_full()},
                {"secondsLeft", left}};
}

void Promod::spawn() {
    std::vector<std::string> args = command;
    for (const std::string& arg :
         {std::string("--promod"), std::string("--roster"), roster.u8string(), std::string("--instance-id"), instance_id,
          std::string("--campaign-id"), campaign, std::string("--port"), std::to_string(port), std::string("--battle-minutes"),
          python_str(json(round_minutes)), std::string("--battle-wait-seconds"), std::string("0"),
          std::string("--promod-engage-seconds"), std::to_string(engagement.seconds), std::string("--promod-engage-grace"),
          std::to_string(engagement.grace), std::string("--promod-idle-damage"), std::to_string(engagement.damage)})
        args.push_back(arg);
    rotate_log(directory / "battle.log", log_keep_bytes);  // appended to by every listener: kept below log_keep_bytes
    process = std::make_unique<Process>(args, directory / "battle.log");
}

void Promod::step(double now, std::unique_lock<std::recursive_mutex>* guard) {
    expire(now);
    if (phase == "active") {
        const std::optional<json> state = snapshot();  // a copy: mercy() may let the lock go
        mercy(state, guard);
        const auto result_ = result();
        if (result_ && result_->over) {
            settle_result(*result_);
            phase = "results";
            if (demos) demos->over();
            phase_deadline = now + intermission;
            assignments.clear();
            vote_due = true;
        }
    }
    if (phase == "active" && !notice.empty() && noticed_generation != generation && now >= active_since + kNoticeSeconds) {
        noticed_generation = generation;  // once per battle, even if the battle server does not take it
        std::string line = notice;
        for (char& c : line)
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        try {
            battle_command(guard, "say", "-", 0, line);
        } catch (const std::exception& error) {
            log_warning(std::string("Promod: battle chat notice not sent: ") + error.what(), kSource);
        }
    }
    // Everyone has voted: no need to wait for the rest of its time.
    if (phase == "results" && vote) {
        const auto here = present();
        if (std::all_of(here.begin(), here.end(), [this](const auto& seat_) { return vote->cast.count(seat_.first) != 0; })) phase_deadline = now;
    }
    if (phase == "results" && now >= phase_deadline.value()) {
        assignments.clear();
        if (replay && draft && draft->phase == "done") {
            // The round failed to sail: launch the same draft once more.
            log_info("Promod: sailing the failed round's draft again", kSource);
            replay = false;
            replayed = true;
            failure.clear();
            phase = "draft";
        } else {
            replay = replayed = false;
            if (!next_vote(now)) phase = "waiting";
        }
    }
    if (phase == "waiting" && !find_land()) return;
    if (phase == "waiting") grow();
    if (phase == "waiting" && (ready_to_draft() || ready_timed_out(now))) start_draft(now);
    if (phase == "draft") {
        // A player who leaves mid-draft does not undo it: the AI picks for them and
        // a newcomer can claim their ship. Only a team left with nobody ends it.
        if (!teams_playable()) {
            log_info("Promod: a team has no player left; the draft waits for players", kSource);
            phase = "waiting";
            draft.reset();
            return;
        }
        relieve();
        draft->tick(now, drafting());
        if (draft->phase == "done") launch_round(now);
    }
    if (phase == "loading") {
        // The battle server's ack keeps clients from going to the previous map.
        if (snapshot()) go_active(guard);
        else if (now >= phase_deadline.value()) throw PromodError("native map transition timed out");
    }
}

void Promod::launch_round(double now) {
    begin();
    if (!listener_running()) {
        spawn();
        // A fresh battle server loads the game data, ships and arena height
        // map first (~15 s on a desktop); a running one switches in under 8 s.
        phase_deadline = now + kListenerStartSeconds;
    } else {
        phase_deadline = now + map_switch_seconds(entries.size());
    }
}

void Promod::go_active(std::unique_lock<std::recursive_mutex>* guard) {
    phase = "active";
    active_since = clock();
    if (demos) demos->started();
    phase_deadline.reset();
    failure.clear();
    std::vector<std::string> spectators;  // session tokens
    for (auto& [token, player] : sessions) {
        if (assignments.count(player.account)) handoff(player);
        else if (watching.count(player.account) && player.in_battle) spectators.push_back(token);
    }
    // Only spectators re-registered with the new round stay: an offline one
    // kept here would be handed into a battle that has no seat for him.
    watching.clear();
    // Each one's watch waits for the battle server's ack with the lock let
    // go (with a guard): the session is looked up again after it. A watch
    // that fails leaves that spectator out, not the round.
    const std::string sent_for = generation;
    for (const std::string& token : spectators) {
        auto found = sessions.find(token);
        if (found == sessions.end() || generation != sent_for || phase != "active") continue;
        const std::string name = found->second.name, address = found->second.address;
        try {
            battle_command(guard, "watch", name, 0, address);
        } catch (const std::exception& error) {
            log_warning("Promod: " + name + " cannot spectate the new round (" + error.what() + ")", kSource);
            continue;
        }
        found = sessions.find(token);
        if (found == sessions.end() || generation != sent_for || phase != "active") continue;
        watching.insert(found->second.account);
        demo_names[found->second.account] = battle_name(found->second);
        handoff(found->second);
    }
}

void Promod::run() {
    while (!stop.wait(.2)) {
        std::unique_lock<std::recursive_mutex> guard(lock);
        if (process) {
            if (const auto code = process->poll()) {
                // Start a fresh battle server instead of stopping for good.
                log_error("Promod: the battle listener stopped (exit " + std::to_string(*code) + ")", kSource);
                process.reset();
                // Between rounds the lobby carries on: the next round starts a new one.
                if (phase == "loading" || phase == "active") {
                    assignments.clear();
                    round_failed("the battle listener stopped; see battle.log", &guard);
                }
            }
        }
        try {
            step(clock(), &guard);
        } catch (const std::exception& error) {
            // One bad round must not stop the rotation for good.
            log_error(std::string("Promod round failed: ") + error.what(), kSource);
            round_failed(error.what(), &guard);
        }
        keep_log(&guard);
    }
}

void Promod::keep_log(std::unique_lock<std::recursive_mutex>* guard) {
    if (phase != "results") {
        log_kept = false;
        return;
    }
    if (log_kept) return;
    log_kept = true;
    // Only this loop starts the battle server (spawn), so the file is not
    // reopened while the lock is let go.
    const fs::path log = directory / "battle.log";
    const std::uintmax_t limit = log_keep_bytes;
    if (guard) guard->unlock();
    rotate_log(log, limit, true);
    if (guard) guard->lock();
}

void Promod::round_failed(const std::string& reason, std::unique_lock<std::recursive_mutex>* guard) {
    // A drafted round that did not sail, or broke off, sails once more with
    // the same draft; a second failure, or one before the draft was done (a
    // broken map), moves the rotation on as before.
    const bool was_loading = phase == "loading";
    replay = !replayed && draft && draft->phase == "done" && (phase == "loading" || phase == "active");
    failure = replay ? reason + "; the same round will be sailed again" : reason;
    failure_text = replay ? client_text("round_failed_replay", {reason}) : client_text("round_failed", {reason});
    phase = "results";
    vote.reset();
    vote_due = false;
    phase_deadline = clock() + intermission;
    if (replay && was_loading && process) {
        // A battle server that never acknowledged the roster is started
        // afresh. Only the round loop (this thread) and close() touch the
        // process, so with a guard the lock is let go while it stops (up to 10 s).
        const std::unique_ptr<Process> dying = std::move(process);
        if (guard) guard->unlock();
        try {
            stop_process(*dying);
        } catch (...) {
            if (guard) guard->lock();
            throw;
        }
        if (guard) guard->lock();
        phase_deadline = clock() + intermission;  // the intermission starts once it is gone
    }
}

void Promod::stop_process(Process& process_) {
    process_.terminate();
    if (!process_.wait(5)) {
        process_.kill();
        process_.wait(5);
    }
}

void Promod::stop_listener() {
    if (process) stop_process(*process);
}

bool Promod::settle_result(const BattleResult& result_) {
    if (!result_.over) throw PromodError("cannot settle an unfinished round");
    const auto [awards, stats] = career_awards(result_, names);
    return ledger->settle(generation, awards, stats);
}

void Promod::close() {
    if (closed_) return;
    closed_ = true;
    stop.set();
    if (thread.joinable()) thread.join();
    stop_listener();
    ledger.reset();
}

}  // namespace promod
