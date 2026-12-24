#include "draft.h"
#include "ruleset.h"

#include "numbers.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>

namespace promod {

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

namespace {

// The team totals some choice of ships reaches, a bit for each multiple of
// the validator's unit up to a cap.
class Totals {
public:
    explicit Totals(long long most) : words_(static_cast<std::size_t>(most / 64 + 1), 0), most_(most) {}
    void set(long long total) { words_[static_cast<std::size_t>(total / 64)] |= 1ULL << (total % 64); }
    // Adds every total of other with br more.
    void add_shifted(const Totals& other, long long br) {
        const auto whole = static_cast<std::size_t>(br / 64);
        const int part = static_cast<int>(br % 64);
        for (std::size_t i = words_.size(); i-- > whole;) {
            std::uint64_t word = other.words_[i - whole] << part;
            if (part && i > whole) word |= other.words_[i - whole - 1] >> (64 - part);
            words_[i] |= word;
        }
        const int last = static_cast<int>(most_ % 64);
        if (last < 63) words_.back() &= (1ULL << (last + 1)) - 1;
    }
    bool any_from(long long low) const {
        if (low > most_) return false;
        auto i = static_cast<std::size_t>(low / 64);
        if (words_[i] >> (low % 64)) return true;
        for (++i; i < words_.size(); ++i)
            if (words_[i]) return true;
        return false;
    }

private:
    std::vector<std::uint64_t> words_;
    long long most_;
};

constexpr long long kCountMost = 1LL << 53;  // what a JSON number holds exactly
constexpr long long kUnitsMost = 1 << 22;    // team totals told apart: far more than any real BR needs

long long capped_add(long long a, long long b) { return a > kCountMost - b ? kCountMost : a + b; }

}  // namespace

DraftValidator::DraftValidator(const json& profile, const std::string& mode_) : mode(mode_) {
    if (mode != "at-or-below" && mode != "exact") throw PromodError("unknown BR mode");
    cap = br_value(profile.at("teamCap"));
    if (mode == "exact") floor = cap.micros;
    else if (profile.contains("brSpread")) floor = std::max(0LL, cap.micros - br_value(profile.at("brSpread")).micros);
    if (profile.contains("copiesPerShip")) copies = py_int(profile.at("copiesPerShip"));
    if (copies < 1 || copies > kMaxTeamSize) throw PromodError("copies per ship must be 1-25");
    std::vector<std::pair<long long, std::string>> rates;
    for (const auto& [rate, ships_] : profile.at("pools").items()) rates.push_back({parse_int(rate, "pools"), rate});
    std::stable_sort(rates.begin(), rates.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (profile.contains("anyRate")) {
        // Free pick with no numbers per rate: one group over the whole pool.
        groups_.push_back({{}, py_int(profile.at("anyRate"))});
    } else {
        for (const auto& [number, rate] : rates) {
            const json count = get(profile.at("slotsByRate"), rate, json());
            if (!count.is_number_integer() || count.get<long long>() < 1) throw PromodError("draft requires ships per rate");
            quotas.emplace_back(rate, count.get<long long>());
            groups_.push_back({{}, count.get<long long>()});
        }
        if (profile.at("slotsByRate").size() != quotas.size()) throw PromodError("draft requires a pool for each rate");
    }
    if (team_size() < 1 || team_size() > kMaxTeamSize) throw PromodError("a team has 1-25 ships");
    unit_ = 0;
    std::vector<long long> all;
    for (std::size_t r = 0; r < rates.size(); ++r) {
        const std::string& rate = rates[r].second;
        const std::size_t group = quotas.empty() ? 0 : r;
        for (const json& ship : profile.at("pools").at(rate)) {
            const std::string preset = ship.at("preset").get<std::string>();
            if (ships.count(preset) || rate_text(ship.at("rate")) != rate)
                throw PromodError("duplicate preset or inconsistent rate in pool");
            const long long br = br_value(ship.at("br")).micros;
            ships[preset] = ship;
            unit_ = std::gcd(unit_, br);
            members_[preset] = {group, br};
            groups_[group].ships.push_back(preset);
            all.push_back(br);
        }
    }
    if (!unit_) unit_ = 1;
    for (Group& group : groups_) std::sort(group.ships.begin(), group.ships.end());
    for (auto& [preset, member] : members_) member.br /= unit_;
    // No team totals more than its size times the strongest ship.
    const long long strongest = all.empty() ? 0 : *std::max_element(all.begin(), all.end()) / unit_;
    cap_ = std::min(cap.micros / unit_, strongest * team_size());
    floor_ = (floor + unit_ - 1) / unit_;
    if (cap_ > kUnitsMost) throw PromodError("battle ratings are too fine to add up");
}

long long DraftValidator::team_size() const {
    long long total = 0;
    for (const Group& group : groups_) total += group.count;
    return total;
}

std::string DraftValidator::shape() const {
    std::string out;
    for (const auto& quota : quotas) out += (out.empty() ? "" : "/") + std::to_string(quota.second);
    return out.empty() ? std::to_string(team_size()) + "-ship" : out;
}

void DraftValidator::check_ids(const std::vector<std::string>& ids) const {
    for (const std::string& id : ids)
        if (!ships.count(id)) throw PromodError("unknown or ineligible hull ID");
}

DraftValidator::Left DraftValidator::remaining(const std::vector<std::string>& picks, const std::vector<std::string>& bans) const {
    Left left;
    for (const auto& [preset, ship] : ships) left.copies[preset] = copies;
    for (const std::string& pick : picks)
        if (--left.copies[pick] < 0) throw PromodError("duplicate hull within team", client_text("pick_duplicate"));
    for (const std::string& pick : picks)
        if (std::find(bans.begin(), bans.end(), pick) != bans.end()) throw PromodError("picked hull is banned", client_text("pick_banned"));
    for (const Group& group : groups_) left.need.push_back(group.count);
    left.cap = cap_;
    left.floor = floor_;
    for (const std::string& pick : picks) {
        const Member& member = members_.at(pick);
        if (--left.need[member.group] < 0) throw PromodError("rate quota already filled", client_text("rate_quota_full"));
        left.cap -= member.br;
        left.floor -= member.br;
    }
    for (const std::string& ban : bans) left.copies[ban] = 0;
    return left;
}

bool DraftValidator::feasible(const Left& left) const {
    if (left.cap < 0) return false;
    std::vector<Totals> reach;  // [ships taken of this group] -> the totals reached
    reach.emplace_back(left.cap);
    reach[0].set(0);
    for (std::size_t g = 0; g < groups_.size(); ++g) {
        const auto need = static_cast<std::size_t>(left.need[g]);
        if (!need) continue;
        std::vector<Totals> next(need + 1, Totals(left.cap));
        next[0] = reach.back();
        for (const std::string& preset : groups_[g].ships) {
            const long long br = members_.at(preset).br;
            if (br > left.cap) continue;
            // Each copy left is one more ship to take or leave.
            for (long long copy = left.copies.at(preset); copy > 0; --copy)
                for (std::size_t n = need; n > 0; --n) next[n].add_shifted(next[n - 1], br);
        }
        reach = {next[need]};
    }
    return reach[0].any_from(std::max(0LL, left.floor));
}

long long DraftValidator::lineups(const std::vector<std::string>& picks, const std::vector<std::string>& bans) const {
    const Left left = remaining(picks, bans);
    if (left.cap < 0) return 0;
    const auto width = static_cast<std::size_t>(left.cap + 1);
    std::vector<long long> reach(width, 0);
    reach[0] = 1;
    for (std::size_t g = 0; g < groups_.size(); ++g) {
        const auto need = static_cast<std::size_t>(left.need[g]);
        if (!need) continue;
        std::vector<std::vector<long long>> next(need + 1, std::vector<long long>(width, 0));
        next[0] = reach;
        for (const std::string& preset : groups_[g].ships) {
            const auto br = static_cast<std::size_t>(members_.at(preset).br);
            // n counts down, so next[n - k] still has no ship of this preset.
            for (std::size_t n = need; n > 0; --n)
                for (std::size_t k = 1; k <= n && static_cast<long long>(k) <= left.copies.at(preset); ++k)
                    for (std::size_t total = k * br; total < width; ++total)
                        next[n][total] = capped_add(next[n][total], next[n - k][total - k * br]);
        }
        reach = std::move(next[need]);
    }
    long long out = 0;
    for (auto total = static_cast<std::size_t>(std::max(0LL, left.floor)); total < width; ++total) out = capped_add(out, reach[total]);
    return out;
}

long long DraftValidator::lineups_without(const std::vector<std::string>& hulls) const {
    std::vector<std::string> known;
    for (const std::string& hull : hulls)
        if (ships.count(hull)) known.push_back(hull);
    return lineups({}, known);
}

double DraftValidator::sameness(const std::vector<std::string>& bans) const {
    const auto all = static_cast<double>(lineups({}, bans));
    if (all <= 0) return 1;
    double same = 0;
    for (const auto& [preset, ship] : ships) {
        if (std::find(bans.begin(), bans.end(), preset) != bans.end()) continue;
        const double share = static_cast<double>(lineups({preset}, bans)) / all;
        same += share * share;
    }
    return same / static_cast<double>(team_size());
}

std::vector<double> DraftValidator::totals() const {
    long long strongest = 0;
    for (const auto& [preset, member] : members_) strongest = std::max(strongest, member.br);
    const auto width = static_cast<std::size_t>(strongest * team_size() + 1);
    std::vector<double> reach(width, 0);
    reach[0] = 1;
    for (const Group& group : groups_) {
        const auto need = static_cast<std::size_t>(group.count);
        std::vector<std::vector<double>> next(need + 1, std::vector<double>(width, 0));
        next[0] = reach;
        for (const std::string& preset : group.ships) {
            const auto br = static_cast<std::size_t>(members_.at(preset).br);
            for (std::size_t n = need; n > 0; --n)  // counts down: next[n - k] has none of this ship yet
                for (std::size_t k = 1; k <= n && static_cast<long long>(k) <= copies; ++k)
                    for (std::size_t total = k * br; total < width; ++total) next[n][total] += next[n - k][total - k * br];
        }
        reach = std::move(next[need]);
    }
    return reach;
}

std::pair<long long, long long> DraftValidator::br_range() const {
    std::pair<long long, long long> out{0, 0};
    for (const Group& group : groups_) {
        std::vector<long long> brs;
        for (const std::string& preset : group.ships)
            for (long long copy = 0; copy < copies; ++copy) brs.push_back(members_.at(preset).br * unit_);
        std::sort(brs.begin(), brs.end());
        if (static_cast<long long>(brs.size()) < group.count) return {0, 0};
        for (long long i = 0; i < group.count; ++i) {
            out.first += brs[static_cast<std::size_t>(i)];
            out.second += brs[brs.size() - 1 - static_cast<std::size_t>(i)];
        }
    }
    return out;
}

std::array<DraftValidator::Left, 2> DraftValidator::state(const Picks& picks, const std::vector<std::string>& bans) const {
    check_ids(bans);
    if (std::set<std::string>(bans.begin(), bans.end()).size() > 12) throw PromodError("at most twelve shared hull bans");
    check_ids(picks[0]);
    Left first = remaining(picks[0], bans);
    check_ids(picks[1]);
    return {std::move(first), remaining(picks[1], bans)};
}

DraftResult DraftValidator::completion(const Picks& picks, const std::vector<std::string>& bans) const {
    const auto left = state(picks, bans);
    for (int team = 0; team < 2; ++team)
        if (!feasible(left[static_cast<std::size_t>(team)]))
            return {false, "team " + std::to_string(team) + ": no " + shape() + " completion " + mode + " BR cap " + cap.text};
    return {true, ""};
}

std::vector<std::string> DraftValidator::legal_picks(int team, const Picks& picks, const std::vector<std::string>& bans) const {
    if (team != 0 && team != 1) throw PromodError("invalid team");
    const auto left = state(picks, bans);
    if (!feasible(left[0]) || !feasible(left[1])) return {};
    const Left& own = left[static_cast<std::size_t>(team)];
    std::vector<std::string> out;
    std::map<std::tuple<std::size_t, long long, long long>, bool> tried;  // ships alike in rate, BR and copies left
    for (const auto& [preset, ship] : ships) {
        const Member& member = members_.at(preset);
        const long long spare = own.copies.at(preset);
        if (spare < 1 || own.need[member.group] < 1) continue;
        const auto [found, fresh] = tried.try_emplace({member.group, member.br, spare}, false);
        if (fresh) {
            Left next = own;
            --next.copies[preset];
            --next.need[member.group];
            next.cap -= member.br;
            next.floor -= member.br;
            found->second = feasible(next);
        }
        if (found->second) out.push_back(preset);
    }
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

std::size_t place_index(const json& spec, long long rate) {
    // A host's shipsPerRate moves "rates"; "places" keeps the set's own three.
    const json& own = spec.contains("places") ? spec.at("places") : spec.at("rates");
    std::size_t at = 0;
    while (at < own.size() && py_int(own[at]) < rate) ++at;
    return std::min<std::size_t>(at, 2);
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

static json ban_rule(const json& rules, const std::optional<std::string>& mode) {
    json rule = mode ? get(rules.at("sets").at(*mode), "bans", json()) : json();
    if (rule.is_null()) {
        rule = get(rules, "banPool", json::object());
        rule["perTeam"] = rules.at("sharedBansPerTeam");
    }
    return rule;
}

// Copies of a ship a team needs so that each rate leaves some choice: 1.4
// ships to choose from for each one brought.
static long long fitting_copies(const std::vector<std::pair<std::size_t, long long>>& needs) {
    long long copies = 1;
    for (const auto& [ships, count] : needs)
        while (ships && copies < kMaxTeamSize && copies * static_cast<long long>(ships) * 10 < count * 14) ++copies;
    return copies;
}

BrLimits fitting_limits(const json& rules, const std::string& name, const json& pools, const DraftValidator& unlimited) {
    const auto range = unlimited.br_range();
    if (unlimited.team_size() < kTeamSize) return {range.second, 0};
    const json& spec = rules.at("sets").at(name);
    double strong = 0.9, weak = 0.1;  // the share of teams at or below the cap, and below the floor
    if (get(spec, "pickMode", json("draft")) != json("free")) {
        const json own = json::parse(read_file(data_dir() / "draft_rules.json")).at("sets").at(name);
        json standard = {{"teamCap", 1000000}, {"pools", json::object()}, {"slotsByRate", json::object()}};
        const long long counts[] = {2, 2, 1};
        bool whole = true;
        for (std::size_t i = 0; i < 3; ++i) {
            const std::string rate = rate_text(own.at("rates").at(i));
            whole = whole && pools.contains(rate) && static_cast<long long>(pools.at(rate).size()) >= counts[i];
            if (whole) standard["pools"][rate] = pools.at(rate), standard["slotsByRate"][rate] = counts[i];
        }
        if (whole) {
            const DraftValidator five(standard);
            const std::vector<double> teams = five.totals();
            const long long cap = br_value(own.at("teamCap")).micros;
            const long long floor = own.contains("brSpread") ? cap - br_value(own.at("brSpread")).micros : 0;
            double all = 0, under = 0, below = 0;
            for (std::size_t total = 0; total < teams.size(); ++total) {
                const long long br = static_cast<long long>(total) * five.unit();
                all += teams[total];
                if (br <= cap) under += teams[total];
                if (br < floor) below += teams[total];
            }
            strong = under / all, weak = below / all;
        }
    }
    const std::vector<double> teams = unlimited.totals();
    double all = 0, seen = 0;
    for (const double count : teams) all += count;
    BrLimits out{range.second, 0};
    bool floored = weak <= 0;
    for (std::size_t total = 0; total < teams.size(); ++total) {
        if (teams[total] <= 0) continue;
        const long long br = static_cast<long long>(total) * unlimited.unit();
        seen += teams[total];
        if (!floored && seen > weak * all) out.floor = br, floored = true;
        if (seen >= strong * all * (1 - 1e-9)) {
            out.cap = br;
            break;
        }
    }
    return out;
}

// How many ships can be banned one after the other, at worst, of the number
// wanted: from a fixed sample of ban phases, given up once no better than `had`.
static long long bans_that_fit(const DraftValidator& validator, const json& rules, const std::string& name, long long wanted, long long had) {
    const std::set<std::string> pool = bannable_hulls(validator, rules, name);
    const std::vector<std::string> hulls(pool.begin(), pool.end());
    Rng rng("bans that fit");
    long long fit = wanted;
    for (int sample = 0; sample < 16 && fit > had; ++sample) {
        std::vector<std::string> bans;
        for (const std::string& hull : rng.shuffled(hulls)) {
            if (static_cast<long long>(bans.size()) >= fit) break;
            bans.push_back(hull);
            if (!validator.completion({}, bans).feasible) bans.pop_back();
        }
        fit = std::min(fit, static_cast<long long>(bans.size()));
    }
    return fit;
}

static std::shared_ptr<DraftValidator> set_of(const json& rules, const std::string& name, const json& hulls);

// A host's own size or number of bans: as many of the same ship as those bans
// need, unless he says how many, and no more ban rounds than leave a legal team.
std::shared_ptr<DraftValidator> set_validator(const json& rules, const std::string& name, const json& hulls) {
    const json& spec = rules.at("sets").at(name);
    std::shared_ptr<DraftValidator> best = set_of(rules, name, hulls);
    if (!spec.contains("bans") && !rules.contains("sharedBansPerTeam")) return best;
    const long long rounds = get(spec, "pickMode", json("draft")) == json("free") ? 0 : py_int(ban_rule(rules, name).at("perTeam"));
    if (!rounds || (!spec.contains("teamSize") && rounds <= 2)) return best;
    long long most = bans_that_fit(*best, rules, name, 2 * rounds, 0);
    if (spec.contains("teamSize") && !spec.contains("copiesPerShip")) {
        json more = rules;
        for (long long copies = best->copies + 1; most < 2 * rounds && copies <= best->team_size(); copies += (copies + 2) / 3) {
            more["sets"][name]["copiesPerShip"] = copies;
            const auto made = set_of(more, name, hulls);
            const long long fit = bans_that_fit(*made, more, name, 2 * rounds, most);
            if (fit > most) most = fit, best = made;
        }
    }
    best->ban_rounds = (most + 1) / 2;
    return best;
}

static std::shared_ptr<DraftValidator> set_of(const json& rules, const std::string& name, const json& hulls) {
    const json& spec = rules.at("sets").at(name);
    json pools = json::object();
    for (const json& rate : spec.at("rates")) pools[rate_text(rate)] = json::array();
    for (const json& hull : hulls) {
        const std::string rate = rate_text(hull.at("rate"));
        if (pools.contains(rate) && !excluded_preset(rules, name, hull.at("preset").get<std::string>()))
            pools[rate].push_back(hull);
    }
    json profile = {{"teamCap", spec.at("teamCap")}, {"pools", pools}};
    if (spec.contains("brSpread")) profile["brSpread"] = spec.at("brSpread");
    std::vector<std::pair<std::size_t, long long>> needs;  // ships to choose from, ships a team brings
    json slots = json::object();
    if (spec.contains("anyRate")) {
        std::size_t hulls_ = 0;
        for (const auto& [rate, pool_] : pools.items()) hulls_ += pool_.size();
        needs.emplace_back(hulls_, py_int(spec.at("anyRate")));
    } else {
        if (spec.contains("shipsPerRate")) slots = spec.at("shipsPerRate");
        else {
            const long long counts[] = {2, 2, 1};
            for (std::size_t i = 0; i < 3; ++i) slots[rate_text(spec.at("rates").at(i))] = counts[i];
        }
        for (const auto& [rate, count] : slots.items()) needs.emplace_back(pools[rate].size(), count.get<long long>());
    }
    // A host's own size brings as many of the same ship as it needs, unless he says how many.
    const long long copies = spec.contains("copiesPerShip") ? py_int(spec.at("copiesPerShip"))
                             : spec.contains("teamSize")    ? fitting_copies(needs) : 1;
    if (copies != 1) profile["copiesPerShip"] = copies;
    if (spec.contains("anyRate")) {
        if (static_cast<long long>(needs[0].first) * copies < needs[0].second)
            throw PromodError(name + ": " + std::to_string(needs[0].first) + " ships in this set, not enough for teams of " +
                              std::to_string(needs[0].second) + "; raise copiesPerShip or add rates with shipsPerRate");
        profile["anyRate"] = needs[0].second;
    } else {
        for (const auto& [rate, count] : slots.items())
            if (static_cast<long long>(pools[rate].size()) * copies < count.get<long long>()) {
                if (!spec.contains("shipsPerRate")) throw PromodError(name + ": not enough hulls for 2/2/1");
                throw PromodError(name + ": shipsPerRate asks for " + count.dump() + " ships of rate " + rate + ", but the set has " +
                                  std::to_string(pools[rate].size()) + "; raise copiesPerShip or use more rates");
            }
        profile["slotsByRate"] = slots;
    }
    if (truthy(get(spec, "autoCap", json(false)))) {
        json open = profile;
        open["teamCap"] = 1000000;
        open.erase("brSpread");
        const BrLimits fit = fitting_limits(rules, name, pools, DraftValidator(open));
        profile["teamCap"] = static_cast<double>(fit.cap) / 1e6;
        if (!spec.contains("brSpread") || !truthy(get(spec, "ownSpread", json(false)))) {
            profile.erase("brSpread");
            if (fit.floor > 0 && fit.floor < fit.cap) profile["brSpread"] = static_cast<double>(fit.cap - fit.floor) / 1e6;
        }
        return std::make_shared<DraftValidator>(profile);
    }
    auto validator = std::make_shared<DraftValidator>(profile, spec.at("mode").get<std::string>());
    if (!validator->completion().feasible) {
        std::string why = name + ": no legal team " + spec.at("mode").get<std::string>() + " " + python_str(spec.at("teamCap")) + " BR";
        if (spec.contains("teamSize")) {
            // A host's own size: say which team BR would do.
            const auto [least, most] = validator->br_range();
            why += "; " + std::to_string(validator->team_size()) + " ships total " + python_str(json(static_cast<double>(least) / 1e6)) +
                   " to " + python_str(json(static_cast<double>(most) / 1e6)) + " BR: change teamCap (and brSpread)";
        }
        throw PromodError(why);
    }
    return validator;
}

json grown_set(const json& spec, const std::string& name, long long size) {
    json out = spec;
    out["teamSize"] = size;
    out["autoCap"] = true;
    out.erase("ownSpread");
    if (spec.contains("anyRate")) {
        out["anyRate"] = size;
        return out;
    }
    std::map<std::string, long long> own;
    const long long usual[] = {2, 2, 1};
    if (spec.contains("shipsPerRate"))
        for (const auto& [rate, count] : spec.at("shipsPerRate").items()) own[rate] = count.get<long long>();
    else
        for (std::size_t i = 0; i < 3; ++i) own[rate_text(spec.at("rates").at(i))] = usual[i];
    long long had = 0;
    for (auto it = own.begin(); it != own.end();) {
        had += it->second;
        it = it->second ? std::next(it) : own.erase(it);
    }
    // The mixes of the client's Offline / LAN page (LocalRules.cs Steps): one more ship is one more step.
    static const std::map<std::string, std::vector<int>> kSteps{
        {"line", {1, 2, 3, 1, 2, 3, 3, 3, 4, 4, 4, 4, 3}},
        {"frigates", {3, 4, 5, 3, 4, 5, 5, 5, 4, 5, 3, 4, 5}},
        {"coastal", {5, 6, 7, 5, 6, 5, 6, 7, 6, 7, 5, 6, 7}}};
    const auto mix = [&](long long ships) {
        std::map<std::string, long long> made;
        if (const auto steps = kSteps.find(name); steps != kSteps.end())
            for (long long i = 0; i < ships; ++i) ++made[std::to_string(steps->second[static_cast<std::size_t>(i) % steps->second.size()])];
        return made;
    };
    std::map<std::string, long long> made = own;
    if (own == mix(had)) made = mix(size);
    else  // the host's own mix: each new ship goes to the rate that is furthest behind its share
        for (long long i = had; i < size; ++i) {
            std::string best;
            for (const auto& [rate, share] : own)
                if (best.empty() || share * (made[best] + 1) > own[best] * (made[rate] + 1)) best = rate;
            ++made[best];
        }
    if (!out.contains("places")) out["places"] = spec.at("rates");
    out["shipsPerRate"] = made;
    out["rates"] = json::array();
    for (const auto& [rate, count] : made) out["rates"].push_back(std::stoll(rate));
    return out;
}

std::set<std::string> bannable_hulls(const DraftValidator& validator, const json& rules, const std::optional<std::string>& mode) {
    const json rule = ban_rule(rules, mode);
    std::vector<long long> rates;
    for (const auto& [preset, ship] : validator.ships) rates.push_back(py_int(ship.at("rate")));
    std::sort(rates.begin(), rates.end());
    rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
    std::set<std::string> classes;
    if (rule.contains("classes"))
        for (const json& c : rule["classes"]) classes.insert(c.get<std::string>());
    else
        classes = {"largest", "middle", "smallest"};
    const char* names[] = {"largest", "middle", "smallest"};
    std::map<std::string, long long> pool;
    for (const auto& [preset, ship] : validator.ships) {
        const long long rate = py_int(ship.at("rate"));
        const auto at = mode ? place_index(rules.at("sets").at(*mode), rate)
                             : std::min<std::size_t>(static_cast<std::size_t>(std::find(rates.begin(), rates.end(), rate) - rates.begin()), 2);
        if (classes.count(names[at])) pool[preset] = br_value(ship.at("br")).micros;
    }
    std::set<std::string> out;
    std::vector<long long> values;
    values.reserve(pool.size());
    for (const auto& [preset, br] : pool) values.push_back(br);
    std::sort(values.rbegin(), values.rend());
    const long long count = rule.contains("topCount")
                                ? py_int(rule["topCount"])
                                : static_cast<long long>(std::ceil(static_cast<double>(values.size()) *
                                                                   py_float(get(rule, "upperShare", json(1)))));
    // More bans than any set of ours has need more ships to ban than its usual
    // places, and a host's own rates may leave none of those: any ship, then.
    if (mode && ((values.empty() && rules.at("sets").at(*mode).contains("shipsPerRate")) || py_int(get(rule, "perTeam", json(1))) > 2)) {
        for (const auto& [preset, ship] : validator.ships) out.insert(preset);
        return out;
    }
    if (values.empty()) throw PromodError("no hull can be banned in this set");
    const long long cut = values[static_cast<std::size_t>(std::min<long long>(static_cast<long long>(values.size()),
                                                                              std::max<long long>(1, count)) - 1)];
    for (const auto& [preset, br] : pool)
        if (br >= cut) out.insert(preset);
    return out;
}

DraftStrength draft_strength(const DraftValidator& validator, const json& rules, const std::string& mode) {
    DraftStrength out;
    out.sameness = validator.sameness();
    const auto bans = static_cast<std::size_t>(2 * std::min(validator.ban_rounds, static_cast<long long>(py_int(ban_rule(rules, mode).at("perTeam")))));
    if (!bans) return out;
    const std::set<std::string> pool = bannable_hulls(validator, rules, mode);
    const std::vector<std::string> hulls(pool.begin(), pool.end());
    // A fixed sample of ban rounds: the start of the server is no place to try them all.
    // How alike the teams are takes longer to count than whether there is one.
    constexpr int kSamples = 400, kCompared = 24;
    Rng rng("draft strength");
    double same = 0;
    int blocked = 0, compared = 0;
    for (int i = 0; i < kSamples; ++i) {
        std::vector<std::string> drawn = rng.shuffled(hulls);
        drawn.resize(std::min(drawn.size(), bans));
        if (!validator.lineups_without(drawn)) ++blocked;
        else if (compared < kCompared) same += validator.sameness(drawn), ++compared;
    }
    out.sameness = compared ? same / compared : 1;
    out.blocked = static_cast<double>(blocked) / kSamples;
    return out;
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
                                             : "Both teams need " + (validator.team_size() == 5 ? "five" : std::to_string(validator.team_size())) +
                                                   " ships in " + validator.shape() + " " + rule + " " + validator.cap.text +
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
    at_once = (team_size + 4) / 5;
    free_pick = mode && get(rules.at("sets").at(*mode), "pickMode", json("draft")) == json("free");
    ban_rounds = free_pick ? 0 : std::min(validator->ban_rounds, static_cast<long long>(py_int(ban_rule(rules, mode).at("perTeam"))));
    if (ban_rounds) bannable = bannable_hulls(*validator, rules, mode);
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
        free_deadline = now + get(seconds, "freePick", json(kFreePickSeconds)).get<double>();
        for (int team = 0; team < 2; ++team) open_turns(team, now);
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
    if (free_pick) return phase == "picks" && team;
    return phase == "picks" && team && static_cast<long long>(picks[static_cast<std::size_t>(*team)].size()) < pick_limit();
}

double RoundDraft::seconds_left(double now, std::optional<int> team, const std::string& account) const {
    if (phase == "picks") {
        if (free_pick) return std::max(0.0, free_deadline - now);
        double best = 0;
        for (int t = 0; t < 2; ++t) {
            if (team && t != *team) continue;
            std::optional<double> soonest;  // the captain's own turn, else the first that ends
            for (const std::string& who : pickers(t)) {
                const auto by = pick_by.find(who);
                if (by == pick_by.end()) continue;
                if (who == account) return std::max(0.0, by->second - now);
                soonest = std::min(soonest.value_or(by->second), by->second);
            }
            if (soonest) best = std::max(best, *soonest - now);
        }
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
    if (free_pick) return std::nullopt;
    const auto& order = pick_order[static_cast<std::size_t>(team)];
    const auto next = std::find_if(order.begin(), order.end(), [&](const std::string& who) { return !turned.count(who); });
    return next == order.end() ? std::nullopt : std::optional<std::string>(*next);
}

std::vector<std::string> RoundDraft::pickers(int team) const {
    std::vector<std::string> out;
    if (free_pick || !picking(team)) return out;
    const auto t = static_cast<std::size_t>(team);
    const auto room = static_cast<std::size_t>(std::min(at_once, pick_limit() - static_cast<long long>(picks[t].size())));
    for (const std::string& who : pick_order[t]) {
        if (out.size() >= room) break;
        if (!turned.count(who)) out.push_back(who);
    }
    return out;
}

void RoundDraft::open_turns(int team, double now) {
    for (const std::string& who : pickers(team)) pick_by.try_emplace(who, now + phase_seconds("pick"));
}

std::optional<long long> RoundDraft::picks_before(int team, const std::string& account) const {
    if (free_pick || (phase != "bans" && phase != "picks") || turned.count(account)) return std::nullopt;
    const auto now_ = pickers(team);
    if (std::find(now_.begin(), now_.end(), account) != now_.end()) return 0;
    long long ahead = 0;
    for (const std::string& who : pick_order[static_cast<std::size_t>(team)]) {
        // The captains of one turn pick in any order: the first of them done lets the next in.
        if (who == account) return std::max<long long>(picking(team) ? 1 : 0, ahead - at_once + 1);
        ahead += !turned.count(who);
    }
    return std::nullopt;
}

std::optional<double> RoundDraft::pick_wait(int team, const std::string& account, double now) const {
    const auto before = picks_before(team, account);
    if (!before || phase != "picks" || ban_round < ban_rounds) return std::nullopt;
    if (!*before) return 0;
    std::multiset<double> ends;
    for (const std::string& who : pickers(team))
        if (const auto by = pick_by.find(who); by != pick_by.end()) ends.insert(by->second);
    double start = now;
    for (long long i = 0; i < *before && !ends.empty(); ++i) {  // everyone ahead takes all their time
        start = std::max(now, *ends.begin());
        ends.erase(ends.begin());
        ends.insert(start + phase_seconds("pick"));
    }
    return start - now;
}

std::string RoundDraft::ai_pick(int team) {
    std::vector<std::string> options = legal(team);
    if (options.empty()) throw PromodError("team " + std::to_string(team) + " has no legal pick left");
    rng.shuffle(options);
    if (free_pick) {
        // Most of a big team may be the AI's: ships near the BR left per seat
        // make a sound fleet; the strongest first would end in the weakest hulls.
        const auto& mine = picks[static_cast<std::size_t>(team)];
        long long left_br = validator->cap.micros;
        for (const std::string& p : mine) left_br -= br_value(validator->ships.at(p).at("br")).micros;
        const long long share = left_br / std::max<long long>(1, team_size - static_cast<long long>(mine.size()));
        const auto off = [&](const std::string& p) { return std::llabs(br_value(validator->ships.at(p).at("br")).micros - share); };
        return *std::min_element(options.begin(), options.end(), [&](const auto& a, const auto& b) { return off(a) < off(b); });
    }
    std::string best = options[0];
    long long best_br = br_value(validator->ships.at(best).at("br")).micros;
    for (const std::string& option : options) {  // max(): the first highest
        const long long br = br_value(validator->ships.at(option).at("br")).micros;
        if (br > best_br) best = option, best_br = br;
    }
    return best;
}

DraftValidator::Picks RoundDraft::picks_without(const std::string& account) const {
    DraftValidator::Picks out = picks;
    const auto own = claims.find(account);
    if (own == claims.end()) return out;
    auto& mine = out[static_cast<std::size_t>(own->second.first)];
    mine.erase(std::find(mine.begin(), mine.end(), own->second.second));
    return out;
}

void RoundDraft::take_back(const std::string& account) {
    const auto own = claims.find(account);
    if (own == claims.end()) return;
    const auto t = static_cast<std::size_t>(own->second.first);
    const auto at = std::find(picks[t].begin(), picks[t].end(), own->second.second) - picks[t].begin();
    picks[t].erase(picks[t].begin() + at);
    pick_by_ai[t].erase(pick_by_ai[t].begin() + at);
    claims.erase(own);
}

void RoundDraft::pick(int team, const std::string& account, const std::string& hull, double now) {
    if (free_pick) {
        if (phase != "picks") throw PromodError("the picks are over", client_text("team_not_picking"));
        const auto options = validator->legal_picks(team, picks_without(account), bans);
        if (std::find(options.begin(), options.end(), hull) == options.end())
            throw PromodError("that ship cannot be picked now", client_text("ship_not_pickable"));
        take_back(account);  // until the time is up a captain may change ship
        do_pick(team, hull, now, false, account);  // the caller's tick ends the picks: it knows who sat down since the start
        return;
    }
    if (!picking(team)) throw PromodError("your team is not picking now", client_text("team_not_picking"));
    const auto turns = pickers(team);
    if (std::find(turns.begin(), turns.end(), account) == turns.end())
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
    if (!captain || free_pick) return;
    turned.insert(*captain);
    pick_by.erase(*captain);
    open_turns(team, now);
}

void RoundDraft::claim(int team, const std::string& account, const std::string& hull, double now) {
    const auto t = static_cast<std::size_t>(team);
    if (phase != "loadout") throw PromodError("hulls are claimed after the picks", client_text("claim_after_picks"));
    if (claimant[t] != account)
        throw !claims.count(account) ? PromodError("wait for your turn in the drawn order", client_text("wait_turn_claim"))
                                     : PromodError("you already chose your ship", client_text("ship_already_chosen"));
    if (std::find(picks[t].begin(), picks[t].end(), hull) == picks[t].end())
        throw PromodError("claim a ship your team drafted", client_text("claim_team_ship"));
    const auto free = free_hulls(team);
    if (std::find(free.begin(), free.end(), hull) == free.end())
        throw PromodError("a teammate already claimed that ship", client_text("ship_claimed"));
    do_claim(team, account, hull, now);
}

void RoundDraft::do_claim(int team, const std::string& account, const std::string& hull, double now) {
    claims[account] = {team, hull};
    claimant[static_cast<std::size_t>(team)].reset();
    claim_deadline[static_cast<std::size_t>(team)] = now + phase_seconds("claim");
}

std::vector<std::optional<std::string>> RoundDraft::captains(int team, const std::optional<Seats>& present) const {
    std::map<std::string, std::vector<std::string>> by_hull;  // copies of a ship go to its captains in account order
    for (const auto& [account, claimed] : claims)
        if (claimed.first == team && (!present || seat_of(*present, account) == team)) by_hull[claimed.second].push_back(account);
    std::map<std::string, std::size_t> given;
    std::vector<std::optional<std::string>> out;
    for (const std::string& p : picks[static_cast<std::size_t>(team)]) {
        const auto& who = by_hull[p];
        std::size_t& next = given[p];
        out.push_back(next < who.size() ? std::optional<std::string>(who[next++]) : std::nullopt);
    }
    return out;
}

std::vector<std::string> RoundDraft::free_hulls(int team) const {
    const auto taken = captains(team);
    std::vector<std::string> out;
    for (std::size_t i = 0; i < taken.size(); ++i)
        if (!taken[i]) out.push_back(picks[static_cast<std::size_t>(team)][i]);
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
    if (free_pick && phase == "picks") take_back(account);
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
                // Nothing left that may be banned: nobody waits for that.
                if (!nominations[t] && std::none_of(bannable.begin(), bannable.end(), [&](const std::string& hull) { return ban_feasible(team, hull, true); })) {
                    nominations[t] = "";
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
            pick_by.clear();
            for (int team = 0; team < 2; ++team) open_turns(team, now);
        } else if (phase == "picks" && free_pick) {
            // Everyone picks at once, until all have or the time is up.
            std::vector<std::string> gone;
            for (const auto& [account, claimed] : claims)
                if (absent(account, claimed.first)) gone.push_back(account);
            for (const std::string& account : gone) take_back(account);
            std::array<std::vector<std::string>, 2> open;
            for (int team = 0; team < 2; ++team)
                for (const std::string& account : present ? members_of(*present, team) : pick_order[static_cast<std::size_t>(team)])
                    if (!claims.count(account)) open[static_cast<std::size_t>(team)].push_back(account);
            if (now < free_deadline && !(open[0].empty() && open[1].empty())) return;
            for (int team = 0; team < 2; ++team) {
                const auto t = static_cast<std::size_t>(team);
                for (const std::string& account : open[t])  // never more captains than ships, whoever is seated
                    if (static_cast<long long>(picks[t].size()) < team_size) do_pick(team, ai_pick(team), now, true, account);
                while (static_cast<long long>(picks[t].size()) < team_size) do_pick(team, ai_pick(team), now, true, std::nullopt);
            }
            phase = "loadout";
            deadline = now + phase_seconds("loadout");
        } else if (phase == "picks") {
            bool waiting = false;
            for (int team = 0; team < 2; ++team) {
                while (picking(team)) {
                    const auto turns = pickers(team);
                    if (turns.empty()) {
                        do_pick(team, ai_pick(team), now, true, std::nullopt);
                        continue;
                    }
                    const auto left = std::find_if(turns.begin(), turns.end(), [&](const std::string& who) { return absent(who, team); });
                    if (left != turns.end()) {
                        auto& order = pick_order[static_cast<std::size_t>(team)];
                        order.erase(std::find(order.begin(), order.end(), *left));  // the next one's turn begins
                        pick_by.erase(*left);
                        open_turns(team, now);
                        continue;
                    }
                    const auto late = std::find_if(turns.begin(), turns.end(), [&](const std::string& who) { return now >= pick_by.at(who); });
                    if (late != turns.end()) {
                        do_pick(team, ai_pick(team), now, true, *late);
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
        json claimed = json::object(), captains_ = json::array();
        for (const auto& [who, claim] : claims)
            if (claim.first == t) claimed[claim.second] = name_or(who, "?");
        for (const auto& who : captains(t)) captains_.push_back(who ? name_or(who, "?") : json(nullptr));
        json order = json::array();
        for (const std::string& who : pick_order[ti]) order.push_back(name_or(who, "?"));
        json turns = json::array();
        for (const std::string& who : pickers(t)) turns.push_back(name_or(who, "?"));
        json counts = json::object();
        for (const auto& [rate, quota] : validator->quotas) counts[rate] = 0;
        for (const std::string& p : picks[ti]) {
            const std::string rate = rate_text(validator->ships.at(p).at("rate"));
            counts[rate] = get(counts, rate, json(0)).get<long long>() + 1;
        }
        json by_ai = json::array();
        for (bool ai : pick_by_ai[ti]) by_ai.push_back(ai);
        teams.push_back({{"banner", banner[ti] ? name_or(banner[ti], nullptr) : json(nullptr)},
                         {"picker", picker(t) ? name_or(picker(t), nullptr) : json(nullptr)},
                         {"pickers", turns},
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
                         {"claims", claimed},
                         {"captains", captains_}});  // beside picks: a team may bring a ship twice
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
    const auto before = team ? picks_before(*team, account) : std::nullopt;
    const auto wait = team ? pick_wait(*team, account, now) : std::nullopt;
    json state = {{"phase", phase},
                  {"secondsLeft", py_round(seconds_left(now, team, account), 1)},
                  {"picksBefore", before ? json(*before) : json(nullptr)},
                  {"pickWait", wait ? json(py_round(*wait, 1)) : json(nullptr)},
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
                  {"pickMode", free_pick ? "free" : "draft"},
                  {"teamSize", team_size},
                  {"copiesPerShip", validator->copies},
                  {"youPick", team && turn == team && (free_pick ? own == claims.end() : picking(team) && before == 0)}};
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
        // Free pick: the player may still change, so their own ship counts as not picked.
        const DraftValidator::Picks others = free_pick ? picks_without(account) : picks;
        LegalKey key{validator.get(), *turn, others, bans};
        auto kept = legal_.find(key);
        if (kept == legal_.end()) {
            if (legal_.size() >= 64) legal_.clear();
            std::vector<std::string> options = validator->legal_picks(*turn, others, bans);
            kept = legal_.emplace(std::move(key), std::move(options)).first;
        }
        state["legalPicks"] = kept->second;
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
