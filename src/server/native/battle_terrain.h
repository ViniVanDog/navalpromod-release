// Land and shallows in a battle drawn over the open world (an _OWI_ scene).
//
// The client draws the open-world height map around the battle's centre
// (PlayerState.OpenWorldCenterX/Z): a battle point (x, z) is the open-world
// point centre + (x, z), in open-world units.
// The roster's "#terrain x z" line gives the centre; the listener reads only
// a window of the map around it (server/common/height_map.h).
//
// Grounding is the retired ServerShipController.CheckLandCollision
// (NOSTALGIA): five rays from the hull centre against the terrain, aimed down
// at -HullHeight/HullLength: two to the forward diagonals and one ahead,
// HullLength/1.5 long, two abeam at 0.7 of that. A hit cancels the forward
// impulse while the hull has way ahead (l = actualVelocity x mass), so sails
// aback still drive it astern, and adds r = input x maxTurningSpeed x 0.3 to
// the rudder's turn whatever the hull's way. That impulse was the whole
// velocity each frame, so the hull stopped where the feeler touched; here
// its way ahead is set to 0. A step whose hull centre would be on drawn land
// does not move either, as the rigidbody stopped on the terrain mesh.
#pragma once

#include "common/height_map.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace naval {

struct BattleTerrain {
    bool active = false;
    double centre_x = 0.0;    // open-world point under battle (0, 0)
    double centre_z = 0.0;
    double units_per_pixel = 1.0;
    height_map::AlphaWindow window;
    // The largest alpha in each kBlock x kBlock square of the window, so a
    // hull in open deep water can skip its feelers (deep_around).
    static constexpr int kBlock = 8;
    std::vector<std::uint8_t> block_max;
    int block_columns = 0;

    // Reads the map around the centre, `reach` battle units each way.
    bool load(const std::string& path, double upp, double x, double z, double reach, std::string& error) {
        active = false;
        if (!(upp > 0.0)) {
            error = "terrain needs --units-per-pixel";
            return false;
        }
        height_map::AlphaWindow probe;
        // The map size is needed to place the window; a 1x1 read gives it cheaply.
        if (!height_map::read_alpha_window(path, 0, 0, 1, 1, probe, error)) {
            return false;
        }
        const int pixels = static_cast<int>(std::ceil(reach / upp)) + 2;
        const int column = static_cast<int>(probe.map_width / 2.0 + x / upp + 0.5);
        const int row = static_cast<int>(probe.map_height / 2.0 - z / upp + 0.5) - 1;
        if (!height_map::read_alpha_window(path, column - pixels, row - pixels, 2 * pixels + 1, 2 * pixels + 1,
                                           window, error)) {
            return false;
        }
        centre_x = x;
        centre_z = z;
        units_per_pixel = upp;
        index_blocks();
        active = true;
        return true;
    }

    // Fills block_max from the window (load() does; a window set by hand
    // calls it, or deep_around answers false).
    void index_blocks() {
        block_columns = (window.width + kBlock - 1) / kBlock;
        const int block_rows = (window.height + kBlock - 1) / kBlock;
        block_max.assign(static_cast<std::size_t>(block_columns) * block_rows, 0);
        for (int row = 0; row < window.height; ++row) {
            for (int column = 0; column < window.width; ++column) {
                auto& top = block_max[static_cast<std::size_t>(row / kBlock) * block_columns + column / kBlock];
                top = std::max(top, window.alpha[static_cast<std::size_t>(row) * window.width + column]);
            }
        }
    }

    // Whether every texel height() can sample within `radius` of (x, z) is
    // alpha 0 (texels outside the window read 0, as in at()).
    bool deep_around(double local_x, double local_z, double radius) const {
        if (!active) return true;
        if (block_max.empty()) return false;
        const double fx = window.map_width / 2.0 + (centre_x + local_x) / units_per_pixel - 0.5;
        const double fy = window.map_height / 2.0 - (centre_z + local_z) / units_per_pixel - 0.5;
        const double pixels = radius / units_per_pixel;
        const int x0 = std::max(static_cast<int>(std::floor(fx - pixels)) - window.left, 0);
        const int x1 = std::min(static_cast<int>(std::floor(fx + pixels)) + 1 - window.left, window.width - 1);
        const int y0 = std::max(static_cast<int>(std::floor(fy - pixels)) - window.top, 0);
        const int y1 = std::min(static_cast<int>(std::floor(fy + pixels)) + 1 - window.top, window.height - 1);
        for (int by = y0 / kBlock; x0 <= x1 && by <= y1 / kBlock; ++by) {
            for (int bx = x0 / kBlock; bx <= x1 / kBlock; ++bx) {
                if (block_max[static_cast<std::size_t>(by) * block_columns + bx] != 0) return false;
            }
        }
        return true;
    }

    // The map column and row alpha() reads at a battle point: the column
    // depends on x alone, the row on z alone.
    int column_of(double local_x) const {
        const double x = centre_x + local_x;
        return static_cast<int>(window.map_width / 2.0 + x / units_per_pixel + 0.5);
    }
    int row_of(double local_z) const {
        const double z = centre_z + local_z;
        return static_cast<int>(window.map_height / 2.0 - z / units_per_pixel + 0.5) - 1;
    }

    // The client's nearest-pixel level (OpenWorldCollision.TraceHeightmap).
    int alpha(double local_x, double local_z) const {
        if (!active) return 0;
        return window.at(column_of(local_x), row_of(local_z));
    }

    // Whether alpha() reads kLandAlpha or more at any of the points
    // (x + i step, z + j step), -cells <= i, j <= cells. Each point's column
    // comes from x + i step and its row from z + j step, so the grid is
    // (2 cells + 1) columns by as many rows; only the pixels in blocks whose
    // block_max reaches land are read (a bot's shore check read every pixel
    // in a square some 450 m across). The same answer as reading all.
    bool land_in_square(double x, double z, double step, int cells) const {
        if (!active || cells < 0) return false;
        const std::size_t count = static_cast<std::size_t>(cells) * 2 + 1;
        std::vector<int> columns(count), rows(count);
        for (int i = -cells; i <= cells; ++i) {
            columns[static_cast<std::size_t>(i + cells)] = column_of(x + i * step);
            rows[static_cast<std::size_t>(i + cells)] = row_of(z + i * step);
        }
        const auto land_at = [&](int column, int row) { return window.at(column, row) >= height_map::kLandAlpha; };
        if (block_max.empty()) {
            for (const int row : rows)
                for (const int column : columns)
                    if (land_at(column, row)) return true;
            return false;
        }
        // Runs of points in one block (columns and rows only grow with i):
        // block index, first point, one past the last. Points off the
        // window read 0, never land.
        struct Run { int block, first, last; };
        const auto runs = [](const std::vector<int>& cells_at, int origin, int size) {
            std::vector<Run> found;
            for (int i = 0; i < static_cast<int>(cells_at.size()); ++i) {
                const int offset = cells_at[static_cast<std::size_t>(i)] - origin;
                if (offset < 0 || offset >= size) continue;
                const int block = offset / kBlock;
                if (!found.empty() && found.back().block == block && found.back().last == i) {
                    ++found.back().last;
                } else {
                    found.push_back({block, i, i + 1});
                }
            }
            return found;
        };
        const std::vector<Run> column_runs = runs(columns, window.left, window.width);
        const std::vector<Run> row_runs = runs(rows, window.top, window.height);
        for (const Run& row_run : row_runs) {
            for (const Run& column_run : column_runs) {
                const auto top = block_max[static_cast<std::size_t>(row_run.block) * block_columns + column_run.block];
                if (top < height_map::kLandAlpha) continue;
                for (int j = row_run.first; j < row_run.last; ++j)
                    for (int i = column_run.first; i < column_run.last; ++i)
                        if (land_at(columns[static_cast<std::size_t>(i)], rows[static_cast<std::size_t>(j)])) return true;
            }
        }
        return false;
    }

    bool land(double local_x, double local_z) const { return alpha(local_x, local_z) >= height_map::kLandAlpha; }

    // The drawn terrain height: alpha interpolated between texel centres.
    // The client draws texel `column` over [column, column + 1) of
    // width/2 + x/upp and PNG row `row` over [row, row + 1) of
    // height/2 - z/upp: the decorator puts each texel's props half a pixel in
    // from OpenWorldCollision.ImageToWorldX/Z. That is half a pixel off the nearest-pixel rule in alpha().
    double height(double local_x, double local_z) const {
        if (!active) return height_map::drawn_height(0.0);
        return height_map::drawn_height(level(local_x, local_z));
    }

    // The interpolated alpha that height() draws.
    double level(double local_x, double local_z) const {
        if (!active) return 0.0;
        const double fx = window.map_width / 2.0 + (centre_x + local_x) / units_per_pixel - 0.5;
        const double fy = window.map_height / 2.0 - (centre_z + local_z) / units_per_pixel - 0.5;
        const int x0 = static_cast<int>(std::floor(fx));
        const int y0 = static_cast<int>(std::floor(fy));
        const double tx = fx - x0;
        const double ty = fy - y0;
        const double top = window.at(x0, y0) * (1.0 - tx) + window.at(x0 + 1, y0) * tx;
        const double bottom = window.at(x0, y0 + 1) * (1.0 - tx) + window.at(x0 + 1, y0 + 1) * tx;
        return top * (1.0 - ty) + bottom * ty;
    }
};

// ServerShipController.CheckLandCollision for a hull at (x, z) with Unity yaw
// `heading_deg` (0 faces +z, clockwise). The rays start at the waterline.
inline bool feelers_touch(const BattleTerrain& terrain, double x, double z, double heading_deg,
                          double hull_length, double hull_height) {
    if (!terrain.active || !(hull_length > 0.0)) return false;
    constexpr double kPi = 3.14159265358979323846;
    const double heading = heading_deg * kPi / 180.0;
    const double forward_x = std::sin(heading), forward_z = std::cos(heading);
    const double right_x = std::cos(heading), right_z = -std::sin(heading);
    const double drop = -std::max(hull_height, 0.0) / hull_length;   // y per unit of ship-space x/z
    // A ray samples no farther than hull_length / 1.5 across the map and no
    // lower than -hull_height / 1.5: over deep water drawn lower than that
    // none can touch, and the samples below would all say so.
    const double reach = hull_length / 1.5;
    static const double deep = height_map::drawn_height(0.0);
    if (deep < -std::max(hull_height, 0.0) / 1.5 && terrain.deep_around(x, z, reach)) return false;
    struct Ray { double across, ahead, reach; };
    const std::array<Ray, 5> rays{{
        {1.0, 1.0, 1.0}, {-1.0, 1.0, 1.0}, {1.0, 0.0, 0.7}, {-1.0, 0.0, 0.7}, {0.0, 1.0, 1.0},
    }};
    constexpr int kSamples = 8;
    for (const Ray& ray : rays) {
        const double flat = std::hypot(ray.across, ray.ahead);
        const double length = std::sqrt(flat * flat + drop * drop);
        const double distance = hull_length / 1.5 * ray.reach;   // along the ray
        for (int sample = 1; sample <= kSamples; ++sample) {
            const double t = distance * sample / kSamples / length;   // in direction units
            const double px = x + (right_x * ray.across + forward_x * ray.ahead) * t;
            const double pz = z + (right_z * ray.across + forward_z * ray.ahead) * t;
            // Deep texels all round draw the same floor: no curve to work out.
            const double level = terrain.level(px, pz);
            if ((level <= 0.0 ? deep : height_map::drawn_height(level)) >= drop * t) {
                return true;
            }
        }
    }
    return false;
}

// CheckLandCollision's r for one step of a grounded hull: the helm input
// (-1 port .. 1 starboard) times 30 % of the hull's turning speed, on top of
// the rudder's own turn (which follows the hull's way and fades as it stops).
inline float grounded_heading(float heading_deg, float helm, float turning_speed_deg, float dt) {
    constexpr float kGroundedTurnShare = 0.3f;
    const float turned = heading_deg + std::clamp(helm, -1.0f, 1.0f) * turning_speed_deg * kGroundedTurnShare * dt;
    const float wrapped = std::fmod(turned, 360.0f);
    return wrapped < 0.0f ? wrapped + 360.0f : wrapped;
}

// Where a hull centre may not go: drawn land above the water.
inline bool hull_blocked(const BattleTerrain& terrain, double x, double z) {
    return terrain.active && terrain.height(x, z) >= 0.0;
}

}  // namespace naval
