// Tests of the battle server's RakNet patches that need real sockets
// (third_party/README.md): two captains whose game drew the same GUID both
// connect, each under a GUID of its own on the server; and what a broadside
// of reliable events costs on the wire, sent the way the battle server sends
// it (instance_message.h). No game data needed:
//   bash src/server/native/tests/raknet.sh   (after native/build.sh)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "MessageIdentifiers.h"
#include "RakPeer.h"
#include "RakPeerInterface.h"
#include "RakSleep.h"
#include "RakMemoryOverride.h"

#include "../instance_message.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr unsigned char kTestMessage = ID_USER_PACKET_ENUM;

struct Peer {
    RakNet::RakPeerInterface* peer = RakNet::RakPeerInterface::GetInstance();
    ~Peer() {
        peer->Shutdown(100);
        RakNet::RakPeerInterface::DestroyInstance(peer);
    }
};

// Every packet each peer receives within `seconds`, by message id.
void pump(std::vector<RakNet::RakPeerInterface*> peers, double seconds,
          std::map<RakNet::RakPeerInterface*, std::vector<RakNet::Packet>>& got,
          std::map<RakNet::RakPeerInterface*, std::vector<std::string>>& data) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < until) {
        for (RakNet::RakPeerInterface* peer : peers)
            for (RakNet::Packet* packet = peer->Receive(); packet;
                 peer->DeallocatePacket(packet), packet = peer->Receive()) {
                got[peer].push_back(*packet);
                data[peer].emplace_back(reinterpret_cast<const char*>(packet->data), packet->length);
            }
        RakSleep(5);
    }
}

std::vector<RakNet::Packet> with_id(const std::vector<RakNet::Packet>& packets,
                                    const std::vector<std::string>& data, unsigned char id) {
    std::vector<RakNet::Packet> out;
    for (std::size_t i = 0; i < packets.size(); ++i)
        if (!data[i].empty() && static_cast<unsigned char>(data[i][0]) == id) out.push_back(packets[i]);
    return out;
}

}  // namespace

TEST_CASE("two clients with one GUID both connect, each under a GUID of its own") {
    Peer server;
    RakNet::SocketDescriptor listen(0, "127.0.0.1");
    REQUIRE(server.peer->Startup(4, &listen, 1) == RakNet::RAKNET_STARTED);
    server.peer->SetMaximumIncomingConnections(4);
    const unsigned short port = server.peer->GetMyBoundAddress().GetPort();

    const RakNet::RakNetGUID shared(0x1234567890abcdefULL);
    Peer first, second;
    RakNet::SocketDescriptor from_first(0, "127.0.0.2"), from_second(0, "127.0.0.3");
    REQUIRE(first.peer->Startup(1, &from_first, 1) == RakNet::RAKNET_STARTED);
    REQUIRE(second.peer->Startup(1, &from_second, 1) == RakNet::RAKNET_STARTED);
    static_cast<RakNet::RakPeer*>(first.peer)->SetMyGUIDForTesting(shared);
    static_cast<RakNet::RakPeer*>(second.peer)->SetMyGUIDForTesting(shared);
    REQUIRE(first.peer->GetMyGUID() == second.peer->GetMyGUID());

    // Both at once, as two captains handed the battle together.
    REQUIRE(first.peer->Connect("127.0.0.1", port, nullptr, 0) == RakNet::CONNECTION_ATTEMPT_STARTED);
    REQUIRE(second.peer->Connect("127.0.0.1", port, nullptr, 0) == RakNet::CONNECTION_ATTEMPT_STARTED);
    std::map<RakNet::RakPeerInterface*, std::vector<RakNet::Packet>> got;
    std::map<RakNet::RakPeerInterface*, std::vector<std::string>> data;
    pump({server.peer, first.peer, second.peer}, 2.0, got, data);

    CHECK(with_id(got[first.peer], data[first.peer], ID_CONNECTION_REQUEST_ACCEPTED).size() == 1);
    CHECK(with_id(got[second.peer], data[second.peer], ID_CONNECTION_REQUEST_ACCEPTED).size() == 1);
    CHECK(with_id(got[first.peer], data[first.peer], ID_ALREADY_CONNECTED).empty());
    CHECK(with_id(got[second.peer], data[second.peer], ID_ALREADY_CONNECTED).empty());
    const auto incoming = with_id(got[server.peer], data[server.peer], ID_NEW_INCOMING_CONNECTION);
    REQUIRE(incoming.size() == 2);
    CHECK(incoming[0].guid != incoming[1].guid);
    CHECK((incoming[0].guid == shared) != (incoming[1].guid == shared));  // the first keeps its own
    CHECK(server.peer->NumberOfConnections() == 2);

    // Each client's own GUID on the server reaches that client, and only it.
    std::map<RakNet::RakNetGUID, std::string> address_of;
    for (const RakNet::Packet& packet : incoming) address_of[packet.guid] = packet.systemAddress.ToString(false);
    for (const auto& [guid, address] : address_of) {
        char message[2] = {static_cast<char>(kTestMessage), address == "127.0.0.2" ? '2' : '3'};
        server.peer->Send(message, 2, HIGH_PRIORITY, RELIABLE_ORDERED, 0, guid, false);
    }
    got.clear();
    data.clear();
    pump({server.peer, first.peer, second.peer}, 1.0, got, data);
    std::set<std::string> first_got, second_got;
    for (const std::string& d : data[first.peer])
        if (d.size() == 2 && static_cast<unsigned char>(d[0]) == kTestMessage) first_got.insert(d.substr(1));
    for (const std::string& d : data[second.peer])
        if (d.size() == 2 && static_cast<unsigned char>(d[0]) == kTestMessage) second_got.insert(d.substr(1));
    CHECK(first_got == std::set<std::string>{"2"});
    CHECK(second_got == std::set<std::string>{"3"});
}

TEST_CASE("a client that connects again from its own address is still refused while connected") {
    Peer server;
    RakNet::SocketDescriptor listen(0, "127.0.0.1");
    REQUIRE(server.peer->Startup(4, &listen, 1) == RakNet::RAKNET_STARTED);
    server.peer->SetMaximumIncomingConnections(4);
    const unsigned short port = server.peer->GetMyBoundAddress().GetPort();
    Peer client;
    RakNet::SocketDescriptor from(0, "127.0.0.4");
    REQUIRE(client.peer->Startup(1, &from, 1) == RakNet::RAKNET_STARTED);
    REQUIRE(client.peer->Connect("127.0.0.1", port, nullptr, 0) == RakNet::CONNECTION_ATTEMPT_STARTED);
    std::map<RakNet::RakPeerInterface*, std::vector<RakNet::Packet>> got;
    std::map<RakNet::RakPeerInterface*, std::vector<std::string>> data;
    pump({server.peer, client.peer}, 1.0, got, data);
    REQUIRE(with_id(got[client.peer], data[client.peer], ID_CONNECTION_REQUEST_ACCEPTED).size() == 1);
    // Stock RakNet: Connect to a system this peer is already connected to.
    CHECK(client.peer->Connect("127.0.0.1", port, nullptr, 0) == RakNet::ALREADY_CONNECTED_TO_ENDPOINT);
    CHECK(server.peer->NumberOfConnections() == 1);
}

TEST_CASE("the incoming allow-list is replaced in one step, limits kept") {
    Peer server;
    RakNet::SocketDescriptor listen(0, "127.0.0.1");
    REQUIRE(server.peer->Startup(4, &listen, 1) == RakNet::RAKNET_STARTED);
    auto* rak = static_cast<RakNet::RakPeer*>(server.peer);
    const char* first[] = {"203.0.113.1", "203.0.113.2"};
    const unsigned limits[] = {2, 3};
    server.peer->ReplaceAllowedIncomingAddresses(first, limits, 2);
    server.peer->SetIncomingConnectionsRestricted(true);
    CHECK(rak->IsIncomingAddressAllowed("203.0.113.1"));
    CHECK(rak->IsIncomingAddressAllowed("203.0.113.2"));
    CHECK_FALSE(rak->IsIncomingAddressAllowed("198.51.100.9"));
    CHECK(rak->IsIncomingAddressAllowed("127.0.0.1"));
    const char* next[] = {"203.0.113.2", "", "198.51.100.9"};
    const unsigned next_limits[] = {4, 1, 0};
    server.peer->ReplaceAllowedIncomingAddresses(next, next_limits, 3);
    CHECK_FALSE(rak->IsIncomingAddressAllowed("203.0.113.1"));
    CHECK(rak->IsIncomingAddressAllowed("203.0.113.2"));
    CHECK(rak->IsIncomingAddressAllowed("198.51.100.9"));
    server.peer->ReplaceAllowedIncomingAddresses(nullptr, nullptr, 0);
    CHECK(rak->IsIncomingAddressAllowed("198.51.100.7"));  // an empty list: the filter is off, as before
}

TEST_CASE("a substitute GUID is never this peer's, never UNASSIGNED, never one already given, and quick") {
    Peer server;
    RakNet::SocketDescriptor listen(0, "127.0.0.1");
    REQUIRE(server.peer->Startup(4, &listen, 1) == RakNet::RAKNET_STARTED);
    auto* rak = static_cast<RakNet::RakPeer*>(server.peer);
    std::set<std::uint64_t> seen;
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 20000; ++i) {
        const RakNet::RakNetGUID guid = rak->UnusedRemoteGUID();
        CHECK(guid != RakNet::UNASSIGNED_RAKNET_GUID);
        CHECK(guid != server.peer->GetMyGUID());
        seen.insert(guid.g);
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    CHECK(seen.size() == 20000);
    // Get64BitUniqueRandomNumber slept 8 ms a call on Windows; 20,000 of
    // those would take minutes.
    CHECK(seconds < 2.0);
    // Its own GUID is skipped even when the generator would give it.
    rak->SetMyGUIDForTesting(rak->UnusedRemoteGUID());
    for (int i = 0; i < 1000; ++i) CHECK(rak->UnusedRemoteGUID() != server.peer->GetMyGUID());
}

namespace {

// A UDP relay between one client and the server that counts the datagrams
// the server sends the client (RakNet's own, ACKs and pings included).
class CountingRelay {
public:
    // Packets to the client of more than `carries` bytes are lost.
    CountingRelay(const char* address, unsigned short server_port, ssize_t carries = 2048) : carries_(carries) {
        front_ = bound(address);
        back_ = bound(address);
        server_.sin_family = AF_INET;
        server_.sin_port = htons(server_port);
        inet_pton(AF_INET, "127.0.0.1", &server_.sin_addr);
        thread_ = std::thread([this] { relay(); });
    }
    ~CountingRelay() {
        stop_ = true;
        thread_.join();
        close(front_);
        close(back_);
    }
    unsigned short port() const {
        sockaddr_in local{};
        socklen_t size = sizeof(local);
        getsockname(front_, reinterpret_cast<sockaddr*>(&local), &size);
        return ntohs(local.sin_port);
    }
    std::uint64_t to_client() const { return to_client_; }
    std::uint64_t bytes_to_client() const { return bytes_to_client_; }

private:
    static int bound(const char* address) {
        const int socket_fd = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in local{};
        local.sin_family = AF_INET;
        inet_pton(AF_INET, address, &local.sin_addr);
        REQUIRE(bind(socket_fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0);
        return socket_fd;
    }
    void relay() {
        char buffer[2048];
        pollfd fds[2] = {{front_, POLLIN, 0}, {back_, POLLIN, 0}};
        while (!stop_) {
            if (poll(fds, 2, 10) <= 0) continue;
            if (fds[0].revents & POLLIN) {
                socklen_t size = sizeof(client_);
                const ssize_t got = recvfrom(front_, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&client_), &size);
                if (got > 0) {
                    known_client_ = true;
                    sendto(back_, buffer, static_cast<std::size_t>(got), 0, reinterpret_cast<const sockaddr*>(&server_),
                           sizeof(server_));
                }
            }
            if (fds[1].revents & POLLIN) {
                const ssize_t got = recv(back_, buffer, sizeof(buffer), 0);
                if (got > 0 && got <= carries_ && known_client_) {
                    ++to_client_;
                    bytes_to_client_ += static_cast<std::uint64_t>(got);
                    sendto(front_, buffer, static_cast<std::size_t>(got), 0, reinterpret_cast<const sockaddr*>(&client_),
                           sizeof(client_));
                }
            }
        }
    }
    const ssize_t carries_;
    int front_ = -1, back_ = -1;
    sockaddr_in server_{}, client_{};
    bool known_client_ = false;
    std::atomic<bool> stop_{false};
    std::atomic<std::uint64_t> to_client_{0}, bytes_to_client_{0};
    std::thread thread_;
};

std::atomic<std::uint64_t> raknet_allocations{0};
void* counting_malloc(size_t size, const char*, unsigned int) {
    ++raknet_allocations;
    return std::malloc(size);
}

// A FIRE_BULLET event as the battle server builds it: ShipsManager,
// SHIP_EVENT, event type, scene, the 53-byte ShipFireBulletMessage.
std::vector<unsigned char> fire_bullet_universal(int ball) {
    std::vector<unsigned char> universal{1, 5};
    naval::wire::append_i32(universal, 21);  // the event type: any i32 here
    naval::wire::append_i32(universal, 7);
    naval::wire::append_i32(universal, 53);
    for (int byte = 0; byte < 53; ++byte) universal.push_back(static_cast<unsigned char>(ball + byte));
    return universal;
}

}  // namespace

TEST_CASE("the CRC eight bytes a step is the byte-at-a-time CRC at every length and alignment") {
    std::vector<unsigned char> bytes(4096 + 16);
    std::uint32_t seed = 12345;
    for (auto& byte : bytes) {
        seed = seed * 1103515245U + 12345U;
        byte = static_cast<unsigned char>(seed >> 24);
    }
    for (std::size_t offset = 0; offset < 8; ++offset) {
        for (std::size_t length = 0; length <= 200; ++length) {
            CAPTURE(offset);
            CAPTURE(length);
            REQUIRE(naval::instance::naval_crc32(bytes.data() + offset, length) ==
                    naval::instance::naval_crc32_bytewise(bytes.data() + offset, length));
        }
        CHECK(naval::instance::naval_crc32(bytes.data() + offset, 4096) ==
              naval::instance::naval_crc32_bytewise(bytes.data() + offset, 4096));
    }
    std::vector<unsigned char> ones(1000, 0xff), zeros(1000, 0);
    CHECK(naval::instance::naval_crc32(ones.data(), ones.size()) ==
          naval::instance::naval_crc32_bytewise(ones.data(), ones.size()));
    CHECK(naval::instance::naval_crc32(zeros.data(), zeros.size()) ==
          naval::instance::naval_crc32_bytewise(zeros.data(), zeros.size()));
}

TEST_CASE("an instance message built into a kept buffer is the message built afresh") {
    const auto small = fire_bullet_universal(1);
    std::vector<unsigned char> large(1500);
    for (std::size_t i = 0; i < large.size(); ++i) large[i] = static_cast<unsigned char>(i * 7);
    std::vector<unsigned char> kept;
    // Large then small: the buffer keeps its storage and holds only the new message.
    const std::vector<std::vector<const std::vector<unsigned char>*>> cases{
        {&large, &small}, {&small}, {&small, &large, &small}};
    for (const auto& parts : cases) {
        for (const unsigned char reliability : {naval::instance::kUnreliableSequenced, naval::instance::kReliableOrdered}) {
            REQUIRE(naval::instance::make_instance_message_into(kept, parts, reliability, 77));
            CHECK(kept == naval::instance::make_instance_message(parts, reliability, 77));
        }
    }
    std::vector<unsigned char> oversized(70000, 1);
    CHECK_FALSE(naval::instance::make_instance_message_into(
        kept, std::vector<const std::vector<unsigned char>*>{&small, &oversized}, naval::instance::kReliableOrdered, 1));
    CHECK(kept.empty());  // send_message sends nothing for it
}

TEST_CASE("the instance message CRC matches the bit-by-bit CRC-32, and the framing is as the client reads it") {
    std::vector<unsigned char> bytes;
    for (int i = 0; i < 5000; ++i) bytes.push_back(static_cast<unsigned char>((i * 131 + 7) ^ (i >> 3)));
    for (const std::size_t length : {std::size_t{0}, std::size_t{1}, std::size_t{53}, std::size_t{5000}}) {
        std::uint32_t value = 0xffffffffU;
        for (std::size_t i = 0; i < length; ++i) {
            value ^= bytes[i];
            for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ (0xedb88320U & (0U - (value & 1U)));
        }
        CHECK(naval::instance::naval_crc32(bytes.data(), length) == (value ^ 0xffffffffU));
    }
    CHECK(naval::instance::naval_crc32(reinterpret_cast<const unsigned char*>("123456789"), 9) == 0xcbf43926U);

    const auto universal = fire_bullet_universal(0);
    auto message = naval::instance::make_instance_message(std::vector<const std::vector<unsigned char>*>{&universal},
                                                          naval::instance::kReliableOrdered, 0x01020304);
    REQUIRE(message.size() == 10 + 3 + universal.size());
    CHECK(message[0] == 163);
    CHECK(message[1] == 3);
    CHECK(message[2] == 4);
    CHECK(message[5] == 1);
    const std::uint32_t crc = naval::instance::naval_crc32(message.data() + 10, message.size() - 10);
    CHECK(message[6] == (crc & 0xff));
    CHECK(message[9] == (crc >> 24));
    CHECK(message[10] == 0);  // unsplit
    CHECK(message[11] == universal.size());
    naval::instance::set_instance_sequence(message, 9);
    CHECK(message[2] == 9);
    CHECK(naval::instance::naval_crc32(message.data() + 10, message.size() - 10) == crc);  // the counter is outside it
    const auto unreliable = naval::instance::make_instance_message(
        std::vector<const std::vector<unsigned char>*>{&universal, &universal}, naval::instance::kUnreliableSequenced, 0);
    CHECK(unreliable.size() == 6 + 2 * (3 + universal.size()));
    CHECK(naval::instance::naval_crc32(unreliable.data() + 6, unreliable.size() - 6) ==
          (static_cast<std::uint32_t>(unreliable[2]) | static_cast<std::uint32_t>(unreliable[3]) << 8 |
           static_cast<std::uint32_t>(unreliable[4]) << 16 | static_cast<std::uint32_t>(unreliable[5]) << 24));
}

// The way to the server carries the client's largest handshake packet (Linux
// splits one the line cannot carry), the way back does not: the ships' data of
// a round's first seconds has to arrive all the same.
TEST_CASE("a client whose line carries less than RakNet's largest packet gets the server's data") {
    Peer server, client;
    RakNet::SocketDescriptor listen(0, "127.0.0.1"), any(0, "127.0.0.1");
    REQUIRE(server.peer->Startup(2, &listen, 1) == RakNet::RAKNET_STARTED);
    server.peer->SetMaximumIncomingConnections(2);
    REQUIRE(client.peer->Startup(1, &any, 1) == RakNet::RAKNET_STARTED);
    CountingRelay relay("127.0.0.10", server.peer->GetMyBoundAddress().GetPort(), 1400 - 28);
    REQUIRE(client.peer->Connect("127.0.0.10", relay.port(), nullptr, 0) == RakNet::CONNECTION_ATTEMPT_STARTED);
    std::map<RakNet::RakPeerInterface*, std::vector<RakNet::Packet>> got;
    std::map<RakNet::RakPeerInterface*, std::vector<std::string>> data;
    pump({server.peer, client.peer}, 1.0, got, data);
    const auto incoming = with_id(got[server.peer], data[server.peer], ID_NEW_INCOMING_CONNECTION);
    REQUIRE(incoming.size() == 1);
    std::string message(20000, 'x');
    message[0] = static_cast<char>(kTestMessage);
    server.peer->Send(message.data(), static_cast<int>(message.size()), HIGH_PRIORITY, RELIABLE_ORDERED, 0, incoming[0].guid, false);
    pump({server.peer, client.peer}, 2.0, got, data);
    CHECK(with_id(got[client.peer], data[client.peer], kTestMessage).size() == 1);
}

TEST_CASE("a 50-ball broadside to 20 clients goes out as 1,000 messages in a few datagrams a client") {
    constexpr int kClients = 20;
    constexpr int kBalls = 50;
    Peer server;
    RakNet::SocketDescriptor listen(0, "127.0.0.1");
    REQUIRE(server.peer->Startup(kClients + 4, &listen, 1) == RakNet::RAKNET_STARTED);
    server.peer->SetMaximumIncomingConnections(kClients + 4);
    const unsigned short port = server.peer->GetMyBoundAddress().GetPort();
    CountingRelay relay("127.0.0.9", port);  // client 0's datagrams pass here

    std::vector<std::unique_ptr<Peer>> clients;
    std::vector<RakNet::RakPeerInterface*> peers{server.peer};
    for (int i = 0; i < kClients; ++i) {
        clients.push_back(std::make_unique<Peer>());
        const std::string address = "127.0.0." + std::to_string(10 + i);
        RakNet::SocketDescriptor from(0, address.c_str());
        REQUIRE(clients.back()->peer->Startup(1, &from, 1) == RakNet::RAKNET_STARTED);
        REQUIRE(clients.back()->peer->Connect(i == 0 ? "127.0.0.9" : "127.0.0.1", i == 0 ? relay.port() : port,
                                              nullptr, 0) ==
                RakNet::CONNECTION_ATTEMPT_STARTED);
        peers.push_back(clients.back()->peer);
    }
    std::map<RakNet::RakPeerInterface*, std::vector<RakNet::Packet>> got;
    std::map<RakNet::RakPeerInterface*, std::vector<std::string>> data;
    pump(peers, 2.0, got, data);
    const auto incoming = with_id(got[server.peer], data[server.peer], ID_NEW_INCOMING_CONNECTION);
    REQUIRE(incoming.size() == kClients);
    got.clear();
    data.clear();

    // As launch_due_bullets: each ball's message built once, then sent to
    // every client with that client's counter (send_spawned); then each
    // client's step update, unreliable at IMMEDIATE_PRIORITY.
    std::vector<unsigned char> step_update(1200, 0x5a);
    const std::uint64_t datagrams_before = relay.to_client();
    const std::uint64_t bytes_before = relay.bytes_to_client();
    raknet_allocations = 0;
    rakMalloc_Ex = counting_malloc;
    std::vector<std::int32_t> next_sequence(kClients, 0);
    int built = 0;
    const auto started = std::chrono::steady_clock::now();
    for (int ball = 0; ball < kBalls; ++ball) {
        const auto universal = fire_bullet_universal(ball);
        auto message = naval::instance::make_instance_message(
            std::vector<const std::vector<unsigned char>*>{&universal}, naval::instance::kReliableOrdered, 0);
        ++built;
        for (int client = 0; client < kClients; ++client) {
            naval::instance::set_instance_sequence(message, next_sequence[client]++);
            naval::instance::send_message(server.peer, incoming[static_cast<std::size_t>(client)].guid, message,
                                          RELIABLE_ORDERED);
        }
    }
    const auto update = naval::instance::make_instance_message(
        std::vector<const std::vector<unsigned char>*>{&step_update}, naval::instance::kUnreliableSequenced, 0);
    for (int client = 0; client < kClients; ++client) {
        naval::instance::send_message(server.peer, incoming[static_cast<std::size_t>(client)].guid, update,
                                      UNRELIABLE_SEQUENCED);
    }
    const double send_ms = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() * 1000.0;
    const std::uint64_t allocations_in_sends = raknet_allocations;
    pump(peers, 1.0, got, data);
    rakMalloc_Ex = RakNet::_RakMalloc_Ex;
    const std::uint64_t datagrams = relay.to_client() - datagrams_before;
    const std::uint64_t datagram_bytes = relay.bytes_to_client() - bytes_before;

    // Every client: the 50 events, in order, each its own message.
    for (int client = 0; client < kClients; ++client) {
        CAPTURE(client);
        std::vector<std::int32_t> sequences;
        int updates = 0;
        for (const std::string& d : data[clients[static_cast<std::size_t>(client)]->peer]) {
            if (d.size() < 10 || static_cast<unsigned char>(d[0]) != 163) continue;
            if (static_cast<unsigned char>(d[1]) == naval::instance::kUnreliableSequenced) {
                ++updates;
                continue;
            }
            const auto* bytes = reinterpret_cast<const unsigned char*>(d.data());
            sequences.push_back(static_cast<std::int32_t>(bytes[2] | bytes[3] << 8 | bytes[4] << 16 | bytes[5] << 24));
            const std::uint32_t crc = bytes[6] | bytes[7] << 8 | bytes[8] << 16 | static_cast<std::uint32_t>(bytes[9]) << 24;
            CHECK(naval::instance::naval_crc32(bytes + 10, d.size() - 10) == crc);
        }
        REQUIRE(sequences.size() == kBalls);
        for (int i = 0; i < kBalls; ++i) CHECK(sequences[static_cast<std::size_t>(i)] == i);
        CHECK(updates == 1);
    }
    const std::size_t message_bytes = 10 + 3 + fire_bullet_universal(0).size();
    MESSAGE("broadside: " << kBalls << " balls x " << kClients << " clients = " << kBalls * kClients
                          << " reliable messages of " << message_bytes << " bytes, " << built
                          << " built; client 0 got them in " << datagrams << " datagrams ("
                          << datagram_bytes << " bytes); " << allocations_in_sends
                          << " RakNet allocations while sending; the sends took " << send_ms << " ms");
    CHECK(built == kBalls);  // framing and CRC once a ball, not once a client
    // 50 x ~90 bytes with RakNet's headers fit in four MTU-sized datagrams;
    // a datagram a message would be 51. A few more for ACKs and pings.
    CHECK(datagrams <= 10);
    // One copy per message queued (RakPeer::SendBuffered); RakNet's own
    // thread may allocate meanwhile, so the bound has some room.
    CHECK(allocations_in_sends <= static_cast<std::uint64_t>(3 * (kBalls + 1) * kClients));
}
