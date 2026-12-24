// Draft feasibility (draft.py, there for the standard 2/2/1 teams only) and the
// round's bans, picks and claims (drafting.py). validate_team (fittings checked against a picked team) is
// not ported: the live lobby never calls it.
#pragma once

#include "common.h"
#include "numbers.h"
#include "rng.h"

#include <array>
#include <map>
#include <set>
#include <tuple>

namespace promod {

// A catalogue BR, exact like Python's Decimal(str(value)): millionths, plus
// the text Python would print for it.
struct Br {
    long long micros = 0;
    std::string text;
    double to_double() const { return static_cast<double>(micros) / 1e6; }
    bool operator<(const Br& other) const { return micros < other.micros; }
};
Br br_value(const json& value);

struct DraftResult {
    bool feasible;
    std::string reason;
};

constexpr long long kTeamSize = 5;       // the standard format's
constexpr long long kMaxTeamSize = 25;   // the battle server's kMaxShipsPerTeam

// Which teams the rules allow. Teams are counted by their BR total, never
// listed: a 13-ship team has millions.
class DraftValidator {
public:
    using Picks = std::array<std::vector<std::string>, 2>;
    // slotsByRate: the ships a team brings of each rate; or anyRate: a team of
    // that many ships of any rate. copiesPerShip: how often a team may bring
    // the same ship (default 1).
    DraftValidator(const json& profile, const std::string& mode = "at-or-below");

    std::string mode;
    Br cap;
    long long floor = 0;  // micros: the least a team may total (cap - brSpread; the cap itself when exact)
    long long copies = 1;
    long long ban_rounds = 1000;  // the most that leave a legal team, whichever ships are banned (set_validator)
    std::vector<std::pair<std::string, long long>> quotas;  // rate -> count, by rate; empty with anyRate
    std::map<std::string, json> ships;                      // preset -> ship

    DraftResult completion(const Picks& picks = {}, const std::vector<std::string>& bans = {}) const;
    std::vector<std::string> legal_picks(int team, const Picks& picks = {}, const std::vector<std::string>& bans = {}) const;
    DraftResult validate_bans(const std::vector<std::string>& nominations, const Picks& picks = {}) const;
    long long team_size() const;
    std::string shape() const;  // "2/2/1"
    // How many legal teams hold these picks and none of these bans (at most 2^53).
    long long lineups(const std::vector<std::string>& picks = {}, const std::vector<std::string>& bans = {}) const;
    // How many hold none of these hulls (unknown ids are in none).
    long long lineups_without(const std::vector<std::string>& hulls) const;
    // The share of ships two legal teams drawn at random have in common (one copy per ship).
    double sameness(const std::vector<std::string>& bans = {}) const;
    // How many teams total each BR, whatever the cap: units of unit() micros.
    std::vector<double> totals() const;
    long long unit() const { return unit_; }
    // The least and the most BR (micros) a full team can total, whatever the cap; 0, 0: not enough ships.
    std::pair<long long, long long> br_range() const;

private:
    struct Group {
        std::vector<std::string> ships;  // sorted
        long long count;
    };
    struct Member {
        std::size_t group;
        long long br;  // in units
    };
    struct Left {  // what a team may still take
        std::map<std::string, long long> copies;
        std::vector<long long> need;  // by group
        long long cap = 0, floor = 0;
    };
    std::vector<Group> groups_;
    std::map<std::string, Member> members_;
    long long unit_ = 1, cap_ = 0, floor_ = 0;  // unit_: micros that divide every BR
    Left remaining(const std::vector<std::string>& picks, const std::vector<std::string>& bans) const;
    std::array<Left, 2> state(const Picks& picks, const std::vector<std::string>& bans) const;
    bool feasible(const Left& left) const;
    void check_ids(const std::vector<std::string>& ids) const;
};

// Whether the rules leave a hull out of this set's draft: of every set
// (excludedPresets) or of this one (the set's own excludedPresets).
bool excluded_preset(const json& rules, const std::string& set, const std::string& preset);

// A rate's place among the set's three: 0 largest, 1 middle, 2 smallest
// (guns, item slots and bans go by it). A rate a host added takes the
// nearest: 4th rates in Line count as its smallest.
std::size_t place_index(const json& spec, long long rate);

// A host's own battle size with no teamCap of its own: "autoCap" in the
// spec. The limits then sit where the set's own do among its 2/2/1 teams: the
// same share of teams is too strong, and too weak. A free pick keeps the
// middle 80%; a team under five ships has no limits.
struct BrLimits {
    long long cap = 0, floor = 0;  // micros
};
BrLimits fitting_limits(const json& rules, const std::string& name, const json& pools, const DraftValidator& unlimited);

json load_rules(const std::optional<fs::path>& path = std::nullopt);
// A validator over pool (dicts with preset/name/rate/br/templateId).
std::shared_ptr<DraftValidator> set_validator(const json& rules, const std::string& name, const json& pool);

// The set with that many ships a team (format.autoGrow), from the host's own
// set: more ships of the rates it has, its limits worked out for the size.
json grown_set(const json& spec, const std::string& name, long long size);
// The hulls the set's rules let a team ban; throws when there is none.
std::set<std::string> bannable_hulls(const DraftValidator& validator, const json& rules, const std::optional<std::string>& mode);
// How much of a choice a set's draft leaves after its bans (a sample of
// them): the ships two teams have in common, and the ban rounds that leave
// no legal team. Today's Line has about 0.70 and 0.21.
struct DraftStrength {
    double sameness = 0, blocked = 0;
};
DraftStrength draft_strength(const DraftValidator& validator, const json& rules, const std::string& mode);
json ban_preview(const DraftValidator& validator, const std::array<std::string, 2>& nominations,
                 const std::vector<std::string>& prior = {});

constexpr double kFreePickSeconds = 60;

using Seats = std::map<std::string, int>;  // account -> team

class RoundDraft {
public:
    RoundDraft(std::shared_ptr<const DraftValidator> validator, const json& rules, const Seats& seats,
               const std::string& seed, double now, const std::optional<std::string>& mode = std::nullopt);

    std::shared_ptr<const DraftValidator> validator;
    long long team_size;
    bool free_pick = false;  // no bans or turns: every captain picks until all have or the time is up
    // Captains of a team who pick at the same time, one for every five of its
    // ships (rounded up): a big team's picks take no longer than five turns.
    long long at_once = 1;
    double free_deadline = 0;                // free pick: the end of it
    std::map<std::string, double> pick_by;   // the captains whose turn it is -> its end
    std::set<std::string> turned;            // those who had theirs
    long long ban_rounds = 0, ban_round = 0;
    std::set<std::string> bannable;
    json seconds;
    Rng rng;
    std::array<std::vector<std::string>, 2> ban_order, pick_order;
    std::array<std::optional<std::string>, 2> banner;
    std::array<std::optional<std::string>, 2> nominations;  // nullopt pending, "" no ban possible
    std::vector<std::string> bans;
    std::array<std::vector<std::string>, 2> picks;
    std::array<bool, 2> ban_by_ai{false, false};
    bool hidden_bans = false;   // each team's ban stays hidden until both are locked
    bool captain_bans = false;  // one drawn player bans every round, not a new one each round
    bool interleaved = false;   // ban rounds between the picks instead of all before them
    std::array<std::vector<bool>, 2> pick_by_ai;
    std::map<std::string, std::pair<int, std::string>> claims;  // account -> (team, preset)
    std::optional<std::array<std::vector<std::string>, 2>> claim_order;
    std::array<std::optional<std::string>, 2> claimant;
    std::array<double, 2> claim_deadline{0, 0};
    bool fitting = false;
    std::set<std::string> ready;
    std::string phase = "bans";
    double deadline = 0;

    bool picking(std::optional<int> team) const;
    long long pick_limit() const;  // picks each team makes before the next ban round
    double seconds_left(double now, std::optional<int> team = std::nullopt, const std::string& account = "") const;
    // With hidden bans, a captain's options and checks never depend on the
    // other team's pending nomination (only the AI, on the server, sees it).
    std::vector<std::string> ban_options(int team, bool blind = true) const;
    std::string ai_ban(int team);
    void nominate(int team, const std::string& account, const std::string& hull, double now);
    std::vector<std::string> legal(int team) const;
    std::optional<std::string> picker(int team) const;  // the first of them
    std::vector<std::string> pickers(int team) const;   // whose turn it is
    // How many of the team pick before it is that captain's turn (0: it is, or will be
    // once the bans are over),
    // and when it comes at the latest. None once they picked, in a free pick,
    // or (the time) with a ban round still to come between the picks.
    std::optional<long long> picks_before(int team, const std::string& account) const;
    std::optional<double> pick_wait(int team, const std::string& account, double now) const;
    std::string ai_pick(int team);
    void pick(int team, const std::string& account, const std::string& hull, double now);
    void claim(int team, const std::string& account, const std::string& hull, double now);
    std::vector<std::string> free_hulls(int team) const;
    // Beside the team's picks: the captain of each, none for the AI's.
    // present: only those still seated there.
    std::vector<std::optional<std::string>> captains(int team, const std::optional<Seats>& present = std::nullopt) const;
    void release(const std::string& account);
    void mark_ready(const std::string& account);
    void tick(double now, const std::optional<Seats>& present = std::nullopt);
    json public_view(const std::string& account, std::optional<int> team, const std::map<std::string, std::string>& names,
                     double now) const;
    long long ban_option_builds() const { return ban_option_builds_; }  // for the tests

private:
    // public_view's banImpact and legalPicks, by what they are worked out
    // from: every client's poll asks for the same ones until a ban or pick.
    using ImpactKey = std::tuple<const DraftValidator*, std::array<std::optional<std::string>, 2>, std::vector<std::string>>;
    using LegalKey = std::tuple<const DraftValidator*, int, std::array<std::vector<std::string>, 2>, std::vector<std::string>>;
    mutable std::optional<std::pair<ImpactKey, json>> impact_;
    mutable std::map<LegalKey, std::vector<std::string>> legal_;
    // The banner's banOptions, polled every second or so while they choose
    // (a feasibility check per bannable hull): by what ban_options() reads.
    using BanKey = std::tuple<const DraftValidator*, int, std::set<std::string>, bool, std::optional<std::string>,
                              std::vector<std::string>, std::array<std::vector<std::string>, 2>>;
    mutable std::map<int, std::pair<BanKey, std::vector<std::string>>> ban_options_;
    mutable long long ban_option_builds_ = 0;
    bool ban_feasible(int team, const std::string& hull, bool blind) const;
    void settle_bans();
    DraftValidator::Picks picks_without(const std::string& account) const;  // free pick: the ship they may change
    void take_back(const std::string& account);  // free pick: their ship out of the picks
    void do_pick(int team, const std::string& hull, double now, bool ai, const std::optional<std::string>& captain);
    void do_claim(int team, const std::string& account, const std::string& hull, double now);
    void run_claims(double now, const Seats& present);
    double phase_seconds(const char* key) const;
    void open_turns(int team, double now);  // starts the clock of each captain whose turn begins
};

}  // namespace promod
