// Tests of the battle server's own steps that no end-to-end test reaches:
// repair kits, ammunition changes, guns knocked out, fires, flooding,
// magazine blasts, dev chat commands, a late join, client frames (chat,
// ship events) and the Promod lobby's command file. Each case starts a
// real BattleServer (game data, a written roster, a RakNet socket) and
// calls its steps directly. battle_server.sh writes the roster and passes
// the battle server's flags after "--".
#define main promod_battle_main
#include "../local_battle.cpp"
#undef main

#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#include <cstdio>
#include <filesystem>

namespace {

Config base_config;

int count_down(const BattleShip& ship) {
    int down = 0;
    for (const auto& deck : ship.destroyed) down += static_cast<int>(std::count(deck.begin(), deck.end(), true));
    return down;
}

float hp(const BattleShip& ship, const char* slot) {
    const naval::ModuleSlot* module = naval::find_module(ship.loadout, slot);
    REQUIRE(module != nullptr);
    return module->current_hp;
}

naval::ShipStats motion_of(const BattleShip& ship) {
    naval::ShipStats stats;
    effective_motion(ship, stats);
    return stats;
}

// The battle log's lines while it lives.
struct LogCapture : naval::log::Sink {
    std::vector<std::string> lines;
    naval::log::Sink* previous = naval::log::set_sink(this);
    ~LogCapture() override { naval::log::set_sink(previous); }
    void write(const std::string& text) override { lines.push_back(text); }
    void flush() override {}
    bool has(const std::string& part) const {
        return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(part) != std::string::npos; });
    }
};

// One started battle server on its own copy of the roster; the test reaches
// its private state as BattleServer's friend.
struct BattleServerTest {
    Config config = base_config;
    std::unique_ptr<BattleServer> server;
    std::string roster;

    explicit BattleServerTest(bool promod = false, float blast_scale = 1.0f, float fire_test_ignite_at = -1.0f,
                              bool dev_commands = false, const std::string& hulls = "Surprise") {
        static int next = 0;
        roster = base_config.roster + ".case" + std::to_string(next++);
        std::filesystem::copy_file(base_config.roster, roster, std::filesystem::copy_options::overwrite_existing);
        if (hulls != "Surprise") {  // every row's hull
            std::ifstream in(roster);
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            in.close();
            for (std::size_t at = 0; (at = text.find("Surprise", at)) != std::string::npos; at += hulls.size()) {
                text.replace(at, 8, hulls);
            }
            std::ofstream(roster, std::ios::trunc) << text;
        }
        config.roster = roster;
        config.port = static_cast<unsigned short>(base_config.port + next % 64);  // a nested case runs beside
        config.promod = promod;
        config.blast_scale = blast_scale;
        config.fire_test_ignite_at = fire_test_ignite_at;
        config.dev_commands = dev_commands;
        server = std::make_unique<BattleServer>(config);
        REQUIRE(server->start() == 0);
        server->fire_random.seed(7);
    }
    ~BattleServerTest() {
        server->peer->Shutdown(0);
        RakNet::RakPeerInterface::DestroyInstance(server->peer);
        server->result_writer.flush();  // nothing lands after the files are removed
        server->state_writer.flush();
        for (const char* suffix : {"", ".command", ".state", ".result"}) std::remove((roster + suffix).c_str());
    }

    // The centre of the triangles of one of the ship's colliders, ship space;
    // `front` keeps only those ahead of midships (POWDER has a fore and an
    // aft room).
    Vec3 collider_centre(int index, const std::string& name, bool front = false) {
        Vec3 sum{0.0f, 0.0f, 0.0f};
        int count = 0;
        for (const auto& mesh : ship(index).internal) {
            if (mesh.name != name) continue;
            for (const auto& triangle : mesh.triangles) {
                for (int corner = 0; corner < 3; ++corner) {
                    const Vec3 point{triangle[3 * corner], triangle[3 * corner + 1], triangle[3 * corner + 2]};
                    if (front && point.z <= 0.0f) continue;
                    sum = sum + point;
                    ++count;
                }
            }
        }
        REQUIRE(count > 0);
        return sum * (1.0f / static_cast<float>(count));
    }
    // Half a metre inside the outermost face of a collider (a gun port's
    // wedge on a broadside deck), ship space: a ball along x reaches it.
    Vec3 inside_outer_face(int index, const std::string& name) {
        Vec3 best{0.0f, 0.0f, 0.0f};
        float best_x = -1.0f;
        for (const auto& mesh : ship(index).internal) {
            if (mesh.name != name) continue;
            for (const auto& triangle : mesh.triangles) {
                const float x = triangle[0];
                if (std::fabs(triangle[3] - x) > 1e-4f || std::fabs(triangle[6] - x) > 1e-4f) continue;
                if (std::fabs(x) <= best_x) continue;
                best_x = std::fabs(x);
                best = Vec3{x, (triangle[1] + triangle[4] + triangle[7]) / 3.0f,
                            (triangle[2] + triangle[5] + triangle[8]) / 3.0f};
            }
        }
        REQUIRE(best_x > 0.0f);
        return best + Vec3{best.x < 0.0f ? 0.5f : -0.5f, 0.0f, 0.0f};
    }
    std::vector<BattleShip>& ships() { return server->ships; }
    const std::vector<std::string>& spawnable() { return server->spawnable; }
    int wind() { return ((server->wind_heading % 360) + 360) % 360; }
    bool wind_pinned() { return server->wind_pinned; }
    std::size_t roster_size() { return server->roster.size(); }
    BattleShip& ship(int index) { return server->ships.at(static_cast<std::size_t>(index)); }
    float now() { return server->game_time_at(BattleServer::Clock::now()); }
    // A connected, spawned captain of that ship (index into clients; a
    // later captain moves the vector, so hold the index, not a reference).
    std::size_t captain(int ship_index, bool spawned = true) {
        BattleClient client;
        client.name = ship(ship_index).player_name;
        client.ship = ship_index;
        client.connected = true;
        client.spawned = spawned;
        client.guid.g = 0x1000 + static_cast<std::uint64_t>(server->clients.size());
        server->clients.push_back(client);
        return server->clients.size() - 1;
    }
    BattleClient& client(std::size_t index) { return server->clients.at(index); }
    // Reliable frames sent to a client so far (its Naval ordered counter).
    std::int32_t sent(std::size_t index) { return client(index).next_reliable_sequence; }
    const BattleCounters& counters() { return server->counters; }

    // A client frame as the game sends it: [163][reliability][counter]
    // [crc][u16 length][handler action content...], delivered from `from`.
    void deliver(std::size_t from, const std::vector<unsigned char>& universal, bool good_crc = true) {
        std::vector<unsigned char> body{static_cast<unsigned char>(universal.size() & 0xff),
                                        static_cast<unsigned char>(universal.size() >> 8)};
        body.insert(body.end(), universal.begin(), universal.end());
        std::vector<unsigned char> frame{163, kReliableOrdered, 0, 0, 0, 0};
        const std::uint32_t crc = naval_crc32(body) ^ (good_crc ? 0u : 1u);
        for (int i = 0; i < 4; ++i) frame.push_back(static_cast<unsigned char>(crc >> (8 * i)));
        frame.insert(frame.end(), body.begin(), body.end());
        RakNet::Packet packet{};
        packet.guid = client(from).guid;
        packet.data = frame.data();
        packet.length = static_cast<unsigned int>(frame.size());
        server->handle_instance_message(&packet);
    }
    // A frame from an address no client owns.
    void deliver_unknown() {
        std::vector<unsigned char> frame{163, 1, 0, 0, 0, 0, 0, 0};
        RakNet::Packet packet{};
        packet.guid.g = 0xdead;
        packet.data = frame.data();
        packet.length = static_cast<unsigned int>(frame.size());
        server->handle_instance_message(&packet);
    }
    static std::vector<unsigned char> ship_event(std::int32_t scene, std::int32_t type,
                                                 const std::vector<unsigned char>& context) {
        std::vector<unsigned char> universal{kShipsManager, kShipEvent};
        append_i32(universal, type);
        append_i32(universal, scene);
        append_i32(universal, static_cast<std::int32_t>(context.size()));
        universal.insert(universal.end(), context.begin(), context.end());
        return universal;
    }
    static std::vector<unsigned char> chat_line(unsigned char action, const std::string& name, const std::string& text) {
        std::vector<unsigned char> universal{kBattleChatManager, action};
        append_dotnet_string(universal, name);
        append_dotnet_string(universal, text);
        universal.push_back(0);
        return universal;
    }

    // The lobby's command file (generation, sequence, action, name, slot,
    // preset or text), then one control pass, as every 100 ms.
    void command(int seq, const std::string& action, const std::string& name, int slot,
                 const std::string& last = "-", const std::string& generation = "unit") {
        std::ofstream(roster + ".command") << generation << '\t' << seq << '\t' << action << '\t' << name << '\t'
                                           << slot << '\t' << last << '\n';
        server->promod_control();
        server->state_writer.flush();  // written off this thread, as the lobby polls it
    }
    // The first line of the state file the lobby reads: generation, the
    // acknowledged sequence and the refusal.
    std::vector<std::string> state_head() {
        std::ifstream in(roster + ".state");
        std::string line;
        std::getline(in, line);
        std::vector<std::string> fields;
        std::istringstream split(line);
        for (std::string field; std::getline(split, field, '\t');) fields.push_back(field);
        return fields;
    }
    int conceded() { return server->promod_conceded; }
    const std::map<std::string, int>& watchers() { return server->promod_watchers; }
    const std::map<std::string, std::string>& watcher_addresses() { return server->promod_watcher_addresses; }
    const std::map<std::string, int>& reservations() { return server->promod_reservations; }
    const std::map<std::string, int>& commands() { return server->promod_commands; }
    void s_release(const std::string& name) { server->release_command(name); }
    std::size_t archived() { return server->promod_archived.size(); }
    void end_battle() { server->battle_over = true; }
    void drop_reservation(const std::string& name) { server->promod_reservations.erase(name); }
    void s_change_ammo(int index, int bullet, int side) {
        server->change_ammo(index, bullet, static_cast<unsigned char>(side));
    }
    void s_step_cannon_repairs(float game_time) { server->step_cannon_repairs(game_time); }
    void s_spread_fire(int index, const std::array<float, 3>& centre, int board, int attacker) {
        server->spread_fire(index, centre, board, attacker, "test", index);
    }
    void s_step_fires_all(float step, float game_time) { server->step_fires_all(step, game_time); }
    void s_step_flooding_all(float step, float game_time) { server->step_flooding_all(step, game_time); }
    void s_flush_syncs() { server->flush_syncs(); }
    void s_send_section_hp(int ship, int section) { server->send_section_hp(server->ships[ship], section); }
    // The ship's right broadside: every loaded gun, or one (single shot).
    bool s_fire_right(int index, bool single) {
        auto context = make_bot_fire_context(ship(index), 1, now(), 200.0f, 0.0f);
        context[kShipFireModeOffset] = single ? kFireModeSingle : 0;
        return server->fire_ship(index, context);
    }
    void load_guns(int index) {
        for (auto& deck : ship(index).reload_until) std::fill(deck.begin(), deck.end(), 0.0f);
    }
    std::size_t due_bullets() { return server->scheduled_bullets.size(); }
    void s_launch_bullets(float game_time) { server->launch_due_bullets(game_time); }
    void s_send_hole_counts() { server->send_hole_counts(); }
    void s_spawn(std::size_t index) { server->spawn_for(client(index)); }
    void s_send_stocked_hold(std::size_t index) { server->send_stocked_hold(client(index)); }
    void s_break_section(int ship, int section) { server->break_section(ship, section); }
    const std::map<std::string, unsigned>& allowed() { return server->allowed_addresses; }
    void s_refresh_allow_list() { server->refresh_allow_list(); }
    // A join (kInstanceJoinInfo: the name as a .NET string) from connection `guid`.
    // `from`, when given, is the connection's IP.
    void join(std::uint64_t guid, const std::string& name, const char* from = nullptr) {
        std::vector<unsigned char> frame{kInstanceJoinInfo};
        append_dotnet_string(frame, name);
        RakNet::Packet packet{};
        packet.guid.g = guid;
        if (from != nullptr) REQUIRE(packet.systemAddress.FromString(from));
        packet.data = frame.data();
        packet.length = static_cast<unsigned int>(frame.size());
        server->handle_join(&packet);
    }
    void s_magazine_blast(int index, float game_time) { server->magazine_blast(index, game_time); }
    void s_note_aim(int index, unsigned char side, float range, float angle) { server->note_aim(index, side, range, angle); }
    BotAim perfect_aim(int index, unsigned char side, const BattleShip& enemy) {
        return resolve_bot_aim(ship(index), side, enemy.motion, [&](float seconds) {
            return server_lookahead(enemy, seconds, server->config.nostalgia_sailing, server->sailing_tuning);
        }, 0.0f, 0.0f);
    }
    void s_report_aim_checks() { server->report_aim_checks(); }
    bool s_extend_roster() { return server->extend_roster(); }
    bool ball_crossed_powder() { return server->ball_crossed_powder; }
    bool repair(int index, const char* slot) { return server->repair_ship(index, naval::slot_id(slot)); }
    void chat(BattleClient& client, const std::string& text) { server->handle_chat_command(client, text); }
    // A ball across the ship at ship-space point `local`, travelling along
    // the ship-space direction `along`.
    void ball(int index, Vec3 local, Vec3 along, float damage = 50.0f) {
        const naval::ShipMotion& motion = ship(index).motion;
        const float width = std::max(ship(index).model.hull_width, 1.0f);
        const Vec3 from = local - along * width;
        const Vec3 world_from = ship_point_to_world(motion, from);
        const Vec3 world_to = ship_point_to_world(motion, from + along);
        server->knock_out_guns(index, along.x < 0.0f ? "ARMOR_RIGHT" : "ARMOR_LEFT", world_from,
                               world_to - world_from, damage, 2);
    }
};

const naval::ProjectileType* ammo(BattleServerTest& t, int ship, int deck) { return t.ship(ship).deck_ammo.at(deck); }

}  // namespace

TEST_CASE("the roster's three Surprises are loaded with ball and full kits") {
    BattleServerTest t;
    REQUIRE(t.ships().size() == 3);
    for (int index = 0; index < 3; ++index) {
        CHECK(t.ship(index).loadout.preset_name == "Surprise");
        CHECK(count_down(t.ship(index)) == 0);
        for (std::size_t deck = 0; deck < t.ship(index).deck_ammo.size(); ++deck) {
            REQUIRE(t.ship(index).deck_ammo[deck] != nullptr);
            CHECK(t.ship(index).deck_ammo[deck]->name == "Ball");
        }
    }
}

TEST_CASE("change_ammo switches every deck on that side that can load the shot") {
    BattleServerTest t;
    const float before = t.now();
    t.s_change_ammo(0, 1, 2);  // chain shot, left
    CHECK(ammo(t, 0, 0)->name == "Chain_Shot");  // DECK_1_LEFT
    CHECK(ammo(t, 0, 1)->name == "Chain_Shot");  // DECK_2_LEFT
    CHECK(ammo(t, 0, 2)->name == "Ball");        // the right side keeps ball
    CHECK(ammo(t, 0, 3)->name == "Ball");
    CHECK(ammo(t, 1, 0)->name == "Ball");        // and so does the next ship
    // A loaded gun is drawn and reloads with the new shot.
    for (float until : t.ship(0).reload_until[0]) CHECK(until > before);

    SUBCASE("a shot the deck cannot load leaves it as it was") {
        t.s_change_ammo(0, 2, 0);  // double shot, bow chasers (ball, chain, canister only)
        CHECK(ammo(t, 0, 4)->name == "Ball");
        t.s_change_ammo(0, 5, 1);  // mortar, right broadside
        CHECK(ammo(t, 0, 2)->name == "Ball");
    }
    SUBCASE("an unknown shot or side changes nothing") {
        const auto reloads = t.ship(0).reload_until;
        t.s_change_ammo(0, 99, 1);
        t.s_change_ammo(0, -1, 1);
        t.s_change_ammo(0, 0, 9);
        CHECK(ammo(t, 0, 2)->name == "Ball");
        CHECK(t.ship(0).reload_until == reloads);
    }
    SUBCASE("the same shot again does not restart the reload") {
        const auto reloads = t.ship(0).reload_until;
        t.s_change_ammo(0, 1, 2);
        CHECK(t.ship(0).reload_until == reloads);
    }
}

TEST_CASE("repair_ship uses a kit only when something is damaged, then rests it") {
    BattleServerTest t;
    CHECK_FALSE(t.repair(0, "ARMOR_FRONT"));  // nothing to repair yet
    const float kits = hp(t.ship(0), "REPAIR_ARMOR");
    CHECK(kits > 0.0f);

    naval::damage_module(t.ship(0).loadout, "ARMOR_LEFT", 500.0f);
    CHECK(t.repair(0, "ARMOR_FRONT"));
    const float left = hp(t.ship(0), "REPAIR_ARMOR");
    CHECK(left < kits);
    CHECK(t.ship(0).repairs.cooldown_until.at("REPAIR_ARMOR") > t.now());
    // Resting: a second hull repair at once is refused and uses nothing.
    naval::damage_module(t.ship(0).loadout, "ARMOR_RIGHT", 500.0f);
    CHECK_FALSE(t.repair(0, "ARMOR_FRONT"));
    CHECK(hp(t.ship(0), "REPAIR_ARMOR") == left);

    SUBCASE("the crew kit brings back lost sailors") {
        const float crew_kits = hp(t.ship(0), "REPAIR_CREW");
        naval::damage_module(t.ship(0).loadout, "CREW", 40.0f);
        CHECK(t.repair(0, "CREW"));
        CHECK(hp(t.ship(0), "REPAIR_CREW") < crew_kits);
    }
    SUBCASE("the sail and generic kits each take their own modules") {
        const float sail_kits = hp(t.ship(0), "REPAIR_SAIL");
        const float generic_kits = hp(t.ship(0), "REPAIR_GENERIC");
        naval::damage_module(t.ship(0).loadout, "SAIL", 800.0f);
        CHECK(t.repair(0, "SAIL"));
        CHECK(hp(t.ship(0), "REPAIR_SAIL") < sail_kits);
        CHECK(hp(t.ship(0), "REPAIR_GENERIC") == generic_kits);
        naval::damage_module(t.ship(0).loadout, "RUDDER", 30.0f);
        CHECK(t.repair(0, "RUDDER"));
        CHECK(hp(t.ship(0), "REPAIR_GENERIC") < generic_kits);
    }
    SUBCASE("a slot with no kit is refused") {
        CHECK_FALSE(t.repair(0, "POWDER"));
    }
}

TEST_CASE("repair_ship refuses bots, struck and sunk ships") {
    BattleServerTest t;
    const float kits = hp(t.ship(0), "REPAIR_ARMOR");
    for (int index = 0; index < 3; ++index) naval::damage_module(t.ship(index).loadout, "ARMOR_LEFT", 500.0f);
    t.ship(0).bot = true;
    t.ship(1).struck = true;
    t.ship(2).flooding.sunk = true;
    for (int index = 0; index < 3; ++index) {
        CHECK_FALSE(t.repair(index, "ARMOR_FRONT"));
        CHECK(hp(t.ship(index), "REPAIR_ARMOR") == kits);
    }
}

TEST_CASE("a hull repair plugs every hole") {
    BattleServerTest t;
    BattleShip& ship = t.ship(0);
    naval::damage_module(ship.loadout, "ARMOR_LEFT", 500.0f);
    ship.flooding.leaks.push_back(naval::Leak{naval::kBoardLeft, 0.5f, false});
    ship.flooding.underwater_holes[naval::kBoardLeft] = 1;
    ship.flooding.board_holes[naval::kBoardRight] = 2;
    CHECK(t.repair(0, "ARMOR_FRONT"));
    CHECK(ship.flooding.leaks.empty());
    CHECK(ship.flooding.underwater_holes[naval::kBoardLeft] == 0);
    CHECK(ship.flooding.board_holes[naval::kBoardRight] == 0);
}

TEST_CASE("a hull repair brings knocked-out guns back one at a time") {
    BattleServerTest t;
    BattleShip& ship = t.ship(0);
    for (int gun = 0; gun < 4; ++gun) ship.destroyed[1][gun] = true;  // DECK_2_LEFT
    ship.destroyed[2][0] = true;                                        // DECK_1_RIGHT
    naval::damage_module(ship.loadout, "ARMOR_LEFT", 500.0f);
    REQUIRE(t.repair(0, "ARMOR_FRONT"));
    REQUIRE(ship.cannon_repair_start >= 0.0f);
    const int total = ship.cannon_repair_total;
    CHECK(total >= 1);
    CHECK(total <= 5);
    t.s_step_cannon_repairs(ship.cannon_repair_start);  // nothing due at the start
    CHECK(count_down(ship) == 5);
    t.s_step_cannon_repairs(ship.cannon_repair_start + ship.cannon_repair_seconds + 1.0f);
    CHECK(count_down(ship) == 5 - total);
    // The deck with the most guns down got them first.
    CHECK(std::count(ship.destroyed[1].begin(), ship.destroyed[1].end(), true) <= 4 - std::min(total, 3));
}

TEST_CASE("knock_out_guns takes guns only on the deck the ball crosses") {
    BattleServerTest t;
    BattleShip& ship = t.ship(0);
    const Vec3 port = t.inside_outer_face(0, "DECK_2_LEFT");  // x < 0: the left broadside
    REQUIRE(port.x < 0.0f);
    // The destroy curve (GLOBAL_SHIP_CANNON_DESTROY_CURVE_PROBABILITY) is 0
    // while the board keeps more than half its armour.
    for (int shot = 0; shot < 100; ++shot) t.ball(0, port, Vec3{1.0f, 0.0f, 0.0f});
    CHECK(count_down(ship) == 0);
    naval::damage_module(ship.loadout, "ARMOR_LEFT", 0.8f * hp(ship, "ARMOR_LEFT"));
    for (int shot = 0; shot < 400 && count_down(ship) == 0; ++shot) t.ball(0, port, Vec3{1.0f, 0.0f, 0.0f});
    REQUIRE(count_down(ship) >= 1);
    for (std::size_t deck = 0; deck < ship.destroyed.size(); ++deck) {
        const int down = static_cast<int>(std::count(ship.destroyed[deck].begin(), ship.destroyed[deck].end(), true));
        if (ship.model.decks[deck].side != 2) CHECK_MESSAGE(down == 0, ship.model.decks[deck].slot_name);
    }
    CHECK(count_down(t.ship(1)) == 0);
}

TEST_CASE("a ball through the powder room is marked for the fire roll") {
    BattleServerTest t;
    const Vec3 powder = t.collider_centre(0, "POWDER", true);  // the fore magazine
    t.ball(0, powder, Vec3{1.0f, 0.0f, 0.0f});
    CHECK(t.ball_crossed_powder());
    t.ball(0, powder + Vec3{0.0f, 40.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f});  // far above the deck
    CHECK_FALSE(t.ball_crossed_powder());
}

TEST_CASE("a fire burns, grows and goes out when the ship sinks") {
    BattleServerTest t;
    BattleShip& ship = t.ship(0);
    const float stern = -0.5f * ship.model.hull_length;
    t.s_spread_fire(0, {0.0f, 1.0f, stern}, naval::kBoardBack, 2);
    REQUIRE(ship.fire.burning);
    const float structure = hp(ship, "INTERNAL_STRUCTURE");
    float game_time = t.now();
    for (int step = 0; step < 200 && ship.fire.burning; ++step) {
        game_time += 0.1f;
        t.s_step_fires_all(0.1f, game_time);
    }
    CHECK(ship.fire.age > 0.0f);
    CHECK(hp(ship, "INTERNAL_STRUCTURE") < structure);
    if (ship.fire.burning) {
        ship.flooding.sunk = true;
        t.s_step_fires_all(0.1f, game_time + 0.1f);
        CHECK_FALSE(ship.fire.burning);
        CHECK(ship.fire.radius == 0.0f);
    }
    CHECK_FALSE(t.ship(1).fire.burning);
}

TEST_CASE("--fire-test-ignite-at sets the first captain's stern alight") {
    BattleServerTest t(false, 1.0f, 0.0f);
    t.ship(0).bot = true;  // a bot is passed over
    t.s_step_fires_all(0.1f, t.now() + 1.0f);
    CHECK_FALSE(t.ship(0).fire.burning);
    CHECK(t.ship(1).fire.burning);
    CHECK_FALSE(t.ship(2).fire.burning);
}

TEST_CASE("a leak past the pump floods the hull, and a full hull sinks") {
    BattleServerTest t;
    BattleShip& ship = t.ship(0);
    naval::damage_module(ship.loadout, "WATER_PUMP", hp(ship, "WATER_PUMP"));  // nothing bails
    ship.flooding.leaks.push_back(naval::Leak{naval::kBoardLeft, 5.0f, false});
    ship.flooding.underwater_holes[naval::kBoardLeft] = 1;
    float game_time = t.now();
    for (int step = 0; step < 100; ++step) {
        game_time += 0.1f;
        t.s_step_flooding_all(0.1f, game_time);
    }
    CHECK(ship.flooding.water > 0.0f);
    CHECK_FALSE(ship.flooding.sunk);
    CHECK(t.ship(1).flooding.water == 0.0f);

    ship.flooding.water = 0.9999f;
    for (int step = 0; step < 50 && !ship.flooding.sunk; ++step) {
        game_time += 0.1f;
        t.s_step_flooding_all(0.1f, game_time);
    }
    CHECK(ship.flooding.sunk);
    CHECK_FALSE(t.ship(1).flooding.sunk);
}

// Seconds until a leak on ship 0 closes in a running battle, holding that
// speed (a share of its best), or `limit`.
float leak_seconds(BattleServerTest& t, float speed_share, float limit = 400.0f) {
    BattleShip& ship = t.ship(0);
    ship.flooding = naval::FloodingState{};
    ship.flooding.leaks.push_back(naval::Leak{naval::kBoardLeft, ship.flood_params.hole_size, false});
    ship.flooding.underwater_holes[naval::kBoardLeft] = 1;
    float seconds = 0.0f;
    for (; !ship.flooding.leaks.empty() && seconds < limit; seconds += 0.1f) {
        ship.motion.speed_mps = speed_share * motion_of(ship).max_speed_mps;
        t.s_step_flooding_all(0.1f, 10.0f + seconds);
    }
    return seconds;
}

TEST_CASE("Survival closes a leak in a running battle, sooner the slower the ship") {
    BattleServerTest t;
    const std::size_t gunner = t.captain(0);
    BattleShip& ship = t.ship(0);
    CHECK(leak_seconds(t, 0.0f, 120.0f) >= 119.0f);  // Survival off: it stays open
    {
        const LogCapture log;
        t.deliver(gunner, BattleServerTest::ship_event(ship.scene_id, kEventSwitchCrewMode, {2}));
        CHECK(log.has("Crew focus: scene=" + std::to_string(ship.scene_id) + " survival=on"));
    }
    REQUIRE((ship.crew_focus & 4u) != 0);
    const float data = ship.flood_params.hole_size /
        naval::ship_attribute_or(ship.loadout, ship.modifiers, "HOLE_DECREASE_RATE", 0.0f);
    const LogCapture log;
    const float sailing = leak_seconds(t, 1.0f), stopped = leak_seconds(t, 0.0f), astern = leak_seconds(t, -1.0f);
    // The shipped rules (leakRepairScale 2.5, leakRepairStopped 3).
    CHECK(sailing == doctest::Approx(data / 2.5f).epsilon(0.02));
    CHECK(stopped == doctest::Approx(data / 7.5f).epsilon(0.02));
    CHECK(astern == doctest::Approx(sailing).epsilon(0.02));
    CHECK(ship.flooding.underwater_holes[naval::kBoardLeft] == 0);
    CHECK(log.has("Leak closed: scene=" + std::to_string(ship.scene_id) + " left=0"));
}

TEST_CASE("clients get the water in the hull as the compass gauge") {
    BattleServerTest t;
    const std::size_t gunner = t.captain(0);
    BattleShip& ship = t.ship(0);
    std::size_t hull = 0;
    while (hull < ship.loadout.modules.size() && &ship.loadout.modules[hull] != naval::find_module(ship.loadout, "STRUCTURE")) ++hull;
    REQUIRE(hull < ship.loadout.modules.size());
    const auto gauge = [&] { return 1.0f - ship.synced_hp.at(hull)[1] / ship.synced_hp.at(hull)[0]; };
    ship.datacore_dirty = true;
    t.s_flush_syncs();
    CHECK(gauge() == doctest::Approx(0.0f));
    ship.flooding.water = 0.4f;
    std::int32_t before = t.sent(gunner);
    t.s_flush_syncs();
    CHECK(t.sent(gunner) == before + 1);
    CHECK(gauge() == doctest::Approx(0.4f));
    CHECK(hp(ship, "STRUCTURE") == naval::find_module(ship.loadout, "STRUCTURE")->base_hp);  // the hull itself is whole
    ship.flooding.water = 0.402f;  // under half a percent: nothing to send
    before = t.sent(gunner);
    t.s_flush_syncs();
    CHECK(t.sent(gunner) == before);
    ship.flooding.water = 0.0f;  // pumped dry: the gauge goes all the way down
    t.s_flush_syncs();
    CHECK(gauge() == doctest::Approx(0.0f));
}

TEST_CASE("an Endymion in a battle has the other big frigates' heel limit") {
    if (!base_config.nostalgia_sailing) return;
    BattleServerTest endymion(false, 1.0f, -1.0f, false, "Endymion");
    CHECK(endymion.ship(0).loadout.preset_name == "Endymion");
    CHECK(motion_of(endymion.ship(0)).max_roll_angle == doctest::Approx(20.0f));
    BattleServerTest diana(false, 1.0f, -1.0f, false, "Diana");
    CHECK(motion_of(diana.ship(0)).max_roll_angle == doctest::Approx(20.0f));
}

TEST_CASE("a ship's leaks go only to those aboard, once per step, and only when the underwater counts change") {
    BattleServerTest t;
    const std::size_t enemy = t.captain(0), captain = t.captain(1), watcher = t.captain(1);
    t.client(watcher).spectator = true;
    t.s_send_hole_counts();
    const std::int32_t e = t.sent(enemy), c = t.sent(captain), w = t.sent(watcher);
    t.s_send_hole_counts();
    CHECK(t.sent(captain) == c);  // nothing changed
    t.ship(1).flooding.underwater_holes[naval::kBoardLeft] = 1;
    t.ship(1).flooding.underwater_holes[naval::kBoardLeft] = 2;  // a second hole in the same step
    t.ship(1).flooding.board_holes[naval::kBoardRight] = 1;
    t.s_send_hole_counts();
    CHECK(t.sent(captain) == c + 1);
    CHECK(t.sent(watcher) == w + 1);
    CHECK(t.sent(enemy) == e);
    t.ship(1).flooding.board_holes[naval::kBoardRight] = 2;  // above the water only
    t.s_send_hole_counts();
    CHECK(t.sent(captain) == c + 1);
    CHECK(t.sent(enemy) == e);
}

TEST_CASE("a captain who comes aboard a leaking ship is told its leaks") {
    const auto spawn_messages = [](bool leaking) {
        BattleServerTest t;
        if (leaking) {
            t.ship(0).flooding.underwater_holes[naval::kBoardLeft] = 2;
            t.s_send_hole_counts();  // before anyone is aboard
        }
        const std::size_t captain = t.captain(0, false);
        t.s_spawn(captain);
        return t.sent(captain);
    };
    CHECK(spawn_messages(true) == spawn_messages(false) + 1);
}

TEST_CASE("a magazine blast hurts the hulls near it and spares those far away") {
    BattleServerTest t;
    t.ship(1).motion.x = t.ship(0).motion.x + 15.0f;  // the mate alongside
    t.ship(1).motion.z = t.ship(0).motion.z;
    t.ship(2).motion.x = t.ship(0).motion.x + 3000.0f;
    const float mate = hp(t.ship(1), "INTERNAL_STRUCTURE");
    const float mate_crew = hp(t.ship(1), "CREW");
    const float enemy = hp(t.ship(2), "INTERNAL_STRUCTURE");
    const float own = hp(t.ship(0), "INTERNAL_STRUCTURE");
    t.s_magazine_blast(0, t.now());
    CHECK(hp(t.ship(1), "INTERNAL_STRUCTURE") < mate);
    CHECK(hp(t.ship(1), "CREW") < mate_crew);
    CHECK(hp(t.ship(2), "INTERNAL_STRUCTURE") == enemy);
    CHECK(hp(t.ship(0), "INTERNAL_STRUCTURE") == own);  // the exploder's own loss is the fire's

    SUBCASE("--blast-scale 0 turns blasts off") {
        BattleServerTest off(false, 0.0f);
        off.ship(1).motion.x = off.ship(0).motion.x + 15.0f;
        off.ship(1).motion.z = off.ship(0).motion.z;
        const float before = hp(off.ship(1), "INTERNAL_STRUCTURE");
        off.s_magazine_blast(0, off.now());
        CHECK(hp(off.ship(1), "INTERNAL_STRUCTURE") == before);
    }
}

TEST_CASE("dev chat commands pin the wind and change hulls") {
    BattleServerTest t(false, 1.0f, -1.0f, true);  // --dev-commands
    BattleClient& gunner = t.client(t.captain(0));
    t.chat(gunner, "/wind 90");
    CHECK(t.wind() == 90);
    CHECK(t.wind_pinned());
    t.chat(gunner, "/wind -30");
    CHECK(t.wind() == 330);
    t.chat(gunner, "/wind auto");
    CHECK_FALSE(t.wind_pinned());

    const std::string other = t.spawnable().front() == "Surprise" ? t.spawnable().back() : t.spawnable().front();
    const std::int32_t scene = t.ship(0).scene_id;
    t.chat(gunner, "/ship " + other);
    CHECK(t.ship(0).loadout.preset_name == other);
    CHECK(t.ship(0).scene_id == scene);
    CHECK(t.ship(0).player_name == "Gunner");
    CHECK(t.ship(0).team == 0);

    t.chat(gunner, "/ship NoSuchHull");
    CHECK(t.ship(0).loadout.preset_name == other);

    // /target replaces the first enemy bot; there is none yet.
    t.chat(gunner, "/target " + other);
    CHECK(t.ship(2).loadout.preset_name == "Surprise");
    t.ship(2).bot = true;
    t.chat(gunner, "/target " + other);
    CHECK(t.ship(2).loadout.preset_name == other);
    CHECK(t.ship(2).bot);

    t.chat(gunner, "/ships");
    t.chat(gunner, "/nonsense");
    CHECK(t.ship(1).loadout.preset_name == "Surprise");
}

// A captain tries the wind, his own hull and an enemy bot's.
void check_commands_refused(BattleServerTest& t) {
    BattleClient& gunner = t.client(t.captain(0));
    const std::string other = t.spawnable().front() == "Surprise" ? t.spawnable().back() : t.spawnable().front();
    const int wind = t.wind();
    const bool pinned = t.wind_pinned();
    t.ship(2).bot = true;
    t.chat(gunner, "/wind " + std::to_string((wind + 90) % 360));
    t.chat(gunner, "/ship " + other);
    t.chat(gunner, "/target " + other);
    CHECK(t.wind() == wind);
    CHECK(t.wind_pinned() == pinned);
    CHECK(t.ship(0).loadout.preset_name == "Surprise");
    CHECK(t.ship(2).loadout.preset_name == "Surprise");
}

TEST_CASE("without --dev-commands the chat commands do nothing") {
    BattleServerTest t;
    check_commands_refused(t);
}

TEST_CASE("under Promod the chat commands do nothing, --dev-commands or not") {
    BattleServerTest plain(true);
    check_commands_refused(plain);
    BattleServerTest dev(true, 1.0f, -1.0f, true);
    check_commands_refused(dev);
}

TEST_CASE("extend_roster adds a late captain and refuses a changed roster") {
    BattleServerTest t;
    CHECK_FALSE(t.s_extend_roster());  // nobody connected yet
    t.captain(0);
    CHECK_FALSE(t.s_extend_roster());  // the roster has not grown
    {
        std::ofstream(t.roster, std::ios::app) << "player\t1\t2\tSurprise\tLate\n";
    }
    REQUIRE(t.s_extend_roster());
    REQUIRE(t.ships().size() == 4);
    CHECK(t.roster_size() == 4);
    CHECK(t.ship(3).player_name == "Late");
    CHECK(t.ship(3).team == 1);
    CHECK(t.ship(0).player_name == "Gunner");

    SUBCASE("a row that changed under a running battle is refused") {
        std::string text;
        {
            std::ifstream in(t.roster);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        const auto mate = text.find("Mate");
        REQUIRE(mate != std::string::npos);
        text.replace(mate, 4, "Bosun");
        std::ofstream(t.roster) << text << "player\t0\t4\tSurprise\tLater\n";
        CHECK_FALSE(t.s_extend_roster());
        CHECK(t.ships().size() == 4);
    }
}

TEST_CASE("frames with a bad CRC, or from no client, are dropped") {
    BattleServerTest t;
    const std::size_t gunner = t.captain(0);
    const auto other = t.counters().other;
    t.deliver(gunner, BattleServerTest::ship_event(t.ship(0).scene_id, 999, {}), false);
    t.deliver_unknown();
    CHECK(t.counters().other == other);
    t.deliver(gunner, BattleServerTest::ship_event(t.ship(0).scene_id, 999, {}));  // an unknown event
    CHECK(t.counters().other == other + 1);
    t.deliver(gunner, BattleServerTest::ship_event(t.ship(1).scene_id, kEventDepowerSails, {}));  // not its ship
    CHECK(t.counters().other == other + 2);
    CHECK_FALSE(t.ship(1).depower_sails);
    t.deliver(gunner, std::vector<unsigned char>{9, 9});  // an unknown handler
    CHECK(t.counters().other == other + 3);
}

TEST_CASE("battle chat reaches everyone, the team, or only the sender") {
    BattleServerTest t(false, 1.0f, -1.0f, true);  // --dev-commands
    const std::size_t gunner = t.captain(0), mate = t.captain(1), enemy = t.captain(2);
    const auto sent = [&] { return std::array<std::int32_t, 3>{t.sent(gunner), t.sent(mate), t.sent(enemy)}; };
    auto before = sent();
    const auto grew = [&](std::array<std::int32_t, 3> by) {
        const auto now = sent();
        for (int i = 0; i < 3; ++i) CHECK_MESSAGE(now[i] - before[i] == by[i], "client " << i);
        before = now;
    };
    t.deliver(gunner, BattleServerTest::chat_line(kAllChat, "Gunner", "Ahoy"));
    grew({1, 1, 1});
    t.deliver(gunner, BattleServerTest::chat_line(kTeamChat, "Gunner", "Ours only"));
    grew({1, 1, 0});
    t.deliver(gunner, BattleServerTest::chat_line(kAllChat, "Gunner", "see www.example.com"));
    grew({1, 0, 0});  // the link notice
    t.deliver(gunner, BattleServerTest::chat_line(kAllChat, "Gunner", "/wind 45"));
    CHECK(t.wind() == 45);
    grew({2, 1, 1});  // the new wind to everyone, and the command's answer
    t.deliver(enemy, BattleServerTest::chat_line(kAllChat, "Enemy", std::string(kMaxBattleChatBytes + 1, 'a')));
    grew({0, 0, 1});  // too long: a notice
    t.deliver(enemy, BattleServerTest::chat_line(kAllChat, "Enemy", std::string(kMaxBattleChatBytes + 1, 'a')));
    grew({0, 0, 0});  // the notices are rate-limited too

    SUBCASE("a flood is cut off after the burst") {
        for (int line = 0; line < 5; ++line) t.deliver(mate, BattleServerTest::chat_line(kAllChat, "Mate", "hi"));
        grew({5, 5, 5});
        t.deliver(mate, BattleServerTest::chat_line(kAllChat, "Mate", "one more"));
        grew({0, 1, 0});  // only the rate notice, to the sender
    }
    SUBCASE("a captain who has not spawned, or a spectator, says nothing") {
        t.client(mate).spawned = false;
        t.deliver(mate, BattleServerTest::chat_line(kAllChat, "Mate", "early"));
        grew({0, 0, 0});
        t.client(mate).spawned = true;
        t.client(mate).spectator = true;
        t.deliver(mate, BattleServerTest::chat_line(kAllChat, "Mate", "watching"));
        grew({0, 0, 0});
    }
    SUBCASE("a line of only control characters is dropped") {
        t.deliver(gunner, BattleServerTest::chat_line(kAllChat, "Gunner", "\x01\x02"));
        grew({0, 0, 0});
    }
}

TEST_CASE("a roster #nochat name can neither send nor read battle chat") {
    BattleServerTest t;
    {
        std::ofstream(t.roster, std::ios::app) << "#nochat Mate\n";
    }
    const std::size_t gunner = t.captain(0), mate = t.captain(1), enemy = t.captain(2);
    const std::int32_t g = t.sent(gunner), m = t.sent(mate), e = t.sent(enemy);
    t.deliver(gunner, BattleServerTest::chat_line(kAllChat, "Gunner", "Ahoy"));
    CHECK(t.sent(gunner) == g + 1);
    CHECK(t.sent(mate) == m);  // gets no one's lines
    CHECK(t.sent(enemy) == e + 1);
    t.deliver(mate, BattleServerTest::chat_line(kAllChat, "Mate", "hello"));
    CHECK(t.sent(mate) == m + 1);  // "Chat is turned off" to the sender only
    CHECK(t.sent(gunner) == g + 1);
    CHECK(t.sent(enemy) == e + 1);
}

TEST_CASE("ship events from the captain: crew focus, standing guns down, surrender, sails") {
    BattleServerTest t;
    const std::size_t gunner = t.captain(0);
    BattleShip& ship = t.ship(0);
    const std::int32_t scene = ship.scene_id;

    const unsigned focus = ship.crew_focus;
    const float gunnery = hp(ship, "CREW_SKILL_2");
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventSwitchCrewMode, {1}));
    CHECK(ship.crew_focus == (focus ^ 2u));
    CHECK(hp(ship, "CREW_SKILL_2") != gunnery);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventSwitchCrewMode, {1}));
    CHECK(ship.crew_focus == (focus ^ 2u));  // refused: one change per wait
    ship.crew_focus_changed_at -= ship_crew_focus_wait(ship) + 1.0f;
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventSwitchCrewMode, {1}));
    CHECK(ship.crew_focus == focus);
    CHECK(hp(ship, "CREW_SKILL_2") == gunnery);
    ship.crew_focus_changed_at = -1.0f;
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventSwitchCrewMode, {kCrewSkills}));  // no such skill
    CHECK(ship.crew_focus == focus);

    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventSyncReloadingDecksMask, {0x05, 0x00}));
    CHECK(ship.reloading_decks_mask == 0x0005);
    const std::int32_t before = t.sent(gunner);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventGetCrewSkillState, {}));
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventGetRepairCooldown, {}));
    CHECK(t.sent(gunner) == before + 2);

    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventShipStartSurrender, {0}));
    CHECK(ship.surrender_at > 0.0f);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventShipCancelSurrender, {}));
    CHECK(ship.surrender_at < 0.0f);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventDepowerSails, {}));
    CHECK(ship.depower_sails);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventDepowerSails, {}));
    CHECK_FALSE(ship.depower_sails);

    // A wreck that is no wreck: the answer is "no", nothing is locked.
    const std::int32_t asked = t.sent(gunner);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventCanAssignCrew,
                                                   {static_cast<unsigned char>(t.ship(2).scene_id)}));
    CHECK(t.sent(gunner) == asked + 1);

    // The ship events the other tests drive directly, here as frames.
    naval::damage_module(ship.loadout, "ARMOR_LEFT", 500.0f);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventUseRepairKit, {static_cast<unsigned char>(naval::slot_id("ARMOR_FRONT"))}));
    CHECK(ship.repairs.cooldown_until.count("REPAIR_ARMOR") == 1);
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventChangeBullet, {3, 1}));  // canister, right
    CHECK(ammo(t, 0, 2)->name == "Canister");
    const auto other = t.counters().other;
    t.deliver(gunner, BattleServerTest::ship_event(scene, kEventChangeBullet, {3}));  // too short
    CHECK(t.counters().other == other + 1);
}

TEST_CASE("only the captain is told the ship's crew focus") {
    BattleServerTest t;
    const std::size_t gunner = t.captain(0), enemy = t.captain(1);
    BattleShip& ship = t.ship(0);
    ship.datacore_dirty = true;
    t.s_flush_syncs();  // the first sync carries every module
    const auto others_see = make_universal_ship_init(ship, Viewer::Other), own = make_universal_ship_init(ship, Viewer::Captain);
    const std::int32_t g = t.sent(gunner), e = t.sent(enemy);

    t.deliver(gunner, BattleServerTest::ship_event(ship.scene_id, kEventSwitchCrewMode, {1}));  // Gunnery off
    REQUIRE((ship.crew_focus & 2u) == 0);
    const std::int32_t answered = t.sent(gunner);
    CHECK(answered == g + 1);  // SET_CREW_SKILL_STATE
    t.s_flush_syncs();
    CHECK(t.sent(gunner) == answered + 1);
    CHECK(t.sent(enemy) == e);
    // Nor from a ship spawned for them later.
    CHECK(make_universal_ship_init(ship, Viewer::Other) == others_see);
    CHECK(make_universal_ship_init(ship, Viewer::Captain) != own);

    naval::damage_module(ship.loadout, "ARMOR_LEFT", 100.0f);  // the hull still shows
    ship.datacore_dirty = true;
    t.s_flush_syncs();
    CHECK(t.sent(enemy) == e + 1);
}

TEST_CASE("each ball's path goes only to those aboard: the captain and a spectator watching from the ship") {
    BattleServerTest t;
    const std::size_t gunner = t.captain(0), enemy = t.captain(1), watcher = t.captain(0), other = t.captain(1);
    t.client(watcher).spectator = t.client(other).spectator = true;
    t.load_guns(0);
    REQUIRE(t.s_fire_right(0, false));
    const auto balls = static_cast<std::int32_t>(t.due_bullets());
    REQUIRE(balls > 1);
    const std::int32_t g = t.sent(gunner), e = t.sent(enemy), w = t.sent(watcher), o = t.sent(other);
    CHECK(e > 0);  // FIRE itself goes to everyone: they draw the broadside from it
    t.s_launch_bullets(t.now() + 60.0f);
    CHECK(t.due_bullets() == 0);
    CHECK(t.sent(gunner) == g + balls);
    CHECK(t.sent(watcher) == w + balls);
    CHECK(t.sent(enemy) == e);
    CHECK(t.sent(other) == o);
}

TEST_CASE("another captain is not told a ship's upgrades, books and perks") {
    BattleServerTest t;
    BattleShip plain = t.ship(0), fitted = t.ship(0);
    const auto deck = std::find_if(plain.loadout.modules.begin(), plain.loadout.modules.end(), [](const naval::ModuleSlot& module) {
        return module.slot_name.rfind("DECK_", 0) == 0 && module.cannon_firepower > 0.0f;
    });
    REQUIRE(deck != plain.loadout.modules.end());
    naval::ItemModule item;  // one of each kind the stock game never shows
    for (const char* effect : {"SHIP_MAX_SPEED", "SHIP_TURNING_SPEED", "FIREZONE_HORIZONTAL_ROTATION_SPEED",
                               "CREW_DAMAGE_RECEIVED_DECREASE_PERCENT", "PERK_CANNON_RELOAD_MODIFICATOR", "MARINES_PERCENTAGE"}) {
        item.modifiers.push_back({"NONE", effect, 0.1f, 5.0f});
    }
    for (const char* effect : {"CANNON_RELOAD_TIME", "CANNON_BASIC_DAMAGE", "CANNON_CREW_REQUIRED", "FIRE_PROBABILITY"}) {
        item.modifiers.push_back({"DECK_ALL", effect, 0.0f, -7.0f});
    }
    for (const char* slot : {"ARMOR_ALL_SIDES", "INTERNAL_STRUCTURE", "SAIL", "RUDDER", "WATER_PUMP"}) {
        item.modifiers.push_back({slot, "MODULE_BASE_HP", 0.0f, 20.0f});
    }
    item.modifiers.push_back({"MAST", "MAST_BOTTOM_SECTION_HP", 0.0f, 25.0f});
    item.modifiers.push_back({"REPAIR_ARMOR", "REPAIR_PERCENT", 0.0f, 10.0f});
    naval::apply_external_module(fitted.modifiers, item);
    naval::materialize_external_base_hp(fitted.loadout, fitted.modifiers);
    init_rigging(fitted);
    CHECK(make_universal_ship_init(fitted, Viewer::Captain) != make_universal_ship_init(plain, Viewer::Captain));
    // To everyone else, and to those watching aboard, the very same ship.
    CHECK(make_universal_ship_init(fitted, Viewer::Other) == make_universal_ship_init(plain, Viewer::Other));
    CHECK(make_universal_ship_init(fitted, Viewer::Spectator) == make_universal_ship_init(plain, Viewer::Spectator));

    // Hit points keep their part of the whole, in the module, the sails and
    // the masts.
    naval::ModuleSlot* side = naval::find_module(fitted.loadout, "ARMOR_LEFT");
    const float plain_base = naval::find_module(plain.loadout, "ARMOR_LEFT")->base_hp;
    REQUIRE(side->base_hp == doctest::Approx(1.2f * plain_base));
    side->current_hp *= 0.5f;
    CHECK(shown_hp(*side, side->current_hp)[0] == plain_base);
    CHECK(shown_hp(*side, side->current_hp)[1] == doctest::Approx(0.5f * plain_base));
    CHECK(shown_sail_scale(fitted) == doctest::Approx(1.0f / 1.2f));
    CHECK(shown_sail_scale(plain) == 1.0f);
    bool bottom = false;
    for (std::size_t section = 0; section < fitted.model.sections.size(); ++section) {
        const bool boosted = fitted.model.sections[section].hp_attribute == "MAST_BOTTOM_SECTION_HP";
        bottom = bottom || boosted;
        CHECK(shown_section_scale(fitted, static_cast<int>(section)) == doctest::Approx(boosted ? 1.0f / 1.25f : 1.0f));
    }
    CHECK(bottom);

    // What the stock game draws a shot or a bounce from stays, as one total.
    naval::ItemModule drawn;
    for (const char* effect : {"CANNON_DISPERSION_PER100M", "CANNON_DISPERSION_VERTICAL_PER100M", "CANNON_BASIC_PENETRATION"}) {
        drawn.modifiers.push_back({"DECK_ALL", effect, 0.0f, -10.0f});
        drawn.modifiers.push_back({"DECK_ALL", effect, 0.0f, 4.0f});
    }
    naval::apply_external_module(fitted.modifiers, drawn);
    const naval::ShipModifiers shown = shown_modifiers(fitted.modifiers);
    for (const char* effect : {"CANNON_DISPERSION_PER100M", "CANNON_DISPERSION_VERTICAL_PER100M", "CANNON_BASIC_PENETRATION"}) {
        CHECK(naval::slot_attribute_or(fitted.loadout, shown, deck->slot_id, effect) ==
              naval::slot_attribute_or(fitted.loadout, fitted.modifiers, deck->slot_id, effect));
    }
    CHECK(shown.external_ship.empty());
    CHECK(make_universal_ship_init(fitted, Viewer::Other) != make_universal_ship_init(plain, Viewer::Other));
}

TEST_CASE("others are told how much of a ship's masts is left, not which section is hurt") {
    BattleServerTest t;
    const std::size_t captain = t.captain(0), enemy = t.captain(1);
    BattleShip& ship = t.ship(0);
    const int sections = static_cast<int>(ship.section_hp.size());
    REQUIRE(sections > 2);
    ship.datacore_dirty = true;
    t.s_flush_syncs();
    std::vector<float> first;
    for (const int hurt : {0, sections - 1}) {
        BattleShip hit = ship;
        hit.section_hp[hurt] -= 50.0f;
        float share = 0.0f;
        const auto shown = shown_section_hp(hit, share);
        CHECK(share < 1.0f);
        if (first.empty()) first = shown;
        for (int section = 0; section < sections; ++section) {
            CHECK(shown[section] == doctest::Approx(ship.section_hp[section] * share));  // all the same part
            CHECK(shown[section] == doctest::Approx(first[section]));
        }
    }
    const std::int32_t c = t.sent(captain), e = t.sent(enemy);
    ship.section_hp[0] *= 0.5f;
    t.s_send_section_hp(0, 0);
    CHECK(t.sent(captain) == c + 1);  // the very section
    CHECK(t.sent(enemy) == e);
    t.s_flush_syncs();
    CHECK(t.sent(captain) == c + 1);
    CHECK(t.sent(enemy) == e + sections);
    t.s_flush_syncs();
    CHECK(t.sent(enemy) == e + sections);  // once
}

TEST_CASE("whoever comes aboard mid-battle is told which masts are down or hurt") {
    // Messages at the spawn, then those with a captain's first input.
    const auto messages = [](bool fallen, bool spectator) {
        BattleServerTest t;
        if (fallen) {
            BattleShip& ship = t.ship(1);
            int top = 0;  // of the first mast
            while (ship.model.sections[top].above >= 0) top = ship.model.sections[top].above;
            t.s_break_section(1, top);
        }
        const std::size_t newcomer = t.captain(0, false);
        t.client(newcomer).spectator = spectator;
        t.s_spawn(newcomer);
        const std::int32_t spawned = t.sent(newcomer);
        if (!spectator) t.s_send_stocked_hold(newcomer);
        return std::array<std::int32_t, 2>{spawned, t.sent(newcomer) - spawned};
    };
    BattleServerTest t;
    const auto masts = make_masts_so_far(t.ship(1), Viewer::Other);
    CHECK(masts.empty());
    const std::int32_t told = static_cast<std::int32_t>(t.ship(1).model.sections.size()) + 1;  // each section, and the fall
    const auto whole = messages(false, false), down = messages(true, false);
    CHECK(down[0] == whole[0]);  // a captain's client is not ready for it yet
    CHECK(down[1] == whole[1] + told);
    CHECK(messages(true, true)[0] == messages(false, true)[0] + told);  // a spectator sends no input to wait for
}

TEST_CASE("battle sails are shown once they are set, not when they are ordered") {
    BattleServerTest t;
    std::vector<BattleShip> one{t.ship(0)};
    const auto sails = [&](naval::SailState order, float level) {
        one[0].motion.sail = order;
        one[0].motion.sail_level_percent = level;
        return make_universal_ship_additional_update(0.0f, one);
    };
    CHECK(sails(naval::SailState::Battle, 90.0f) == sails(naval::SailState::Full, 90.0f));
    CHECK(sails(naval::SailState::Battle, 90.0f) == sails(naval::SailState::Stop, 90.0f));
    CHECK(sails(naval::SailState::Battle, 75.0f) != sails(naval::SailState::Full, 75.0f));
}

TEST_CASE("the water in a hull is told to its captain and to those watching aboard") {
    BattleServerTest t;
    const std::size_t captain = t.captain(0), enemy = t.captain(1), watcher = t.captain(0);
    t.client(watcher).spectator = true;
    BattleShip& ship = t.ship(0);
    const auto dry = make_universal_ship_init(ship, Viewer::Other);
    ship.datacore_dirty = true;
    t.s_flush_syncs();
    const std::int32_t c = t.sent(captain), e = t.sent(enemy), w = t.sent(watcher);
    ship.flooding.water = 0.4f;
    t.s_flush_syncs();
    CHECK(t.sent(captain) > c);
    CHECK(t.sent(watcher) > w);
    CHECK(t.sent(enemy) == e);
    CHECK(make_universal_ship_init(ship, Viewer::Other) == dry);
    CHECK(make_universal_ship_init(ship, Viewer::Spectator) != dry);
}

// A captain's client, honest or not: helm messages with the aim report behind
// them (client/loader/AimReport.cs, GunAim.cs), and shots.
struct AimClient {
    BattleShip& ship;
    float clock = 100.0f;
    int side = 1, camera = 4, flags = 0x10;  // the aiming view, the guns following it
    float across = 0.0f, up = 0.0f, wanted = 0.0f;
    float look = 90.0f, look_up = 0.0f, height = 0.0f;

    explicit AimClient(BattleShip& of) : ship(of) { stand(); }
    void stand() { height = ship_point_to_world(ship.motion, {ship.model.decks[deck()].aim_x, ship.model.decks[deck()].aim_y, ship.model.decks[deck()].aim_z}).y; }
    std::size_t deck() const {
        naval::guard::ZoneGuns guns;
        return static_cast<std::size_t>(aiming_deck(ship, static_cast<unsigned char>(side), nullptr, guns));
    }
    std::vector<unsigned char> message(int more = 0) const {
        std::vector<unsigned char> input{kShipsManager, kShipInput};
        append_f32(input, 0.0f);  // helm
        input.push_back(2);       // sails
        append_f32(input, 0.0f);
        append_f32(input, 0.0f);
        input.push_back(0);
        input.push_back(static_cast<unsigned char>(0x80 | (side << 4)));
        append_f32(input, 0.0f);
        append_f32(input, clock);
        const auto put = [&](float value) { append_i16(input, static_cast<std::int16_t>(std::lround(std::clamp(value, -32767.0f, 32767.0f)))); };
        put(across / 90.0f * 16000.0f);
        input.push_back(static_cast<unsigned char>(camera | flags | more));
        put(up * 360.0f);
        put(wanted * 360.0f);
        put(look * 180.0f);
        put(look_up * 360.0f);
        append_i16(input, static_cast<std::int16_t>(static_cast<std::uint16_t>(height * 100.0f)));
        input.push_back(45);
        return input;
    }
    bool send(const std::vector<unsigned char>& bytes) {
        ReceivedUniversal received;
        received.content = bytes.data() + 2;
        received.content_length = bytes.size() - 2;
        AimReport report;
        if (!decode_aim_report(received, report)) return false;
        take_aim_report(ship, report, clock);
        return true;
    }
    // Looks there, and the guns said to be there already.
    void aim(float to_across, float to_up) {
        look = 90.0f - to_across;
        look_up = to_up * 1.5f;
        across = to_across;
        up = wanted = to_up;
    }
    void hold(float seconds) {
        for (const float end = clock + seconds; clock < end; clock += 0.05f) send(message());
    }
    struct Shot { float across, range; };
    // Asks for a range and an angle; what the server fires at instead.
    Shot fire(float range, float angle, bool told = true) {
        if (told) send(message(0x20));
        auto context = make_bot_fire_context(ship, static_cast<unsigned char>(side), clock, range, angle);
        enforce_aim(ship, context, clock, true);
        return {read_f32(context.data() + 19) * 90.0f, read_f32(context.data() + 7)};
    }
    float range(float at_up) const {
        naval::guard::ZoneGuns guns;
        aiming_deck(ship, static_cast<unsigned char>(side), nullptr, guns);
        return static_cast<float>(naval::guard::zone_distance_at(guns, at_up));
    }
};

TEST_CASE("an aim report is read as the client packs it") {
    BattleServerTest t;
    std::vector<unsigned char> message = AimClient(t.ship(0)).message();
    CHECK(message.size() == 39);
    // The very bytes of the client's own test (tests/DemoTests.cs).
    message = {0x01, 0x0a, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0x0f, 0xb7, 0x28, 0x3f, 0, 0xa0, 0, 0, 0, 0, 0, 0x59, 0x0c, 0xe5, 0x42, 0xfe, 0xff,
               0x14, 0x68, 0x01, 0x68, 0x01, 0x4c, 0xc6, 0x68, 0x01, 0x90, 0x01, 0x2d};
    message.erase(message.begin() + 19);  // written above with one zero too many
    ReceivedUniversal received;
    received.content = message.data() + 2;
    received.content_length = message.size() - 2;
    AimReport report;
    REQUIRE(decode_aim_report(received, report));
    CHECK(static_cast<int>(report.side) == 2);
    CHECK(report.camera == AimCamera::Aiming);
    CHECK(report.turning);
    CHECK_FALSE(report.shot);
    CHECK_FALSE(report.keys);
    CHECK(report.up_deg == 1.0f);
    CHECK(report.up_wanted_deg == 1.0f);
    CHECK(report.look_up_deg == 1.0f);
    CHECK(report.look_deg == doctest::Approx(-82.0667f));
    CHECK(report.camera_height == 4.0f);
    received.content_length = 25;  // the stock client reports nothing
    CHECK_FALSE(decode_aim_report(received, report));
}

TEST_CASE("a range is measured with the flight time the client was given") {
    BattleServerTest t;
    BattleShip& ship = t.ship(0);
    naval::guard::ZoneGuns plain, trimmed;
    ship.loadout.slot_modifiers.clear();
    REQUIRE(aiming_deck(ship, 1, nullptr, plain) >= 0);
    apply_gunnery_trims(ship.loadout, 1.5f, 0.8f);
    REQUIRE(aiming_deck(ship, 1, nullptr, trimmed) >= 0);
    CHECK(trimmed.fly_time == doctest::Approx(1.5 * plain.fly_time));
    CHECK(trimmed.altitude == plain.altitude);
    CHECK(trimmed.speed == plain.speed);
}

TEST_CASE("guns do not follow a look the screen did not show") {
    BattleServerTest t;
    BattleShip& ship = t.ship(0);
    AimClient me(ship);
    me.hold(5.0f);
    me.aim(10.0f, 0.0f);
    me.flags |= 0x80;  // the client: the picture was of something else
    me.hold(20.0f);
    CHECK(me.fire(me.range(0.0f), 10.0f).across == 0.0f);
    me.flags &= ~0x80;
    me.hold(20.0f);
    CHECK(me.fire(me.range(0.0f), 10.0f).across == doctest::Approx(10.0f));
}

TEST_CASE("a shot the captain aims goes where they aimed it") {
    BattleServerTest t;
    AimClient me(t.ship(0));
    me.aim(0.0f, 0.0f);
    me.hold(3.0f);
    auto shot = me.fire(me.range(0.0f), 0.0f);
    CHECK(shot.range == me.range(0.0f));
    CHECK(shot.across == 0.0f);
    const float side = 0.5f * effective_fire_zone(me.ship).max_horizontal_angle;
    me.aim(side, 3.0f);
    me.hold(30.0f);
    shot = me.fire(me.range(3.0f), side);
    CHECK(shot.range == me.range(3.0f));
    CHECK(shot.across == doctest::Approx(side).epsilon(0.001));
}

#ifdef MORE_TESTS  // battle_server.sh: more of the same kind, from another file
#include MORE_TESTS
#endif

TEST_CASE("single shots keep to the hull's cooldown") {
    BattleServerTest t;
    t.load_guns(0);
    const float cooldown = naval::ship_attribute_or(t.ship(0).loadout, t.ship(0).modifiers, "SHIP_SINGLE_SHOT_COOLDOWN", 0.0f);
    CHECK(cooldown == 1.0f);  // the game data's, on every hull
    int fired = 0;
    for (int attempt = 0; attempt < 8; ++attempt) fired += t.s_fire_right(0, true);
    CHECK(fired == 3);  // all at once: the allowance for a slow line
    CHECK(t.due_bullets() == 3);
    CHECK_FALSE(t.s_fire_right(0, true));
    t.load_guns(1);
    CHECK(t.s_fire_right(1, true));      // each ship on its own
    t.ship(0).single_shot_due -= cooldown;  // a second later
    CHECK(t.s_fire_right(0, true));
    CHECK_FALSE(t.s_fire_right(0, true));
    CHECK(t.s_fire_right(0, false));     // a broadside does not wait
}

TEST_CASE("a roster that cannot be read keeps the last address list") {
    BattleServerTest t(true);
    std::string text;
    {
        std::ifstream in(t.roster);
        std::ostringstream all;
        all << in.rdbuf();
        text = all.str();
    }
    std::ofstream(t.roster) << "#allow 10.1.2.3\n" << text;
    t.s_refresh_allow_list();
    REQUIRE(t.allowed().count("10.1.2.3") == 1);
    std::remove(t.roster.c_str());  // the lobby replacing it, or a failed read
    t.s_refresh_allow_list();
    CHECK(t.allowed().count("10.1.2.3") == 1);  // not an empty list, which would switch the filter off
    std::ofstream(t.roster) << "#allow 10.9.9.9\n" << text;
    t.s_refresh_allow_list();
    CHECK(t.allowed().count("10.1.2.3") == 0);
    CHECK(t.allowed().count("10.9.9.9") == 1);
}

TEST_CASE("a captain's join checks the address the roster lists for the seat now") {
    BattleServerTest t(true);
    std::string text;
    {
        std::ifstream in(t.roster);
        std::ostringstream all;
        all << in.rdbuf();
        text = all.str();
    }
    REQUIRE(t.reservations().at("Gunner") == 0);
    const auto refused_from = [&](std::uint64_t guid, const char* from) {
        const LogCapture log;
        t.join(guid, "Gunner", from);
        return log.has("not the address that joined");
    };
    std::ofstream(t.roster) << "#addr 0 10.1.2.3\n" << text;
    t.s_refresh_allow_list();  // the 100 ms check reads it first
    CHECK(refused_from(0x6001, "10.9.9.9"));
    // The captain joined the lobby again from another address: the next
    // join reads the roster's new #addr.
    std::ofstream(t.roster) << "#addr 0 10.9.9.9\n" << text;
    CHECK(refused_from(0x6002, "10.1.2.3"));
    std::remove(t.roster.c_str());  // gone for a moment: the last list stands
    CHECK(refused_from(0x6003, "10.1.2.3"));
    std::ofstream(t.roster) << "#addr 0 10.9.9.9\n" << text;
    CHECK_FALSE(refused_from(0x6004, "10.9.9.9"));
}

namespace {

}  // namespace

TEST_CASE("a join over the rate limit is refused at once unless the connection has joined") {
    BattleServerTest t;
    const std::string bad(100, 'x');  // not a valid captain name: refused, but it spends the join
    {
        LogCapture log;
        for (int i = 0; i < 3; ++i) t.join(0x5150, bad);
        CHECK_FALSE(log.has("too many joins"));
        t.join(0x5150, bad);
        CHECK(log.has("Join refused: too many joins"));  // closed, not left to the join deadline
        CHECK_FALSE(log.has("Join ignored"));
    }
    {
        LogCapture log;
        const std::size_t joined = t.captain(0);
        for (int i = 0; i < 4; ++i) t.join(t.client(joined).guid.g, bad);
        CHECK(log.has("Join ignored: too many joins"));  // a joined connection keeps its seat
        CHECK_FALSE(log.has("Join refused: too many joins"));
    }
}

TEST_CASE("Promod lobby commands: concede, say, watch") {
    BattleServerTest t(true);
    t.command(1, "concede", "-", 1);
    CHECK(t.conceded() == 1);
    CHECK(t.state_head().at(1) == "1");
    CHECK(t.state_head().at(2).empty());

    t.command(2, "say", "-", 0, "Server update in five minutes");
    CHECK(t.state_head().at(1) == "2");
    CHECK(t.state_head().at(2).empty());

    const std::size_t visitor = t.captain(0, false);
    t.client(visitor).name = "Visitor";
    t.command(3, "watch", "Visitor", 2, "127.0.0.5");
    CHECK(t.watchers().at("Visitor") == 2);
    CHECK(t.watcher_addresses().at("Visitor") == "127.0.0.5");
    CHECK(t.client(visitor).spectator);
    CHECK(t.client(visitor).ship == 2);

    SUBCASE("an old sequence or another battle's command is ignored") {
        t.command(3, "concede", "-", 0);
        CHECK(t.conceded() == 1);
        t.command(9, "concede", "-", 0, "-", "an-older-battle");
        CHECK(t.conceded() == 1);
        CHECK(t.state_head().at(1) == "3");
    }
    SUBCASE("after the battle a concession changes nothing") {
        t.end_battle();
        t.command(4, "concede", "-", 0);
        CHECK(t.conceded() == 1);
        CHECK(t.state_head().at(1) == "4");
    }
}

TEST_CASE("Promod lobby commands: admit a captain to a bot's ship") {
    BattleServerTest t(true);
    t.command(1, "admit", "Newcomer", 2, "Surprise");
    CHECK(t.state_head().at(2) == "bot slot is unavailable");  // a captain sails it
    t.command(2, "admit", "Newcomer", 9, "Surprise");
    CHECK(t.state_head().at(2) == "bot slot is unavailable");  // no such slot

    t.ship(2).bot = true;  // the enemy captain left; a bot sails it
    t.drop_reservation("Enemy");
    t.command(3, "admit", "Newcomer", 2, "Surprise");
    CHECK(t.state_head().at(2) == "ship could not be loaded");  // the roster does not name them yet

    std::string text;
    {
        std::ifstream in(t.roster);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    const auto enemy = text.find("Enemy");
    REQUIRE(enemy != std::string::npos);
    text.replace(enemy, 5, "Newcomer");
    std::ofstream(t.roster) << text;
    t.command(4, "fly", "Newcomer", 2, "Surprise");
    CHECK(t.state_head().at(2) == "invalid Promod operation");
    t.command(5, "admit", "Newcomer", 2, "Surprise");
    CHECK(t.state_head().at(2).empty());
    CHECK(t.ship(2).player_name == "Newcomer");
    CHECK_FALSE(t.ship(2).bot);
    CHECK(t.reservations().at("Newcomer") == 2);
    CHECK(t.archived() == 1);  // the bot's part of the result is kept apart

    t.ship(1).bot = true;
    t.drop_reservation("Mate");
    t.command(6, "admit", "Newcomer", 1, "Surprise");  // already admitted
    CHECK(t.state_head().at(2) == "invalid Promod operation");
}

TEST_CASE("Promod lobby commands: a sunk captain takes over a bot's ship") {
    BattleServerTest t(true);
    t.ship(1).bot = true;  // the bot of the captain's team
    t.ship(1).player_name = "[BOT] Surprise";
    t.drop_reservation("Mate");
    const std::string captain = t.ship(0).player_name;
    const std::size_t me = t.captain(0);

    t.command(1, "take", captain, 1);
    CHECK(t.state_head().at(2) == "only a captain whose ship is lost can take over a bot");  // still afloat
    t.ship(0).flooding.sunk = true;
    t.command(2, "take", captain, 2);
    CHECK(t.state_head().at(2) == "that ship cannot be taken over");  // an enemy captain's
    t.ship(2).bot = true;
    t.command(3, "take", captain, 2);
    CHECK(t.state_head().at(2) == "that ship cannot be taken over");  // an enemy bot's
    t.command(4, "take", "Nobody", 1);
    CHECK(t.state_head().at(2) == "only a captain whose ship is lost can take over a bot");
    CHECK(t.client(me).ship == 0);

    naval::damage_module(t.ship(1).loadout, "ARMOR_LEFT", 500.0f);
    const float hull = hp(t.ship(1), "ARMOR_LEFT");
    const unsigned focus = t.ship(1).crew_focus;
    const float x = t.ship(1).motion.x;
    t.command(5, "take", captain, 1);
    CHECK(t.state_head().at(2).empty());
    CHECK(t.client(me).ship == 1);
    CHECK_FALSE(t.client(me).spectator);
    CHECK(t.ship(1).commanded);
    // The same ship, as it was, and still the bot's in the result.
    CHECK(hp(t.ship(1), "ARMOR_LEFT") == hull);
    CHECK(t.ship(1).motion.x == x);
    CHECK(t.ship(1).bot);
    CHECK(t.ship(1).player_name == "[BOT] Surprise");
    CHECK(t.reservations().at(captain) == 0);
    CHECK(t.archived() == 0);

    const std::int32_t scene = t.ship(1).scene_id;
    SUBCASE("they use its crew, kits and guns; they cannot strike its colours") {
        t.deliver(me, BattleServerTest::ship_event(scene, kEventSwitchCrewMode, {1}));
        CHECK(t.ship(1).crew_focus == (focus ^ 2u));
        CHECK(t.repair(1, "ARMOR_FRONT"));
        t.deliver(me, BattleServerTest::ship_event(scene, kEventShipStartSurrender, {0}));
        CHECK(t.ship(1).surrender_at < 0.0f);
        t.s_release(captain);
        CHECK_FALSE(t.ship(1).commanded);
        CHECK(t.ship(1).crew_focus == focus);  // the bot's own again
        CHECK(t.client(me).ship == 0);
        CHECK_FALSE(t.repair(1, "SAIL"));
    }
    SUBCASE("watching a teammate gives the ship back") {
        t.command(6, "watch", captain, 1);
        CHECK(t.commands().empty());
        CHECK_FALSE(t.ship(1).commanded);
        CHECK(t.client(me).spectator);
    }
    SUBCASE("a second captain cannot take it") {
        // Ship 2's captain, moved to this team, lost their ship too.
        t.ship(2).bot = false;
        t.ship(2).team = t.ship(0).team;
        t.ship(2).flooding.sunk = true;
        t.command(6, "take", t.ship(2).player_name, 1);
        CHECK(t.state_head().at(2) == "another captain already commands that ship");
        CHECK(t.commands().at(captain) == 1);
    }
    SUBCASE("nobody can be admitted to it while they command it") {
        t.command(6, "admit", "Newcomer", 1, "Surprise");
        CHECK(t.state_head().at(2) == "bot slot is unavailable");
        CHECK(t.ship(1).commanded);
        CHECK(t.ship(1).bot);
        CHECK(t.ship(1).player_name == "[BOT] Surprise");
        CHECK(t.commands().at(captain) == 1);
        CHECK(t.reservations().count("Newcomer") == 0);
        CHECK(t.client(me).ship == 1);
    }
    SUBCASE("a ship lost under them cannot be taken again") {
        t.ship(1).flooding.sunk = true;
        t.command(6, "take", captain, 1);
        CHECK(t.state_head().at(2) == "that ship cannot be taken over");
    }
}

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    int split = 1;
    while (split < argc && std::string(argv[split]) != "--") ++split;
    if (split == argc) {
        std::cerr << "usage: promod-battle-server-tests [doctest options] -- <battle server flags>\n";
        return 2;
    }
    std::vector<char*> server_args{argv[0]};
    for (int i = split + 1; i < argc; ++i) server_args.push_back(argv[i]);
    base_config = parse_args(static_cast<int>(server_args.size()), server_args.data());
    if (base_config.nostalgia_sailing) {
        auto table = std::make_shared<naval::NostalgiaTable>();
        std::string error;
        const bool loaded = base_config.nostalgia_table_path.empty()
            ? naval::build_nostalgia_table(base_config.nostalgia_database, base_config.nostalgia_ship_data, *table, error)
            : naval::read_nostalgia_table(base_config.nostalgia_table_path, *table, error);
        if (!loaded) {
            std::cerr << "Cannot load NOSTALGIA sailing: " << error << "\n";
            return 1;
        }
        base_config.nostalgia = std::move(table);
    }
    doctest::Context context(split, argv);
    return context.run();
}

// -- the server's demo (battle_demo.h) -------------------------------------------

TEST_CASE("demo: a disk that fails ends the recording, not the battle") {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / ("promod-demo-" + std::to_string(::getpid()));
    fs::create_directories(folder);
    const std::string order_file = (folder / "demo.order").string(), file = (folder / "demos" / "a.napdemo").string();
    std::ofstream(order_file) << "g1\n" << file << "\n\n{\"battle\":\"g1\"}\n";
    naval::BattleDemo::Order order;
    CHECK(!naval::BattleDemo::read_order(order_file, "g2", order));  // the last round's order
    CHECK(!naval::BattleDemo::read_order(order_file, "", order));
    CHECK(!naval::BattleDemo::read_order(order_file + "-none", "g1", order));
    REQUIRE(naval::BattleDemo::read_order(order_file, "g1", order));

    const std::vector<unsigned char> message(50000, 7);
    std::string why;
    {
        naval::BattleDemo demo;
        demo.sent({1}, true, message);  // not recording: nothing
        CHECK(!fs::exists(file));
        demo.start(order, order_file + ".seal");
        demo.joined(1, "{\"name\":\"Ana\"}");
        for (int i = 0; i < 20; ++i) demo.sent({1, 2}, true, message);
        demo.sent({1}, true, std::vector<unsigned char>(65535, 1));  // does not fit a record: left out
        CHECK(demo.tick(why));
        demo.stop("{\"end\":1}");
        CHECK(!demo.active());
        std::ifstream seal(order_file + ".seal");
        std::string generation, id, text;
        int blocks = 0;
        seal >> generation >> id >> blocks >> text;
        CHECK(generation == "g1");
        CHECK(blocks == 4);  // 1 MB in blocks of 256 KB
        CHECK(text.size() == 64);
        CHECK(fs::file_size(file) > 1000);
    }
    for (const std::string& bad : {(folder / "demo.order" / "in a file" / "a.napdemo").string(), std::string("/dev/full")}) {
        naval::BattleDemo demo;
        order.file = bad;
        demo.start(order, order_file + ".seal");
        bool told = false;
        for (int i = 0; i < 400 && !told; ++i) {
            for (int j = 0; j < 6; ++j) demo.sent({1}, true, message);
            told = !demo.tick(why);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK_MESSAGE(told, bad);
        CHECK(!why.empty());
        CHECK(!demo.active());
        CHECK(demo.tick(why));  // said once
        demo.sent({1}, true, message);
        demo.stop("{}");
    }
    fs::remove_all(folder);
}
