#include "model.h"

#include "sqlite3.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <set>

namespace promod {

const char* const kCounters[7] = {"rounds", "wins", "losses", "draws", "kills", "shipsLost", "hullDamage"};

namespace {

bool is_int(const json& value) { return value.is_number_integer(); }

std::set<long long> int_set(const json& value) {
    std::set<long long> out;
    if (value.is_array())
        for (const json& item : value)
            if (item.is_number_integer()) out.insert(item.get<long long>());
    return out;
}

bool subset(const std::set<long long>& a, const std::set<long long>& b) {
    return std::includes(b.begin(), b.end(), a.begin(), a.end());
}

long long xp_of(const json& row) {
    const json& xp = row.at("XP");
    return xp.is_string() ? std::stoll(xp.get<std::string>()) : xp.get<long long>();
}

// A prepared statement, finalized on scope exit; or one the ledger keeps,
// reset and its bindings cleared on scope exit.
struct Statement {
    sqlite3_stmt* handle = nullptr;
    bool owned = true;
    Statement(sqlite3* db, const std::string& sql) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &handle, nullptr) != SQLITE_OK)
            throw PromodError(std::string("ledger: ") + sqlite3_errmsg(db));
    }
    explicit Statement(sqlite3_stmt* kept) : handle(kept), owned(false) {}
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    ~Statement() {
        if (owned) {
            sqlite3_finalize(handle);
        } else {
            sqlite3_reset(handle);
            sqlite3_clear_bindings(handle);
        }
    }
    Statement& bind(int index, const std::string& text) {
        sqlite3_bind_text(handle, index, text.c_str(), static_cast<int>(text.size()), SQLITE_TRANSIENT);
        return *this;
    }
    Statement& bind(int index, long long number) {
        sqlite3_bind_int64(handle, index, number);
        return *this;
    }
    bool row() {
        const int status = sqlite3_step(handle);
        if (status == SQLITE_ROW) return true;
        if (status != SQLITE_DONE) throw PromodError(std::string("ledger: ") + sqlite3_errmsg(sqlite3_db_handle(handle)));
        return false;
    }
    std::string text(int column) {
        const auto* value = sqlite3_column_text(handle, column);
        return value ? std::string(reinterpret_cast<const char*>(value), sqlite3_column_bytes(handle, column)) : "";
    }
    long long number(int column) { return sqlite3_column_int64(handle, column); }
};

// BEGIN ... COMMIT, rolled back unless committed.
struct Transaction {
    sqlite3* db;
    bool done = false;
    explicit Transaction(sqlite3* d) : db(d) { sqlite3_exec(db, "BEGIN", nullptr, nullptr, nullptr); }
    void commit() {
        sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
        done = true;
    }
    ~Transaction() {
        if (!done) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
};

}  // namespace

std::vector<std::string> map_modes(const json& arena, const json& sets) {
    const std::set<long long> rates = int_set(arena.at("tier").value("allowedRates", json::array()));
    std::vector<std::string> out;
    if (!arena.contains("modes")) {
        for (const auto& [name, spec] : sets.items())
            if (subset(int_set(spec.at("rates")), rates)) out.push_back(name);
        return out;
    }
    const json& modes = arena["modes"];
    const std::string id = arena.at("id").get<std::string>();
    std::set<std::string> seen;
    if (!modes.is_array()) throw PromodError(id + ": unknown or repeated battle mode");
    for (const json& mode : modes) {
        if (!mode.is_string() || !sets.contains(mode.get<std::string>()) || !seen.insert(mode.get<std::string>()).second)
            throw PromodError(id + ": unknown or repeated battle mode");
    }
    for (const json& mode : modes) {
        const json& spec = sets[mode.get<std::string>()];
        if (!subset(int_set(spec.at("rates")), rates)) {
            // A host added rates this arena has no water for: the set sails on the others.
            if (spec.contains("places") && subset(int_set(spec.at("places")), rates)) continue;
            throw PromodError(id + ": " + mode.get<std::string>() + " needs rates its tier does not allow");
        }
        out.push_back(mode.get<std::string>());
    }
    return out;
}

json load_maps(const fs::path& path, bool allow_preview, const json* sets) {
    json document = read_json(path);
    if (document.value("schemaVersion", json()) != 1 || document.value("teamSize", json()) != 5)
        throw PromodError("expected Promod schema 1, five ships per team");
    json maps = document.value("maps", json::array());
    std::set<std::string> ids;
    for (const json& m : maps)
        if (!ids.insert(m.at("id").get<std::string>()).second) throw PromodError("duplicate map identity");
    const bool preview_pack = document.value("status", std::string()) == "local-map-preview";
    for (json& m : maps) {
        if (!m.value("enabled", false)) continue;
        const std::string id = m.at("id").get<std::string>();
        const json& tier = m.at("tier");
        const json& rates = tier.at("allowedRates");
        const std::string status = tier.value("status", std::string());
        const bool preview = allow_preview && preview_pack && status == "preview";
        bool bad_rates = !rates.is_array() || rates.empty();
        if (!bad_rates)
            for (const json& r : rates)
                if (!is_int(r) || r.get<long long>() < 1 || r.get<long long>() > 7) bad_rates = true;
        if (!(status == "confirmed" || preview) || bad_rates) throw PromodError(id + ": confirmed rates required");
        const json profile = m.value("battleProfile", json());
        if (!profile.is_object() || !profile.contains("scene") || profile["scene"].empty() ||
            (profile["scene"].is_string() && profile["scene"].get<std::string>().empty()) ||
            !profile.contains("terrainCentre") || profile["terrainCentre"].empty())
            throw PromodError(id + ": authored terrain profile required");
        if (profile.contains("starts")) {
            const json& starts = profile["starts"];
            bool good = starts.is_array() && !starts.empty();
            if (good)
                for (const json& start : starts)
                    good = good && start.is_array() && start.size() == 2 && start[0].is_number() && start[1].is_number();
            if (!good) throw PromodError(id + ": its starting places are damaged");
        }
        if (sets) m["modes"] = map_modes(m, *sets);
    }
    return maps;
}

bool team_allowed(const std::array<int, 2>& counts, const json& team, long long size) {
    if (!team.is_number_integer()) return false;
    const long long t = team.get<long long>();
    if ((t != 0 && t != 1) || counts[static_cast<std::size_t>(t)] >= size) return false;
    std::array<int, 2> after = counts;
    after[static_cast<std::size_t>(t)] += 1;
    // Never more than one ahead. The side behind may always be joined: captains
    // who leave can put a big team several behind, and somebody must fill it.
    const auto own = static_cast<std::size_t>(t);
    return after[own] <= after[1 - own] + 1;
}

void validate_terrain(const json& maps, const json& manifest, double scale, const std::string& scene) {
    for (const json& arena : maps) {
        if (!arena.value("enabled", false)) continue;
        const json& profile = arena.at("battleProfile");
        const json package = profile.value("terrainPackage", json());
        const json world = profile.value("worldScale", json());
        const bool scale_ok = world.is_number() &&
                              std::fabs(world.get<double>() - scale) <=
                                  1e-9 * std::max(std::fabs(world.get<double>()), std::fabs(scale));
        if (package != manifest.value("profile", json()) || !scale_ok || profile.value("scene", json()) != scene)
            throw PromodError(arena.at("id").get<std::string>() +
                              ": terrain package, world scale or scene does not match the arena");
    }
}

json rank_profile(const json& ranks, long long xp) {
    std::size_t rank = 0;
    for (std::size_t i = 0; i < ranks.size(); ++i)
        if (xp >= xp_of(ranks[i])) rank = i;
    const long long threshold = xp_of(ranks[rank]);
    const bool last = rank + 1 >= ranks.size();
    const long long following = last ? 0 : xp_of(ranks[rank + 1]);
    return json{{"rank", rank},
                {"title", ranks[rank].at("Name")},
                {"xp", xp},
                {"rankXP", threshold},
                {"nextRankXP", last ? json(nullptr) : json(following)},
                {"xpToNext", last ? 0 : std::max(0LL, following - xp)},
                {"progress", last ? 1.0 : static_cast<double>(xp - threshold) / static_cast<double>(following - threshold)},
                {"maxRank", last}};
}

Ledger::Ledger(const fs::path& path) {
    fs::create_directories(path.parent_path());
    if (sqlite3_open(path.u8string().c_str(), &db_) != SQLITE_OK) {
        const std::string message = db_ ? sqlite3_errmsg(db_) : "out of memory";
        sqlite3_close(db_);
        db_ = nullptr;
        throw PromodError("cannot open " + path.string() + ": " + message);
    }
    sqlite3_busy_timeout(db_, 5000);
    exec(R"(
      PRAGMA journal_mode=WAL;
      CREATE TABLE IF NOT EXISTS identities (
        id TEXT PRIMARY KEY, name TEXT NOT NULL, xp INTEGER NOT NULL DEFAULT 0);
      CREATE TABLE IF NOT EXISTS settlements (battle TEXT PRIMARY KEY);
      CREATE TABLE IF NOT EXISTS rotation (id INTEGER PRIMARY KEY CHECK(id=1), map_id TEXT);
      CREATE TABLE IF NOT EXISTS rotation_state (id INTEGER PRIMARY KEY CHECK(id=1), value TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS career_stats (id TEXT PRIMARY KEY, value TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS career_awards (
        battle TEXT NOT NULL, id TEXT NOT NULL, xp INTEGER NOT NULL,
        before_xp INTEGER NOT NULL, after_xp INTEGER NOT NULL,
        PRIMARY KEY(battle,id));
      CREATE TABLE IF NOT EXISTS arena_history (
        mode TEXT NOT NULL, map TEXT NOT NULL,
        votes INTEGER NOT NULL, ballots INTEGER NOT NULL, PRIMARY KEY(mode,map));
      CREATE INDEX IF NOT EXISTS career_awards_id ON career_awards(id);
    )");
    // identities.seen (Unix seconds, at most a day stale): rows of names that
    // never earned anything are forgotten kIdentityDays after they were
    // last seen. Careers (XP, statistics, awards) are kept for good.
    bool has_seen = false;
    {
        Statement columns(db_, "PRAGMA table_info(identities)");
        while (columns.row()) has_seen = has_seen || columns.text(1) == "seen";
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!has_seen) {
        exec("ALTER TABLE identities ADD COLUMN seen INTEGER NOT NULL DEFAULT 0");
        Statement stamp(db_, "UPDATE identities SET seen=? WHERE seen=0");
        stamp.bind(1, now);
        stamp.row();
    }
    Statement prune(db_, "DELETE FROM identities WHERE xp=0 AND seen<? AND id NOT IN (SELECT id FROM career_stats) "
                         "AND id NOT IN (SELECT id FROM career_awards)");
    prune.bind(1, now - kIdentityDays * 86400);
    prune.row();
}

Ledger::~Ledger() {
    for (const auto& [sql, statement] : statements_) sqlite3_finalize(statement);
    sqlite3_close(db_);
}

sqlite3_stmt* Ledger::prepared(const char* sql) {
    const auto found = statements_.find(sql);
    if (found != statements_.end()) return found->second;
    sqlite3_stmt* handle = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &handle, nullptr) != SQLITE_OK)
        throw PromodError(std::string("ledger: ") + sqlite3_errmsg(db_));
    statements_.emplace(sql, handle);
    return handle;
}

void Ledger::forget() {
    profiles_.clear();
    ++revision_;
}

void Ledger::exec(const std::string& sql) {
    char* error = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
        const std::string message = error ? error : "unknown error";
        sqlite3_free(error);
        throw PromodError("ledger: " + message);
    }
}

json Ledger::stats(const std::string& key) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    json out = json::object();
    for (const char* counter : kCounters) out[counter] = 0;
    Statement select(prepared("SELECT value FROM career_stats WHERE id=?"));
    select.bind(1, key);
    if (select.row()) {
        const json saved = json::parse(select.text(0));
        for (const auto& [field, value] : saved.items()) out[field] = value;
    }
    return out;
}

json Ledger::blank(const std::string& key, const std::string& name, const json& ranks) {
    json out = rank_profile(ranks, 0);
    out["id"] = key;
    out["name"] = name;
    json stats = json::object();
    for (const char* counter : kCounters) stats[counter] = 0;
    out["stats"] = stats;
    out["lastReward"] = nullptr;
    return out;
}

json Ledger::profile(const std::string& key, const json& ranks) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    const auto cached = profiles_.find(key);
    if (cached != profiles_.end() && cached->second.first == &ranks) return cached->second.second;
    Statement select(prepared("SELECT name,xp FROM identities WHERE id=?"));
    select.bind(1, key);
    if (!select.row()) throw PromodError("unknown career");
    const std::string name = select.text(0);
    const long long xp = select.number(1);
    // career_awards_id: the index makes this one row read, not a table scan.
    Statement latest(prepared("SELECT battle,xp,before_xp,after_xp FROM career_awards WHERE id=? ORDER BY rowid DESC LIMIT 1"));
    latest.bind(1, key);
    json reward = nullptr;
    if (latest.row())
        reward = json{{"generation", latest.text(0)},
                      {"xp", latest.number(1)},
                      {"rankBefore", rank_profile(ranks, latest.number(2))["rank"]},
                      {"rankAfter", rank_profile(ranks, latest.number(3))["rank"]}};
    json out = rank_profile(ranks, xp);
    out["id"] = key;
    out["name"] = name;
    out["stats"] = stats(key);
    out["lastReward"] = reward;
    if (profiles_.size() > 4096) profiles_.clear();  // bounded: names seen since the last round
    profiles_[key] = {&ranks, out};
    return out;
}

long long Ledger::identity(const std::string& key, const std::string& name) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    const long long now = static_cast<long long>(std::time(nullptr));
    {
        // Every state poll asks: a write only when the name changed or the
        // row was last stamped more than a day ago.
        Statement known(prepared("SELECT name,xp,seen FROM identities WHERE id=?"));
        known.bind(1, key);
        if (known.row() && known.text(0) == name && known.number(2) > now - 86400) return known.number(1);
    }
    Statement insert(prepared("INSERT INTO identities(id,name,seen) VALUES (?,?,?) "
                              "ON CONFLICT(id) DO UPDATE SET name=excluded.name, seen=excluded.seen"));
    insert.bind(1, key).bind(2, name).bind(3, now);
    insert.row();
    profiles_.erase(key);  // its name may have changed
    ++revision_;
    Statement select(prepared("SELECT xp FROM identities WHERE id=?"));
    select.bind(1, key);
    select.row();
    return select.number(0);
}

bool Ledger::settle(const std::string& battle, const std::map<std::string, long long>& awards, const json& stats) {
    for (const auto& [key, xp] : awards)
        if (xp < 0) throw PromodError("invalid XP award");
    std::lock_guard<std::recursive_mutex> guard(lock_);
    Transaction transaction(db_);
    {
        Statement seen(db_, "SELECT 1 FROM settlements WHERE battle=?");
        seen.bind(1, battle);
        if (seen.row()) return false;
    }
    std::map<std::string, long long> combined = awards;
    std::map<std::string, json> totals;
    for (const auto& [key, values] : stats.items()) {
        bool bad = !values.is_object() || values.size() != 7;
        for (const char* counter : kCounters) {
            if (bad) break;
            if (!values.contains(counter)) { bad = true; break; }
            const json& v = values[counter];
            if (!v.is_number() || !std::isfinite(v.get<double>()) || v.get<double>() < 0) bad = true;
            else if (std::string(counter) != "hullDamage" && !v.is_number_integer()) bad = true;
        }
        if (!bad && (values["rounds"] != 1 ||
                     values["wins"].get<long long>() + values["losses"].get<long long>() + values["draws"].get<long long>() != 1))
            bad = true;
        if (bad) throw PromodError("invalid career statistics");
        json& target = totals[key];
        if (target.is_null())
            for (const char* counter : kCounters) target[counter] = 0;
        for (const char* counter : kCounters) {
            const std::string field = counter;
            if (field == "rounds" || field == "wins" || field == "losses" || field == "draws")
                target[field] = std::max(target[field].get<long long>(), values[field].get<long long>());
            else if (values[field].is_number_integer() && target[field].is_number_integer())
                target[field] = target[field].get<long long>() + values[field].get<long long>();
            else
                target[field] = target[field].get<double>() + values[field].get<double>();
        }
    }
    for (const auto& [key, total] : totals)
        if (!combined.count(key)) throw PromodError("career statistics need an XP recipient");
    for (const auto& [key, total] : totals)
        if (total["wins"].get<long long>() + total["losses"].get<long long>() + total["draws"].get<long long>() != 1)
            throw PromodError("conflicting career outcomes");
    for (const auto& [key, xp] : combined) {
        Statement previous(db_, "SELECT xp FROM identities WHERE id=?");
        previous.bind(1, key);
        if (!previous.row()) throw PromodError("unknown XP recipient");
        const long long before = previous.number(0);
        Statement update(db_, "UPDATE identities SET xp=xp+? WHERE id=?");
        update.bind(1, xp).bind(2, key);
        update.row();
        Statement award(db_, "INSERT INTO career_awards VALUES (?,?,?,?,?)");
        award.bind(1, battle).bind(2, key).bind(3, xp).bind(4, before).bind(5, before + xp);
        award.row();
        const auto total = totals.find(key);
        if (total != totals.end()) {
            json merged = this->stats(key);
            for (const char* counter : kCounters) {
                const json& add = total->second[counter];
                json& field = merged[counter];
                if (field.is_number_integer() && add.is_number_integer())
                    field = field.get<long long>() + add.get<long long>();
                else
                    field = field.get<double>() + add.get<double>();
            }
            Statement save(db_, "INSERT OR REPLACE INTO career_stats VALUES (?,?)");
            save.bind(1, key).bind(2, merged.dump());
            save.row();
        }
    }
    Statement settled(db_, "INSERT INTO settlements VALUES (?)");
    settled.bind(1, battle);
    settled.row();
    transaction.commit();
    forget();  // XP, statistics and the last reward changed
    return true;
}

json Ledger::rotation() {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    Statement select(db_, "SELECT value FROM rotation_state WHERE id=1");
    if (select.row()) return json::parse(select.text(0));
    return json{{"mode", nullptr}, {"maps", json::object()}};
}

void Ledger::save_rotation(const json& state) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    Statement save(db_, "INSERT OR REPLACE INTO rotation_state VALUES (1,?)");
    save.bind(1, state.dump());
    save.row();
}

std::map<std::pair<std::string, std::string>, Ledger::ArenaPast> Ledger::arena_history() {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    std::map<std::pair<std::string, std::string>, ArenaPast> out;
    Statement rows(db_, "SELECT mode, map, votes, ballots FROM arena_history");
    while (rows.row()) out[{rows.text(0), rows.text(1)}] = {rows.number(2), rows.number(3)};
    return out;
}

void Ledger::add_history(const std::string& set, const std::string& arena, const ArenaPast& more) {
    std::lock_guard<std::recursive_mutex> guard(lock_);
    Statement add(db_, "INSERT INTO arena_history VALUES (?,?,?,?) ON CONFLICT(mode,map) DO UPDATE SET "
                       "votes=votes+excluded.votes, ballots=ballots+excluded.ballots");
    add.bind(1, set);
    add.bind(2, arena);
    add.bind(3, more.votes);
    add.bind(4, more.ballots);
    add.row();
}

}  // namespace promod
