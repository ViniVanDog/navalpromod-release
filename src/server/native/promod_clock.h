#pragma once

#include <algorithm>
#include <cmath>
#include <set>

namespace naval {

// Times are elapsed battle seconds, excluding the pre-battle wait. Ownership
// changes do not change a hull's roster slot and cannot award another bonus.
struct PromodClock {
    float deadline = 900.0f;
    float last_sink = 0.0f;
    float last_extension = 0.0f;
    std::set<int> sunk_slots;

    void reset(float initial_seconds) {
        deadline = initial_seconds;
        last_sink = last_extension = 0.0f;
        sunk_slots.clear();
    }

    float remaining(float elapsed) const {
        return std::max(0.0f, deadline - std::max(0.0f, elapsed));
    }

    float sink(int slot, float elapsed) {
        // An event at/after expiry cannot revive a round. Two losses in the
        // same simulation tick share a single elapsed interval.
        if (elapsed < last_sink || elapsed >= deadline || slot < 0 ||
            !sunk_slots.insert(slot).second) return 0.0f;
        const float extension = (elapsed - last_sink) * 0.5f;
        if (extension > 0.0f) last_extension = extension;
        last_sink = elapsed;
        deadline += extension;
        return extension;
    }
};

// A ship's damage dealt as the lobby's scoreboard counts it: to a tenth.
inline float promod_shown_damage(float damage) {
    return std::round(damage * 10.0f) / 10.0f;
}

// The winner when the clock runs out: the side that lost fewer hulls (sunk or
// struck); equal losses, the side that dealt more damage to enemy ships (hull,
// sails and masts, not crew), compared in whole points as the scoreboard shows
// the team totals, so a tie on the scoreboard is a draw. A round with no hull
// lost is a draw. -1 = draw.
inline int promod_expiry_winner(const int lost[2], const float damage[2]) {
    if (lost[0] == 0 && lost[1] == 0) return -1;
    if (lost[0] != lost[1]) return lost[0] < lost[1] ? 0 : 1;
    const long shown[2] = {std::lround(damage[0]), std::lround(damage[1])};
    if (shown[0] != shown[1]) return shown[0] > shown[1] ? 0 : 1;
    return -1;
}

}  // namespace naval
