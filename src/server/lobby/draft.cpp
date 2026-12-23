#include "draft.h"
#include "ruleset.h"

#include "numbers.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace promod {

// -- bitsets ---------------------------------------------------------------

Bits::Bits(std::size_t size, bool on) : words_((size + 63) / 64, on ? ~0ULL : 0), size_(size) {
    if (on && size % 64) words_.back() = (1ULL << (size % 64)) - 1;
}

Bits& Bits::operator&=(const Bits& other) {
    for (std::size_t i = 0; i < words_.size(); ++i) words_[i] &= other.words_[i];
    return *this;
}

Bits& Bits::and_not(const Bits& other) {
    for (std::size_t i = 0; i < words_.size(); ++i) words_[i] &= ~other.words_[i];
    return *this;
}

bool Bits::any() const {
    for (std::uint64_t word : words_)
        if (word) return true;
    return false;
}

long long Bits::count() const {
    long long total = 0;
    for (std::uint64_t word : words_) total += __builtin_popcountll(word);
    return total;
}

bool Bits::intersects(const Bits& other) const {
    for (std::size_t i = 0; i < words_.size(); ++i)
        if (words_[i] & other.words_[i]) return true;
    return false;
}

long long Bits::lowest() const {
    for (std::size_t i = 0; i < words_.size(); ++i)
        if (words_[i]) return static_cast<long long>(i * 64 + static_cast<std::size_t>(__builtin_ctzll(words_[i])));
    return -1;
}

// -- the validator -----------------------------------------------------

static std::string rate_text(const json& rate) { return python_str(rate); }

Br br_value(const json& value) {
    const std::string text = trim(python_str(value));
    long long micros = 0;
    try {
        micros = parse_scaled(text, 6);
    } catch (const NotFinite&) {
        throw PromodError("BR must be finite and positive");
    } catch (const PromodError&) {
        throw PromodError("invalid BR");
    }
    if (micros <= 0) throw PromodError("BR must be finite and positive");
    return Br{micros, text};
}


static void combinations(const std::vector<std::string>& items, std::size_t count, std::size_t start,
                         std::vector<std::string>& current, std::vector<std::vector<std::string>>& out) {
    if (current.size() == count) {
        out.push_back(current);
        return;
    }
    for (std::size_t i = start; i < items.size(); ++i) {
        current.push_back(items[i]);
        combinations(items, count, i + 1, current, out);
        current.pop_back();
    }
}

DraftValidator::DraftValidator(const json& profile, const std::string& mode_) : mode(mode_) {
    if (mode != "at-or-below" && mode != "exact") throw PromodError("unknown BR mode");
    cap = br_value(profile.at("teamCap"));
    if (mode == "exact") floor = cap.micros;
    else if (profile.contains("brSpread")) floor = std::max(0LL, cap.micros - br_value(profile.at("brSpread")).micros);
    std::vector<std::pair<long long, std::pair<std::string, json>>> sorted_quotas;
    for (const auto& [rate, count] : profile.at("slotsByRate").items())
        sorted_quotas.push_back({parse_int(rate, "slotsByRate"), {rate, count}});
    std::stable_sort(sorted_quotas.begin(), sorted_quotas.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    const long long expected[] = {2, 2, 1};
    bool ok = sorted_quotas.size() == 3;
    for (std::size_t i = 0; ok && i < 3; ++i)
        ok = sorted_quotas[i].second.second.is_number_integer() && sorted_quotas[i].second.second.get<long long>() == expected[i];
    if (!ok) throw PromodError("draft requires ordered 2/2/1 quotas");
    for (const auto& entry : sorted_quotas) quotas.emplace_back(entry.second.first, entry.second.second.get<long long>());
    std::vector<std::vector<std::vector<std::string>>> groups;
    for (const auto& [rate, count] : quotas) {
        std::vector<json> pool;
        for (const json& ship : profile.at("pools").at(rate)) pool.push_back(ship);
        std::stable_sort(pool.begin(), pool.end(), [](const json& a, const json& b) {
            return a.at("preset").get<std::string>() < b.at("preset").get<std::string>();
        });
        std::vector<std::string> presets;
        for (const json& ship : pool) {
            const std::string preset = ship.at("preset").get<std::string>();
            if (ships.count(preset) || rate_text(ship.at("rate")) != rate)
                throw PromodError("duplicate preset or inconsistent rate in pool");
            br_value(ship.at("br"));
            ships[preset] = ship;
            presets.push_back(preset);
        }
        std::vector<std::vector<std::string>> group;
        std::vector<std::string> current;
        combinations(presets, static_cast<std::size_t>(count), 0, current, group);
        groups.push_back(std::move(group));
    }
    std::map<std::string, long long> br;
    for (const auto& [preset, ship] : ships) br[preset] = br_value(ship.at("br")).micros;
    std::vector<std::size_t> index(groups.size(), 0);
    bool empty = false;
    for (const auto& group : groups) empty = empty || group.empty();
    while (!empty) {
        std::vector<std::string> team;
        long long total = 0;
        for (std::size_t g = 0; g < groups.size(); ++g)
            for (const std::string& preset : groups[g][index[g]]) {
                team.push_back(preset);
                total += br[preset];
            }
        if (total <= cap.micros && total >= floor) lineups.push_back(std::move(team));
        std::size_t g = groups.size();
        while (g-- > 0) {
            if (++index[g] < groups[g].size()) break;
            index[g] = 0;
        }
        if (g == static_cast<std::size_t>(-1)) break;
    }
    for (const auto& [preset, ship] : ships) containing_.emplace(preset, Bits(lineups.size()));
    for (std::size_t i = 0; i < lineups.size(); ++i)
        for (const std::string& preset : lineups[i]) containing_.at(preset).set(i);
}

long long DraftValidator::team_size() const {
    long long total = 0;
    for (const auto& quota : quotas) total += quota.second;
    return total;
}

long long DraftValidator::lineups_without(const std::vector<std::string>& hulls) const {
    Bits left(lineups.size(), true);
    for (const std::string& hull : hulls) {
        const auto found = containing_.find(hull);
        if (found != containing_.end()) left.and_not(found->second);
    }
    return left.count();
}

void DraftValidator::check_ids(const std::vector<std::string>& ids) const {
    for (const std::string& id : ids)
        if (!ships.count(id)) throw PromodError("unknown or ineligible hull ID");
}

Bits DraftValidator::remaining(const std::vector<std::string>& picks, const std::vector<std::string>& bans) const {
    if (std::set<std::string>(picks.begin(), picks.end()).size() != picks.size())
        throw PromodError("duplicate hull within team", client_text("pick_duplicate"));
    for (const std::string& pick : picks)
        if (std::find(bans.begin(), bans.end(), pick) != bans.end()) throw PromodError("picked hull is banned", client_text("pick_banned"));
    std::map<std::string, long long> counts;
    for (const std::string& pick : picks) ++counts[rate_text(ships.at(pick).at("rate"))];
    for (const auto& [rate, count] : quotas)
        if (counts[rate] > count) throw PromodError("rate quota already filled", client_text("rate_quota_full"));
    Bits left(lineups.size(), true);
    for (const std::string& ban : bans) left.and_not(containing_.at(ban));
    for (const std::string& pick : picks) left &= containing_.at(pick);
    return left;
}

std::array<Bits, 2> DraftValidator::state(const Picks& picks, const std::vector<std::string>& bans) const {
    check_ids(bans);
    if (std::set<std::string>(bans.begin(), bans.end()).size() > 12) throw PromodError("at most twelve shared hull bans");
    check_ids(picks[0]);
    Bits first = remaining(picks[0], bans);
    check_ids(picks[1]);
    return {first, remaining(picks[1], bans)};
}

DraftResult DraftValidator::completion(const Picks& picks, const std::vector<std::string>& bans) const {
    const auto left = state(picks, bans);
    for (int team = 0; team < 2; ++team)
        if (!left[static_cast<std::size_t>(team)].any())
            return {false, "team " + std::to_string(team) + ": no 2/2/1 completion " + mode + " BR cap " + cap.text, {}};
    return {true, "", {lineups[static_cast<std::size_t>(left[0].lowest())], lineups[static_cast<std::size_t>(left[1].lowest())]}};
}

std::vector<std::string> DraftValidator::legal_picks(int team, const Picks& picks, const std::vector<std::string>& bans) const {
    if (team != 0 && team != 1) throw PromodError("invalid team");
    const auto left = state(picks, bans);
    if (!left[0].any() || !left[1].any()) return {};
    const auto& used = picks[static_cast<std::size_t>(team)];
    std::vector<std::string> out;
    for (const auto& [preset, ship] : ships)
        if (std::find(used.begin(), used.end(), preset) == used.end() &&
            left[static_cast<std::size_t>(team)].intersects(containing_.at(preset)))
            out.push_back(preset);
    return out;
}

DraftResult DraftValidator::validate_bans(const std::vector<std::string>& nominations, const Picks& picks) const {
    if (nominations.size() != 2) throw PromodError("one ban nomination per team required");
    return completion(picks, nominations);
}

// -- rules -------------------------------------------------------------

bool excluded_preset(const json& rules, const std::string& set, const std::string& preset) {
    const auto lists = [&](const json& from) {
        const auto found = from.find("excludedPresets");
        return found != from.end() && std::find(found->begin(), found->end(), preset) != found->end();
    };
    return lists(rules) || lists(rules.at("sets").at(set));
}

json load_rules(const std::optional<fs::path>& path) {
    json rules = read_json(path ? *path : rule_file("draft_rules.json"));
    if (rules.value("schemaVersion", json()) != 1 || rules.value("sharedBansPerTeam", json()) != 1 ||
        !truthy(get(rules, "distinctBans", json())))
        throw PromodError("unsupported Promod draft rules");
    std::vector<long long> order;
    for (const json& team : rules.at("pickOrder")) order.push_back(py_int(team));
    std::sort(order.begin(), order.end());
    if (order != std::vector<long long>{0, 0, 0, 0, 0, 1, 1, 1, 1, 1})
        throw PromodError("pick order needs five picks per team");
    const json& sets = rules.at("sets");
    const json& cycle = rules.at("modeCycle");
    bool known = !cycle.empty();
    for (const json& mode : cycle) known = known && sets.contains(mode.get<std::string>());
    if (!known) throw PromodError("mode cycle names an unknown battle set");
    for (const auto& [name, spec] : sets.items()) {
        const json& rates = spec.at("rates");
        bool ok = rates.is_array() && rates.size() == 3;
        for (std::size_t i = 0; ok && i < 3; ++i) {
            ok = rates[i].is_number_integer() && rates[i].get<long long>() >= 1 && rates[i].get<long long>() <= 7 &&
                 (i == 0 || rates[i].get<long long>() > rates[i - 1].get<long long>());
        }
        const json& mode = spec.at("mode");
        if (!ok || !(mode == "at-or-below" || mode == "exact"))
            throw PromodError(name + ": three ascending rates and a BR mode required");
        br_value(spec.at("teamCap"));
        if (spec.contains("brSpread")) br_value(spec.at("brSpread"));
        if (spec.contains("excludedPresets")) {
            const json& excluded = spec["excludedPresets"];
            if (!excluded.is_array() || !std::all_of(excluded.begin(), excluded.end(), [](const json& p) { return p.is_string(); }))
                throw PromodError(name + ": excludedPresets must list presets");
        }
        if (spec.contains("bans") && !spec["bans"].is_null()) {
            const json& bans = spec["bans"];
            const json per = get(bans, "perTeam", json());
            bool bad = !per.is_number_integer() || per.get<long long>() < 0 || per.get<long long>() > 6;
            const json classes = get(bans, "classes", json::array());
            for (const json& c : classes)
                bad = bad || !(c == "largest" || c == "middle" || c == "smallest");
            if (bad) throw PromodError(name + ": bans need 0-6 per team and known classes");
        }
    }
    if (rules.contains("gunFamilies") && !rules["gunFamilies"].is_null()) {
        const json& guns = rules["gunFamilies"];
        const json by_rate = get(guns, "byRate", json::array());
        bool ok = by_rate.size() == 3 && get(guns, "fallback", json("")).is_string();
        for (const json& family : by_rate) ok = ok && family.is_string();
        if (!ok) throw PromodError("gunFamilies needs one family per rate position and a fallback");
    }
    const json& phases = rules.at("phaseSeconds");
    bool ok = phases.size() == 4;
    for (const char* key : {"bans", "pick", "claim", "loadout"})
        ok = ok && phases.contains(key) && phases[key].is_number() && phases[key].get<double>() > 0;
    if (!ok) throw PromodError("phase timers must be positive");
    return rules;
}

std::shared_ptr<DraftValidator> set_validator(const json& rules, const std::string& name, const json& hulls) {
    const json& spec = rules.at("sets").at(name);
    json pools = json::object();
    for (const json& rate : spec.at("rates")) pools[rate_text(rate)] = json::array();
    for (const json& hull : hulls) {
        const std::string rate = rate_text(hull.at("rate"));
        if (pools.contains(rate) && !excluded_preset(rules, name, hull.at("preset").get<std::string>()))
            pools[rate].push_back(hull);
    }
    json slots = json::object();
    const long long counts[] = {2, 2, 1};
    std::size_t i = 0;
    for (const json& rate : spec.at("rates")) {
        if (i < 3) slots[rate_text(rate)] = counts[i];
        ++i;
    }
    for (const auto& [rate, count] : slots.items())
        if (static_cast<long long>(pools[rate].size()) < count.get<long long>())
            throw PromodError(name + ": not enough hulls for 2/2/1");
    json profile = {{"teamCap", spec.at("teamCap")}, {"pools", pools}, {"slotsByRate", slots}};
    if (spec.contains("brSpread")) profile["brSpread"] = spec.at("brSpread");
    auto validator = std::make_shared<DraftValidator>(profile, spec.at("mode").get<std::string>());
    if (validator->lineups.empty())
        throw PromodError(name + ": no legal team " + spec.at("mode").get<std::string>() + " " +
                          python_str(spec.at("teamCap")) + " BR");
    return validator;
}

json ban_preview(const DraftValidator& validator, const std::array<std::string, 2>& nominations,
                 const std::vector<std::string>& prior) {
    // legal_picks lists presets in order (the validator's std::map): looked up by binary search.
    const auto has = [](const std::vector<std::string>& sorted, const std::string& p) {
        return std::binary_search(sorted.begin(), sorted.end(), p);
    };
    const std::vector<std::string> baseline = validator.legal_picks(0, {}, prior);
    json individual = json::array();
    for (const std::string& hull : nominations) {
        std::vector<std::string> bans = prior;
        if (!hull.empty()) bans.push_back(hull);
        const DraftResult result = validator.completion({}, bans);
        const std::vector<std::string> allowed = validator.legal_picks(0, {}, bans);
        json lost = json::array();
        if (result.feasible)
            for (const std::string& p : baseline)
                if (!has(allowed, p) && p != hull) lost.push_back(p);
        individual.push_back({{"hull", hull}, {"feasible", result.feasible}, {"indirectlyUnavailable", lost}});
    }
    std::vector<std::string> bans = prior;
    for (const std::string& hull : nominations)
        if (!hull.empty()) bans.push_back(hull);
    const DraftResult result = validator.completion({}, bans);
    const bool distinct = !(!nominations[0].empty() && !nominations[1].empty() && nominations[0] == nominations[1]);
    const std::vector<std::string> allowed = validator.legal_picks(0, {}, bans);
    const std::string rule = validator.mode == "exact" ? "exactly" : "at or below";
    json baseline_unavailable = json::array(), combined = json::array();
    for (const auto& [preset, ship] : validator.ships)
        if (!has(baseline, preset)) baseline_unavailable.push_back(preset);
    if (result.feasible)
        for (const std::string& p : baseline)
            if (!has(allowed, p) && std::find(bans.begin(), bans.end(), p) == bans.end()) combined.push_back(p);
    return json{{"ready", !nominations[0].empty() && !nominations[1].empty()},
                {"feasible", result.feasible && distinct},
                {"reason", !distinct ? "Choose two different hulls: each team must use a distinct shared ban."
                           : result.feasible ? ""
                                             : "Both teams need five ships in 2/2/1 " + rule + " " + validator.cap.text +
                                                   " BR; these bans leave no legal completion."},
                {"startingCompletions", validator.lineups_without(prior)},
                {"remainingCompletions", validator.lineups_without(bans)},
                {"individual", individual},
                {"baselineUnavailable", baseline_unavailable},
                {"combinedUnavailable", combined}};
}

// -- one round ---------------------------------------------------------

static std::vector<std::string> members_of(const Seats& seats, int team) {
    std::vector<std::string> out;
    for (const auto& [account, seat] : seats)
        if (seat == team) out.push_back(account);  // std::map: sorted
    return out;
}

static std::optional<int> seat_of(const Seats& seats, const std::string& account) {
    const auto found = seats.find(account);
    return found == seats.end() ? std::nullopt : std::optional<int>(found->second);
}

RoundDraft::RoundDraft(std::shared_ptr<const DraftValidator> validator_, const json& rules, const Seats& seats,
                       const std::string& seed, double now, const std::optional<std::string>& mode)
    : validator(std::move(validator_)), rng(seed) {
    team_size = validator->team_size();
    json rule = mode ? get(rules.at("sets").at(*mode), "bans", json()) : json();
    if (rule.is_null()) {
        rule = get(rules, "banPool", json::object());
        rule["perTeam"] = rules.at("sharedBansPerTeam");
    }
    ban_rounds = py_int(rule.at("perTeam"));
    std::vector<long long> rates;
    for (const auto& [preset, ship] : validator->ships) rates.push_back(py_int(ship.at("rate")));
    std::sort(rates.begin(), rates.end());
    rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
    std::set<std::string> classes;
    if (rule.contains("classes"))
        for (const json& c : rule["classes"]) classes.insert(c.get<std::string>());
    else
        classes = {"largest", "middle", "smallest"};
    const char* names[] = {"largest", "middle", "smallest"};
    std::map<std::string, long long> pool;
    for (const auto& [preset, ship] : validator->ships) {
        const auto at = std::find(rates.begin(), rates.end(), py_int(ship.at("rate"))) - rates.begin();
        if (classes.count(names[std::min<long long>(at, 2)])) pool[preset] = br_value(ship.at("br")).micros;
    }
    std::vector<long long> values;
    values.reserve(pool.size());
    for (const auto& [preset, br] : pool) values.push_back(br);
    std::sort(values.rbegin(), values.rend());
    const long long count = rule.contains("topCount")
                                ? py_int(rule["topCount"])
                                : static_cast<long long>(std::ceil(static_cast<double>(values.size()) *
                                                                   py_float(get(rule, "upperShare", json(1)))));
    if (values.empty()) throw PromodError("no hull can be banned in this set");
    const long long cut = values[static_cast<std::size_t>(std::min<long long>(static_cast<long long>(values.size()),
                                                                              std::max<long long>(1, count)) - 1)];
    for (const auto& [preset, br] : pool)
        if (br >= cut) bannable.insert(preset);
    seconds = rules.at("phaseSeconds");
    hidden_bans = get(rules, "hiddenBans", json(false)).get<bool>();
    captain_bans = get(rules, "banner", json("rotating")) == json("captain");
    interleaved = get(rules, "banOrder", json("first")) == json("interleaved");
    for (int team = 0; team < 2; ++team) ban_order[static_cast<std::size_t>(team)] = rng.shuffled(members_of(seats, team));
    for (int team = 0; team < 2; ++team) {
        const auto& order = ban_order[static_cast<std::size_t>(team)];
        banner[static_cast<std::size_t>(team)] = order.empty() ? std::nullopt : std::optional<std::string>(order[0]);
    }
    for (int team = 0; team < 2; ++team) pick_order[static_cast<std::size_t>(team)] = rng.shuffled(members_of(seats, team));
    deadline = now + phase_seconds("bans");
    if (!ban_rounds) {
        phase = "picks";
        pick_deadline = {now + phase_seconds("pick"), now + phase_seconds("pick")};
    }
}

double RoundDraft::phase_seconds(const char* key) const { return seconds.at(key).get<double>(); }

// Interleaved: ban round r (counting from 0) comes once each team has made
// team_size * r / ban_rounds picks, rounded down; with 5 ships and 2 ban rounds:
// ban, 2 picks, ban, 3 picks. The earlier the second ban, the fewer of the
// bannable ships are already picked (a picked ship can't be banned).
long long RoundDraft::pick_limit() const {
    return interleaved && ban_round < ban_rounds ? team_size * ban_round / ban_rounds : team_size;
}

bool RoundDraft::picking(std::optional<int> team) const {
    return phase == "picks" && team && static_cast<long long>(picks[static_cast<std::size_t>(*team)].size()) < pick_limit();
}

double RoundDraft::seconds_left(double now, std::optional<int> team) const {
    if (phase == "picks") {
        double best = 0;
        for (int t = 0; t < 2; ++t)
            if (picking(t) && (!team || t == *team)) best = std::max(best, pick_deadline[static_cast<std::size_t>(t)] - now);
        return best;
    }
    if (phase == "loadout" && !fitting) {
        std::optional<double> soonest;
        for (int t = 0; t < 2; ++t)
            if (claimant[static_cast<std::size_t>(t)])
                soonest = soonest ? std::min(*soonest, claim_deadline[static_cast<std::size_t>(t)])
                                  : claim_deadline[static_cast<std::size_t>(t)];
        return soonest ? std::max(0.0, *soonest - now) : 0;
    }
    return phase == "done" ? 0 : std::max(0.0, deadline - now);
}

bool RoundDraft::ban_feasible(int team, const std::string& hull, bool blind) const {
    // With hidden bans a captain's options never depend on the other team's
    // pending nomination; only the AI, on the server, sees it.
    static const std::optional<std::string> unseen;
    const auto& other = blind && hidden_bans ? unseen : nominations[static_cast<std::size_t>(1 - team)];
    if (std::find(bans.begin(), bans.end(), hull) != bans.end() || (other && !other->empty() && hull == *other))
        return false;
    for (const auto& side : picks)  // interleaved: a ship already picked can't be banned
        if (std::find(side.begin(), side.end(), hull) != side.end()) return false;
    std::vector<std::string> trial = bans;
    if (other && !other->empty()) trial.push_back(*other);
    if (!hull.empty()) trial.push_back(hull);
    return validator->completion(picks, trial).feasible;
}

std::vector<std::string> RoundDraft::ban_options(int team, bool blind) const {
    std::vector<std::string> out;
    for (const std::string& hull : bannable)
        if (ban_feasible(team, hull, blind)) out.push_back(hull);
    return out;
}

std::string RoundDraft::ai_ban(int team) {
    const auto options = ban_options(team, false);
    return options.empty() ? "" : rng.choice(options);
}

void RoundDraft::nominate(int team, const std::string& account, const std::string& hull, double now) {
    const auto t = static_cast<std::size_t>(team);
    if (phase != "bans") throw PromodError("the ban phase is over", client_text("ban_phase_over"));
    if (banner[t] != account) throw PromodError("only the drawn player bans for this team", client_text("drawn_player_bans"));
    if (nominations[t]) throw PromodError("this team already chose its ban", client_text("ban_already_chosen"));
    if (!validator->ships.count(hull)) throw PromodError("that ship is outside this battle set", client_text("ship_outside_set"));
    if (!bannable.count(hull)) throw PromodError("that ship cannot be banned in this set", client_text("ship_not_bannable"));
    if (!ban_feasible(team, hull, true)) throw PromodError("that ban leaves no legal team, or repeats a ban", client_text("ban_not_legal"));
    nominations[t] = hull;
    tick(now);
}

void RoundDraft::settle_bans() {
    // Two nominations made without seeing each other: the same hull is banned
    // once, and two that each leave a legal team but not together keep one, drawn.
    const std::string& first = *nominations[0];
    const std::string& second = *nominations[1];
    if (!first.empty() && !second.empty() && first != second) {
        std::vector<std::string> trial = bans;
        trial.push_back(first);
        trial.push_back(second);
        if (!validator->completion(picks, trial).feasible) {
            const std::size_t dropped = static_cast<std::size_t>(rng.below(2));
            nominations[dropped] = "";
        }
    }
    for (const auto& hull : nominations)
        if (!hull->empty() && std::find(bans.begin(), bans.end(), *hull) == bans.end()) bans.push_back(*hull);
}

std::vector<std::string> RoundDraft::legal(int team) const { return validator->legal_picks(team, picks, bans); }

std::optional<std::string> RoundDraft::picker(int team) const {
    const auto& order = pick_order[static_cast<std::size_t>(team)];
    const std::size_t done = picks[static_cast<std::size_t>(team)].size();
    return done < order.size() ? std::optional<std::string>(order[done]) : std::nullopt;
}

std::string RoundDraft::ai_pick(int team) {
    std::vector<std::string> options = legal(team);
    if (options.empty()) throw PromodError("team " + std::to_string(team) + " has no legal pick left");
    rng.shuffle(options);
    std::string best = options[0];
    long long best_br = br_value(validator->ships.at(best).at("br")).micros;
    for (const std::string& option : options) {  // max(): the first highest
        const long long br = br_value(validator->ships.at(option).at("br")).micros;
        if (br > best_br) best = option, best_br = br;
    }
    return best;
}

void RoundDraft::pick(int team, const std::string& account, const std::string& hull, double now) {
    if (!picking(team)) throw PromodError("your team is not picking now", client_text("team_not_picking"));
    if (picker(team) != account)
        throw PromodError("wait for your turn: each captain picks his own ship in the drawn order", client_text("wait_turn_pick"));
    const auto options = legal(team);
    if (std::find(options.begin(), options.end(), hull) == options.end())
        throw PromodError("that ship cannot be picked now", client_text("ship_not_pickable"));
    do_pick(team, hull, now, false, account);
    tick(now);
}

void RoundDraft::do_pick(int team, const std::string& hull, double now, bool ai, const std::optional<std::string>& captain) {
    const auto t = static_cast<std::size_t>(team);
    if (captain) claims[*captain] = {team, hull};
    picks[t].push_back(hull);
    pick_by_ai[t].push_back(ai);
    pick_deadline[t] = now + phase_seconds("pick");
}

void RoundDraft::claim(int team, const std::string& account, const std::string& hull, double now) {
    const auto t = static_cast<std::size_t>(team);
    if (phase != "loadout") throw PromodError("hulls are claimed after the picks", client_text("claim_after_picks"));
    if (claimant[t] != account)
        throw !claims.count(account) ? PromodError("wait for your turn in the drawn order", client_text("wait_turn_claim"))
                                     : PromodError("you already chose your ship", client_text("ship_already_chosen"));
    if (std::find(picks[t].begin(), picks[t].end(), hull) == picks[t].end())
        throw PromodError("claim a ship your team drafted", client_text("claim_team_ship"));
    for (const auto& [other, claimed] : claims)
        if (claimed == std::make_pair(team, hull)) throw PromodError("a teammate already claimed that ship", client_text("ship_claimed"));
    do_claim(team, account, hull, now);
}

void RoundDraft::do_claim(int team, const std::string& account, const std::string& hull, double now) {
    claims[account] = {team, hull};
    claimant[static_cast<std::size_t>(team)].reset();
    claim_deadline[static_cast<std::size_t>(team)] = now + phase_seconds("claim");
}

std::vector<std::string> RoundDraft::free_hulls(int team) const {
    std::set<std::string> taken;
    for (const auto& [account, claimed] : claims)
        if (claimed.first == team) taken.insert(claimed.second);
    std::vector<std::string> out;
    for (const std::string& p : picks[static_cast<std::size_t>(team)])
        if (!taken.count(p)) out.push_back(p);
    return out;
}

void RoundDraft::run_claims(double now, const Seats& present) {
    if (!claim_order) {
        claim_order.emplace();
        for (int team = 0; team < 2; ++team) {
            std::vector<std::string> captains = members_of(present, team);
            rng.shuffle(captains);
            (*claim_order)[static_cast<std::size_t>(team)] = captains;
            claim_deadline[static_cast<std::size_t>(team)] = now + phase_seconds("claim");
        }
    }
    for (int team = 0; team < 2; ++team) {
        const auto t = static_cast<std::size_t>(team);
        auto& order = (*claim_order)[t];
        for (const std::string& account : members_of(present, team))
            if (std::find(order.begin(), order.end(), account) == order.end()) order.push_back(account);
        while (true) {
            std::vector<std::string> pending;
            for (const std::string& account : order)
                if (seat_of(present, account) == team && !claims.count(account)) pending.push_back(account);
            const auto free = free_hulls(team);
            if (pending.empty() || free.empty()) {
                claimant[t].reset();
                break;
            }
            if (claimant[t] != pending[0]) {
                if (claimant[t]) claim_deadline[t] = now + phase_seconds("claim");  // he left: the next starts afresh
                claimant[t] = pending[0];
            }
            if (now < claim_deadline[t]) break;
            do_claim(team, pending[0], free[0], now);
        }
    }
    if (!claimant[0] && !claimant[1] && !fitting) {
        fitting = true;
        deadline = now + phase_seconds("loadout");
    }
}

void RoundDraft::release(const std::string& account) {
    claims.erase(account);
    ready.erase(account);
    if (claim_order)
        for (auto& order : *claim_order) {
            const auto found = std::find(order.begin(), order.end(), account);
            if (found != order.end()) order.erase(found);
        }
}

void RoundDraft::mark_ready(const std::string& account) {
    if (phase != "loadout") throw PromodError("ready is for the loadout phase", client_text("ready_loadout_only"));
    ready.insert(account);
}

void RoundDraft::tick(double now, const std::optional<Seats>& present) {
    const auto absent = [&](const std::string& account, int team) {
        return present && seat_of(*present, account) != team;
    };
    while (true) {
        if (phase == "bans") {
            for (int team = 0; team < 2; ++team) {
                const auto t = static_cast<std::size_t>(team);
                auto& order = ban_order[t];
                while (!nominations[t] && banner[t] && absent(*banner[t], team)) {
                    // The banner left: the ban passes to the next teammate in the drawn order.
                    order.erase(std::find(order.begin(), order.end(), *banner[t]));
                    banner[t] = order.empty() ? std::nullopt
                                              : std::optional<std::string>(order[static_cast<std::size_t>(
                                                    captain_bans ? 0 : ban_round % static_cast<long long>(order.size()))]);
                }
                if (!nominations[t] && (!banner[t] || now >= deadline)) {
                    nominations[t] = ai_ban(team);
                    ban_by_ai[t] = true;
                }
            }
            if (!nominations[0] || !nominations[1]) return;
            settle_bans();
            ++ban_round;
            if (ban_round < ban_rounds && !interleaved) {
                nominations = {std::nullopt, std::nullopt};
                for (int team = 0; team < 2; ++team) {
                    const auto& order = ban_order[static_cast<std::size_t>(team)];
                    banner[static_cast<std::size_t>(team)] =
                        order.empty() ? std::nullopt
                                      : std::optional<std::string>(order[captain_bans ? 0 : static_cast<std::size_t>(ban_round) % order.size()]);
                }
                deadline = now + phase_seconds("bans");
                continue;
            }
            phase = "picks";
            pick_deadline = {now + phase_seconds("pick"), now + phase_seconds("pick")};
        } else if (phase == "picks") {
            bool waiting = false;
            for (int team = 0; team < 2; ++team) {
                while (picking(team)) {
                    const auto who = picker(team);
                    if (who && absent(*who, team)) {
                        auto& order = pick_order[static_cast<std::size_t>(team)];
                        order.erase(std::find(order.begin(), order.end(), *who));  // he left: his turn goes on
                        continue;
                    }
                    if (!who || now >= pick_deadline[static_cast<std::size_t>(team)]) {
                        do_pick(team, ai_pick(team), now, true, who);
                        continue;
                    }
                    waiting = true;
                    break;
                }
            }
            if (waiting) return;
            if (ban_round < ban_rounds) {  // interleaved: the next ban round, then the rest of the picks
                phase = "bans";
                nominations = {std::nullopt, std::nullopt};
                for (int team = 0; team < 2; ++team) {
                    const auto& order = ban_order[static_cast<std::size_t>(team)];
                    banner[static_cast<std::size_t>(team)] =
                        order.empty() ? std::nullopt
                                      : std::optional<std::string>(order[captain_bans ? 0 : static_cast<std::size_t>(ban_round) % order.size()]);
                }
                deadline = now + phase_seconds("bans");
                continue;
            }
            phase = "loadout";
            deadline = now + phase_seconds("loadout");
        } else {
            if (phase == "loadout" && present) {
                run_claims(now, *present);
                bool all_ready = true;
                for (const auto& [account, team] : *present) all_ready = all_ready && ready.count(account);
                if (fitting && (now >= deadline || all_ready)) phase = "done";
            }
            return;
        }
    }
}

json RoundDraft::public_view(const std::string& account, std::optional<int> team,
                             const std::map<std::string, std::string>& names, double now) const {
    const auto name_or = [&](const std::optional<std::string>& who, const json& fallback) -> json {
        if (!who) return fallback;
        const auto found = names.find(*who);
        return found == names.end() ? fallback : json(found->second);
    };
    const std::optional<int> turn = picking(team) ? team : std::nullopt;
    json teams = json::array();
    for (int t = 0; t < 2; ++t) {
        const auto ti = static_cast<std::size_t>(t);
        long long total = 0;
        for (const std::string& p : picks[ti]) total += br_value(validator->ships.at(p).at("br")).micros;
        json claimed = json::object();
        for (const auto& [who, claim] : claims)
            if (claim.first == t) claimed[claim.second] = name_or(who, "?");
        json order = json::array();
        for (const std::string& who : pick_order[ti]) order.push_back(name_or(who, "?"));
        json counts = json::object();
        for (const auto& [rate, quota] : validator->quotas) {
            long long n = 0;
            for (const std::string& p : picks[ti]) n += rate_text(validator->ships.at(p).at("rate")) == rate;
            counts[rate] = n;
        }
        json by_ai = json::array();
        for (bool ai : pick_by_ai[ti]) by_ai.push_back(ai);
        teams.push_back({{"banner", banner[ti] ? name_or(banner[ti], nullptr) : json(nullptr)},
                         {"picker", picker(t) ? name_or(picker(t), nullptr) : json(nullptr)},
                         {"pickOrder", order},
                         // Hidden bans: while they run, a captain sees their own
                         // team's nomination only; spectators see none.
                         {"nomination", nominations[ti] && (!hidden_bans || phase != "bans" || team == t)
                                            ? json(*nominations[ti]) : json(nullptr)},
                         {"nominated", nominations[ti].has_value()},
                         {"banByAi", ban_by_ai[ti]},
                         {"picks", picks[ti]},
                         {"pickByAi", by_ai},
                         {"picking", picking(t)},
                         {"br", static_cast<double>(total) / 1e6},
                         {"remaining", static_cast<double>(validator->cap.micros - total) / 1e6},
                         {"counts", counts},
                         {"claims", claimed}});
    }
    const auto own = claims.find(account);
    const bool loadout = phase == "loadout" && claim_order.has_value();
    for (int t = 0; t < 2; ++t) {
        const auto ti = static_cast<std::size_t>(t);
        json order = json::array();
        if (loadout)
            for (const std::string& who : (*claim_order)[ti]) order.push_back(name_or(who, "?"));
        teams[ti]["claimOrder"] = order;
        teams[ti]["claimant"] = loadout && claimant[ti] ? name_or(claimant[ti], nullptr) : json(nullptr);
    }
    json quotas = json::object();
    for (const auto& [rate, count] : validator->quotas) quotas[rate] = count;
    const bool you_ban = team && phase == "bans" && banner[static_cast<std::size_t>(*team)] == account &&
                         !nominations[static_cast<std::size_t>(*team)];
    json state = {{"phase", phase},
                  {"secondsLeft", py_round(seconds_left(now, team), 1)},
                  {"choosing", loadout && !fitting},
                  {"youClaim", loadout && team && claimant[static_cast<std::size_t>(*team)] == account},
                  {"teams", teams},
                  {"bans", bans},
                  {"turn", turn ? json(*turn) : json(nullptr)},
                  {"quotas", quotas},
                  {"cap", validator->cap.to_double()},
                  {"brMode", validator->mode},
                  {"ownClaim", own == claims.end() ? json(nullptr) : json(own->second.second)},
                  {"ready", ready.count(account) != 0},
                  {"banRound", std::min(ban_round + 1, ban_rounds)},
                  {"banRounds", ban_rounds},
                  {"hiddenBans", hidden_bans},
                  {"captainBans", captain_bans},
                  {"banOrder", interleaved ? "interleaved" : "first"},
                  {"youBan", you_ban},
                  {"youPick", team && turn == team && picker(*team) == account}};
    if (you_ban) {
        const auto t = static_cast<std::size_t>(*team);
        // As ban_feasible() sees the other team's nomination: not at all while bans are hidden.
        BanKey key{validator.get(), *team, bannable, hidden_bans, hidden_bans ? std::nullopt : nominations[1 - t], bans, picks};
        auto kept = ban_options_.find(*team);
        if (kept == ban_options_.end() || kept->second.first != key) {
            ++ban_option_builds_;
            std::vector<std::string> options = ban_options(*team);
            kept = ban_options_.insert_or_assign(*team, std::make_pair(std::move(key), std::move(options))).first;
        }
        state["banOptions"] = kept->second.second;
    }
    if (turn) {
        LegalKey key{validator.get(), *turn, picks, bans};
        auto& kept = legal_[*turn];
        if (kept.first != key) kept = {std::move(key), legal(*turn)};
        state["legalPicks"] = kept.second;
    }
    if (phase != "bans") {
        ImpactKey key{validator.get(), nominations, bans};
        if (!impact_ || impact_->first != key)
            impact_.emplace(std::move(key), ban_preview(*validator, {nominations[0].value_or(""), nominations[1].value_or("")}, bans));
        state["banImpact"] = impact_->second;
    }
    return state;
}

}  // namespace promod
