// The client's economy design (extracted/economy/): game/economy.py, with
// game/sized_upgrades.py, game/elite_cannons.py and game/nostalgia_items.py
// applied at load as in Python. Only what the lobby uses is ported (the
// open world's warehouse, outpost and gun-craft accessors are not).
#pragma once

#include "common.h"

#include <map>
#include <mutex>
#include <unordered_map>

namespace promod {

struct Template {
    long long id = 0;
    std::string template_class;  // e.g. ShipTemplate
    std::string item_type;       // the client item class
    std::string name;
    long long max_stack = 1;
    long long base_price = -1;
    double weight = 0;
    json raw;

    bool is_ship() const { return template_class == "ShipTemplate"; }
    long long field(const char* key, long long fallback = 0) const;
    long long first_persistent_module_slot() const;
    long long first_upgrade_module_slot() const;
    long long first_officer_slot() const;
    long long first_deck_slot() const;
    struct CannonSlot {
        long long guns;
        json limits;
        bool mortar;
    };
    // (guns, limits, is_mortar) of a physical cannon slot, in
    // ShipHelpers.GetDeckItems order; nullopt when slot is not a mount.
    std::optional<CannonSlot> cannon_slot(long long slot) const;
};

struct SizedFamily {
    std::string name;
    long long kept;
    std::array<long long, 2> removed;  // S, L
};
// "Name - S" -> "Name" (whitespace collapsed); nullopt without a size suffix.
std::optional<std::pair<std::string, char>> sized_name(const std::string& name);

class Economy {
public:
    // Loads root (default: game("extracted/economy")).
    static std::shared_ptr<Economy> load(const std::optional<fs::path>& root = std::nullopt);

    // Templates in the order of item_templates.json (Python dict order).
    const std::vector<Template>& templates() const { return list_; }
    bool has(long long id) const { return index_.count(id) != 0; }
    const Template& at(long long id) const;
    Template& at(long long id);

    json design;
    json ranks;  // ranks.json "Ranks"
    std::map<long long, long long> sized_upgrade_aliases;  // removed S/L id -> kept
    std::map<long long, long long> elite_cannon_aliases;   // removed Elite id -> kept
    std::map<long long, std::string> restored_ids;         // restored NOSTALGIA id -> name
    std::map<long long, long long> admiralty_recipes;      // recipe id -> item

    const json& value(const std::string& key, const json& fallback = nullptr) const;
    long long officer_max_slots() const;
    std::vector<long long> officer_rank_xp() const;
    // (level based, perk template ids) per group of design.json, read once
    // (design is not changed after the groups are first asked for).
    using PerkGroups = std::vector<std::pair<bool, std::vector<long long>>>;
    const PerkGroups& officer_perk_groups() const;
    long long officer_perk_points_spent(const std::vector<long long>& perks) const;

    void add(Template template_);  // for tests

private:
    std::vector<Template> list_;
    std::unordered_map<long long, std::size_t> index_;
    mutable std::mutex perk_groups_lock_;
    mutable std::unique_ptr<const PerkGroups> perk_groups_;
};

// Applied by Economy::load; public for tests.
std::vector<SizedFamily> sized_families(const Economy& economy);
void install_sized_upgrades(Economy& economy);
void install_elite_cannons(Economy& economy);
void install_nostalgia_items(Economy& economy, const fs::path& root);

}  // namespace promod
