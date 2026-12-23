#pragma once

#include <algorithm>
#include <vector>

namespace naval {

// Promod engagement countdown (anti-flee). Each hull must deal or take enemy
// fire within `limit` seconds; the first countdown also waits out `grace`
// while the teams close. Once it runs out, the hull loses `damage_percent`
// of its structure every `period` seconds until it engages again. Allied
// hits and the penalty itself never reset it. Times are elapsed battle
// seconds, excluding the pre-battle wait.
struct PromodEngagement {
    float limit = 180.0f;
    float grace = 300.0f;
    float damage_percent = 2.0f;
    float period = 10.0f;
    std::vector<float> last;          // last engagement; negative before any
    std::vector<float> next_penalty;  // when the next penalty tick is due
    std::vector<int> warned;          // last warning threshold sent (seconds)

    static constexpr int kWarnings[] = {60, 30, 10, 0};

    void reset(std::size_t ships) {
        last.assign(ships, -1.0f);
        next_penalty.assign(ships, -1.0f);
        warned.assign(ships, 1 << 30);
    }

    bool enabled() const { return limit > 0.0f; }

    float deadline(std::size_t ship) const {
        const float since = ship < last.size() ? last[ship] : -1.0f;
        return std::max(since >= 0.0f ? since + limit : limit, grace);
    }

    float seconds_left(std::size_t ship, float elapsed) const {
        return std::max(0.0f, deadline(ship) - elapsed);
    }

    void engaged(std::size_t ship, float elapsed) {
        if (ship >= last.size()) return;
        last[ship] = std::max(last[ship], elapsed);
        next_penalty[ship] = -1.0f;
        warned[ship] = 1 << 30;
    }

    // The warning threshold just crossed (60, 30, 10 or 0), or -1.
    int warning(std::size_t ship, float elapsed) {
        if (!enabled() || ship >= warned.size()) return -1;
        const float left = deadline(ship) - elapsed;
        // The lowest threshold reached; passing several at once sends only it.
        int crossed = -1;
        for (const int threshold : kWarnings) {
            if (left <= static_cast<float>(threshold)) crossed = threshold;
        }
        if (crossed < 0 || crossed >= warned[ship]) return -1;
        warned[ship] = crossed;
        return crossed;
    }

    // Fraction of base structure to remove now (0 when no tick is due).
    float penalty(std::size_t ship, float elapsed) {
        if (!enabled() || ship >= next_penalty.size() || elapsed < deadline(ship)) return 0.0f;
        if (next_penalty[ship] < 0.0f) next_penalty[ship] = deadline(ship);
        if (elapsed < next_penalty[ship]) return 0.0f;
        next_penalty[ship] += period;
        return damage_percent / 100.0f;
    }
};

}  // namespace naval
