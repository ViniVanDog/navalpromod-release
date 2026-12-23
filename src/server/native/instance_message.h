// The battle server's instance message (RakNet id 163): its framing, its
// CRC and how it is handed to RakNet. Shared by local_battle.cpp and the
// RakNet tests (tests/raknet_tests.cpp), which send it the way the server
// does and count what reaches the wire.
//
// Server to client: id 163, reliability, the Naval ordered counter (i32)
// only when reliable-ordered, the CRC32 of what follows, then one or more
// parts, each the unsplit marker (0), a u16 length and one universal
// message. Nothing counts the parts: a reader takes them until the
// message ends.
#pragma once

#include "RakPeerInterface.h"
#include "common/wire.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

namespace naval::instance {

constexpr unsigned char kInstanceMessage = 163;
constexpr unsigned char kUnreliableSequenced = 1;
constexpr unsigned char kReliableOrdered = 3;
constexpr unsigned char kUnsplitUniversalMessage = 0;

// The CRC-32 the client checks (reflected, polynomial 0xedb88320): eight
// bytes a step through eight tables ("slicing by 8"), the same value as a
// byte at a time from the first table (naval_crc32_bytewise), itself the
// bit-by-bit loop's value. Every client's step update (a kilobyte or two)
// is checksummed every step.
inline const std::array<std::array<std::uint32_t, 256>, 8>& crc32_tables() {
    static const std::array<std::array<std::uint32_t, 256>, 8> tables = [] {
        std::array<std::array<std::uint32_t, 256>, 8> built{};
        for (std::uint32_t index = 0; index < 256; ++index) {
            std::uint32_t value = index;
            for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ (0xedb88320U & (0U - (value & 1U)));
            built[0][index] = value;
        }
        for (std::size_t slice = 1; slice < 8; ++slice) {
            for (std::uint32_t index = 0; index < 256; ++index) {
                const std::uint32_t previous = built[slice - 1][index];
                built[slice][index] = (previous >> 8) ^ built[0][previous & 0xffU];
            }
        }
        return built;
    }();
    return tables;
}

inline const std::array<std::uint32_t, 256>& crc32_table() { return crc32_tables()[0]; }

inline std::uint32_t naval_crc32_bytewise(const unsigned char* data, std::size_t length) {
    const auto& table = crc32_table();
    std::uint32_t value = 0xffffffffU;
    for (std::size_t index = 0; index < length; ++index) value = (value >> 8) ^ table[(value ^ data[index]) & 0xffU];
    return value ^ 0xffffffffU;
}

inline std::uint32_t naval_crc32(const unsigned char* data, std::size_t length) {
    const auto& t = crc32_tables();
    std::uint32_t value = 0xffffffffU;
    std::size_t index = 0;
    // The bytes are put together by hand, so any byte order gives the same.
    for (; index + 8 <= length; index += 8) {
        const unsigned char* p = data + index;
        const std::uint32_t low = value ^ (static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                                           (static_cast<std::uint32_t>(p[2]) << 16) |
                                           (static_cast<std::uint32_t>(p[3]) << 24));
        value = t[7][low & 0xffU] ^ t[6][(low >> 8) & 0xffU] ^ t[5][(low >> 16) & 0xffU] ^ t[4][low >> 24] ^
                t[3][p[4]] ^ t[2][p[5]] ^ t[1][p[6]] ^ t[0][p[7]];
    }
    for (; index < length; ++index) value = (value >> 8) ^ t[0][(value ^ data[index]) & 0xffU];
    return value ^ 0xffffffffU;
}

inline std::uint32_t naval_crc32(const std::vector<unsigned char>& input) {
    return naval_crc32(input.data(), input.size());
}

// Reliable-ordered frames carry the Naval ordered counter; other
// reliabilities go straight to the CRC (RakNetClientConnectionManager).
// The universals are given by address, so a part every client gets (the
// step's SHIP_UPDATE) is built once and not copied per client. Empty when a
// part is over the u16 frame length.
// Into `result` (its storage kept: the step update is built into the same
// buffer for every client, every step); false and empty when a part is
// over the u16 frame length.
inline bool make_instance_message_into(std::vector<unsigned char>& result,
                                       const std::vector<const std::vector<unsigned char>*>& parts,
                                       unsigned char reliability, std::int32_t sequence) {
    std::size_t size = 0;
    for (const auto* part : parts) size += 3 + part->size();
    const std::size_t header = reliability == kReliableOrdered ? 10 : 6;
    result.clear();
    result.reserve(header + size);
    result.push_back(kInstanceMessage);
    result.push_back(reliability);
    if (reliability == kReliableOrdered) wire::append_i32(result, sequence);
    wire::append_u32(result, 0);  // the CRC, filled in below
    for (const auto* part : parts) {
        const auto& universal = *part;
        if (universal.size() > 65535) {
            // A frame's length is a UInt16. Such a message (a long name or
            // text a client managed to get in) is dropped, not sent cut short,
            // and never ends the battle; send_message skips the empty frame.
            std::cerr << "Universal message of " << universal.size()
                      << " bytes exceeds the UInt16 frame length; dropped\n";
            result.clear();
            return false;
        }
        result.push_back(kUnsplitUniversalMessage);
        wire::append_u16(result, static_cast<std::uint16_t>(universal.size()));
        result.insert(result.end(), universal.begin(), universal.end());
    }
    const std::uint32_t crc = naval_crc32(result.data() + header, result.size() - header);
    for (int byte = 0; byte < 4; ++byte) {
        result[header - 4 + static_cast<std::size_t>(byte)] = static_cast<unsigned char>((crc >> (8 * byte)) & 0xff);
    }
    return true;
}

inline std::vector<unsigned char> make_instance_message(const std::vector<const std::vector<unsigned char>*>& parts,
                                                        unsigned char reliability, std::int32_t sequence) {
    std::vector<unsigned char> result;
    make_instance_message_into(result, parts, reliability, sequence);
    return result;
}

inline std::vector<unsigned char> make_instance_message(const std::vector<std::vector<unsigned char>>& universals,
                                                        unsigned char reliability, std::int32_t sequence) {
    std::vector<const std::vector<unsigned char>*> parts;
    parts.reserve(universals.size());
    for (const auto& universal : universals) parts.push_back(&universal);
    return make_instance_message(parts, reliability, sequence);
}

// A reliable-ordered instance message's Naval ordered counter, in place:
// it sits before the CRC, outside what the CRC covers, so one message built
// for every client takes each client's counter without being built again.
inline void set_instance_sequence(std::vector<unsigned char>& message, std::int32_t sequence) {
    const auto value = static_cast<std::uint32_t>(sequence);
    for (int byte = 0; byte < 4; ++byte) {
        message[2 + static_cast<std::size_t>(byte)] = static_cast<unsigned char>((value >> (8 * byte)) & 0xff);
    }
}

// Hands a message to RakNet, which queues it and packs the queued messages
// into datagrams up to the MTU on its own thread (ReliabilityLayer::Update):
// events sent in one step reach a client in a few datagrams, not one each.
// Nothing here flushes per message.
inline void send_message(RakNet::RakPeerInterface* peer, const RakNet::RakNetGUID& recipient,
                         const std::vector<unsigned char>& message, PacketReliability reliability) {
    if (message.empty()) return;  // make_instance_message refused an oversized frame
    // The 20 Hz transform stream (UNRELIABLE_SEQUENCED) has its own ordering
    // channel. On channel 0 RakNet sequenced it behind the RELIABLE_ORDERED
    // fire/hit/sync messages, so a delayed or resent broadside packet held
    // every ship's position: the client extrapolated, then the enemy jumped
    // (the enemy visibly jumps when the player fires).
    // It also goes out at IMMEDIATE_PRIORITY, ahead of the per-ball reliable
    // hit, statistic and sync bursts queued at HIGH_PRIORITY, so a broadside
    // does not delay the next transform. IMMEDIATE_PRIORITY only wakes
    // RakNet's thread at once (RakPeer::SendBuffered); the step's reliable
    // events, queued before it, go out in the same datagrams.
    const char channel = reliability == UNRELIABLE_SEQUENCED ? 1 : 0;
    peer->Send(reinterpret_cast<const char*>(message.data()), static_cast<int>(message.size()),
               reliability == UNRELIABLE_SEQUENCED ? IMMEDIATE_PRIORITY : HIGH_PRIORITY, reliability, channel,
               recipient, false);
}

}  // namespace naval::instance
