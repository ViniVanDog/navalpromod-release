#include "water_sim.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace naval {
namespace {

// The largest of the heights; NaN when one is NaN, so that no caller skips
// sampling on its account.
float highest(const std::vector<float>& heights) {
    float top = -std::numeric_limits<float>::infinity();
    for (const float height : heights) {
        if (std::isnan(height)) return height;
        top = std::max(top, height);
    }
    return top;
}

// Constants read from WaterWorker.dll's .rdata (bit patterns preserved).
float bits(std::uint32_t value) {
    float result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

const float kRandToUnit = bits(0x38000100);       // 1 / 32767
const float kRandToAngle = bits(0x3949116d);      // 2 pi / 32767
const float kMinUniform = bits(0x358637bd);       // 1e-6
const float kWaveStep = bits(0x3bcde32e);         // 2 pi / 1000
const float kWaveStepSquared = bits(0x382595a1);  // (2 pi / 1000)^2
const float kInverseGravity = bits(0x3a859c50);   // 1 / 981
const float kSmallWaveRatio = bits(0x3a83126f);   // 0.001
const float kGravity = 981.0f;
const float kInverseSqrt2 = bits(0x3f3504f4);
const float kPeriodNumerator = bits(0x45c4597c);  // 2 pi * 1000
const float kMillisToSeconds = bits(0x3a83126f);  // 0.001
const float kHoleThreshold = -10000.0f;

// The DLL's own MSVC CRT generator: srand(seed) then rand().
class MsvcRand {
public:
    explicit MsvcRand(std::uint32_t seed) : state_(seed) {}
    int next() {
        state_ = state_ * 214013u + 2531011u;
        return static_cast<int>((state_ >> 16) & 0x7fff);
    }

private:
    std::uint32_t state_;
};

// cvtps2dq: round to nearest even; NaN, infinity and overflow give INT_MIN.
std::int32_t convert_to_int32(float value) {
    if (!std::isfinite(value) || value >= 2147483648.0f || value < -2147483648.0f) {
        return std::numeric_limits<std::int32_t>::min();
    }
    return static_cast<std::int32_t>(std::nearbyint(value));
}

// nearbyint for the splat without the library call (x86-64 has no inline
// rounding before SSE4.1): adding and taking back 1.5 * 2^23 rounds to the
// nearest even integer in the default mode; larger values are whole already.
float round_even(float value) {
    constexpr float kMagic = 12582912.0f;  // 1.5 * 2^23
    return std::fabs(value) < 8388608.0f ? (value + kMagic) - kMagic : value;
}

// a % d by multiplication (Lemire, "Faster remainder by direct computation"),
// exact for every 32-bit a and d > 0; `magic` is fastmod_magic(d).
std::uint64_t fastmod_magic(std::uint32_t d) { return ~std::uint64_t{0} / d + 1; }

std::uint32_t fastmod(std::uint32_t a, std::uint64_t magic, std::uint32_t d) {
    const std::uint64_t low = magic * a;
    return static_cast<std::uint32_t>((static_cast<unsigned __int128>(low) * d) >> 64);
}

int wrap_index(long value, int n) {
    const long wrapped = value % n;
    return static_cast<int>(wrapped < 0 ? wrapped + n : wrapped);
}

}  // namespace

WaterParams battle_ocean_params() {
    WaterParams params;
    params.random_seed = 0;
    params.sim_size = 256;
    params.wind_speed = 3319.0f;
    params.wind_dir_angle = 0.0f;
    params.dir_dependency = 0.037f;
    params.time_scale = 0.13f;
    params.amp_factor = 0.0002f;
    params.choppiness = 5.0f;
    params.uv_scale_x = 0.008f;
    params.uv_scale_z = 0.006f;
    params.global_wave_scale = 0.1f;
    return params;
}

WaterSim::WaterSim(const WaterParams& params)
    : params_(params), n_(params.sim_size) {
    const std::size_t cells = static_cast<std::size_t>(n_) * n_;
    heights_.assign(cells, 0.0f);
    for (auto* plane : {&h_re_, &h_im_, &dx_re_, &dx_im_, &dz_re_, &dz_im_}) {
        plane->assign(cells, 0.0f);
    }

    int log2n = 0;
    while ((1 << log2n) < n_) {
        ++log2n;
    }
    bit_reverse_.resize(n_);
    for (int i = 0; i < n_; ++i) {
        int reversed = 0;
        for (int bit = 0; bit < log2n; ++bit) {
            reversed |= ((i >> bit) & 1) << (log2n - 1 - bit);
        }
        bit_reverse_[i] = reversed;
    }
    twiddle_re_.resize(n_ / 2);
    twiddle_im_.resize(n_ / 2);
    for (int i = 0; i < n_ / 2; ++i) {
        const double angle = -2.0 * 3.14159265358979323846 * i / n_;
        twiddle_re_[i] = static_cast<float>(std::cos(angle));
        twiddle_im_[i] = static_cast<float>(std::sin(angle));
    }
    generate_h0();
    prepare_cells();
}

void WaterSim::prepare_cells() {
    const int n = n_;
    const int cells = n * n;
    const float half = static_cast<float>(n) * 0.5f;
    const float amp = params_.amp_factor;
    const float period_numerator = kPeriodNumerator / params_.time_scale;
    cells_.resize(cells);
    for (int row = 0; row < n; ++row) {
        for (int col = 0; col < n; ++col) {
            const int index = row * n + col;
            // The DLL's negated-k index; column 0 lands one row lower.
            const int mirror = ((n - row + 1) * n - col) % cells;
            Cell& cell = cells_[index];
            cell.h0_re = h0_omega_[index * 3] * amp;
            cell.h0_im = h0_omega_[index * 3 + 1] * amp;
            cell.omega = h0_omega_[index * 3 + 2];
            cell.mirror_re = h0_omega_[mirror * 3] * amp;
            cell.mirror_im = h0_omega_[mirror * 3 + 1] * amp;
            cell.period_ms = convert_to_int32(period_numerator / cell.omega);
            cell.period_magic = cell.period_ms > 0 ? fastmod_magic(static_cast<std::uint32_t>(cell.period_ms)) : 0;
            const float kx = static_cast<float>(col) - half;
            const float kz = static_cast<float>(row) - half;
            const float length_squared = kx * kx + kz * kz;
            const float inverse =
                length_squared > 0.0f ? -1.0f / std::sqrt(length_squared) : 0.0f;
            cell.kx_unit = kx * inverse;
            cell.kz_unit = kz * inverse;
        }
    }
}

// WaterWorker FUN_1800149c0: Phillips spectrum with directional damping and
// small-wave suppression, Box-Muller Gaussians from rand(), omega = sqrt(g k).
// Units are centimetres (g = 981, patch length 1000). Rows are the wind's
// cos axis and columns its sin axis.
void WaterSim::generate_h0() {
    h0_omega_.assign(static_cast<std::size_t>(n_) * n_ * 3, 0.0f);
    MsvcRand random(static_cast<std::uint32_t>(params_.random_seed));
    const float half = static_cast<float>(n_) * 0.5f;
    const float wind_length = params_.wind_speed * params_.wind_speed * kInverseGravity;
    const float small_length = wind_length * kSmallWaveRatio;
    const float wind_sin = std::sin(params_.wind_dir_angle);
    const float wind_cos = std::cos(params_.wind_dir_angle);

    std::size_t out = 0;
    for (int row = 0; row < n_; ++row) {
        const float fi = static_cast<float>(row) - half;
        const float ky = fi * kWaveStep;
        const float ky2 = fi * fi * kWaveStepSquared;
        for (int col = 0; col < n_; ++col) {
            const float fj = static_cast<float>(col) - half;
            float amplitude = 0.0f;
            if (!(ky == 0.0f && fj * kWaveStep == 0.0f)) {
                const float k2 = fj * fj * kWaveStepSquared + ky2;
                const float dot = wind_cos * ky + wind_sin * (fj * kWaveStep);
                float phillips = std::exp(-1.0f / (k2 * wind_length * wind_length));
                phillips = (phillips / (k2 * k2 * k2)) * dot * dot;
                if (dot < 0.0f) {
                    phillips *= params_.dir_dependency;
                }
                const float suppression = std::exp(-(k2 * small_length * small_length));
                amplitude = std::sqrt(suppression * phillips);
            }
            float gaussian[2];
            for (float& value : gaussian) {
                float uniform = static_cast<float>(random.next()) * kRandToUnit;
                const float angle = static_cast<float>(random.next()) * kRandToAngle;
                const float cosine = std::cos(angle);
                if (uniform <= kMinUniform) {
                    uniform = kMinUniform;
                }
                const float log_uniform = std::log(uniform);
                value = cosine * std::sqrt(log_uniform * -2.0f) * amplitude * kInverseSqrt2;
            }
            h0_omega_[out++] = gaussian[0];
            h0_omega_[out++] = gaussian[1];
            h0_omega_[out++] = std::sqrt(std::sqrt(fj * fj * kWaveStepSquared + ky2) * kGravity);
        }
    }
}

namespace {

// Four floats per operation (GCC vector extensions; SSE on x86-64). Each lane
// does the scalar butterfly's own multiplies and adds, so the result is the
// same to the bit.
using Lanes = float __attribute__((vector_size(16)));
constexpr int kLanes = 4;

Lanes load(const float* p) {
    Lanes v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

void store(float* p, Lanes v) { std::memcpy(p, &v, sizeof(v)); }

// In place, square, in 16 x 16 tiles.
void transpose(float* a, int n) {
    constexpr int kTile = 16;
    for (int r0 = 0; r0 < n; r0 += kTile) {
        for (int c0 = r0; c0 < n; c0 += kTile) {
            for (int r = r0; r < std::min(r0 + kTile, n); ++r) {
                for (int c = std::max(c0, r + 1); c < std::min(c0 + kTile, n); ++c) {
                    std::swap(a[static_cast<std::size_t>(r) * n + c], a[static_cast<std::size_t>(c) * n + r]);
                }
            }
        }
    }
}

}  // namespace

void WaterSim::fft_columns(float* re, float* im) const {
    // Every column at once: swap and butterfly whole rows so the inner loops
    // run over contiguous memory.
    const int n = n_;
    for (int i = 0; i < n; ++i) {
        const int j = bit_reverse_[i];
        if (j > i) {
            std::swap_ranges(re + static_cast<std::size_t>(i) * n, re + static_cast<std::size_t>(i) * n + n,
                             re + static_cast<std::size_t>(j) * n);
            std::swap_ranges(im + static_cast<std::size_t>(i) * n, im + static_cast<std::size_t>(i) * n + n,
                             im + static_cast<std::size_t>(j) * n);
        }
    }
    for (int length = 2; length <= n; length <<= 1) {
        const int half = length / 2;
        const int twiddle_step = n / length;
        for (int start = 0; start < n; start += length) {
            for (int k = 0; k < half; ++k) {
                const float w_re = twiddle_re_[k * twiddle_step];
                const float w_im = twiddle_im_[k * twiddle_step];
                float* even_re = re + static_cast<std::size_t>(start + k) * n;
                float* even_im = im + static_cast<std::size_t>(start + k) * n;
                float* odd_re = re + static_cast<std::size_t>(start + k + half) * n;
                float* odd_im = im + static_cast<std::size_t>(start + k + half) * n;
                int col = 0;
                for (; col + kLanes <= n; col += kLanes) {
                    const Lanes o_re = load(odd_re + col), o_im = load(odd_im + col);
                    const Lanes e_re = load(even_re + col), e_im = load(even_im + col);
                    const Lanes t_re = w_re * o_re - w_im * o_im;
                    const Lanes t_im = w_re * o_im + w_im * o_re;
                    store(odd_re + col, e_re - t_re);
                    store(odd_im + col, e_im - t_im);
                    store(even_re + col, e_re + t_re);
                    store(even_im + col, e_im + t_im);
                }
                for (; col < n; ++col) {
                    const float t_re = w_re * odd_re[col] - w_im * odd_im[col];
                    const float t_im = w_re * odd_im[col] + w_im * odd_re[col];
                    odd_re[col] = even_re[col] - t_re;
                    odd_im[col] = even_im[col] - t_im;
                    even_re[col] += t_re;
                    even_im[col] += t_im;
                }
            }
        }
    }
}

void WaterSim::fft_2d(std::vector<float>& re, std::vector<float>& im) const {
    // Rows first, as columns of the transpose, then the columns. Profiling
    // showed the row-at-a-time transform was most of the ocean's cost.
    transpose(re.data(), n_);
    transpose(im.data(), n_);
    fft_columns(re.data(), im.data());
    transpose(re.data(), n_);
    transpose(im.data(), n_);
    fft_columns(re.data(), im.data());
}

void WaterSim::update(std::uint32_t water_time_ms) {
    mix_from_ = mix_to_ = nullptr;
    const int n = n_;
    const std::size_t cells = static_cast<std::size_t>(n) * n;
    const float time_scale = params_.time_scale;

    // FUN_180015120: h(k, t) = h0(k) e^{i w t} + conj(h0(-k)) e^{-i w t}, with
    // each cell's time wrapped by its own whole-millisecond period, and the
    // choppy displacement spectra D = -i k/|k| h.
    for (std::size_t index = 0; index < cells; ++index) {
        const Cell& cell = cells_[index];
        const std::uint32_t phase = cell.period_ms == 0 ? 0u
            : cell.period_magic != 0 ? fastmod(water_time_ms, cell.period_magic, static_cast<std::uint32_t>(cell.period_ms))
                                     : water_time_ms % static_cast<std::uint32_t>(cell.period_ms);
        const float angle = static_cast<float>(static_cast<std::int32_t>(phase)) *
            kMillisToSeconds * cell.omega * time_scale;
        const float cosine = std::cos(angle);
        const float sine = std::sin(angle);
        const float re = (cell.mirror_re + cell.h0_re) * cosine -
            (cell.mirror_im + cell.h0_im) * sine;
        const float im = (cell.h0_im - cell.mirror_im) * cosine +
            (cell.h0_re - cell.mirror_re) * sine;
        h_re_[index] = re;
        h_im_[index] = im;
        dx_re_[index] = cell.kx_unit * -1.0f * im;
        dx_im_[index] = cell.kx_unit * re;
        dz_re_[index] = cell.kz_unit * -1.0f * im;
        dz_im_[index] = cell.kz_unit * re;
    }

    fft_2d(h_re_, h_im_);
    fft_2d(dx_re_, dx_im_);
    fft_2d(dz_re_, dz_im_);

    // FUN_180015800 (MakeFinalHeightsSSE): checkerboard sign, then splat each
    // height to its displaced cell, keeping the highest. The original scales
    // the z displacement into cells but not the x displacement; kept as is.
    const float scale = params_.global_wave_scale;
    const float chop = params_.choppiness;
    const float cells_per_unit_z = 1.0f / (1.0f / (static_cast<float>(n) * params_.uv_scale_z));
    std::fill(heights_.begin(), heights_.end(), -std::numeric_limits<float>::max());
    for (int row = 0; row < n; ++row) {
        for (int col = 0; col < n; ++col) {
            const std::size_t index = static_cast<std::size_t>(row) * n + col;
            const float sign = ((row + col) & 1) ? -1.0f : 1.0f;
            const float x = dx_re_[index] * chop * sign;
            const float y = h_re_[index] * sign;
            const float z = dz_re_[index] * chop * sign;
            const int target_col = wrap_index(
                static_cast<long>(round_even(x * scale)) + col, n);
            const int target_row = wrap_index(
                static_cast<long>(round_even(z * scale * cells_per_unit_z)) + row, n);
            float& cell = heights_[static_cast<std::size_t>(target_row) * n + target_col];
            cell = std::max(cell, y * scale);
        }
    }

    // FUN_180015d40: fill cells nothing landed on with the mean of valid
    // neighbours, 4-neighbourhood first, then the DLL's 8-entry table (which
    // lists (1, 1) twice and omits (-1, -1)). Row-major, in place.
    static const int kNeighbours[8][2] = {
        {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, 1}, {1, 1}, {1, -1}, {1, 1}};
    const int last = n - 1;
    for (int row = 0; row < n; ++row) {
        for (int col = 0; col < n; ++col) {
            float& cell = heights_[static_cast<std::size_t>(row) * n + col];
            if (cell > kHoleThreshold) {
                continue;
            }
            float sum = 0.0f;
            int count = 0;
            for (int pass_count : {4, 8}) {
                for (int i = 0; i < pass_count; ++i) {
                    const int r = std::clamp(row + kNeighbours[i][0], 0, last);
                    const int c = std::clamp(col + kNeighbours[i][1], 0, last);
                    const float value = heights_[static_cast<std::size_t>(r) * n + c];
                    if (value > kHoleThreshold) {
                        sum += value;
                        ++count;
                    }
                }
                if (count > 0) {
                    break;
                }
            }
            cell = count > 0 ? sum / static_cast<float>(count) : 0.0f;
        }
    }
    max_height_ = highest(heights_);
}

// FUN_180016700 (GetWaveHeightAtPos): bilinear lookup in the height grid.
// Cell indices truncate toward zero and negative fractions get +1, as in the
// original (so negative coordinates sample one cell over).
void WaterSim::blend(const WaterSim& from, const WaterSim& to, float fraction) {
    mix_from_ = mix_to_ = nullptr;
    heights_.resize(from.heights_.size());
    for (std::size_t i = 0; i < heights_.size(); ++i) {
        heights_[i] = from.heights_[i] + (to.heights_[i] - from.heights_[i]) * fraction;
    }
    max_height_ = highest(heights_);
}

void WaterSim::blend_lazily(const WaterSim& from, const WaterSim& to, float fraction) {
    mix_from_ = &from;
    mix_to_ = &to;
    mix_fraction_ = fraction;
    const float a = from.max_height_, b = to.max_height_;
    max_height_ = std::isnan(a) || std::isnan(b) ? std::numeric_limits<float>::quiet_NaN() : std::max(a, b);
}

float WaterSim::height_at(float x, float z) const {
    const int n = n_;
    const float grid_x = params_.uv_scale_x * x * static_cast<float>(n);
    const float grid_z = params_.uv_scale_z * z * static_cast<float>(n);
    const auto cell_x = static_cast<std::uint32_t>(static_cast<std::int64_t>(grid_x));
    const auto cell_z = static_cast<std::uint32_t>(static_cast<std::int64_t>(grid_z));
    const int col = static_cast<int>(cell_x % static_cast<std::uint32_t>(n));
    const int row = static_cast<int>(cell_z % static_cast<std::uint32_t>(n));
    const int col1 = (col + 1) % n;
    const int row1 = (row + 1) % n;
    float integral = 0.0f;
    float fraction_z = std::modf(grid_z, &integral);
    float fraction_x = std::modf(grid_x, &integral);
    if (fraction_z < 0.0f) {
        fraction_z += 1.0f;
    }
    if (fraction_x < 0.0f) {
        fraction_x += 1.0f;
    }
    auto at = [&](int r, int c) {
        const std::size_t i = static_cast<std::size_t>(r) * n + c;
        if (mix_from_ == nullptr) return heights_[i];
        return mix_from_->heights_[i] + (mix_to_->heights_[i] - mix_from_->heights_[i]) * mix_fraction_;
    };
    const float near_col = (at(row1, col) - at(row, col)) * fraction_z + at(row, col);
    const float far_col = (at(row1, col1) - at(row, col1)) * fraction_z + at(row, col1);
    return (far_col - near_col) * fraction_x + near_col;
}

}  // namespace naval
