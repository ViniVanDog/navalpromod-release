// 2/2/1 draft feasibility (draft.py) and the round's bans, picks and claims
// (drafting.py). validate_team (fittings checked against a picked team) is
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
    std::vector<std::vector<std::string>> witnesses;
};

class Bits {
public:
    explicit Bits(std::size_t size = 0, bool on = false);
    void set(std::size_t index) { words_[index / 64] |= 1ULL << (index % 64); }
    Bits& operator&=(const Bits& other);
    Bits& and_not(const Bits& other);
    bool any() const;
    long long count() const;  // bits set
    bool intersects(const Bits& other) const;
    long long lowest() const;  // -1 when empty
private:
    std::vector<std::uint64_t> words_;
    std::size_t size_ = 0;
};

class DraftValidator {
public:
    using Picks = std::array<std::vector<std::string>, 2>;
    DraftValidator(const json& profile, const std::string& mode = "at-or-below");

    std::string mode;
    Br cap;
    long long floor = 0;  // micros: the least a team may total (cap - brSpread; the cap itself when exact)
    std::vector<std::pair<std::string, long long>> quotas;  // rate -> count, by rate
    std::map<std::string, json> ships;                      // preset -> ship
    std::vector<std::vector<std::string>> lineups;

    DraftResult completion(const Picks& picks = {}, const std::vector<std::string>& bans = {}) const;
    std::vector<std::string> legal_picks(int team, const Picks& picks = {}, const std::vector<std::string>& bans = {}) const;
    DraftResult validate_bans(const std::vector<std::string>& nominations, const Picks& picks = {}) const;
    long long team_size() const;
    // How many lineups none of these hulls is in (unknown ids are in none).
    long long lineups_without(const std::vector<std::string>& hulls) const;

private:
    std::map<std::string, Bits> containing_;
    Bits remaining(const std::vector<std::string>& picks, const std::vector<std::string>& bans) const;
    std::array<Bits, 2> state(const Picks& picks, const std::vector<std::string>& bans) const;
    void check_ids(const std::vector<std::string>& ids) const;
};

// Whether the rules leave a hull out of this set's draft: of every set
// (excludedPresets) or of this one (the set's own excludedPresets).
bool excluded_preset(const json& rules, const std::string& set, const std::string& preset);

json load_rules(const std::optional<fs::path>& path = std::nullopt);
// A validator over pool (dicts with preset/name/rate/br/templateId).
std::shared_ptr<DraftValidator> set_validator(const json& rules, const std::string& name, const json& pool);
json ban_preview(const DraftValidator& validator, const std::array<std::string, 2>& nominations,
                 const std::vector<std::string>& prior = {});

using Seats = std::map<std::string, int>;  // account -> team

class RoundDraft {
public:
    RoundDraft(std::shared_ptr<const DraftValidator> validator, const json& rules, const Seats& seats,
               const std::string& seed, double now, const std::optional<std::string>& mode = std::nullopt);

    std::shared_ptr<const DraftValidator> validator;
    long long team_size;
    std::array<double, 2> pick_deadline{0, 0};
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
    double seconds_left(double now, std::optional<int> team = std::nullopt) const;
    // With hidden bans, a captain's options and checks never depend on the
    // other team's pending nomination (only the AI, on the server, sees it).
    std::vector<std::string> ban_options(int team, bool blind = true) const;
    std::string ai_ban(int team);
    void nominate(int team, const std::string& account, const std::string& hull, double now);
    std::vector<std::string> legal(int team) const;
    std::optional<std::string> picker(int team) const;
    std::string ai_pick(int team);
    void pick(int team, const std::string& account, const std::string& hull, double now);
    void claim(int team, const std::string& account, const std::string& hull, double now);
    std::vector<std::string> free_hulls(int team) const;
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
    mutable std::map<int, std::pair<LegalKey, std::vector<std::string>>> legal_;
    // The banner's banOptions, polled every second or so while they choose
    // (a feasibility check per bannable hull): by what ban_options() reads.
    using BanKey = std::tuple<const DraftValidator*, int, std::set<std::string>, bool, std::optional<std::string>,
                              std::vector<std::string>, std::array<std::vector<std::string>, 2>>;
    mutable std::map<int, std::pair<BanKey, std::vector<std::string>>> ban_options_;
    mutable long long ban_option_builds_ = 0;
    bool ban_feasible(int team, const std::string& hull, bool blind) const;
    void settle_bans();
    void do_pick(int team, const std::string& hull, double now, bool ai, const std::optional<std::string>& captain);
    void do_claim(int team, const std::string& account, const std::string& hull, double now);
    void run_claims(double now, const Seats& present);
    double phase_seconds(const char* key) const;
};

}  // namespace promod
