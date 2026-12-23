// NOSTALGIA sailing as a table of numbers (data/nostalgia_sailing.tsv).
//
// --sailing-model nostalgia overlays the retired client's navigation on each
// hull: its ShipStats, its masts' sail curves and thresholds, its yard and
// spanker turn speeds, a few global curves, and a same-rate donor for hulls
// the retired client lacks. Those values come from the retired client's
// Database and ship catalog. This table holds only those values, so a host
// needs neither; it is written by `promod-battle --write-nostalgia-table`
// from the retired data, and read back exactly (floats as %.9g).
#pragma once

#include <map>
#include <string>
#include <vector>

#include "design_data.h"
#include "ship_motion.h"

namespace naval {

struct RetiredHull {
    std::string visual_name;
    ShipStats motion;
    float rhea_turn_speed = 0.0f;
    float spanker_turn_speed = 0.0f;
    bool has_model = false;          // its ship catalog entry loaded
    std::vector<SailMast> masts;     // when has_model
};

struct NostalgiaTable {
    std::map<std::string, RetiredHull> hulls;      // retired preset -> values
    std::map<std::string, std::string> donors;     // live preset -> retired preset
    AttributeMap globals;                          // the retired GlobalVariables the sailing reads
};

// The global names nostalgia_sailing_tuning reads.
const std::vector<std::string>& nostalgia_global_names();

// From the retired Database and ship catalog (directory with donors.tsv).
bool build_nostalgia_table(const std::string& database_dir, const std::string& ship_dir,
                           NostalgiaTable& table, std::string& error);

bool write_nostalgia_table(const std::string& path, const NostalgiaTable& table, std::string& error);
bool read_nostalgia_table(const std::string& path, NostalgiaTable& table, std::string& error);

// Every value a hull's sailing reads, as text: equal text, equal sailing.
std::string describe_navigation(const ShipStats& motion, const std::vector<SailMast>& masts,
                                float rhea_turn_speed, float spanker_turn_speed);

}  // namespace naval
