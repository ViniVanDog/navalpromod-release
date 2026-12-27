#include "battle.h"

#include "unicode.h"

#include "log.h"
#include "numbers.h"
#include "sys.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace promod {

namespace {

const char* const kStatusKeys[8] = {"LeftArmor", "RightArmor", "FrontArmor", "BackArmor",
                                    "Sails",     "InternalStructure", "Rudder", "Pump"};

std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t at = text.find(separator, start);
        out.push_back(text.substr(start, at == std::string::npos ? std::string::npos : at - start));
        if (at == std::string::npos) break;
        start = at + 1;
    }
    return out;
}

long long to_int(const std::string& text) { return parse_int(text, "result"); }
double to_float(const std::string& text) { return py_float(json(text)); }

// Python's str.splitlines() for the line endings a result file can have.
std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = text.find_first_of("\r\n", start);
        if (end == std::string::npos) {
            out.push_back(text.substr(start));
            break;
        }
        out.push_back(text.substr(start, end - start));
        start = end + ((text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n') ? 2 : 1);
    }
    return out;
}

bool full_match_preset(const std::string& text) {
    if (text.empty()) return false;
    for (unsigned char c : text)
        if (!(std::isalnum(c) || c == '_')) return false;
    return true;
}

// DECK_(?:[1-4]|(?:[2-4]_)?(?:FRONT|BACK)|CENTRAL)
bool cannon_group(const std::string& group) {
    if (!starts_with(group, "DECK_")) return false;
    std::string rest = group.substr(5);
    if (rest.size() == 1 && rest[0] >= '1' && rest[0] <= '4') return true;
    if (rest == "CENTRAL") return true;
    if (rest.size() > 2 && rest[0] >= '2' && rest[0] <= '4' && rest[1] == '_') rest = rest.substr(2);
    return rest == "FRONT" || rest == "BACK";
}

bool printable(const std::string& text) {
    for (unsigned char c : text)
        if (c < 0x20) return false;
    return true;
}

bool secret(const std::string& text) {
    if (text.empty() || text.size() > 64) return false;
    for (unsigned char c : text)
        if (!(std::isalnum(c) || c == '_' || c == '-')) return false;
    return true;
}

std::string join(const std::vector<long long>& values) {
    std::string out;
    for (std::size_t i = 0; i < values.size(); ++i) out += (i ? "," : "") + std::to_string(values[i]);
    return out;
}

}  // namespace

std::optional<BattleResult> parse_result(const std::string& text) {
    BattleResult result;
    std::map<long long, std::pair<double, long long>> hull_hp;
    struct Hit {
        long long target, attacker;
        double damage, crew;
    };
    std::vector<Hit> hits;
    std::map<long long, std::array<long long, 4>> ammo;
    std::map<long long, std::pair<long long, double>> aims;
    long long battle_lines = 0;
    for (const std::string& line : lines_of(text)) {
        const auto fields = split(line, '\t');
        try {
            const std::string& kind = fields[0];
            if (kind == "hp" && fields.size() == 4) {
                hull_hp[to_int(fields[1])] = {to_float(fields[2]), to_int(fields[3])};
            } else if (kind == "timeout" && fields.size() == 2 && !fields[1].empty()) {
                result.timed_out.push_back(fields[1]);
            } else if (kind == "zone" && fields.size() == 3 && !fields[1].empty()) {
                result.zone_held[casefold(fields[1])] = to_float(fields[2]);
            } else if (kind == "ammo" && fields.size() == 3) {
                const auto values = split(fields[2], ',');
                if (values.size() != 4) throw PromodError("ammo");
                std::array<long long, 4> counts{};
                for (int i = 0; i < 4; ++i) counts[static_cast<std::size_t>(i)] = std::max(0LL, to_int(values[static_cast<std::size_t>(i)]));
                ammo[to_int(fields[1])] = counts;
            } else if (kind == "aim" && fields.size() == 4) {
                aims[to_int(fields[1])] = {std::max(0LL, to_int(fields[2])), std::max(0.0, to_float(fields[3]))};
            } else if (kind == "hit" && fields.size() == 5) {
                hits.push_back({to_int(fields[1]), to_int(fields[2]), to_float(fields[3]), to_float(fields[4])});
            } else if (kind == "battle" && fields.size() == 4) {
                // The listener writes exactly one: a second means a broken
                // file, never "the last one wins".
                if (++battle_lines > 1) {
                    log_warning("refusing a battle result with more than one battle line", "promod_server.game.battle_results");
                    return std::nullopt;
                }
                const bool over = fields[1] == "1";
                const long long win = to_int(fields[2]);
                const double seconds = to_float(fields[3]);
                result.over = over, result.win_team = win, result.seconds = seconds;
            } else if (kind == "ship" && (fields.size() == 20 || fields.size() == 21)) {
                ResultShip ship;
                ship.name = fields[1];
                ship.bot = fields[2] == "1";
                ship.team = static_cast<int>(to_int(fields[3]));
                ship.preset = fields[4];
                ship.status = fields[5];
                ship.damage_dealt = to_float(fields[6]);
                ship.damage_taken = to_float(fields[7]);
                ship.kills = to_int(fields[8]);
                ship.crew = to_float(fields[9]);
                ship.crew_start = to_float(fields[10]);
                for (int i = 0; i < 8; ++i)
                    ship.health[kStatusKeys[i]] = std::min(std::max(to_float(fields[static_cast<std::size_t>(11 + i)]), 0.0), 1.0);
                const auto repairs = split(fields[19], ',');
                if (repairs.size() != 3) throw PromodError("repairs");
                for (int i = 0; i < 3; ++i) ship.repairs_left[static_cast<std::size_t>(i)] = to_int(repairs[static_cast<std::size_t>(i)]);
                ship.fleet_owner = fields.size() == 21 ? fields[20] : "";
                result.ships.push_back(ship);
            }
        } catch (const PromodError&) {
            log_warning("ignoring malformed battle result line " + py_repr(line), "promod_server.game.battle_results");
        }
    }
    for (std::size_t index = 0; index < result.ships.size(); ++index) {
        ResultShip& ship = result.ships[index];
        const auto hp = hull_hp.find(static_cast<long long>(index));
        if (hp != hull_hp.end()) ship.hull_hp = hp->second.first, ship.killed_by = hp->second.second;
        for (const Hit& hit : hits)
            if (hit.target == static_cast<long long>(index)) {
                ship.damage_from[hit.attacker] = hit.damage;
                ship.crew_from[hit.attacker] = hit.crew;
            }
        const auto left = ammo.find(static_cast<long long>(index));
        if (left != ammo.end()) ship.ammo_left = left->second;
        const auto aim = aims.find(static_cast<long long>(index));
        if (aim != aims.end()) ship.aim_shots = aim->second.first, ship.aim_gap = aim->second.second;
    }
    if (result.ships.empty()) return std::nullopt;
    return result;
}

fs::path result_path(const fs::path& roster) {
    fs::path path = roster;
    return path.replace_extension(".result");
}

std::optional<BattleResult> read_result(const fs::path& roster) {
    try {
        return parse_result(read_file(result_path(roster)));
    } catch (const PromodError&) {
        return std::nullopt;
    }
}

static double from(const std::map<long long, double>& by, std::size_t index) {
    const auto found = by.find(static_cast<long long>(index));
    return found == by.end() ? 0.0 : found->second;
}

std::pair<long long, long long> rewards(const BattleResult& result, std::size_t me) {
    const ResultShip& row = result.ships.at(me);
    double damage = 0, crew = 0, xp = 0;
    for (const ResultShip& ship : result.ships) {
        if (ship.team == row.team) continue;
        const double dealt = from(ship.damage_from, me);
        damage += dealt;
        crew += from(ship.crew_from, me);
        if (ship.lost() && (ship.killed_by == static_cast<long long>(me) || dealt >= ship.hull_hp * kAssistHpShare))
            xp += std::max(0.0, dealt * kXpPerKillDamage);
    }
    const long long gold = static_cast<long long>((damage * 3.0 + crew * 17.55) * 4.0);
    return {gold, static_cast<long long>(xp)};
}

json round_summary(const std::optional<BattleResult>& result, const std::string& generation, std::optional<int> team,
                   const std::map<std::string, std::string>& ship_names) {
    if (!result || !result->over) return nullptr;
    // Python's round() of an int sum stays an int: 0 until some damage is listed.
    const auto rounded = [](double value, bool real) { return real ? json(py_round(value, 1)) : json(0); };
    json rows = json::array();
    std::vector<double> hull_damage;
    std::vector<bool> hull_real;
    for (std::size_t index = 0; index < result->ships.size(); ++index) {
        const ResultShip& ship = result->ships[index];
        long long assists = 0;
        double dealt = 0, killed = 0;
        bool dealt_real = false, killed_real = false;
        for (const ResultShip& enemy : result->ships) {
            if (enemy.team == ship.team) continue;
            const double damage = from(enemy.damage_from, index);
            dealt_real = dealt_real || enemy.damage_from.count(static_cast<long long>(index));
            killed_real = killed_real || enemy.crew_from.count(static_cast<long long>(index));
            assists += enemy.lost() && enemy.killed_by != static_cast<long long>(index) && damage > 0 &&
                       damage >= enemy.hull_hp * kAssistHpShare;
            dealt += damage;
            killed += from(enemy.crew_from, index);
        }
        const auto name = ship_names.find(ship.preset);
        hull_damage.push_back(py_round(dealt, 1));
        hull_real.push_back(dealt_real);
        rows.push_back({{"name", ship.name},
                        {"bot", ship.bot},
                        {"team", ship.team},
                        {"ship", name == ship_names.end() ? ship.preset : name->second},
                        {"status", ship.status},
                        {"kills", ship.kills},
                        {"assists", assists},
                        {"hullDamage", rounded(dealt, dealt_real)},
                        {"crewKilled", rounded(killed, killed_real)},
                        {"damageTaken", py_round(ship.damage_taken, 1)},
                        {"xp", rewards(*result, index).second}});
        // Aim accuracy, a player stat: only when the battle server measured
        // some FIREs (older listeners write no aim line).
        if (ship.aim_shots > 0) {
            rows.back()["aimShots"] = ship.aim_shots;
            rows.back()["aimGap"] = py_round(ship.aim_gap * 100.0, 1);  // per cent of the range
        }
    }
    json totals = json::array();
    for (int t = 0; t < 2; ++t) {
        double damage = 0;
        long long lost = 0, kills = 0;
        bool real = false;
        for (std::size_t i = 0; i < result->ships.size(); ++i) {
            if (result->ships[i].team != t) continue;
            damage += hull_damage[i];
            real = real || hull_real[i];
            kills += result->ships[i].kills;
            lost += result->ships[i].lost();
        }
        totals.push_back({{"team", t}, {"hullDamage", rounded(damage, real)}, {"lost", lost}, {"kills", kills}});
    }
    const std::string outcome = result->win_team < 0 ? "draw"
                                : !team               ? "spectator"
                                : result->win_team == *team ? "victory"
                                                            : "defeat";
    return json{{"generation", generation},
                {"winner", result->win_team},
                {"outcome", outcome},
                {"yourTeam", team ? json(*team) : json(nullptr)},
                {"seconds", py_round(result->seconds, 1)},
                {"rows", rows},
                {"teams", totals}};
}

const char* const kCareerCounters[7] = {"rounds", "wins", "losses", "draws", "kills", "shipsLost", "hullDamage"};

std::pair<std::map<std::string, long long>, json> career_awards(const BattleResult& result,
                                                                const std::map<std::string, std::string>& identities) {
    std::map<std::string, long long> awards;
    json stats = json::object();
    std::map<std::string, std::set<int>> teams;
    for (std::size_t index = 0; index < result.ships.size(); ++index) {
        const ResultShip& row = result.ships[index];
        const auto key = identities.find(row.name);
        if (key == identities.end()) continue;
        awards[key->second] += rewards(result, index).second;
        json& total = stats[key->second];
        if (total.is_null())
            for (const char* counter : kCareerCounters) total[counter] = 0;
        teams[key->second].insert(row.team);
        total["kills"] = total["kills"].get<long long>() + row.kills;
        total["shipsLost"] = total["shipsLost"].get<long long>() + (row.lost() ? 1 : 0);
        double damage = 0;
        bool any = false;
        for (const ResultShip& enemy : result.ships)
            if (enemy.team != row.team && enemy.damage_from.count(static_cast<long long>(index))) {
                damage += enemy.damage_from.at(static_cast<long long>(index));
                any = true;
            }
        // Python's sum() stays the int 0 until an enemy took damage from this ship.
        if (any || total["hullDamage"].is_number_float())
            total["hullDamage"] = total["hullDamage"].get<double>() + damage;
    }
    for (auto& [key, total] : stats.items()) {
        if (teams[key].size() != 1) throw PromodError("one career cannot fight on both teams in a round");
        total["rounds"] = 1;
        const char* outcome = result.win_team < 0 ? "draws" : teams[key].count(static_cast<int>(result.win_team)) ? "wins" : "losses";
        total[outcome] = 1;
    }
    return {awards, stats};
}

void RosterEntry::validate() const {
    if (team != 0 && team != 1) throw PromodError("roster team must be 0 or 1, not " + std::to_string(team));
    if (nation < 0 || nation > 255) throw PromodError("roster nation must be 0..255, not " + std::to_string(nation));
    if (!full_match_preset(preset)) throw PromodError("roster preset must be a Presets file name, not " + py_repr(preset));
    if (name.empty() || name.size() > 64 || !printable(name))
        throw PromodError("roster name must be 1..64 printable characters, not " + py_repr(name));
    // The battle server reads "*" as any captain: a name never carries a
    // wildcard (clean_name refuses them at the join already).
    if (name.find_first_of("*?") != std::string::npos)
        throw PromodError("roster name must not hold a wildcard, not " + py_repr(name));
    for (long long module : modules)
        if (module <= 0 || module >= 1000000000) {
            std::string tuple = "(";  // Python's repr() of the tuple
            for (std::size_t i = 0; i < modules.size(); ++i) tuple += (i ? ", " : "") + std::to_string(modules[i]);
            throw PromodError("roster modules must be item template ids, not " + tuple + (modules.size() == 1 ? ",)" : ")"));
        }
    if (skin < 0 || skin > 255) throw PromodError("roster skin must be 0..255, not " + std::to_string(skin));
    if (flag < 0 || flag > 100000) throw PromodError("roster flag must be 0..100000, not " + std::to_string(flag));
    std::set<std::string> seen;
    for (const auto& [group, design] : cannons)
        if (!cannon_group(group) || !seen.insert(group).second || design.size() > 128 || !printable(design) ||
            design.find_first_of(",=\t") != std::string::npos)
            throw PromodError("invalid fitted cannon " + py_repr(group) + "=" + py_repr(design));
}

std::string RosterEntry::line() const {
    validate();
    std::string out = std::string(bot ? "bot" : "player") + "\t" + std::to_string(team) + "\t" + std::to_string(nation) + "\t" + preset + "\t" + name;
    const bool fitted = !cannons.empty();
    const bool dressed = skin || flag || fitted;
    if (!modules.empty() || dressed) {
        out += "\t-\t-\t" + (modules.empty() ? std::string("-") : join(modules));
    }
    if (dressed) out += "\t" + std::to_string(skin) + "," + std::to_string(flag);
    if (fitted) {
        out += "\t-\t-\t-\t-\t";
        for (std::size_t i = 0; i < cannons.size(); ++i)
            out += (i ? "," : "") + cannons[i].first + "=" + (cannons[i].second.empty() ? "-" : cannons[i].second);
    }
    return out;
}

std::string seat_token(const std::string& round_key, const std::string& generation, long long slot) {
    if (round_key.size() < 16) throw PromodError("no round key for join tokens");
    return sha256_hex("promod seat\n" + round_key + "\n" + generation + "\n" + std::to_string(slot)).substr(0, 32);
}

std::string roster_text(const std::vector<RosterEntry>& entries, const RosterHead& head) {
    if (entries.empty()) throw PromodError("a roster needs at least one player");
    int counts[2] = {0, 0};
    for (const RosterEntry& entry : entries) {
        entry.validate();
        if (++counts[entry.team] > 25) throw PromodError("a battle side has more than 25 ships");
    }
    std::string text;
    if (head.generation) {
        if (!secret(*head.generation)) throw PromodError("invalid battle generation");
        text += "#battle " + *head.generation + "\n";
    }
    if (head.terrain_centre) text += "#terrain " + python_str(head.terrain_centre->first) + " " + python_str(head.terrain_centre->second) + "\n";
    if (head.campaign) {
        if (!secret(*head.campaign)) throw PromodError("invalid campaign secret");
        text += "#campaign " + *head.campaign + "\n";
    }
    if (!head.luck.empty()) {
        if (head.luck.size() != 64 || !secret(head.luck)) throw PromodError("invalid shot luck");
        text += "#luck " + head.luck + "\n";
    }
    for (const auto& [slot, address] : head.addresses) {
        bool ok = slot >= 0 && slot < static_cast<long long>(entries.size()) && address.size() >= 2 && address.size() <= 45;
        for (char c : address) ok = ok && (std::isxdigit(static_cast<unsigned char>(c)) || c == '.' || c == ':');
        if (!ok) throw PromodError("invalid player address " + std::to_string(slot) + " " + py_repr(address));
        text += "#addr " + std::to_string(slot) + " " + address + "\n";
    }
    for (const auto& [slot, token] : head.tokens) {
        bool ok = slot >= 0 && slot < static_cast<long long>(entries.size()) && token.size() >= 16 && token.size() <= 128;
        for (char c : token) ok = ok && std::isxdigit(static_cast<unsigned char>(c));
        if (!ok) throw PromodError("invalid join token for slot " + std::to_string(slot));
        text += "#token " + std::to_string(slot) + " " + token + "\n";
    }
    if (!head.tokens.empty()) text += "#require-token\n";
    for (const std::string& address : head.allow) {
        bool ok = address.size() >= 2 && address.size() <= 45;
        for (char c : address) ok = ok && (std::isxdigit(static_cast<unsigned char>(c)) || c == '.' || c == ':');
        if (!ok) throw PromodError("invalid allow address " + py_repr(address));
        text += "#allow " + address + "\n";
    }
    for (const auto& [slot, rank] : head.cosmetic_ranks) {
        if (slot < 0 || slot >= static_cast<long long>(entries.size()) || rank < 0 || rank >= 12)
            throw PromodError("cosmetic rank needs an existing slot and rank 0..11");
        text += "#promod-rank " + std::to_string(slot) + " " + std::to_string(rank) + "\n";
    }
    for (const auto& [item, effects] : head.item_scales)
        for (const auto& [effect, factor] : effects) {
            bool ok = item > 0 && !effect.empty() && effect.size() <= 64 && factor >= 0 && factor <= 3;
            for (char c : effect) ok = ok && (std::isupper(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '_' || effect == "*");
            if (!ok) throw PromodError("invalid item value " + std::to_string(item) + " " + py_repr(effect));
            text += "#item " + std::to_string(item) + " " + effect + " " + float_repr(factor) + "\n";
        }
    if (head.daylight_hold) text += "#daylight hold\n";
    if (head.spawn) {
        const SpawnSettings& spawn = *head.spawn;
        if (!(spawn.distance_min >= 100 && spawn.distance_max >= spawn.distance_min && spawn.distance_max <= 5000 &&
              spawn.gap_min >= 1.5 && spawn.gap_max >= spawn.gap_min && spawn.gap_max <= 10 && spawn.angle >= 0 &&
              spawn.angle <= 90))
            throw PromodError("spawn settings out of bounds");
        text += "#spawn " + float_repr(spawn.distance_min) + " " + float_repr(spawn.distance_max) + " " +
                float_repr(spawn.gap_min) + " " + float_repr(spawn.gap_max) + " " + float_repr(spawn.angle) + "\n";
    }
    if (head.bots) {
        const BotSettings& bots = *head.bots;
        if (!(bots.skill >= 0 && bots.skill <= 1) || !(bots.spread >= 0 && bots.spread <= 0.5) ||
            bots.max_on_player < 0 || bots.max_on_player > 25 || !(bots.max_miss >= 0 && bots.max_miss <= 0.2))
            throw PromodError("bot settings need skill 0..1, spread 0..0.5, a cap of 0..25 and a max miss of 0..0.2");
        text += "#bots " + float_repr(bots.skill) + "\n";
        text += "#botspread " + float_repr(bots.spread) + "\n";
        text += "#botcap " + std::to_string(bots.max_on_player) + "\n";
        if (bots.repairs) text += "#botrepairs\n";
        if (bots.match_aim) text += "#botmatchaim\n";
        text += "#botmaxmiss " + float_repr(bots.max_miss) + "\n";
    }
    for (const RosterEntry& entry : entries) text += entry.line() + "\n";
    return text;
}

bool result_matches_roster(const BattleResult& result, const std::vector<RosterEntry>& entries) {
    if (result.ships.size() != entries.size()) return false;
    for (std::size_t i = 0; i < entries.size(); ++i)
        if (result.ships[i].name != entries[i].name || result.ships[i].team != entries[i].team ||
            result.ships[i].bot != entries[i].bot)
            return false;
    return true;
}

void write_roster(const fs::path& path, const std::vector<RosterEntry>& entries, const RosterHead& head) {
    const std::string text = roster_text(entries, head);
    fs::create_directories(path.parent_path());
    write_file_atomic(path, text);
}

}  // namespace promod
