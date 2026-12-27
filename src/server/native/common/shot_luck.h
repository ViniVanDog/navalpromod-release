// Where in its spread each ball falls, drawn so that it can be checked after
// the round. For the lobby, which makes and later shows the secret, and the
// battle server, which draws from it.
//
//   secret      64 hex digits, new for every round, made by the lobby
//   commitment  SHA-256 of "NAPromod luck 1\n" + round + "\n" + secret: signed
//               into the players' demos from the battle's start (lobby/demos.h)
//   key         HMAC-SHA256 of the same text without the secret, under the
//               secret: what the battle server gets, in the roster's "#luck"
//   a ball      HMAC-SHA256 of "ball SHIP SHOT DECK GUN PELLET" under the key,
//               all in decimal: SHIP its slot in the roster, SHOT how many
//               times that ship has fired, from 1, whoever commands it. The
//               first eight bytes are two numbers, big-endian; the upper 24
//               bits of each are its place across and along, evenly 0 to 1.
//
// Nothing the shooter sends (aim, time) is in it. Whole numbers only, so every
// build draws the same. The secret is shown when the round is over, never
// before. tools/fair_play.py draws the same again.
#pragma once

#include "sha256.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace naval::luck {

using Digest = std::array<std::uint8_t, 32>;

// HMAC-SHA256 with the two blocks the key makes worked out once: a ball costs
// two blocks then, not four. Texts up to 55 bytes in a block, longer in more.
class Hmac {
public:
    explicit Hmac(const std::string& key) {
        std::array<unsigned char, 64> pad{};
        if (key.size() > pad.size()) {
            const Digest hashed = finish(Sha256{}, key, 0);
            std::copy(hashed.begin(), hashed.end(), pad.begin());
        } else {
            std::copy(key.begin(), key.end(), pad.begin());
        }
        for (unsigned char& byte : pad) byte ^= 0x36;
        inner_.block(pad.data());
        for (unsigned char& byte : pad) byte ^= 0x36 ^ 0x5c;
        outer_.block(pad.data());
    }
    Digest operator()(const std::string& text) const {
        const Digest first = finish(inner_, text, 64);
        return finish(outer_, std::string(first.begin(), first.end()), 64);
    }

private:
    // The end of a SHA-256 that has taken `before` bytes.
    static Digest finish(Sha256 state, const std::string& text, std::uint64_t before) {
        std::string padded = text;
        padded += static_cast<char>(0x80);
        while (padded.size() % 64 != 56) padded += '\0';
        const std::uint64_t bits = (before + text.size()) * 8;
        for (int i = 7; i >= 0; --i) padded += static_cast<char>((bits >> (8 * i)) & 0xff);
        for (std::size_t i = 0; i < padded.size(); i += 64) state.block(reinterpret_cast<const unsigned char*>(padded.data() + i));
        Digest out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<std::uint8_t>(state.h[i / 4] >> (24 - 8 * (i % 4)));
        return out;
    }
    Sha256 inner_, outer_;
};

inline std::string hex(const Digest& bytes) {
    std::string out;
    for (const std::uint8_t byte : bytes) {
        char two[3];
        std::snprintf(two, sizeof(two), "%02x", byte);
        out += two;
    }
    return out;
}

inline std::string text_of(const std::string& round) { return "NAPromod luck 1\n" + round + "\n"; }
inline std::string commitment(const std::string& round, const std::string& secret) { return sha256_hex(text_of(round) + secret); }
inline std::string round_key(const std::string& round, const std::string& secret) { return hex(Hmac(secret)(text_of(round))); }

// Each 0 to 1, 1 left out, in steps of 2^-24, as a float holds them exactly.
struct Draw {
    float across = 0.5f;
    float along = 0.5f;
};

// One round's luck; none (ready() false) without a key.
class Shots {
public:
    Shots() : Shots(std::string()) {}
    explicit Shots(const std::string& key) : ready_(!key.empty()), draw_(key) {}
    bool ready() const { return ready_; }
    Draw ball(int ship, int shot, int deck, int gun, int pellet) const {
        char text[80];
        std::snprintf(text, sizeof(text), "ball %d %d %d %d %d", ship, shot, deck, gun, pellet);
        const Digest bytes = draw_(text);
        const auto number = [&](std::size_t at) {
            const std::uint32_t top = std::uint32_t(bytes[at]) << 16 | std::uint32_t(bytes[at + 1]) << 8 | bytes[at + 2];
            return static_cast<float>(top) / 16777216.0f;
        };
        return {number(0), number(4)};
    }

private:
    bool ready_;
    Hmac draw_;
};

}  // namespace naval::luck
