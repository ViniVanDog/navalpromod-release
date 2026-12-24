// The Promod cut (leaders.py) and modules, books and perks by class
// (class_rules.py). Modifier sums are exact like Python's Decimal: values in
// billionths (the game's modifiers have at most five decimals).
#pragma once

#include "upgrades.h"

#include <functional>
#include <map>
#include <mutex>
#include <set>

namespace promod {

// One dimension of an item's advantage: (slot, attribute, unit) or, for an
// effect whose direction depends on use, (slot, attribute, unit, most|least).
struct EffectKey {
    std::string slot, attribute, unit, extreme;  // extreme "" for plain effects
    bool operator<(const EffectKey& o) const {
        return std::tie(slot, attribute, unit, extreme) < std::tie(o.slot, o.attribute, o.unit, o.extreme);
    }
    bool operator==(const EffectKey& o) const {
        return std::tie(slot, attribute, unit, extreme) == std::tie(o.slot, o.attribute, o.unit, o.extreme);
    }
};
using EffectVector = std::map<EffectKey, long long>;  // billionths, signed: positive = better

struct Vectors {
    std::map<long long, EffectVector> vectors;                  // by item id
    std::map<long long, std::vector<std::string>> held;         // items kept for review, with reasons
};
Vectors effect_vectors(const std::vector<long long>& ids, const Modifiers& modifiers);
bool inert_attribute(const std::string& attribute);

struct LeadersResult {
    std::vector<long long> keep;
    std::map<long long, std::vector<EffectKey>> wins;
    std::map<long long, std::vector<std::string>> held;
};
LeadersResult leaders(const std::vector<long long>& ids, const Modifiers& modifiers);
std::vector<long long> undominated(const std::vector<long long>& ids, const Modifiers& modifiers,
                                   const std::map<long long, long long>& cost, long long budget);

class ClassRules;

// The resolved rules of one class in one set.
struct ClassPolicy {
    std::string name;
    json rule;
    std::string key;  // name and rule as text, for the caches keyed on a policy ("" built by hand)
    const ClassRules* rules = nullptr;
    std::optional<std::set<long long>> perks_kept;

    std::pair<long long, long long> caps() const;
    long long perk_points() const;
    long long max_perks() const;
    std::optional<long long> perk_level() const;
    std::string rejection(const std::string& kind, long long item_id) const;
    std::string class_rejection(const std::string& kind, long long item_id) const;  // by Promod's rules alone
    // A rejection's words as the client's text (empty id for others).
    static ClientText rejection_text(const std::string& why);
    bool allows(const std::string& kind, long long item_id) const { return rejection(kind, item_id).empty(); }
    // Turned off by the host. Off after the cuts: what it outclassed stays out too.
    bool off(const std::string& kind, long long item_id) const;
    std::vector<const Template*> narrow(const std::string& kind, const std::vector<const Template*>& items) const;
    // perks: the JSON list a player sent.
    std::optional<std::string> perk_conflict(const Economy& economy, const json& perks) const;
};

const char* place(const std::vector<long long>& rates, long long rate);  // largest|middle|smallest, or nullptr

class ClassRules {
public:
    ClassRules(std::shared_ptr<const Economy> economy, const std::optional<json>& document = std::nullopt,
               const std::optional<fs::path>& modules = std::nullopt);

    const std::set<std::string>& effects(long long item_id) const;
    json rule(const std::optional<std::string>& mode, const std::string& name) const;
    // One per set and class, made once (document is not changed after the
    // constructor): every equipment request asks for it several times.
    std::shared_ptr<const ClassPolicy> policy(const std::optional<std::string>& mode, const std::string& name) const;
    const std::set<long long>& cut(const std::vector<long long>& sorted_ids) const;

    std::shared_ptr<const Economy> economy;
    json document;
    Modifiers modifiers;

private:
    void check() const;
    mutable std::map<long long, std::set<std::string>> effects_;
    mutable std::map<std::vector<long long>, std::set<long long>> cuts_;
    mutable std::map<std::string, std::set<long long>> perk_cuts_;
    mutable std::mutex policies_lock_;
    mutable std::map<std::pair<std::optional<std::string>, std::string>, std::shared_ptr<const ClassPolicy>> policies_;
    std::shared_ptr<const ClassPolicy> make_policy(const std::optional<std::string>& mode, const std::string& name) const;
};

}  // namespace promod
