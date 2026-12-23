// Named rulesets: promod_server/ruleset.py. rulesets/<id>/ruleset.json holds
// the format, sailing and battle values; a rule file in the ruleset's folder
// replaces data/'s. rulesets/official.json (tools/ruleset.py --write) records
// each shipped ruleset's hash and values, so a server reports how it differs.
#pragma once

#include "common.h"

#include <map>

namespace promod {

extern const char* const kRuleFiles[4];  // class_rules.json, draft_rules.json, gun_families.json, nostalgia_sailing.tsv

struct Ruleset {
    std::string id, label;
    fs::path folder;
    json values;                                // "section.key" -> value
    std::map<std::string, fs::path> files;      // rule file name -> the path used
    std::map<std::string, std::string> digests; // "ruleset.json" and each rule file -> sha256
    json sets = json::object();   // battle set -> {teamCap, bansPerTeam, upgradeSlots, bookSlots, perkSlots, items}
    json items = json::object();  // item id -> effect ("*" every one) -> factor, every set
    std::string hash;
    bool modified = true;  // not a shipped ruleset, or differs from it
    std::vector<std::string> changed;

    json info() const;  // {id, label, hash, modified, changed}
};

fs::path ruleset_root();  // server_root()/rulesets
std::vector<std::string> available_rulesets(const fs::path& root, const std::optional<fs::path>& extra = std::nullopt);
std::string rule_digest(const fs::path& path);  // sha256 with CRLF folded to LF
// The ruleset from extra/<id> (the host's [paths] rulesets) or root/<id>
// (shipped), compared with root's official.json.
Ruleset load_ruleset(const std::string& id, const fs::path& root, const std::optional<fs::path>& data = std::nullopt,
                     const std::optional<fs::path>& extra = std::nullopt);

// The rule files with the ruleset's values: phase timers, engagement and each
// set's team cap and bans; each set's upgrade, book and perk slots. The items
// themselves (which books, perks, upgrades and guns) never change.
json draft_with_values(json rules, const Ruleset& ruleset);
json class_rules_with_values(json document, const Ruleset& ruleset);
// item id -> effect ("*" every one) -> factor for one battle set: the
// ruleset's "items", then the set's own over them.
using ItemScales = std::map<long long, std::map<std::string, double>>;
ItemScales item_scales(const Ruleset& ruleset, const std::string& set);

// The ruleset whose rule files the lobby reads (set once at start; empty: data/ only).
void set_ruleset_dir(const fs::path& folder);
fs::path rule_file(const std::string& name);

}  // namespace promod
