// Single-instance round supervisor and authenticated Promod operations
// (service.py). A round runs: results (intermission) -> draft (bans, picks,
// hull claims and loadout) -> loading -> active. The battle set ("mode")
// cycles through modeCycle; each mode then takes the next map that runs it.
#pragma once

#include "battle.h"
#include "demos.h"
#include "draft.h"
#include "fittings.h"
#include "model.h"
#include "ruleset.h"
#include "sys.h"

#include <atomic>
#include <functional>
#include <memory>
#include <set>
#include <thread>

namespace promod {

// Engagement countdown (anti-flee), passed to the battle server, and the mercy
// rule: draft_rules.json "engagement" (see its note).
struct Engagement {
    long long seconds = 0, grace = 0, damage = 0, mercy = 0;
};
Engagement engagement_rules(const json& rules);

constexpr double kFileReadSeconds = 0.5;  // snapshot() and result() read a file again at least this often
constexpr double kNoticeSeconds = 20;  // after a battle goes active, so the captains have spawned
constexpr double kListenerStartSeconds = 120;  // fresh battle server: load data, then ack
constexpr double kMapSwitchSeconds = 8;        // running one: switch to the next roster, of five a side
// A bigger battle has more ships to load: 28 s at most for 25 a side.
constexpr double map_switch_seconds(std::size_t ships) { return kMapSwitchSeconds + (ships > 10 ? .5 * static_cast<double>(ships - 10) : 0); }
constexpr double kSessionIdleSeconds = 60;     // a client polls state every 0.75-2 s
constexpr std::size_t kProfileHulls = 200;
constexpr std::size_t kProfilePerks = 32;
constexpr std::size_t kProfileBooks = 8;
constexpr std::size_t kProfileModules = 8;  // a ship has 3 module slots at most; the same headroom as books
constexpr std::size_t kProfileSets = 16;

// The officer perks and books a player takes into one battle set (line,
// frigates, coastal…), whatever ship he sails in it.
struct SetLoadout {
    json perks = json::array();  // perk template ids
    json books = json::array();  // book template ids by book slot, 0 empty
};

std::string perk_name(std::string name, std::optional<long long> level = std::nullopt);

// A request one session sends faster than the lobby serves it (HTTP 429, code "slow").
class TooFast : public PromodError {
public:
    using PromodError::PromodError;
};

// One session's allowance for a kind of request: up to `burst` at once,
// refilled at `rate` per second.
struct Pace {
    double tokens = -1, at = 0;  // -1: full, never used
    bool take(double now, double rate, double burst);
};
constexpr double kKitRate = 2, kKitBurst = 10;     // equipment, fit and perks
constexpr double kWatchRate = 1, kWatchBurst = 3;  // watch (a battle server command each)
constexpr double kSeatRate = 0.2, kSeatBurst = 3;  // seat and unseat changes
// an account's paces outlive its session this long, so leaving and
// joining again does not refill them.
constexpr double kPacesKeptSeconds = 300;
struct KeptPaces {
    Pace kit, watch, seat;
    double at = 0;
};

// One connected client: who it is and where it should be.
struct Player {
    std::string account, name;
    long long flag = 0;
    std::string address;      // the IP that joined; the battle accepts this name only from it
    std::string battle_host;  // literal IPv4 of this server as the client reaches it
    double seen = 0;
    bool in_battle = false;
    long long battle_seq = 0;  // increases each time the client must (re)enter the battle
    long long joined = 0;      // join order (Python's session dict order)
    std::optional<std::string> careers;  // the slots' careers this client says it holds (state_reply); none: a client that asks for them each time
    // The player's saved loadouts, kept on their own PC and sent at join:
    // hull preset -> fitting (guns and upgrades). With per_ship the fitting
    // also holds that ship's own books and perks; an older client has them
    // per battle set instead, whatever ship it sails there. Checked on use.
    std::map<std::string, json> fittings;
    bool per_ship = false;
    std::map<std::string, SetLoadout> sets;
    SetLoadout fallback;  // for a set he sent nothing for (an older client's one list)
    Pace kit_pace, watch_pace, seat_pace;
    json demo_seals;  // for the next state reply: the answer to the seal its call brought

    const SetLoadout& kit_of(const std::string& set) const {
        const auto found = sets.find(set);
        return found == sets.end() ? fallback : found->second;
    }
    // The books and perks for this ship in this set.
    SetLoadout loadout(const std::string& set, const std::string& preset) const;
    SetLoadout& kit(const std::string& set) {
        const auto found = sets.find(set);
        return found != sets.end() ? found->second : sets.emplace(set, fallback).first->second;
    }
};

// The wood of a ship whose captain chose none, and of the bots' ships.
constexpr const char* kDefaultWood = "broadside";

// The fields of the state reply every client at one lobby state sees alike
// (all but teams, slots, roundResult and the client's own), each serialized
// once with its key.
struct SharedReply {
    json value;  // the object
    std::vector<std::pair<std::string, std::string>> fields;  // key, "\"key\":value", in key order
    explicit SharedReply(json value_);
};

// What Promod::request answers: a plain value, or a state reply made of
// shared parts and this client's own fields. value() is the reply as one
// json; text() its bytes, the shared parts spliced in as they were
// serialized (the same bytes as dump(-1, ' ', true) of value()).
struct Answer {
    json plain;  // when no shared part is set
    // Parts of plain kept as they were serialized: the keys down to each,
    // where plain holds null. value() puts the part's value there, text()
    // its bytes.
    std::vector<std::pair<std::vector<std::string>, std::shared_ptr<const ReplyPart>>> spliced;
    std::shared_ptr<const SharedReply> shared;
    std::shared_ptr<const ReplyPart> teams, slots, round_result;  // round_result: none is null
    json own = json::object();  // the client's own top-level fields
    json value() const;
    std::string text() const;
};

struct Loadout {
    std::map<std::string, json> fittings;
    bool per_ship = false;
    std::map<std::string, SetLoadout> sets;
    SetLoadout fallback;
};

// The join's profile: {perShip: true, fittings: {preset: {cannons, modules,
// books, perks, wood}}}, or from an older client {fittings: {preset: fitting},
// sets: {set: {perks: [ids], books: [ids]}}}. Only the shape is checked;
// entries of the wrong shape are dropped. A profile from before 0.2 (perks per ship class, books
// in each fitting) gives its first perk list and its first fitting's books
// to every set.
Loadout loadout_profile(const ordered_json& value);

// The official Promod set for the client's Loadouts tab: per battle set, the
// ships it drafts (by rate, the strongest first) and, for each, the modules
// and books the official rules offer in each slot and the officer perks of
// its class (the same choices a lobby gives); and which items cannot be
// fitted together. Written
// into src/client/loader/official_loadouts.json by `promod-server
// loadout-pool --write`; the tests check it stays in step with the rules.
json loadout_pool(std::shared_ptr<const Economy> economy);

struct PromodOptions {
    fs::path catalogue, directory;
    std::vector<std::string> command;  // the battle server
    std::string host;
    long long port = 0;
    std::vector<Hull> hulls;
    double intermission = 12, round_minutes = 15;
    double vote_seconds = 0;  // see Config::vote_seconds
    bool allow_preview = false;
    bool visitors_watch = false;  // see Config::visitors_watch
    bool bots = false;            // see Config::bots
    BotSettings bot_settings;     // see Config::bot_skill and the rest
    bool daylight_hold = false;   // see Config::daylight_hold
    std::optional<SpawnSettings> spawn_settings;  // see Config::spawn_random; none: fixed lines
    std::vector<std::string> only_maps;
    // Whether an arena's land is here (land.h); none: every arena's is.
    std::function<bool(const std::string&)> arena_ready;
    std::optional<json> rules;
    std::function<bool(const std::string&)> preset_ready;  // default: complete_preset
    std::optional<Engagement> engagement;  // default: the rules' engagement block
    std::optional<json> class_rules;       // default: data/class_rules.json
    std::map<std::string, ItemScales> item_scales;  // battle set -> the ruleset's item values
    long long min_per_team = 5;
    bool ready_up = false;  // ruleset format.readyUp
    bool auto_grow = false;  // ruleset format.autoGrow: teams follow the players connected
    long long max_players = 16;  // see Config::max_players: how far they may grow
    double ready_up_timeout = 120;  // see Config::ready_up_timeout; 0: never
    std::string instance_id = "promod", sailing_model = "nostalgia";
    std::shared_ptr<Demos> demos;  // none: no seals and no server demos (tests)
    std::shared_ptr<const Economy> economy;  // default: Economy::load()
};

class Promod {
public:
    explicit Promod(PromodOptions options);
    virtual ~Promod();

    json rules;
    json maps;  // enabled arenas
    std::map<std::string, Hull> hulls;
    std::vector<std::string> modes;
    fs::path directory;
    std::unique_ptr<Ledger> ledger;
    std::unique_ptr<Fittings> fittings;
    std::unique_ptr<ClassRules> class_rules;
    std::map<std::string, ItemScales> item_scales;  // battle set -> the ruleset's item values
    json item_scales_json() const;  // this round's set: {"<id>": {"<EFFECT>": factor}}, {} when none
    long long min_per_team;
    // Ruleset format.readyUp: once both teams are full, the draft waits until
    // every seated captain is ready (a captain who changes seats is no longer
    // ready), or, once at least half are, for ready_up_timeout seconds.
    bool ready_up = false;
    double ready_up_timeout = 120;
    bool visitors_watch = false;  // a visitor may watch the round
    std::shared_ptr<Demos> demos;
    // Who sailed or watched this round, with their name in it: their demo's last seal comes after its end.
    std::map<std::string, std::string> demo_names;
    bool bots = false;            // unclaimed hulls sail with bot captains
    BotSettings bot_settings;     // how they play (the roster's bot lines)
    bool daylight_hold = false;   // rounds held at one daylight hour, not swept
    std::optional<SpawnSettings> spawn_settings;  // random mirrored spawns, within these
    std::optional<double> ready_since;  // when at least half were ready, teams full
    std::set<std::string> lobby_ready;
    std::vector<RosterEntry> entries;
    json wood_builds;                                // build -> [frame, planking] module ids
    std::map<std::string, std::string> round_woods;  // this round's builds by roster name, kept through the results
    std::string wood(const std::string& account, const std::string& preset);
    fs::path roster;
    std::vector<std::string> command;
    std::string host;
    long long port;
    double intermission, round_minutes;
    // After a round's results its captains vote on the next set, then on one of
    // its maps: the seconds each vote may take (0: the rotation decides).
    double vote_seconds = 0;
    bool vote_due = false;  // the results are up, the votes come next
    struct NextVote {
        struct Choice {
            std::string set;
            std::optional<std::size_t> arena;  // in maps; none: the vote on the set
            const char* why;    // "favourite", "random", or "" (a favourite's place, no votes for it yet)
        };
        std::vector<Choice> choices;              // sets: the rotation's next first
        std::map<std::string, std::size_t> cast;  // account -> choice
        bool on_map() const { return choices.front().arena.has_value(); }
    };
    std::optional<NextVote> vote;
    Engagement engagement;
    std::recursive_mutex lock;
    StopEvent stop;
    std::unique_ptr<Process> process;
    bool log_kept = false;  // keep_log ran in this intermission
    std::thread thread;
    std::string instance_id, sailing_model;
    std::string campaign;                          // this round's battle password half
    std::string seat_key;                          // this round's secret for join tokens (seat_token); never sent
    std::map<std::string, Player> sessions;        // session token -> player
    std::map<std::string, KeptPaces> kept_paces;   // account -> its last session's paces
    std::map<std::string, int> seats;              // account -> team, kept across rounds while connected
    std::map<std::string, long long> assignments;  // account -> battle slot this round, sunk included
    std::set<std::string> watching;
    std::array<std::set<std::string>, 2> concede_votes;
    bool conceded = false;
    std::map<std::string, std::string> names;  // result name -> career key
    long long seq = 0;
    long long joins = 0;  // numbers Player::joined
    std::string generation;
    std::string phase = "draft";
    std::optional<double> phase_deadline;
    std::unique_ptr<RoundDraft> draft;
    std::string failure;
    ClientText failure_text;  // failure as the client's text (errorId/errorArgs in the state)
    // A drafted round that failed to sail (load timeout, battle server exit)
    // sails once more with the same draft before the rotation moves on.
    bool replay = false, replayed = false;
    std::string mode;
    // A line every captain sees in battle chat, once per battle, a little
    // after it goes active (the update notice; "" none).
    std::string notice;
    std::string noticed_generation;
    double active_since = 0;
    std::size_t index = 0;
    // The clock and the random tokens; a test replaces them.
    std::function<double()> clock = monotonic;
    std::function<std::string(std::size_t)> hex_token = token_hex, url_token = token_urlsafe;

    // -- battle size (the ruleset's teamSize, shipsPerRate, copiesPerShip and pickMode)
    long long team_size(const std::optional<std::string>& mode = std::nullopt) const;  // ships per team, this round's set by default
    // The teams the next round of a set gets (format.autoGrow): as many as it
    // takes for everyone here, between the host's own size and half the slots.
    // The size of a round never changes once its draft has begun.
    bool auto_grow = false;
    long long max_players = 16;
    long long most_ships(const std::string& mode) const;  // per team, grown as far as it goes
    long long seats_open() const;  // per team, for a captain who sits down now
    void grow();
    long long captains_needed() const;  // per team to start a round: min_per_team, at most a full team
    long long most_captains_needed() const;  // the same, for the set of the rotation that needs the most
    // 5 a side, one of each ship, drafted: what clients before 0.1.2 show.
    bool standard_battles();
    json outcome();
    void check_draft(const std::string& mode, const json& arena);  // throws when it cannot be drafted, warns when it is weak

    // -- catalogue
    json pool(const std::string& mode, const json& arena) const;
    std::shared_ptr<const DraftValidator> validator(const std::string& mode, const json& arena);
    const json& arena() const { return maps.at(index); }
    std::shared_ptr<const DraftValidator> current_validator() { return validator(mode, arena()); }
    void validate_ship(const json& preset);
    std::vector<std::string> sets_next(const json& rotation) const;
    std::vector<std::size_t> arenas_next(const json& rotation, const std::string& set, bool any) const;
    void go_to(const std::string& set, std::size_t arena);
    void advance();
    bool vote_on_set(double now);
    bool vote_on_map(const std::string& set, double now);
    bool next_vote(double now);
    std::vector<long long> vote_counts() const;
    std::vector<std::size_t> arenas_to_vote(const std::string& set) const;
    void cast_vote(const std::string& account, const json& set, const json& map);
    json vote_view(const std::string& account) const;
    // On start: the set and map the rotation was on, if they still exist.
    bool resume_rotation();
    std::function<bool(const std::string&)> arena_ready;  // see PromodOptions
    bool land_here(const json& arena_) const { return !arena_ready || arena_ready(arena_.at("id").get<std::string>()); }
    // False while no arena has its land: rounds wait for a player's game to send some.
    bool find_land();

    // -- fittings
    const Template& ship(const std::string& preset) const;
    std::vector<std::string> gun_families(const std::string& preset, const std::optional<std::string>& mode = std::nullopt) const;
    const char* ship_class(const std::string& preset, const std::optional<std::string>& mode = std::nullopt) const;
    std::shared_ptr<const ClassPolicy> policy(const std::string& preset) const;
    Player* session_of(const std::string& account);
    // What the player's ship sails with: their saved fitting, conformed to
    // these rules (virtual: a test counts the calls).
    virtual json fitting(const std::string& account, const std::string& preset);
    // A fit's books into the player's list for this set: only slots he changed.
    void keep_books(Player& player, const json& shown, const json& chosen);
    // A per-ship client's fit: what the player changed goes into their own
    // fitting; what these rules hide stays in it.
    void keep_ship(Player& player, const std::string& preset, const json& shown, const json& checked);
    // What of the player's set loadout this hull leaves off, and why
    // (sails: fitting(account, preset), when the caller has it already).
    json left_off(const std::string& account, const std::string& preset, const json* sails = nullptr);
    virtual RosterEntry equipped(const std::string& account, const std::string& preset, RosterEntry entry);
    json class_perks(const std::string& account, const std::string& preset);
    json perk_choices(const std::string& account, const std::string& preset);
    void save_perks(const std::string& account, const std::string& preset, const json& perks);
    bool locked(const std::string& account) const;

    // -- roster and careers
    virtual void write_entries();
    json career_for_name(const std::string& name);
    json career_profile(const std::string& key);

    // -- sessions
    std::pair<std::string, Player*> connect(const std::string& account, std::string name, long long flag,
                                            const std::string& address, std::optional<double> now = std::nullopt,
                                            const ordered_json& profile = ordered_json());
    // The same with the profile already read (loadout_profile(), which needs
    // no lock: a join reads it before it takes the lock).
    std::pair<std::string, Player*> connect(const std::string& account, std::string name, long long flag,
                                            const std::string& address, std::optional<double> now, Loadout loadout);
    void disconnect(const std::string& token);
    void expire(double now);
    Player* player(const std::string& token, const std::optional<std::string>& address = std::nullopt);
    std::map<std::string, int> present() const;
    // The next set may have smaller teams than the seats taken in the last
    // round. Those over its size keep their seat and sit this round out: who
    // sat out more often before sails first, then who joined first.
    std::set<std::string> resting;
    std::map<std::string, int> drafting() const;  // present() without them
    std::map<std::string, std::string> display_names() const;
    std::pair<long long, std::array<int, 2>> counts() const;

    // -- battle server IPC
    // The battle server's state for this round: the file is read again only
    // when its time or size changes (and at least every kFileReadSeconds),
    // so the polls of every client and the round loop share one read.
    // Read in place: the value stays until the next snapshot(), which may
    // come from another thread once the lock is let go (copy it to keep it).
    virtual const std::optional<json>& snapshot();
    std::optional<json> read_state(const std::string& generation) const;  // no lock needed
    // A command, and its acknowledgement, with the lock held (at most ~4 s).
    virtual void native(const std::string& action, const std::string& name, const json& slot, const std::string& preset = "-");
    // The same, the lock released while the battle server acknowledges: the
    // caller must look its session up again afterwards.
    virtual void native_released(std::unique_lock<std::recursive_mutex>& guard, const std::string& action,
                                 const std::string& name, const json& slot, const std::string& preset = "-");
    // Writes the command file; when another command still waits for its ack,
    // waits for it (at most 4 s), with the lock released when guard is given.
    long long send_command(const std::string& action, const std::string& name, const json& slot, const std::string& preset,
                           std::unique_lock<std::recursive_mutex>* guard = nullptr);
    // native_released when there is a guard to release, else native.
    void battle_command(std::unique_lock<std::recursive_mutex>* guard, const std::string& action, const std::string& name,
                        const json& slot, const std::string& preset = "-");
    void await_ack(const std::string& generation, long long number);
    std::string battle_name(const Player& player) const;
    json battle_centre() const;
    json battle_params(const Player& player) const;
    json join_token(const Player& player) const;
    std::optional<BattleResult> result();  // read like snapshot()
    void handoff(Player& player);

    // -- requests (data: the parsed request body)
    json request(const std::string& token, const json& data, const std::optional<std::string>& address = std::nullopt);
    // The same reply as the bytes the web layer sends (reply_body() of
    // request()'s value), serialized with the lock let go and the shared
    // part of a state reply spliced in as it was serialized once.
    std::string request_text(const std::string& token, const json& data, const std::optional<std::string>& address = std::nullopt);
    Answer answer(const std::string& token, const json& data, const std::optional<std::string>& address = std::nullopt);
    // The state reply: the part every client sees alike is built and
    // serialized once per lobby state (see ReplyBase), then this player's
    // own fields go in beside it.
    json reply(Player& player, double now) { return state_reply(player, now).value(); }
    Answer state_reply(Player& player, double now);
    // After rules, maps, hulls or item_scales change once the service runs
    // (nothing in the server changes them; a test may): forgets what was
    // built from them. Everything else a reply reads is compared each poll.
    void touch();
    long long reply_base_builds() const { return reply_base_builds_; }  // for the tests
    // For the tests: how often a shared part of the state reply (the shared
    // fields, a team list, the slots, a round result) was serialized.
    static long long reply_part_serializations();

    // -- round lifecycle
    void start_draft(double now);
    void begin();
    RosterEntry bot_entry(int team, const std::string& preset, const std::vector<RosterEntry>& rows);
    void start();
    bool teams_full() const;
    bool teams_playable() const;  // every team has a player seated
    bool ready_to_draft() const;
    json lobby_readiness(const std::string& account) const;
    virtual void spawn();
    virtual bool listener_running() const { return process != nullptr; }
    // One turn of the round loop. guard: the loop's hold of the lock, let go
    // while a battle command waits for its ack or the battle server stops
    // (none: the lock is kept, as tests drive it).
    void step(double now, std::unique_lock<std::recursive_mutex>* guard = nullptr);
    bool ready_timed_out(double now);
    void launch_round(double now);
    void go_active(std::unique_lock<std::recursive_mutex>* guard = nullptr);
    void run();
    // Once each intermission: battle.log rotated (rotate_log, held open) at
    // log_keep_bytes, since a listener that serves round after round is
    // never spawned again. guard: let go meanwhile.
    void keep_log(std::unique_lock<std::recursive_mutex>* guard = nullptr);
    std::uintmax_t log_keep_bytes = kLogKeepBytes;
    void round_failed(const std::string& reason, std::unique_lock<std::recursive_mutex>* guard = nullptr);
    void stop_listener();
    static void stop_process(Process& process);  // terminate, then kill after 5 s
    bool settle_result(const BattleResult& result);
    void close();

    // A file's modification time and size, as last read; nothing when it is missing.
    using FileStamp = std::optional<std::pair<fs::file_time_type, std::uintmax_t>>;
    static FileStamp file_stamp(const fs::path& path);

private:
    // What snapshot() and result() last read, and of which file and round.
    struct StateRead {
        std::string generation;
        FileStamp stamp;
        double at;
        std::optional<json> value;
    };
    struct ResultRead {
        std::string generation;
        FileStamp stamp;
        double at;
        std::optional<BattleResult> value;  // parsed, before the roster check
        long long serial;                   // a new number for each read that read other words
        std::optional<std::string> body;    // the words read (none: no file)
    };
    std::optional<StateRead> state_read_;
    // result() read in place, for a state poll: valid until the next
    // result() (the poll calls it once).
    const std::optional<BattleResult>& result_in_place();
    std::optional<BattleResult> void_result_;  // result_in_place()'s answer for a refused file
    std::optional<ResultRead> result_read_;
    long long result_reads_ = 0;
    bool result_refused_ = false;  // result()'s last answer was the void one (roster mismatch)
    // reply()'s pieces that depend only on the catalogue and the rules: the
    // pool and its validator per set and arena, the item values per set, the
    // round summary per result read and team.
    struct PoolEntry {
        json pool;
        json presets;
        std::shared_ptr<const DraftValidator> validator;
    };
    mutable std::map<std::tuple<std::string, std::string, long long>, std::shared_ptr<const PoolEntry>> pools_;  // set, arena, team size
    std::set<std::tuple<std::string, std::string, long long>> no_team_;  // sizes that arena has no legal team of
    json own_sets_;  // the host's sets as written, before any growth
    long long wanted_ships() const;
    std::shared_ptr<const PoolEntry> resize(const std::string& mode, const json& arena, long long size);
    std::shared_ptr<const PoolEntry> pool_entry(const std::string& mode, const json& arena);
    mutable std::map<std::string, json> item_scales_json_;
    std::optional<std::map<std::string, std::string>> ship_names_;
    std::map<std::tuple<long long, std::string, std::optional<int>>, json> round_summaries_;
    // The part of the state reply that is the same for every client at
    // one lobby state, with what it was built from. reply() compares those
    // inputs (a few small maps, the battle state, two counters) on every
    // poll and builds it again only when one differs, so no code path has
    // to remember to invalidate it.
    struct ReplyBase {
        // -- inputs
        long long touched = 0;
        std::string phase, phase_name, mode, generation, failure, failure_id, sailing_model, careers_key;
        std::vector<std::string> failure_args;
        std::size_t index = 0;
        std::optional<json> state;      // the battle state read (phases that read it)
        long long result_serial = -1;   // -1: no result read for this phase
        bool result_refused = false;
        const Ledger* ledger = nullptr;
        long long ledger_revision = 0;  // as it stood after the careers were read
        std::vector<std::pair<std::string, std::string>> sessions;  // (account, name) in token order
        std::map<std::string, int> seats;
        std::map<std::string, std::string> names, round_woods;
        long long min_per_team = 0, engage_seconds = 0, team_size = 0;
        bool ready_up = false;
        // -- built (parts are made on first use, with the lock held, then only read)
        std::shared_ptr<const SharedReply> shared;  // no teams, slots, roundResult or per-client fields
        json teams;   // the team lists, no canSeat
        json rows;    // the slots, careers in, nobody's idle timer hidden
        std::array<int, 2> seated{0, 0};
        std::map<std::pair<bool, bool>, std::shared_ptr<const ReplyPart>> team_lists;  // by each team's canSeat
        // By who sees them (a team, or nobody: -1; the results show all: 2) and whether that client holds the careers.
        std::map<std::pair<int, bool>, std::shared_ptr<const ReplyPart>> slots;
        std::map<std::optional<int>, std::shared_ptr<const ReplyPart>> round_results;  // the round summary as one team sees it
    };
    std::unique_ptr<ReplyBase> reply_base_;
    json careers_ = json::object();  // the slots' careers as last sent, by name; careers_serial_ counts the changes
    long long careers_serial_ = 0;
    std::map<std::string, long long> times_rested_;  // account -> rounds sat out while here
    std::vector<std::string> by_turn_to_sail(int team) const;
    void choose_resting();
    void relieve();  // a captain left the draft: one who sat out takes the place
    long long reply_base_builds_ = 0, touched_ = 0;
    bool reply_base_current(const ReplyBase& base, const std::optional<json>& state, long long result_serial,
                            const std::string& phase_name) const;
    ReplyBase& reply_base(const std::optional<json>& state, const std::optional<BattleResult>& result_, long long result_serial,
                          const std::string& phase_name);
    void seat(Player& player, const json& team, double now);
    json watch_target(const Player& player, const json& rows, const json& slot) const;
    json take_target(const Player& player, const json& rows, const json& slot) const;
    // A player who has no ship this round takes a living bot's (late_join).
    void late_join(std::unique_lock<std::recursive_mutex>& guard, const std::string& token,
                   const std::optional<std::string>& address, const json& rows, const json& slot);
    void watched(const std::string& token, const std::optional<std::string>& address, const std::string& generation);
    std::optional<int> team_of(const std::string& account, const json& rows) const;
    std::set<std::string> captains(int team, const json& rows) const;
    void concede(const std::string& account, const json& vote, const std::optional<json>& state,
                 std::unique_lock<std::recursive_mutex>& guard);
    void mercy(const std::optional<json>& state, std::unique_lock<std::recursive_mutex>* guard);
    std::map<std::tuple<std::string, long long, std::vector<std::string>>, std::shared_ptr<const DraftValidator>> validators_;
    std::set<std::pair<std::string, const DraftValidator*>> judged_;  // drafts check_draft has looked at
    bool closed_ = false;
    std::string refused_result_;  // the generation whose result was refused (logged once)
    std::atomic<bool> command_busy_{false};  // a battle command waits for its ack (one at a time)
};

}  // namespace promod
