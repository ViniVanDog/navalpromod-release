// Little-endian byte helpers shared by the battle and open-world servers.
//
// The client writes and reads its packets with .NET BinaryWriter/BinaryReader,
// which are little-endian; strings are .NET 7-bit-length-prefixed.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace naval::wire {

using Bytes = std::vector<unsigned char>;

inline void append_u8(Bytes& output, std::uint8_t value) {
    output.push_back(value);
}

inline void append_u16(Bytes& output, std::uint16_t value) {
    output.push_back(static_cast<unsigned char>(value & 0xff));
    output.push_back(static_cast<unsigned char>((value >> 8) & 0xff));
}

inline void append_i16(Bytes& output, std::int16_t value) {
    append_u16(output, static_cast<std::uint16_t>(value));
}

inline void append_u32(Bytes& output, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        output.push_back(static_cast<unsigned char>((value >> shift) & 0xff));
    }
}

inline void append_i32(Bytes& output, std::int32_t value) {
    append_u32(output, static_cast<std::uint32_t>(value));
}

inline void append_u64(Bytes& output, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        output.push_back(static_cast<unsigned char>((value >> shift) & 0xff));
    }
}

inline void append_i64(Bytes& output, std::int64_t value) {
    append_u64(output, static_cast<std::uint64_t>(value));
}

inline void append_f32(Bytes& output, float value) {
    static_assert(sizeof(float) == sizeof(std::uint32_t));
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    append_u32(output, bits);
}

inline void append_f64(Bytes& output, double value) {
    static_assert(sizeof(double) == sizeof(std::uint64_t));
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    append_u64(output, bits);
}

inline void append_7bit_int(Bytes& output, std::size_t value) {
    while (value >= 0x80) {
        output.push_back(static_cast<unsigned char>((value & 0x7f) | 0x80));
        value >>= 7;
    }
    output.push_back(static_cast<unsigned char>(value));
}

inline void append_dotnet_string(Bytes& output, const std::string& value) {
    append_7bit_int(output, value.size());
    output.insert(output.end(), value.begin(), value.end());
}

inline std::uint32_t read_u32(const unsigned char* input) {
    return static_cast<std::uint32_t>(input[0]) |
        (static_cast<std::uint32_t>(input[1]) << 8) |
        (static_cast<std::uint32_t>(input[2]) << 16) |
        (static_cast<std::uint32_t>(input[3]) << 24);
}

inline std::int32_t read_i32(const unsigned char* input) {
    return static_cast<std::int32_t>(read_u32(input));
}

inline std::uint64_t read_u64(const unsigned char* input) {
    return static_cast<std::uint64_t>(read_u32(input)) |
        (static_cast<std::uint64_t>(read_u32(input + 4)) << 32);
}

inline float read_f32(const unsigned char* input) {
    const std::uint32_t bits = read_u32(input);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline double read_f64(const unsigned char* input) {
    const std::uint64_t bits = read_u64(input);
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

}  // namespace naval::wire
