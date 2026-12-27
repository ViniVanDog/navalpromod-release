// The client's open-world height map (height_terrain_navigation.png) for the
// open-world listener and battle listeners.
//
// The bake writes an 8-bit RGBA, non-interlaced PNG; only alpha matters: 0
// deep water, 1-3 the shallow shelf, 4 and up land; drawn_height gives the
// height the client draws for an alpha. The decoder streams the image and keeps alpha for one
// rectangle, so a battle listener holds a few dozen pixels around its battle
// instead of the 64 MB map.
//
// Pixel rules follow OpenWorldCollision: a world point (x, z) samples column
// (int)(width/2 + x/upp + .5) and PNG row (int)(height/2 - z/upp + .5) - 1.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <zlib.h>

namespace naval::height_map {

constexpr int kLandAlpha = 4;                       // OpenWorldCollision.HeightThreshold + 1
constexpr double kPatchHeightMetres = -75.0;        // level1_OW_Client PatchHeight
constexpr double kTerrainHeightMetres = 4096.0;     // TerrainHeight, alpha 255

// The drawn terrain height for an alpha, relative to sea level: the client's
// CPU copy of the terrain shader's curve
// (PlayerCenteredCoordinates_SceneRoot_Decorator.getHeightAtPosition) on the
// patch base. It is not linear: alpha 0, 1, 2, 3, 4, 5 draw at about -88, -63,
// -42, -27, -17, -7 m, sea level falls at alpha 5.9 and land rises twice as
// fast from alpha 30. Assumed applied to the filtered sample, as a shader
// would (the decorator only ever passes whole texels).
inline double drawn_height(double alpha) {
    const auto clamp01 = [](double v) { return std::clamp(v, 0.0, 1.0); };
    const auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    double n = alpha / 255.0 - 3.0 / 680.0;
    n *= lerp(1.0, 2.0, clamp01((n - 1.0 / 32.0) * 12.0));
    n = lerp(n * 0.1, n, clamp01(n * 12.0)) + 0.013137254901960785;
    double height = -kTerrainHeightMetres * clamp01(1.0 - n - 251.0 / 255.0) * 18.0 + n * kTerrainHeightMetres;
    if (height < 52.0) {
        const double k = clamp01(-(height - 52.0) / 2048.0);
        height = lerp(52.0, height * 32.0, k * k);
    }
    return height - 2.0 + kPatchHeightMetres;
}

// Alpha of a rectangle of the map, PNG rows from the top. Outside the
// rectangle (or the map) reads as 0, like SampleMapAt outside the map.
struct AlphaWindow {
    int map_width = 0;
    int map_height = 0;
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> alpha;

    bool loaded() const { return map_width > 0; }

    std::uint8_t at(int column, int row) const {
        const int x = column - left;
        const int y = row - top;
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return 0;
        }
        return alpha[static_cast<std::size_t>(y) * width + x];
    }
};

inline std::uint32_t read_be32(const unsigned char* input) {
    return (static_cast<std::uint32_t>(input[0]) << 24) | (static_cast<std::uint32_t>(input[1]) << 16)
        | (static_cast<std::uint32_t>(input[2]) << 8) | static_cast<std::uint32_t>(input[3]);
}

// Reverses one PNG scanline filter in place (bytes per pixel = bpp).
inline bool unfilter_row(unsigned char filter, unsigned char* row, const unsigned char* above,
                         std::size_t length, std::size_t bpp) {
    for (std::size_t i = 0; i < length; ++i) {
        const int left = i >= bpp ? row[i - bpp] : 0;
        const int up = above[i];
        const int up_left = i >= bpp ? above[i - bpp] : 0;
        int predictor = 0;
        switch (filter) {
        case 0: return true;
        case 1: predictor = left; break;
        case 2: predictor = up; break;
        case 3: predictor = (left + up) / 2; break;
        case 4: {
            const int estimate = left + up - up_left;
            const int to_left = std::abs(estimate - left);
            const int to_up = std::abs(estimate - up);
            const int to_up_left = std::abs(estimate - up_left);
            predictor = to_left <= to_up && to_left <= to_up_left ? left : (to_up <= to_up_left ? up : up_left);
            break;
        }
        default: return false;
        }
        row[i] = static_cast<unsigned char>(row[i] + predictor);
    }
    return true;
}

// A lobby's land file (server/lobby/land.h): "NALAND1\n", the canvas side and
// the piece count, then each piece's x, y, width, height and heights (32-bit
// little-endian numbers, rows from the top). Everything else is deep water.
inline bool read_land_window(const std::string& path, const std::vector<unsigned char>& data, int left, int top,
                             int width, int height, AlphaWindow& out, std::string& error) {
    const auto number = [&](std::size_t at) {
        return static_cast<std::uint32_t>(data[at]) | (static_cast<std::uint32_t>(data[at + 1]) << 8)
            | (static_cast<std::uint32_t>(data[at + 2]) << 16) | (static_cast<std::uint32_t>(data[at + 3]) << 24);
    };
    if (data.size() < 16 || number(8) < 1 || number(8) > 8192) {
        error = path + " is not an arena land file";
        return false;
    }
    const int canvas = static_cast<int>(number(8));
    if (width <= 0 || height <= 0) {
        left = top = 0;
        width = height = canvas;
    }
    AlphaWindow window;
    window.map_width = window.map_height = canvas;
    window.left = std::clamp(left, 0, canvas);
    window.top = std::clamp(top, 0, canvas);
    window.width = std::clamp(left + width, 0, canvas) - window.left;
    window.height = std::clamp(top + height, 0, canvas) - window.top;
    window.alpha.assign(static_cast<std::size_t>(window.width) * window.height, 0);
    std::size_t at = 16;
    for (std::uint32_t left_over = number(12); left_over > 0; --left_over) {
        if (data.size() - at < 16) {
            error = path + " is truncated";
            return false;
        }
        const std::uint32_t x = number(at), y = number(at + 4), w = number(at + 8), h = number(at + 12);
        at += 16;
        const std::uint32_t side = static_cast<std::uint32_t>(canvas);
        if (w > side || h > side || x > side - w || y > side - h
            || data.size() - at < static_cast<std::size_t>(w) * h) {
            error = path + " has a piece outside its canvas or cut short";
            return false;
        }
        for (std::uint32_t row = 0; row < h; ++row) {
            const int target = static_cast<int>(y + row) - window.top;
            if (target < 0 || target >= window.height) continue;
            const int first = std::max(static_cast<int>(x), window.left);
            const int last = std::min(static_cast<int>(x + w), window.left + window.width);
            for (int column = first; column < last; ++column) {
                window.alpha[static_cast<std::size_t>(target) * window.width + (column - window.left)] =
                    data[at + static_cast<std::size_t>(row) * w + (column - static_cast<int>(x))];
            }
        }
        at += static_cast<std::size_t>(w) * h;
    }
    out = std::move(window);
    return true;
}

// Decodes alpha for columns [left, left + width) and PNG rows [top, top +
// height), clamped to the map; width or height <= 0 means the whole map.
// Rows below the rectangle are never inflated.
inline bool read_alpha_window(const std::string& path, int left, int top, int width, int height,
                              AlphaWindow& out, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open " + path;
        return false;
    }
    const std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (data.size() >= 8 && std::memcmp(data.data(), "NALAND1\n", 8) == 0) {
        return read_land_window(path, data, left, top, width, height, out, error);
    }
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (data.size() < 8 || std::memcmp(data.data(), signature, 8) != 0) {
        error = path + " is not a PNG";
        return false;
    }
    int map_width = 0;
    int map_height = 0;
    std::vector<unsigned char> compressed;
    for (std::size_t offset = 8; offset + 12 <= data.size();) {
        const std::size_t length = read_be32(data.data() + offset);
        if (offset + 12 + length > data.size()) {
            error = path + " is truncated";
            return false;
        }
        const std::string type(reinterpret_cast<const char*>(data.data() + offset + 4), 4);
        const unsigned char* body = data.data() + offset + 8;
        if (type == "IHDR" && length >= 13) {
            map_width = static_cast<int>(read_be32(body));
            map_height = static_cast<int>(read_be32(body + 4));
            if (body[8] != 8 || body[9] != 6 || body[12] != 0) {
                error = path + " must be an 8-bit RGBA PNG without interlacing";
                return false;
            }
        } else if (type == "IDAT") {
            compressed.insert(compressed.end(), body, body + length);
        } else if (type == "IEND") {
            break;
        }
        offset += 12 + length;
    }
    if (map_width <= 0 || map_height <= 0 || compressed.empty()) {
        error = path + " has no image data";
        return false;
    }
    if (width <= 0 || height <= 0) {
        left = 0;
        top = 0;
        width = map_width;
        height = map_height;
    }
    const int first_column = std::clamp(left, 0, map_width);
    const int last_column = std::clamp(left + width, 0, map_width);
    const int first_row = std::clamp(top, 0, map_height);
    const int last_row = std::clamp(top + height, 0, map_height);
    AlphaWindow window;
    window.map_width = map_width;
    window.map_height = map_height;
    window.left = first_column;
    window.top = first_row;
    window.width = last_column - first_column;
    window.height = last_row - first_row;
    window.alpha.assign(static_cast<std::size_t>(window.width) * window.height, 0);

    const std::size_t stride = static_cast<std::size_t>(map_width) * 4;
    std::vector<unsigned char> above(stride, 0);
    std::vector<unsigned char> row(stride + 1);
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) {
        error = "zlib inflateInit failed";
        return false;
    }
    stream.next_in = const_cast<unsigned char*>(compressed.data());
    stream.avail_in = static_cast<uInt>(compressed.size());
    for (int y = 0; y < last_row; ++y) {
        stream.next_out = row.data();
        stream.avail_out = static_cast<uInt>(row.size());
        while (stream.avail_out > 0) {
            const int status = inflate(&stream, Z_NO_FLUSH);
            if (status == Z_STREAM_END) {
                break;
            }
            if (status != Z_OK) {
                inflateEnd(&stream);
                error = path + " has corrupt image data";
                return false;
            }
        }
        if (stream.avail_out != 0 || !unfilter_row(row[0], row.data() + 1, above.data(), stride, 4)) {
            inflateEnd(&stream);
            error = path + " image data ends early or uses an unknown filter";
            return false;
        }
        if (y >= first_row) {
            for (int x = first_column; x < last_column; ++x) {
                window.alpha[static_cast<std::size_t>(y - first_row) * window.width + (x - first_column)] =
                    row[1 + static_cast<std::size_t>(x) * 4 + 3];
            }
        }
        std::copy(row.begin() + 1, row.end(), above.begin());
    }
    inflateEnd(&stream);
    out = std::move(window);
    return true;
}

}  // namespace naval::height_map
