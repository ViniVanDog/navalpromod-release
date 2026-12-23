// Headless battle client for development: joins the battle listener the way
// the game client does, spawns, sends idle SHIP_INPUT at 20 Hz, fires
// broadsides and prints what the server sends back (hit logs, ship events).
// It lets the server be exercised without the Wine/Proton client; it is not
// a protocol authority (the real client is).
//
//   bash tools/battle_probe/build.sh
//   tools/battle_probe/bin/battle-probe --port 27960 --name Ana --bind 127.0.0.2 \
//       --password <instanceId>|<campaignId> --fire-every 8 --side 1 --distance 400 --seconds 40
// Ported from the main (open-world) repository's tools/battle_probe for the
// Promod tests (tools/e2e_round.py).
#include <algorithm>
#include "RakPeerInterface.h"
#include "MessageIdentifiers.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr unsigned char kInstanceJoinInfo = 159;
constexpr unsigned char kInstanceJoinAccept = 161;
constexpr unsigned char kInstanceMessage = 163;
constexpr unsigned char kReliableOrdered = 3;
constexpr unsigned char kUnreliableSequenced = 1;

void put_u16(std::vector<unsigned char>& out, std::uint16_t v) {
    out.push_back(v & 0xff);
    out.push_back(v >> 8);
}
void put_u32(std::vector<unsigned char>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back((v >> (8 * i)) & 0xff);
}
void put_f32(std::vector<unsigned char>& out, float v) {
    std::uint32_t bits;
    std::memcpy(&bits, &v, 4);
    put_u32(out, bits);
}
std::uint32_t get_u32(const unsigned char* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
float get_f32(const unsigned char* p) {
    const std::uint32_t bits = get_u32(p);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}
std::uint32_t crc32(const unsigned char* data, std::size_t size) {
    std::uint32_t value = 0xffffffffU;
    for (std::size_t i = 0; i < size; ++i) {
        value ^= data[i];
        for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ (0xedb88320U & (-(value & 1U)));
    }
    return value ^ 0xffffffffU;
}
// .NET BinaryReader string: 7-bit length, UTF-8 bytes.
void put_string(std::vector<unsigned char>& out, const std::string& text) {
    std::size_t size = text.size();
    do {
        unsigned char byte = size & 0x7f;
        size >>= 7;
        out.push_back(byte | (size ? 0x80 : 0));
    } while (size);
    out.insert(out.end(), text.begin(), text.end());
}
bool get_string(const unsigned char*& p, const unsigned char* end, std::string& text) {
    std::size_t size = 0;
    int shift = 0;
    while (p < end) {
        const unsigned char byte = *p++;
        size |= static_cast<std::size_t>(byte & 0x7f) << shift;
        if (!(byte & 0x80)) break;
        shift += 7;
    }
    if (p + size > end) return false;
    text.assign(reinterpret_cast<const char*>(p), size);
    p += size;
    return true;
}

struct Options {
    unsigned short port = 60000;
    std::string host = "127.0.0.1";
    std::string bind;  // local address to send from (the battle takes a name only from the IP that joined the lobby)
    std::string password = "local-battle|local-campaign";
    std::string name = "probe";
    float fire_every = 8.0f;
    float first_fire = 4.0f;
    int side = 1;
    float distance = 400.0f;
    int bullet = 0;
    float seconds = 30.0f;
    int sail = 0;
    float rudder = 0.0f;
    float surrender_at = -1.0f;
    float repair_at = -1.0f;  // hull repair (USE_REPAIR_KIT, ARMOR_FRONT) at this time
    int init_action = 0;
    // --fuzz N: once spawned, N malformed client frames every 50 ms (a
    // robustness test of the game layer); --fuzz-seed picks them.
    int fuzz = 0;
    unsigned fuzz_seed = 1;
    // The client renders ships max(RTT, 0.1 s) behind its clock
    // (ClientShipController); on loopback RTT is ~0.
    float render_delay = 0.1f;
    // --join-delay S: wait S seconds after the connection is accepted before
    // joining, as the game does while Unity loads the battle (its join waits
    // for the main thread; a cold load can take 6 s).
    float join_delay = 0.0f;
};

}  // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    Options o;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i], v = argv[i + 1];
        if (a == "--port") o.port = static_cast<unsigned short>(std::stoi(v));
        else if (a == "--host") o.host = v;
        else if (a == "--bind") o.bind = v;
        else if (a == "--password") o.password = v;
        else if (a == "--name") o.name = v;
        else if (a == "--fire-every") o.fire_every = std::stof(v);
        else if (a == "--first-fire") o.first_fire = std::stof(v);
        else if (a == "--side") o.side = std::stoi(v);
        else if (a == "--distance") o.distance = std::stof(v);
        else if (a == "--bullet") o.bullet = std::stoi(v);
        else if (a == "--seconds") o.seconds = std::stof(v);
        else if (a == "--render-delay") o.render_delay = std::stof(v);
        else if (a == "--join-delay") o.join_delay = std::stof(v);
        else if (a == "--sail") o.sail = std::stoi(v);
        else if (a == "--rudder") o.rudder = std::stof(v);
        else if (a == "--surrender-at") o.surrender_at = std::stof(v);
        else if (a == "--repair-at") o.repair_at = std::stof(v);
        else if (a == "--init-action") o.init_action = std::stoi(v);
        else if (a == "--fuzz") o.fuzz = std::stoi(v);
        else if (a == "--fuzz-seed") o.fuzz_seed = static_cast<unsigned>(std::stoul(v));
        else { std::cerr << "unknown " << a << "\n"; return 2; }
    }

    RakNet::RakPeerInterface* peer = RakNet::RakPeerInterface::GetInstance();
    RakNet::SocketDescriptor socket(0, o.bind.empty() ? nullptr : o.bind.c_str());
    if (const auto startup = peer->Startup(1, &socket, 1); startup != RakNet::RAKNET_STARTED) {
        std::cout << "Startup failed (" << static_cast<int>(startup) << ") binding " << (o.bind.empty() ? "*" : o.bind) << "\n";
        RakNet::RakPeerInterface::DestroyInstance(peer);
        return 1;
    }
    if (const auto attempt = peer->Connect(o.host.c_str(), o.port, o.password.data(), static_cast<int>(o.password.size()));
        attempt != RakNet::CONNECTION_ATTEMPT_STARTED) {
        std::cout << "Connect failed (" << static_cast<int>(attempt) << ")\n";
        peer->Shutdown(0);
        RakNet::RakPeerInterface::DestroyInstance(peer);
        return 1;
    }
    std::cout << "Connecting to " << o.host << ":" << o.port << " from " << peer->GetMyBoundAddress().ToString(true)
              << "\n";
    RakNet::SystemAddress server;
    bool connected = false;
    std::int32_t sequence = 0;
    std::int32_t own_scene = -1;
    bool spawned = false;
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    bool reported_waiting = false;
    std::map<std::int32_t, float> bullet_launched_at;
    std::map<std::string, int> seen;
    int hits = 0, misses = 0, penetrated = 0;
    // Link quality as the client feels it: bytes in, and the longest silence
    // between instance messages once spawned (RakNetClient shows "Poor
    // connection" after 0.5 s without one).
    std::uint64_t bytes_in = 0, instance_packets = 0;
    float max_gap = 0.0f;
    int gaps_over_half_second = 0;
    // Gap histogram, ms: <60, 60-80, 80-120, 120-250, 250-500, >500.
    int gap_buckets[6] = {0, 0, 0, 0, 0, 0};
    std::chrono::steady_clock::time_point last_instance_at{};
    float damage_dealt = 0.0f;

    // Interpolation margin as PositionInterpolator would see it. The client
    // clock is modelled as the server clock minus the smallest observed
    // (arrival - stamp); render time = clock - render_delay. Whenever render
    // time passes the newest sample the client extrapolates (height, pitch
    // and roll frozen) and later blends back: the "timenudge" wobble.
    struct Stream {
        const char* name;
        float newest = -1.0f;            // newest server stamp received
        double last_arrival = -1.0;      // local seconds
        std::vector<float> gaps_ms;      // arrival gaps between new stamps
        double extrapolating_s = 0.0, observed_s = 0.0;
        int entries = 0;
        bool extrapolating = false;
        float worst_overrun_ms = 0.0f;
    };
    Stream others{"others"}, own{"own"};
    float own_motion_t = -1.0f, own_y = 0.0f, own_pitch = 0.0f, own_roll = 0.0f;
    float own_rate_max[3] = {0, 0, 0}, own_rate_at[3] = {0, 0, 0};
    double clock_offset = 1e9;          // min(arrival - stamp)
    double last_meter_at = -1.0;
    auto local_seconds = [&] { return std::chrono::duration<double>(Clock::now() - started).count(); };
    auto receive_stamp = [&](Stream& stream, float stamp) {
        const double at = local_seconds();
        clock_offset = std::min(clock_offset, at - static_cast<double>(stamp));
        if (stamp <= stream.newest) return;
        if (stream.last_arrival >= 0.0) stream.gaps_ms.push_back(static_cast<float>((at - stream.last_arrival) * 1000.0));
        stream.last_arrival = at;
        stream.newest = stamp;
    };
    auto meter = [&](Stream& stream, double at, double dt) {
        if (stream.newest < 0.0f || clock_offset > 1e8) return;
        const double render = at - clock_offset - o.render_delay;
        const bool over = render > stream.newest;
        stream.observed_s += dt;
        if (over) {
            stream.extrapolating_s += dt;
            stream.worst_overrun_ms = std::max(stream.worst_overrun_ms, static_cast<float>((render - stream.newest) * 1000.0));
            if (!stream.extrapolating) ++stream.entries;
        }
        stream.extrapolating = over;
    };

    auto send_universal = [&](const std::vector<unsigned char>& universal, bool reliable) {
        std::vector<unsigned char> body;
        put_u16(body, static_cast<std::uint16_t>(universal.size()));
        body.insert(body.end(), universal.begin(), universal.end());
        std::vector<unsigned char> frame{kInstanceMessage,
                                         reliable ? kReliableOrdered : kUnreliableSequenced};
        if (reliable) put_u32(frame, static_cast<std::uint32_t>(sequence++));
        put_u32(frame, crc32(body.data(), body.size()));
        frame.insert(frame.end(), body.begin(), body.end());
        peer->Send(reinterpret_cast<const char*>(frame.data()), static_cast<int>(frame.size()),
                   HIGH_PRIORITY, reliable ? RELIABLE_ORDERED : UNRELIABLE_SEQUENCED, 0, server,
                   false);
    };
    auto send_event = [&](std::int32_t type, const std::vector<unsigned char>& context) {
        std::vector<unsigned char> u{1, 5};
        put_u32(u, type);
        put_u32(u, static_cast<std::uint32_t>(own_scene));
        put_u32(u, static_cast<std::uint32_t>(context.size()));
        u.insert(u.end(), context.begin(), context.end());
        send_universal(u, true);
    };
    // Malformed frames from a logged-in client: ship events of every type with
    // wrong lengths and edge-case floats, other handlers and actions, bad
    // SHIP_INPUT, and raw 163 frames with a wrong envelope (CRC, lengths).
    std::mt19937 fuzz_rng(o.fuzz_seed);
    long long fuzz_sent = 0;
    auto fuzz_byte = [&]() { return static_cast<unsigned char>(fuzz_rng() & 0xff); };
    auto fuzz_float = [&]() {
        static const float edge[] = {
            std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::denorm_min(), -std::numeric_limits<float>::denorm_min(),
            std::numeric_limits<float>::min(), std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
            0.0f, -0.0f, 1e-30f, 1e30f, -1e30f, 1e7f, 2.5e9f, -2.5e9f, 65536.0f, 1.0f, -1.0f, 90.0f, 5000.0f};
        if (fuzz_rng() % 3 == 0) {
            float random;
            const std::uint32_t bits = fuzz_rng();
            std::memcpy(&random, &bits, 4);
            return random;
        }
        return edge[fuzz_rng() % (sizeof(edge) / sizeof(edge[0]))];
    };
    auto fuzz_content = [&](std::vector<unsigned char>& out, std::size_t length) {
        while (out.size() < length) {
            if (fuzz_rng() % 2 && length - out.size() >= 4) put_f32(out, fuzz_float());
            else out.push_back(fuzz_byte());
        }
        out.resize(length);
    };
    auto send_fuzz = [&]() {
        static const std::size_t sizes[] = {0, 1, 2, 3, 4, 5, 8, 12, 16, 24, 25, 33, 48, 49, 50, 64, 200, 1000};
        const unsigned kind = fuzz_rng() % 7;
        ++fuzz_sent;
        if (kind == 6) {  // a FIRE laid out right (49 bytes, side 0-4, every deck) with edge-case floats
            std::vector<unsigned char> fire{static_cast<unsigned char>(fuzz_rng() % 5)};
            put_u16(fire, 0xffff);
            for (int i = 0; i < 6; ++i) put_f32(fire, fuzz_rng() % 3 ? fuzz_float() : 100.0f);
            fire.push_back(static_cast<unsigned char>(fuzz_rng() % 8));  // bullet
            fire.push_back(static_cast<unsigned char>(fuzz_rng() % 4));  // mode
            fire.push_back(static_cast<unsigned char>(fuzz_rng() % 4));  // distribution
            fire.push_back(fuzz_byte());
            put_u16(fire, static_cast<std::uint16_t>(fuzz_rng()));
            for (int i = 0; i < 16; ++i) fire.push_back(fuzz_byte());
            send_event(0, fire);
        } else if (kind <= 2) {  // a ship event: any type, length near or far from its own
            std::vector<unsigned char> context;
            fuzz_content(context, sizes[fuzz_rng() % (sizeof(sizes) / sizeof(sizes[0]))]);
            const std::int32_t type = fuzz_rng() % 8 == 0 ? static_cast<std::int32_t>(fuzz_rng())
                                                           : static_cast<std::int32_t>(fuzz_rng() % 128);
            std::vector<unsigned char> u{1, 5};
            put_u32(u, static_cast<std::uint32_t>(type));
            put_u32(u, fuzz_rng() % 4 ? static_cast<std::uint32_t>(own_scene) : fuzz_rng());
            // The declared context length: right, or wrong.
            put_u32(u, fuzz_rng() % 4 ? static_cast<std::uint32_t>(context.size()) : fuzz_rng());
            u.insert(u.end(), context.begin(), context.end());
            send_universal(u, fuzz_rng() % 2);
        } else if (kind == 3) {  // SHIP_INPUT with edge-case floats and any length
            std::vector<unsigned char> input{1, 10};
            fuzz_content(input, 2 + sizes[fuzz_rng() % (sizeof(sizes) / sizeof(sizes[0]))]);
            if (fuzz_rng() % 2 && input.size() >= 27) {
                std::vector<unsigned char> floats;
                for (int i = 0; i < 6; ++i) put_f32(floats, fuzz_float());
                std::copy(floats.begin(), floats.begin() + 4, input.begin() + 2);
                std::copy(floats.begin() + 4, floats.begin() + 8, input.begin() + 7);
                std::copy(floats.begin() + 8, floats.begin() + 12, input.begin() + 17);
            }
            send_universal(input, false);
        } else if (kind == 4) {  // any handler and action
            std::vector<unsigned char> u{static_cast<unsigned char>(fuzz_rng() % 16), fuzz_byte()};
            fuzz_content(u, 2 + sizes[fuzz_rng() % (sizeof(sizes) / sizeof(sizes[0]))]);
            send_universal(u, fuzz_rng() % 2);
        } else {  // a raw 163 frame with a wrong envelope
            std::vector<unsigned char> frame{kInstanceMessage, fuzz_byte()};
            const std::size_t body = sizes[fuzz_rng() % (sizeof(sizes) / sizeof(sizes[0]))];
            std::vector<unsigned char> rest;
            fuzz_content(rest, body);
            if (fuzz_rng() % 2 && rest.size() >= 6) {  // a right CRC over a wrong u16 length
                rest[4] = fuzz_byte();
                rest[5] = fuzz_byte();
                const std::uint32_t crc = crc32(rest.data() + 4, rest.size() - 4);
                for (int i = 0; i < 4; ++i) rest[i] = static_cast<unsigned char>(crc >> (8 * i));
            }
            frame.insert(frame.end(), rest.begin(), rest.end());
            peer->Send(reinterpret_cast<const char*>(frame.data()), static_cast<int>(frame.size()), HIGH_PRIORITY,
                       fuzz_rng() % 2 ? RELIABLE_ORDERED : UNRELIABLE, 0, server, false);
        }
    };
    auto handle_universal = [&](const unsigned char* u, std::size_t size) {
        if (size < 2) return;
        const int handler = u[0], action = u[1];
        const unsigned char* c = u + 2;
        const unsigned char* end = u + size;
        std::string key = std::to_string(handler) + "/" + std::to_string(action);
        if (handler == 1 && action == 5 && size >= 14) {
            const std::int32_t type = static_cast<std::int32_t>(get_u32(c));
            const std::int32_t scene = static_cast<std::int32_t>(get_u32(c + 4));
            key += " event " + std::to_string(type);
            const unsigned char* ctx = c + 12;
            if (type == 4 && ctx + 51 <= end) {
                const auto id = static_cast<std::int32_t>(get_u32(ctx + 47));
                bullet_launched_at[id] = std::chrono::duration<float>(Clock::now() - started).count();
            } else if (type == 48) {
                // ShootLoggerMessage
                const unsigned char* p = ctx;
                p += 4;
                const bool water = *p++;
                p += 1;
                const auto bullet_id = static_cast<std::int32_t>(get_u32(p));
                p += 4;
                std::string object;
                get_string(p, end, object);
                p += 12;
                const std::int32_t hit_scene = static_cast<std::int32_t>(get_u32(p));
                p += 4;
                const bool pen = *p++;
                const float dmg = get_f32(p);
                p += 4;
                std::string cannon;
                get_string(p, end, cannon);
                p += 4 + 1 + 4;
                const int slot = *p++;
                p += 1;
                const int damage_type = *p++;
                const float flight_time = get_f32(p);
                p += 4;
                const float angle = get_f32(p);
                const float penetration = get_f32(p + 4);
                const float thickness = get_f32(p + 8);
                const float final_thickness = get_f32(p + 12);
                p += 16;
                std::int32_t entries = static_cast<std::int32_t>(get_u32(p));
                p += 4;
                if (water) {
                    ++misses;
                } else {
                    ++hits;
                    penetrated += pen ? 1 : 0;
                    std::cout << "HIT scene=" << hit_scene << " " << object << " slot=" << slot
                              << " type=" << damage_type << " pen=" << pen << " dmg=" << dmg
                              << " angle=" << angle << " penetration=" << penetration
                              << " thickness=" << thickness << "/" << final_thickness
                              << " flight=" << flight_time << " since-launch="
                              << (bullet_launched_at.count(bullet_id)
                                  ? std::chrono::duration<float>(Clock::now() - started).count() - bullet_launched_at[bullet_id] : -1.0f)
                              << " entries=";
                    for (int e = 0; e < entries && p + 5 <= end; ++e, p += 5) {
                        std::cout << "(" << static_cast<int>(p[4]) << ":" << get_f32(p) << ")";
                        damage_dealt += get_f32(p);
                    }
                    std::cout << "\n";
                }
            } else if (type == 40 && ctx + 8 <= end) {
                // SHIP_SINKING: (above, underwater) holes per board: front, back, left, right.
                std::cout << "HOLES scene=" << scene << " above/under";
                for (int b = 0; b < 4; ++b) std::cout << " " << int(ctx[2 * b]) << "/" << int(ctx[2 * b + 1]);
                std::cout << "\n";
            } else if (type != 4 && type != 26 && type != 9) {
                std::cout << "EVENT " << type << " scene=" << scene << " bytes=" << (size - 14)
                          << "\n";
            }
        }
        if (handler == 1 && (action == 6 || action == 7) && size >= 6) {
            receive_stamp(action == 6 ? others : own, get_f32(c));
        }
        if (handler == 1 && action == 7 && size >= 2 + 4 + 1 + 24) {
            // Own HQ transform: watch for step changes in height, pitch and
            // roll (a "bounce") beyond what one 50 ms step of swell makes.
            const unsigned char* q = c + 4;
            q += (*q & 0x80) ? 2 : 1;   // packed scene id
            if (q + 24 <= end) {
                const float y = get_f32(q + 4), pitch = get_f32(q + 12), roll = get_f32(q + 20);
                const float t = get_f32(c);
                if (own_motion_t >= 0.0f && t > own_motion_t) {
                    const float dt = t - own_motion_t;
                    auto wrap = [](float d) { while (d > 180.0f) d -= 360.0f; while (d < -180.0f) d += 360.0f; return d; };
                    const float rates[3] = {std::fabs(y - own_y) / dt, std::fabs(wrap(pitch - own_pitch)) / dt,
                                            std::fabs(wrap(roll - own_roll)) / dt};
                    for (int i = 0; i < 3; ++i) {
                        if (rates[i] > own_rate_max[i]) { own_rate_max[i] = rates[i]; own_rate_at[i] = t; }
                    }
                }
                own_motion_t = t; own_y = y; own_pitch = pitch; own_roll = roll;
            }
        }
        if (handler == 0 && action == 13 && !spawned) {
            std::cout << "INFO_PLAYERS received; requesting spawn\n";
            send_universal(std::vector<unsigned char>{2, static_cast<unsigned char>(o.init_action)}, true);
        }
        if (handler == 1 && action == 12 && size >= 6) {
            own_scene = static_cast<std::int32_t>(get_u32(c));
            spawned = true;
            std::cout << "Own scene " << own_scene << "\n";
        }
        if (handler == 0 && action == 15 && size >= 15) {
            std::cout << "INFO_TIME mode=" << static_cast<std::int32_t>(get_u32(c + 8))
                      << " win=" << static_cast<int>(static_cast<signed char>(c[12])) << "\n";
        }
        if (handler == 0 && action == 17 && size >= 7) {
            // CP_UPDATE: whether the Leave button is enabled, and its countdown.
            std::cout << "CP_UPDATE leave=" << static_cast<int>(c[0]) << " seconds=" << get_f32(c + 1) << "\n";
        }
        if (handler == 0 && action == 14) {
            std::cout << "INFO_PLAYER update\n";
        }
        if (handler == 1 && action == 4 && size >= 6) {
            std::cout << "SHIP_REMOVE scene=" << static_cast<std::int32_t>(get_u32(c)) << "\n";
        }
        ++seen[key];
    };

    auto next_input = started;
    float next_fire = o.first_fire;
    Clock::time_point spawned_at{};
    bool bullet_sent = false;
    bool surrender_sent = false;
    bool repair_sent = false;
    Clock::time_point join_due{};
    bool join_pending = false;
    while (std::chrono::duration<float>(Clock::now() - started).count() < o.seconds) {
        if (join_pending && Clock::now() >= join_due) {
            join_pending = false;
            std::vector<unsigned char> join{kInstanceJoinInfo};
            put_string(join, o.name);
            peer->Send(reinterpret_cast<const char*>(join.data()), static_cast<int>(join.size()),
                       HIGH_PRIORITY, RELIABLE_ORDERED, 0, server, false);
            std::cout << "Connected; joined as " << o.name << "\n";
        }
        for (RakNet::Packet* packet = peer->Receive(); packet;
             peer->DeallocatePacket(packet), packet = peer->Receive()) {
            const unsigned char id = packet->data[0];
            bytes_in += packet->length;
            if (id == kInstanceMessage && spawned) {
                const auto at = std::chrono::steady_clock::now();
                if (last_instance_at != std::chrono::steady_clock::time_point{}) {
                    const float gap = std::chrono::duration<float>(at - last_instance_at).count();
                    max_gap = std::max(max_gap, gap);
                    gaps_over_half_second += gap > 0.5f ? 1 : 0;
                    const float ms = gap * 1000.0f;
                    ++gap_buckets[ms < 60 ? 0 : ms < 80 ? 1 : ms < 120 ? 2 : ms < 250 ? 3 : ms < 500 ? 4 : 5];
                }
                last_instance_at = at;
                ++instance_packets;
            }
            if (id == ID_CONNECTION_REQUEST_ACCEPTED) {
                server = packet->systemAddress;
                connected = true;
                join_due = Clock::now() + std::chrono::milliseconds(static_cast<int>(o.join_delay * 1000.0f));
                join_pending = true;
                if (o.join_delay > 0.0f) std::cout << "Connected; joining in " << o.join_delay << " s\n";
            } else if (id == ID_ALREADY_CONNECTED && !connected) {
                // A repeated handshake packet answered while the first is
                // still being accepted (seen under load): not an end. The
                // accept (or the timeout) decides.
                std::cout << "Already connecting; waiting for the accept\n";
            } else if (id == ID_CONNECTION_ATTEMPT_FAILED || id == ID_INVALID_PASSWORD ||
                       id == ID_DISCONNECTION_NOTIFICATION || id == ID_CONNECTION_LOST ||
                       id == ID_NO_FREE_INCOMING_CONNECTIONS || id == ID_CONNECTION_BANNED ||
                       id == ID_ALREADY_CONNECTED || id == ID_INCOMPATIBLE_PROTOCOL_VERSION ||
                       id == ID_IP_RECENTLY_CONNECTED) {
                std::cout << "Connection ended (id " << static_cast<int>(id) << ")\n";
                peer->Shutdown(0);
                RakNet::RakPeerInterface::DestroyInstance(peer);
                return 1;
            } else if (id == kInstanceJoinAccept) {
                std::cout << "Join accepted\n";
            } else if (id == kInstanceMessage && packet->length > 6) {
                const unsigned char* p = packet->data + 2;
                if (packet->data[1] == kReliableOrdered) p += 4;
                p += 4;  // CRC
                const unsigned char* end = packet->data + packet->length;
                while (p + 3 <= end) {
                    p += 1;  // unsplit marker
                    const std::size_t size = p[0] | (p[1] << 8);
                    p += 2;
                    if (p + size > end) break;
                    handle_universal(p, size);
                    p += size;
                }
            }
        }
        const auto now = Clock::now();
        {
            const double at = local_seconds();
            if (spawned_at != Clock::time_point{}
                && std::chrono::duration<float>(now - spawned_at).count() > 5.0f && last_meter_at >= 0.0) {
                meter(others, at, at - last_meter_at);
                meter(own, at, at - last_meter_at);
            }
            last_meter_at = at;
        }
        if (connected && spawned && now >= next_input) {
            if (spawned_at == Clock::time_point{}) spawned_at = now;
            next_input = now + std::chrono::milliseconds(50);
            std::vector<unsigned char> input{1, 10};
            put_f32(input, o.rudder);
            input.push_back(static_cast<unsigned char>(o.sail));
            put_f32(input, 0.0f);
            put_f32(input, 0.0f);
            input.push_back(0);
            input.push_back(0);
            put_f32(input, 0.0f);
            put_f32(input, 0.0f);
            put_u16(input, 0);
            send_universal(input, false);
            const float since = std::chrono::duration<float>(now - spawned_at).count();
            if (o.fuzz > 0 && since >= 1.0f) {
                for (int i = 0; i < o.fuzz; ++i) send_fuzz();
            }
            if (o.surrender_at >= 0.0f && !surrender_sent && since >= o.surrender_at) {
                send_event(68, std::vector<unsigned char>{0});  // SHIP_START_SURRENDER
                surrender_sent = true;
                std::cout << "SHIP_START_SURRENDER sent at " << since << " s\n";
            }
            if (o.repair_at >= 0.0f && !repair_sent && since >= o.repair_at) {
                send_event(7, std::vector<unsigned char>{5});  // USE_REPAIR_KIT, SlotId ARMOR_FRONT
                repair_sent = true;
                std::cout << "USE_REPAIR_KIT hull sent at " << since << " s\n";
            }
            if (o.bullet != 0 && !bullet_sent && since >= 1.0f) {
                // CHANGE_BULLET: [BulletType, SIDE]
                send_event(6, std::vector<unsigned char>{static_cast<unsigned char>(o.bullet),
                                                         static_cast<unsigned char>(o.side)});
                bullet_sent = true;
                std::cout << "CHANGE_BULLET " << o.bullet << " sent\n";
            }
            if (o.fire_every > 0.0f && since >= next_fire) {
                next_fire += o.fire_every;
                std::vector<unsigned char> fire;
                fire.push_back(static_cast<unsigned char>(o.side));
                put_u16(fire, 0xffff);
                put_f32(fire, since);
                put_f32(fire, o.distance);
                put_f32(fire, o.distance);
                put_f32(fire, 20.0f);
                put_f32(fire, 0.0f);
                put_f32(fire, 1.0f);
                fire.push_back(static_cast<unsigned char>(o.bullet));
                fire.push_back(0);  // FireMode.All
                fire.push_back(1);  // Rolling_Front
                fire.push_back(0);
                put_u16(fire, 0);
                fire.insert(fire.end(), 16, 0);
                send_event(0, fire);
                std::cout << "FIRE sent at " << since << " s\n";
            }
        }
        if (!connected && !reported_waiting && Clock::now() - started > std::chrono::seconds(8)) {
            reported_waiting = true;  // RakNet gives up after its own attempts; say so meanwhile
            std::cout << "Not connected after 8 s (state " << static_cast<int>(peer->GetConnectionState(
                RakNet::SystemAddress(o.host.c_str(), o.port))) << ")\n";
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (o.fuzz > 0) std::cout << "Fuzz: sent=" << fuzz_sent << "\n";
    std::cout << "Summary: hits=" << hits << " penetrated=" << penetrated << " misses=" << misses
              << " damage-entries-total=" << damage_dealt << "\n";
    const float spawned_for = spawned_at == Clock::time_point{}
        ? 0.0f : std::chrono::duration<float>(Clock::now() - spawned_at).count();
    std::cout << "Link: spawned-seconds=" << spawned_for << " bytes-in=" << bytes_in
              << " kbit/s=" << (spawned_for > 0 ? bytes_in * 8.0f / 1000.0f / spawned_for : 0.0f)
              << " instance-packets/s=" << (spawned_for > 0 ? instance_packets / spawned_for : 0.0f)
              << " max-gap-ms=" << max_gap * 1000.0f << " gaps-over-500ms=" << gaps_over_half_second
              << " gaps-ms[<60,60-80,80-120,120-250,250-500,>500]=" << gap_buckets[0] << ","
              << gap_buckets[1] << "," << gap_buckets[2] << "," << gap_buckets[3] << ","
              << gap_buckets[4] << "," << gap_buckets[5]
              << "\n  messages:";
    for (const auto& [key, count] : seen) std::cout << " [" << key << "]=" << count;
    std::cout << "\n";
    for (Stream* stream : {&others, &own}) {
        auto gaps = stream->gaps_ms;
        std::sort(gaps.begin(), gaps.end());
        auto pct = [&](double q) { return gaps.empty() ? 0.0f : gaps[std::min(gaps.size() - 1, static_cast<std::size_t>(q * gaps.size()))]; };
        std::cout << "Interp " << stream->name << ": samples=" << gaps.size() + (stream->newest >= 0 ? 1 : 0)
                  << " gap-ms p50=" << pct(0.5) << " p95=" << pct(0.95) << " p99=" << pct(0.99)
                  << " max=" << (gaps.empty() ? 0.0f : gaps.back())
                  << " extrapolating=" << (stream->observed_s > 0 ? 100.0 * stream->extrapolating_s / stream->observed_s : 0.0)
                  << "% entries=" << stream->entries << " worst-overrun-ms=" << stream->worst_overrun_ms
                  << " render-delay=" << o.render_delay << "\n";
    }
    std::cout << "Own motion max rate: y=" << own_rate_max[0] << " m/s at t=" << own_rate_at[0]
              << " pitch=" << own_rate_max[1] << " deg/s at t=" << own_rate_at[1]
              << " roll=" << own_rate_max[2] << " deg/s at t=" << own_rate_at[2] << "\n";
    peer->Shutdown(100);
    RakNet::RakPeerInterface::DestroyInstance(peer);
    return 0;
}
