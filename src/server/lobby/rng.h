// The draft's random numbers: promod_server/rng.py, draw for draw.
// FNV-1a 64 seed, SplitMix64, unbiased below(n), Fisher-Yates from the end.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace promod {

inline std::uint64_t fnv1a64(const std::string& data) {
    std::uint64_t value = 0xCBF29CE484222325ULL;
    for (unsigned char byte : data) {
        value ^= byte;
        value *= 0x100000001B3ULL;
    }
    return value;
}

class Rng {
public:
    explicit Rng(const std::string& seed) : state_(fnv1a64(seed)) {}
    explicit Rng(std::uint64_t state) : state_(state) {}

    std::uint64_t next() {
        state_ += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    // 0 <= x < n; r is drawn again while r >= 2^64 - (2^64 mod n).
    std::uint64_t below(std::uint64_t n) {
        if (n == 0) throw std::invalid_argument("below needs n > 0");
        const std::uint64_t remainder = (0 - n) % n;  // 2^64 mod n
        for (;;) {
            const std::uint64_t r = next();
            if (remainder == 0 || r < 0 - remainder) return r % n;
        }
    }

    template <class T>
    void shuffle(std::vector<T>& items) {
        for (std::size_t i = items.size(); i-- > 1;) {
            const std::size_t j = static_cast<std::size_t>(below(i + 1));
            std::swap(items[i], items[j]);
        }
    }

    template <class T>
    std::vector<T> shuffled(std::vector<T> items) {
        shuffle(items);
        return items;
    }

    template <class T>
    const T& choice(const std::vector<T>& items) {
        if (items.empty()) throw std::out_of_range("choice from an empty sequence");
        return items[static_cast<std::size_t>(below(items.size()))];
    }

private:
    std::uint64_t state_;
};

}  // namespace promod
