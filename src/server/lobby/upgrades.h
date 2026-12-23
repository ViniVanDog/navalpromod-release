// Permanent modules, books and officer perks a hull can mount (game/upgrades.py),
// and the warship hulls the draft can offer (game/hulls.py).
#pragma once

#include "economy.h"

#include <set>

namespace promod {

struct ModifierRow {
    std::string slot, attribute;
    double absolute, percentage;
};
// extracted/items/modules.txt: item id -> modifier rows (std::map: id order;
// Python's dict keeps file order, which no caller depends on).
using Modifiers = std::map<long long, std::vector<ModifierRow>>;
Modifiers read_modifiers(const std::optional<fs::path>& path = std::nullopt);

// ("modules", n), ("books", n), optionally capped.
std::vector<std::pair<std::string, long long>> upgrade_counts(const Template& ship,
                                                              const std::optional<std::pair<long long, long long>>& caps = std::nullopt);
bool can_mount(const Template& ship, const Template& module);
// Templates of ModuleType kind (1 modules, 0 books) for slot index of ship,
// in template order; any_size skips the hull's rate limits.
std::vector<const Template*> upgrade_choices(const Economy& economy, const std::set<long long>& battle_ids,
                                             const Template& ship, long long kind, long long index,
                                             bool any_size = false);
std::optional<std::string> upgrade_conflict(const Economy& economy, const std::string& kind,
                                            const std::vector<long long>& ids);
long long full_perk_budget(const Economy& economy);
std::optional<std::string> perk_conflict(const Economy& economy, const std::vector<long long>& perks, long long budget);

struct Hull {
    long long template_id;
    std::string name, preset;
    long long rate;
    double battle_rating;
    std::string policy;  // candidate, dlc, blocked, starter-only, tutorial-only, manual-review, projection-only
    bool battle_spawnable;
    bool trader;
};
// In template order (Python dict order).
std::vector<Hull> load_hulls(const Economy& economy, const std::optional<fs::path>& database = std::nullopt,
                             const std::optional<fs::path>& ship_data = std::nullopt);

// drafting.complete_preset: the preset and every design it names exist.
bool complete_preset(const std::string& preset, const std::optional<fs::path>& database = std::nullopt);

}  // namespace promod
