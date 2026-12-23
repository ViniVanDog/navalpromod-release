// Native reimplementation of the client's CPU ocean (WaterWorker.dll, loaded
// through CPU_WaterGen.dll), so the server floats ships on the same waves the
// client draws. It reproduces the DLL's Phillips-spectrum h0 (MSVC srand/rand),
// per-cell wrapped time phases, three 2D FFTs (height and choppy x/z
// displacement), the forward "splat" of heights to their displaced cells with
// hole filling, and GetWaveHeightAtPos's bilinear lookup, including the
// original's quirks.

#pragma once

#include <cstdint>
#include <limits>
#include <vector>

namespace naval {

// CPUWaterGen.FFTSimParams, in the DLL's field order.
struct WaterParams {
    std::int32_t random_seed = 0;
    std::int32_t sim_size = 512;
    float wind_speed = 315.0f;
    float wind_dir_angle = 0.0f;  // radians
    float dir_dependency = 0.0f;
    float time_scale = 1.0f;
    float amp_factor = 0.01f;
    float choppiness = 1.0f;
    float uv_scale_x = 1.0f;
    float uv_scale_z = 1.0f;
    float global_wave_scale = 1.0f;
};

// level1SUN_PVE: the scene's only active OceanFFT (opwOcean4OPW_00),
// fftSimParams[0], with OceanFFT.globalWaveScale 0.1. Weather presets later
// move globalWaveScale between 0.09 and 0.14; that is not modelled yet.
WaterParams battle_ocean_params();

class WaterSim {
public:
    explicit WaterSim(const WaterParams& params);

    // UpdateHeightmap: rebuild the height grid for an integer water time in
    // milliseconds (the EnvironmentContent.WaterTime the client also uses).
    void update(std::uint32_t water_time_ms);

    // GetWaveHeightAtPos: world-space height of the water surface at (x, z).
    float height_at(float x, float z) const;

    // These heights: `from` and `to` (grids of the same params) mixed at
    // `fraction` (0 = from). height_at is bilinear, so sampling the mix is
    // the mix of the samples.
    void blend(const WaterSim& from, const WaterSim& to, float fraction);

    // The same mix, each cell worked out only when height_at reads it, by
    // blend's own expression (so every height is blend's very float): a
    // step reads a few hundred cells of the 65,536 that blend wrote every
    // step. `from` and `to` must stay alive and unchanged while it is in
    // use (WaterKeyframes holds both). update() and blend() end it.
    // max_height() is then the higher of the two grids' highest, which no
    // mix of them exceeds (bar rounding, which its readers allow for).
    void blend_lazily(const WaterSim& from, const WaterSim& to, float fraction);

    // GetH0Omega: per cell h0 real, h0 imaginary, omega (row-major).
    const std::vector<float>& h0_omega() const { return h0_omega_; }

    const WaterParams& params() const { return params_; }

    // The highest height in the grid: height_at() mixes four of them with
    // weights in [0, 1], so it reads no higher (bar float rounding).
    float max_height() const { return max_height_; }

private:
    WaterParams params_;
    int n_;
    std::vector<float> h0_omega_;
    std::vector<float> heights_;  // splatted, hole-filled, times global scale
    float max_height_ = 0.0f;
    // blend_lazily's grids and fraction; nullptr when heights_ holds them.
    const WaterSim* mix_from_ = nullptr;
    const WaterSim* mix_to_ = nullptr;
    float mix_fraction_ = 0.0f;

    // Per-cell constants that do not change with time.
    struct Cell {
        float h0_re, h0_im, mirror_re, mirror_im;  // already times amp_factor
        float omega;
        std::int32_t period_ms;  // the DLL's rounded per-cell wrap period
        std::uint64_t period_magic;  // for the remainder by period_ms (0: plain %)
        float kx_unit, kz_unit;  // -k/|k|
    };
    std::vector<Cell> cells_;

    // Split real/imaginary planes for the three spectra.
    std::vector<float> h_re_, h_im_, dx_re_, dx_im_, dz_re_, dz_im_;
    std::vector<float> twiddle_re_, twiddle_im_;
    std::vector<int> bit_reverse_;

    void generate_h0();
    void prepare_cells();
    void fft_2d(std::vector<float>& re, std::vector<float>& im) const;
    void fft_columns(float* re, float* im) const;
};

}  // namespace naval
