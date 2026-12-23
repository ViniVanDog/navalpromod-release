// The water a battle step reads: the two keyframe grids around the step's
// water time, interpolated (every kKeyframeMs).
//
// The 256-cell FFT rebuild takes ~20 ms, which held back that step's
// transform sends and gave clients 80 ms sample gaps. Water time is a function of the step's game time,
// so the next keyframe is built on a worker while the current ones are in
// use; the heights are identical.
#pragma once

#include "water_sim.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <future>
#include <utility>

namespace naval {

class WaterKeyframes {
public:
    static constexpr std::uint32_t kKeyframeMs = 400;

    explicit WaterKeyframes(const WaterParams& params)
        : water_(params), from_(params), to_(params), next_(params) {}
    WaterKeyframes(const WaterKeyframes&) = delete;             // the worker holds next_
    WaterKeyframes& operator=(const WaterKeyframes&) = delete;

    // The blended heights, as of the last advance().
    WaterSim& water() { return water_; }

    // The next advance() builds fresh keyframes (a new battle's clock).
    void restart() { to_ms_ = 0; }

    // Keyframes around `water_ms`; on a clock jump, rebuilt in place.
    void advance(std::uint32_t water_ms) {
        if (water_ms < from_ms_ || water_ms >= to_ms_) {
            const std::uint32_t from = water_ms - water_ms % kKeyframeMs;
            if (pending_.valid()) pending_.get();
            if (to_ms_ == from && pending_ms_ == from + kKeyframeMs) {
                std::swap(from_, to_);
                std::swap(to_, next_);
            } else {
                from_.update(from);   // first keyframes, or the clock jumped
                to_.update(from + kKeyframeMs);
            }
            from_ms_ = from;
            to_ms_ = from + kKeyframeMs;
            pending_ms_ = to_ms_ + kKeyframeMs;
            pending_ = std::async(std::launch::async, [this, ms = pending_ms_] { next_.update(ms); });
        }
        // Lazily: a step reads a few hundred heights, and blending all
        // 65,536 took ~0.1 ms of every step.
        water_.blend_lazily(from_, to_, static_cast<float>(water_ms - from_ms_) / static_cast<float>(kKeyframeMs));
    }

private:
    WaterSim water_, from_, to_, next_;
    std::uint32_t from_ms_ = 0, to_ms_ = 0, pending_ms_ = 0;
    // Declared after next_: destroyed first, so a pending build finishes
    // before next_ goes.
    std::future<void> pending_;
};

// Where a shell's step from (from_x, from_y, from_z) to (to_x, to_y, to_z)
// first meets the moving water: t in [0, 1] (0 when it starts under it), or
// -1 when it stays above. Samples twice per grid cell crossed (up to 512),
// then halves the bracket 12 times. A step whose two ends are both above the
// grid's highest height (WaterSim::max_height, with a margin for rounding)
// cannot meet it, and skips the samples (`skip_above`; tests turn it off):
// most of a shell's flight is well above the waves.
inline float first_water_crossing(float from_x, float from_y, float from_z, float to_x, float to_y, float to_z,
                                  const WaterSim& water, bool skip_above = true) {
    const float travel_x = to_x - from_x, travel_y = to_y - from_y, travel_z = to_z - from_z;
    if (skip_above) {
        const float ceiling = water.max_height();
        if (std::min(from_y, to_y) > ceiling + 0.01f + 1e-5f * std::fabs(ceiling)) return -1.0f;
    }
    const auto& params = water.params();
    const float crossed_cells = std::max(
        std::fabs(travel_x) * params.uv_scale_x * static_cast<float>(params.sim_size),
        std::fabs(travel_z) * params.uv_scale_z * static_cast<float>(params.sim_size));
    const int samples = std::clamp(static_cast<int>(std::ceil(crossed_cells * 2.0f)), 1, 512);
    const auto clearance = [&](float t) {
        const float x = from_x + travel_x * t, y = from_y + travel_y * t, z = from_z + travel_z * t;
        return y - water.height_at(x, z);
    };
    float previous_t = 0.0f;
    if (clearance(previous_t) <= 0.0f) return 0.0f;
    for (int sample = 1; sample <= samples; ++sample) {
        const float current_t = static_cast<float>(sample) / static_cast<float>(samples);
        const float current_clearance = clearance(current_t);
        if (current_clearance <= 0.0f) {
            float low = previous_t;
            float high = current_t;
            for (int iteration = 0; iteration < 12; ++iteration) {
                const float middle = (low + high) * 0.5f;
                if (clearance(middle) > 0.0f) {
                    low = middle;
                } else {
                    high = middle;
                }
            }
            return high;
        }
        previous_t = current_t;
    }
    return -1.0f;
}

}  // namespace naval
