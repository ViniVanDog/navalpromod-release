// One wind for the open world and every battle.
//
// The frozen client's WindController.ChangingByRule is the vanilla schedule
// (Assembly-CSharp, NavalAction.Common.Battle.Environment.WindController):
// hold for 1,100 s, then veer 95–180° over 300 s, and a ±7° flutter that
// moves for 5 s and holds for 60 s. The original open world did not run that
// rule on the client. It snapped WindController to ID_WORLD_STATUS. Battle
// clients ease EnvironmentContent.Wind toward the value we send. Both
// processes evaluate this function from the host clock, so a battle starts
// in the same wind the captain was just sailing.
//
// Heading 0 is +z (north). The wind blows toward the heading, which is the
// client's Euler(0, degrees, 0) forward. The epoch wind is due east.

#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace naval::wind {

constexpr double kIdleSeconds = 1100.0;
constexpr double kShiftSeconds = 300.0;
constexpr double kCycleSeconds = kIdleSeconds + kShiftSeconds;
constexpr double kShiftMinDegrees = 95.0;
constexpr double kShiftMaxDegrees = 180.0;
constexpr double kFlutterIdleSeconds = 60.0;
constexpr double kFlutterMoveSeconds = 5.0;
constexpr double kFlutterCycleSeconds = kFlutterIdleSeconds + kFlutterMoveSeconds;
constexpr double kFlutterDegrees = 7.0;
constexpr double kEpochDegrees = 90.0;
// Not vanilla. On the Brazil map, land lies due west of the ports on average
// (bearing 271° over every port's leave point; most capitanias 224–296°). A
// held wind that blows toward the coast would leave everyone running onto it
// downwind or beating off it for 18 minutes. A veer may still pass through
// this arc during a shift, but it never ends inside it, so the wind never
// holds there. The 220° left over leaves room for a 95–180° veer from any hold.
constexpr double kInlandDegrees = 270.0;
constexpr double kInlandHalfDegrees = 70.0;

inline double unix_seconds() {
    return std::chrono::duration<double>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

inline double wrap360(double degrees) {
    degrees = std::fmod(degrees, 360.0);
    if (degrees < 0.0) {
        degrees += 360.0;
    }
    return degrees;
}

inline std::uint32_t mix(std::uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

inline double unit_interval(std::uint32_t seed) {
    return static_cast<double>(mix(seed) >> 8) * (1.0 / 16777216.0);
}

// The signed veer applied across one 300 s shift. Cycle 0 veers first.
inline double shift_degrees(std::uint32_t cycle) {
    const double span = kShiftMinDegrees
        + unit_interval(cycle + 1u) * (kShiftMaxDegrees - kShiftMinDegrees);
    const double sign = (mix(cycle + 0x9e3779b9u) & 1u) != 0u ? 1.0 : -1.0;
    return sign * span;
}

inline double flutter_degrees(double unix_time) {
    if (unix_time < 0.0) {
        unix_time = 0.0;
    }
    const auto cycle = static_cast<std::uint64_t>(unix_time / kFlutterCycleSeconds);
    const double phase = std::fmod(unix_time, kFlutterCycleSeconds);
    const double target = (cycle % 2u) == 0u ? kFlutterDegrees : -kFlutterDegrees;
    // The client's extra rule begins a move at once, then holds, then reverses.
    if (phase < kFlutterMoveSeconds) {
        return -target + (target - (-target)) * (phase / kFlutterMoveSeconds);
    }
    return target;
}

inline bool blows_inland(double degrees) {
    return std::abs(std::remainder(degrees - kInlandDegrees, 360.0)) < kInlandHalfDegrees;
}

// The veer actually applied from `base`: the vanilla roll, else the same span
// the other way, else the first span from 95° (rolled sign first) whose hold
// does not blow inland. One always exists while the inland arc is under 170°.
inline double steered_shift_degrees(std::uint32_t cycle, double base) {
    const double rolled = shift_degrees(cycle);
    if (!blows_inland(base + rolled)) {
        return rolled;
    }
    if (!blows_inland(base - rolled)) {
        return -rolled;
    }
    const double sign = rolled >= 0.0 ? 1.0 : -1.0;
    for (double span = kShiftMinDegrees; span <= kShiftMaxDegrees; span += 1.0) {
        if (!blows_inland(base + sign * span)) {
            return sign * span;
        }
        if (!blows_inland(base - sign * span)) {
            return -sign * span;
        }
    }
    return rolled;
}

// Base heading at the start of `cycle`, wrapped to [0, 360). The first call
// walks from 1970; later calls only add the shifts since the last one. Every
// kCheckpointCycles cycles walked the heading is kept, so a call for an
// earlier cycle walks on from the checkpoint at or below it instead of from
// 1970 again (the same steps from the same value: the same result).
constexpr std::uint32_t kCheckpointCycles = 1024;

inline double base_degrees(std::uint32_t cycle) {
    struct Cache {
        std::uint32_t cycle = 0;
        double degrees = kEpochDegrees;
        std::vector<double> checkpoints{kEpochDegrees};  // [k]: the base at cycle k * kCheckpointCycles
    };
    static Cache cache;
    if (cycle < cache.cycle) {
        // Every checkpoint up to the furthest cycle walked is kept.
        const std::uint32_t checkpoint = cycle / kCheckpointCycles;
        cache.cycle = checkpoint * kCheckpointCycles;
        cache.degrees = cache.checkpoints[checkpoint];
    }
    while (cache.cycle < cycle) {
        cache.degrees = wrap360(cache.degrees + steered_shift_degrees(cache.cycle, cache.degrees));
        cache.cycle += 1;
        if (cache.cycle % kCheckpointCycles == 0 && cache.cycle / kCheckpointCycles == cache.checkpoints.size()) {
            cache.checkpoints.push_back(cache.degrees);
        }
    }
    return cache.degrees;
}

inline int battle_degrees_of(double degrees) {
    const double wrapped = wrap360(degrees);
    int rounded = static_cast<int>(std::floor(wrapped + 0.5));
    if (rounded >= 360) {
        rounded -= 360;
    }
    if (rounded < 0) {
        rounded += 360;
    }
    return rounded;
}

// ID_WORLD_STATUS: the client does byte/127*180. Due east is byte 64.
inline std::int8_t open_world_byte(double degrees) {
    double wrapped = wrap360(degrees);
    if (wrapped > 180.0) {
        wrapped -= 360.0;
    }
    const int byte = static_cast<int>(std::lround(wrapped / 180.0 * 127.0));
    if (byte > 127) {
        return 127;
    }
    if (byte < -127) {
        return -127;
    }
    return static_cast<std::int8_t>(byte);
}

struct Sample {
    double degrees = kEpochDegrees;  // blows toward, wrapped to [0, 360)
    double radians = 0.0;            // same angle, 0 = +z
    int battle_degrees = 90;         // EnvironmentContent.Wind
    std::int8_t open_world_byte = 64;
};

inline Sample sample_at(double unix_time) {
    if (unix_time < 0.0) {
        unix_time = 0.0;
    }
    const auto cycle = static_cast<std::uint32_t>(unix_time / kCycleSeconds);
    const double phase = unix_time - static_cast<double>(cycle) * kCycleSeconds;
    const double base = base_degrees(cycle);
    double degrees = base;
    if (phase >= kIdleSeconds) {
        const double t = (phase - kIdleSeconds) / kShiftSeconds;
        degrees += steered_shift_degrees(cycle, base) * t;
    }
    degrees += flutter_degrees(unix_time);
    Sample sample;
    sample.degrees = wrap360(degrees);
    sample.radians = sample.degrees * 3.1415926535897932 / 180.0;
    sample.battle_degrees = battle_degrees_of(sample.degrees);
    sample.open_world_byte = open_world_byte(sample.degrees);
    return sample;
}

}  // namespace naval::wind
