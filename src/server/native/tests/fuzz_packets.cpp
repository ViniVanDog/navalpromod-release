// libFuzzer target for what the battle server reads from the network before
// a client is trusted: the instance frame (parse_instance_message), the ship
// events, inputs and chat lines in it, a join's name (read_dotnet_string) and
// the chat filter (battle_guard.h). Built by fuzz.sh with clang; not part of
// the server build. The battle server's own file is included, so its
// internal parsers are the ones fuzzed.
#define main promod_battle_main
#include "../local_battle.cpp"
#undef main

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <vector>

constexpr unsigned char kInstanceMessageId = 163;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;
    // The first byte picks the reader; the rest is the input.
    const unsigned char pick = data[0];
    std::vector<unsigned char> bytes(data + 1, data + size);
    RakNet::Packet packet{};
    packet.data = bytes.data();
    packet.length = static_cast<unsigned int>(bytes.size());
    switch (pick % 4) {
    case 0: {
        // A client frame, and everything the server decodes from it.
        const ReceivedUniversal received = parse_instance_message(&packet);
        if (received.valid) {
            ReceivedShipEvent event;
            (void) decode_ship_event(received, event);
            naval::ShipControl control{};
            (void) decode_ship_input(received, control);
            std::string text;
            if (decode_chat_text(received.content, received.content_length, text)) {
                (void) naval::guard::contains_link(text);
                (void) naval::guard::chat_display_text(text);
            }
        }
        // The same bytes as a frame with a right CRC and length, so the
        // fuzzer gets past both: [id][reliability][counter if ordered][crc]
        // [u16 length][handler action content...].
        if (bytes.size() >= 2) {
            std::vector<unsigned char> framed{kInstanceMessageId, bytes[0]};
            if (bytes[0] == kReliableOrdered) framed.insert(framed.end(), 4, 0);
            const std::size_t universal = std::min<std::size_t>(bytes.size() - 1, 0xffff);
            std::vector<unsigned char> body{static_cast<unsigned char>(universal & 0xff),
                                            static_cast<unsigned char>(universal >> 8)};
            body.insert(body.end(), bytes.begin() + 1, bytes.begin() + 1 + static_cast<std::ptrdiff_t>(universal));
            const std::uint32_t crc = naval_crc32(body);
            for (int i = 0; i < 4; ++i) framed.push_back(static_cast<unsigned char>(crc >> (8 * i)));
            framed.insert(framed.end(), body.begin(), body.end());
            RakNet::Packet fixed{};
            fixed.data = framed.data();
            fixed.length = static_cast<unsigned int>(framed.size());
            const ReceivedUniversal again = parse_instance_message(&fixed);
            if (again.valid) {
                ReceivedShipEvent event;
                (void) decode_ship_event(again, event);
                naval::ShipControl control{};
                (void) decode_ship_input(again, control);
                std::string text;
                if (decode_chat_text(again.content, again.content_length, text)) {
                    (void) naval::guard::contains_link(text);
                    (void) naval::guard::chat_display_text(text);
                }
            }
        }
        break;
    }
    case 1: {
        // A join's name, then the name checks.
        const std::string name = read_dotnet_string(&packet);
        (void) naval::guard::valid_joined_name(name);
        (void) naval::guard::field_text(name);
        break;
    }
    case 2: {
        // Chat text straight into the filter.
        const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        (void) naval::guard::contains_link(text);
        (void) naval::guard::chat_display_text(text);
        (void) naval::guard::field_text(text);
        (void) naval::guard::names_equal(text, "Ana");
        break;
    }
    default: {
        // A roster, as the lobby writes it.
        std::istringstream input(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        std::vector<RosterEntry> roster;
        std::string error;
        (void) parse_roster(input, roster, error, false, true);
        break;
    }
    }
    return 0;
}
