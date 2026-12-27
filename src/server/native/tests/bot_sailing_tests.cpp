// How bot captains sail around other hulls: keeping clear of a stopped ship,
// and working free after a collision; and where the balls of a broadside are sent. Each case steps a real BattleServer
// (step_simulation: the bots' decisions, sails, yards, movement, contacts)
// without a socket and without the game's data, so it runs in CI. The hulls
// sail with the retired client's own numbers (data/nostalgia_sailing.tsv);
// their sizes, footprints and guns are stand-ins (kHulls), and shots are
// counted but not flown, so nothing sinks.
//
//   bot_sailing.sh             the tests
//   bot_sailing.sh --measure   tables to compare two versions by (~1 min)
#define main promod_battle_main
#include "../local_battle.cpp"
#undef main

#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#include <cstdio>
#include <thread>

namespace {

// Hull length, beam, and how far the bowsprit reaches past the stem: metres.
struct HullSize {
    const char* preset;
    float length, beam, bowsprit;
};
constexpr HullSize kHulls[] = {
    {"BasicCutter", 21.0f, 6.5f, 8.0f}, {"Brig", 32.0f, 9.0f, 10.0f},          {"Surprise", 44.0f, 11.0f, 14.0f},
    {"Trincomalee", 50.0f, 12.0f, 16.0f}, {"Constitution", 60.0f, 13.5f, 18.0f}, {"Bellona", 58.0f, 14.5f, 18.0f},
    {"Santisima", 68.0f, 16.5f, 20.0f},
};
constexpr std::size_t kHullCount = std::size(kHulls);

std::string table_path;

const std::shared_ptr<const naval::NostalgiaTable>& sailing_table() {
    static const std::shared_ptr<const naval::NostalgiaTable> table = [] {
        auto read = std::make_shared<naval::NostalgiaTable>();
        std::string error;
        if (!naval::read_nostalgia_table(table_path, *read, error)) {
            std::cerr << "cannot read " << table_path << ": " << error << "\n";
            std::exit(1);
        }
        return read;
    }();
    return table;
}

// A hull of that size with its retired sailing values, a pointed footprint,
// a bowsprit and one broadside deck a side.
BattleShip make_hull(const HullSize& size) {
    BattleShip ship;
    const naval::RetiredHull& retired = sailing_table()->hulls.at(size.preset);
    ship.loadout.preset_name = size.preset;
    ship.loadout.motion = retired.motion;
    ship.loadout.motion.sail_rising_speed *= 1.25f;  // the public ruleset's sailRateScale
    ship.loadout.motion.sail_decreasing_speed *= 1.25f;
    ship.loadout.rhea_turn_speed = retired.rhea_turn_speed;
    ship.loadout.spanker_turn_speed = retired.spanker_turn_speed;
    ship.loadout.fire_zone = {40.0f, 45.0f, 0.0f};
    ship.model.masts = retired.masts;
    ship.model.sized = true;
    ship.model.hull_length = size.length;
    ship.model.hull_width = ship.model.ship_size_x = size.beam;
    ship.model.ship_size_y = size.length;
    ship.model.hull_height = size.beam * 0.8f;
    ship.model.surface_hull_height = size.beam * 0.5f;
    const float half = size.length * 0.5f, beam = size.beam * 0.5f;
    const float outline[][2] = {{0.0f, half}, {-beam * 0.7f, half * 0.75f}, {-beam, half * 0.3f}, {-beam, -half * 0.7f},
                                {-beam * 0.7f, -half}, {beam * 0.7f, -half}, {beam, -half * 0.7f}, {beam, half * 0.3f},
                                {beam * 0.7f, half * 0.75f}};
    naval::ColliderMesh hull;
    hull.name = "HULL_COLLISION";
    hull.layer = 16;
    for (std::size_t i = 1; i + 1 < std::size(outline); ++i) {
        hull.triangles.push_back({outline[0][0], 0.0f, outline[0][1], outline[i][0], 0.0f, outline[i][1],
                                  outline[i + 1][0], 0.0f, outline[i + 1][1]});
    }
    ship.model.meshes.push_back(hull);
    naval::ColliderBox bowsprit;
    bowsprit.name = "Section_000_001";
    bowsprit.layer = 29;
    bowsprit.centre = {0.0f, 5.0f, half + size.bowsprit * 0.5f};
    bowsprit.axes = {{{0.4f, 0.0f, 0.0f}, {0.0f, 0.4f, 0.0f}, {0.0f, 0.0f, size.bowsprit * 0.5f}}};
    ship.model.boxes.push_back(bowsprit);
    // Penetration falls to 70 % at 300 m: the bots' fighting range.
    static const auto gun = [] {
        auto attributes = std::make_shared<naval::AttributeMap>();
        naval::AttributeDef loss{};
        loss.is_curve = true;
        loss.curve = {{0.0f, 1.0f, -1.0f, -1.0f}, {1.0f, 0.0f, -1.0f, -1.0f}};
        (*attributes)["CANNON_PENETRATION_DEGRADATION"] = loss;
        return attributes;
    }();
    for (const int side : {1, 2}) {
        naval::DeckLayoutDeck deck{};
        deck.side = static_cast<std::uint8_t>(side);
        deck.slot_name = side == 1 ? "DECK_1_RIGHT" : "DECK_1_LEFT";
        for (int gun = 0; gun < 10; ++gun) {
            deck.cannons.push_back({side == 1 ? beam : -beam, 3.0f, half * 0.6f * (1.0f - gun / 4.5f), gun});
        }
        deck.aim_x = side == 1 ? beam : -beam;
        deck.aim_y = 3.0f;
        ship.model.decks.push_back(deck);
        naval::ModuleSlot module{};
        module.slot_id = naval::slot_id(deck.slot_name);
        module.slot_name = module.template_name = deck.slot_name;
        module.base_hp = module.current_hp = 100.0f;
        module.cannon_reload_seconds = 40.0f;
        module.cannon_basic_damage = 50.0f;
        module.cannon_firepower = 500.0f;
        module.cannon_forward_fly_time = 0.4f;
        module.cannon_forward_firepower_loss = 0.5f;
        module.cannon_gravity_multiplier = 1.0f;
        module.cannon_bullets_per_shot = 1;
        module.bullet_types = {0};
        module.attributes = gun;
        ship.loadout.modules.push_back(module);
    }
    ship.loadout.wave = naval::wave_pitching_stats(size.beam, size.length, 0.0f);
    ship.footprint = hull_footprint(ship.model);
    ship.sail_reference = naval::reference_sail_force(ship.model);
    ship.deck_ammo.assign(ship.model.decks.size(), nullptr);
    reset_cannon_reloads(ship);
    init_rigging(ship);
    return ship;
}

const BattleShip& hull_of(std::size_t kind) {
    static std::array<std::unique_ptr<BattleShip>, kHullCount> made;
    if (!made[kind]) made[kind] = std::make_unique<BattleShip>(make_hull(kHulls[kind]));
    return *made[kind];
}

struct Quiet : naval::log::Sink {
    void write(const std::string&) override {}
    void flush() override {}
};

float point_to_segment(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 d = b - a;
    const float along = std::clamp(dot(p - a, d) / std::max(dot(d, d), 1e-6f), 0.0f, 1.0f);
    return length_xz(p - (a + d * along));
}

// The outline the eye sees at the waterline and over it: the footprint with
// the bowsprit's end.
std::vector<Vec3> outline_with_bowsprit(const BattleShip& ship) {
    std::vector<Vec3> points = world_footprint(ship);
    const auto& box = ship.model.boxes.front();
    points.push_back(rotate_y({0.0f, 0.0f, box.centre[2] + box.axes[2][2]}, ship.motion.heading_deg) +
                     Vec3{ship.motion.x, 0.0f, ship.motion.z});
    return points;
}

// The water between two hulls, bowsprits included; 0 when they touch.
float gap_between(const BattleShip& a, const BattleShip& b) {
    const auto first = outline_with_bowsprit(a), second = outline_with_bowsprit(b);
    float gap = std::numeric_limits<float>::infinity();
    const auto edges = [](const std::vector<Vec3>& points) {
        // The hull's own edges, and the bowsprit's line from the stem.
        std::vector<std::pair<Vec3, Vec3>> lines;
        const std::size_t hull = points.size() - 1;
        std::size_t stem = 0;
        for (std::size_t i = 0; i < hull; ++i) {
            lines.push_back({points[i], points[(i + 1) % hull]});
            if (length_xz(points[i] - points[hull]) < length_xz(points[stem] - points[hull])) stem = i;
        }
        lines.push_back({points[stem], points[hull]});
        return lines;
    };
    const auto cross = [](Vec3 o, Vec3 p, Vec3 q) { return (p.x - o.x) * (q.z - o.z) - (p.z - o.z) * (q.x - o.x); };
    for (const auto& [a0, a1] : edges(first)) {
        for (const auto& [b0, b1] : edges(second)) {
            if (cross(a0, a1, b0) * cross(a0, a1, b1) < 0.0f && cross(b0, b1, a0) * cross(b0, b1, a1) < 0.0f) return 0.0f;
            gap = std::min({gap, point_to_segment(a0, b0, b1), point_to_segment(a1, b0, b1),
                            point_to_segment(b0, a0, a1), point_to_segment(b1, a0, a1)});
        }
    }
    return gap;
}

bool hulls_touch(const BattleShip& a, const BattleShip& b) {
    ShipContact contact;
    BattleShip near_a = a;
    // Pushed apart each step: a hand's breadth still counts as touching.
    const Vec3 toward = normalized_xz({b.motion.x - a.motion.x, 0.0f, b.motion.z - a.motion.z});
    near_a.motion.x += toward.x * 0.3f;
    near_a.motion.z += toward.z * 0.3f;
    return footprints_overlap(near_a, b, contact);
}

// A battle without a socket or files; the harness is BattleServer's friend.
struct BattleServerTest {
    static constexpr float kStep = 0.05f;
    Config config;
    std::unique_ptr<BattleServer> server;
    float time = 0.0f;
    double cpu_seconds = 0.0;
    int steps = 0;

    BattleServerTest(float wind, unsigned seed, float skill = 0.7f, float spread = 0.1f) {
        config.nostalgia_sailing = true;
        config.nostalgia = sailing_table();
        config.roster = "/tmp/promod-bot-sailing-" + std::to_string(getpid());
        config.wind = static_cast<std::int16_t>(wind);
        config.wind_pinned = true;
        config.wait_seconds = 0.0f;
        config.battle_minutes = 60.0f;
        config.nostalgia_heel_scale = 0.5f;
        server = std::make_unique<BattleServer>(config);
        // A small sea: the hulls bob on it, and it moves none of them.
        naval::WaterParams sea = naval::battle_ocean_params();
        sea.sim_size = 16;
        server->water_frames.~WaterKeyframes();
        new (&server->water_frames) naval::WaterKeyframes(sea);
        server->sailing_globals = config.nostalgia->globals;
        server->sailing_tuning = nostalgia_sailing_tuning(server->sailing_globals);
        server->tables.settings.armor_thickness_degradation.resize(1);
        server->bot_tuning.skill = skill;
        server->bot_tuning.spread = spread;
        server->bot_random.seed(seed);
        server->fire_random.seed(seed);
        server->bowsprit_break_knots = 1e9f;  // the sections are stand-ins
        server->wind_heading = config.wind;
        server->promod_human = [this](std::size_t ship) { return !server->ships[ship].bot; };
    }
    ~BattleServerTest() {
        server->result_writer.flush();
        std::remove((config.roster + ".result").c_str());
    }
    std::vector<BattleShip>& ships() { return server->ships; }
    BattleShip& add(std::size_t kind, int team, bool bot, float x, float z, float heading, float speed = 0.0f) {
        BattleShip ship = hull_of(kind);
        ship.scene_id = 100 + static_cast<int>(ships().size());
        ship.team = static_cast<std::uint8_t>(team);
        ship.bot = bot;
        ship.motion.x = x;
        ship.motion.z = z;
        ship.motion.heading_deg = heading;
        ship.motion.speed_mps = speed;
        ship.motion.sail_level_percent = speed > 0.0f ? 100.0f : 0.0f;
        ships().push_back(std::move(ship));
        return ships().back();
    }
    void begin() {
        server->start_battle();
        server->player_paused.assign(ships().size(), false);
        server->next_result_write = 1e9f;
    }
    void naval_land(const naval::BattleTerrain& land) { server->terrain = land; }
    const naval::BattleTerrain& land() const { return server->terrain; }
    // A captain takes this bot's ship (begin_command).
    void take(int slot) {
        BattleClient client;
        server->begin_command(client, slot);
    }
    void settle(const naval::luck::Shots& luck) {
        server->shot_luck = luck;
        server->luck_shots.clear();
    }
    // A broadside of all that side's guns, loaded: where each ball is sent.
    std::vector<PlannedBullet> fire(int index, unsigned char side) {
        reset_cannon_reloads(ships()[index]);
        server->scheduled_bullets.clear();
        std::vector<PlannedBullet> plans;
        if (!server->fire_ship(index, make_bot_fire_context(ships()[index], side, 0.0f, 400.0f, 3.0f))) return plans;
        for (const ScheduledBullet& bullet : server->scheduled_bullets) plans.push_back(bullet.plan);
        return plans;
    }
    void step() {
        // The battle's clock is this loop's: a shot reads the time now.
        const auto now = BattleServer::Clock::now();
        const auto since = std::chrono::duration_cast<BattleServer::Clock::duration>(std::chrono::duration<double>(time));
        server->battle_started_at = now - since;
        server->next_step_at = now;
        server->step_simulation(kStep);
        cpu_seconds += std::chrono::duration<double>(BattleServer::Clock::now() - now).count();
        server->scheduled_bullets.clear();
        server->projectiles.clear();
        time += kStep;
        ++steps;
    }
};

// ---- One bot, one stopped ship ---------------------------------------------

struct PassResult {
    bool hit = false;           // hulls touched
    float least_gap = 1e9f;     // metres of water, bowsprits included
    float touching = 0.0f;      // seconds with hulls touching
    int broadsides = 0;
};

// A bot under way towards a stopped ship `off` metres to the side of its
// course. `friendly`: the ship is a mate, lying between the bot and its
// enemy 1200 m beyond; else it is the bot's own enemy, a stopped player.
PassResult pass_stopped(std::size_t bot_kind, std::size_t stopped_kind, bool friendly, float distance, float off,
                        float stopped_heading, float wind, unsigned seed, float seconds) {
    BattleServerTest t(wind, seed);
    const float way = hull_of(bot_kind).loadout.motion.max_speed_mps * 0.6f;
    t.add(bot_kind, 1, true, 0.0f, 0.0f, 0.0f, way);
    t.add(stopped_kind, friendly ? 1 : 0, false, off, distance, stopped_heading);
    if (friendly) t.add(3, 0, false, 0.0f, distance + 1200.0f, 90.0f);
    t.begin();
    PassResult result;
    for (int step = 0; step < static_cast<int>(seconds / BattleServerTest::kStep); ++step) {
        t.step();
        const BattleShip &bot = t.ships()[0], &stopped = t.ships()[1];
        if (std::hypot(bot.motion.x - stopped.motion.x, bot.motion.z - stopped.motion.z) > 150.0f) continue;
        if (step % 4 != 0) continue;
        result.least_gap = std::min(result.least_gap, gap_between(bot, stopped));
        if (hulls_touch(bot, stopped)) {
            result.hit = true;
            result.touching += 4 * BattleServerTest::kStep;
        }
    }
    result.broadsides = t.ships()[0].broadsides;
    return result;
}

// ---- Ships already touching ------------------------------------------------

struct StuckResult {
    float clear_at = -1.0f;     // seconds until 15 m of water, -1: never
    float touching = 0.0f;
};

enum class Tangle { BowInSide, SideBySide, BowToBow, SternIn, Count };
const char* const kTangleNames[] = {"bow in the side", "side by side", "bow to bow", "bow in the stern"};

StuckResult work_free(Tangle tangle, std::size_t bot_kind, std::size_t other_kind, bool other_bot, bool other_friendly,
                      float wind, float slant, unsigned seed, float seconds) {
    BattleServerTest t(wind, seed);
    const HullSize &mine = kHulls[bot_kind], &theirs = kHulls[other_kind];
    // The other ship lies at the origin heading north; the bot touches it.
    float x = 0.0f, z = 0.0f, heading = 0.0f;
    switch (tangle) {
        case Tangle::BowInSide:
            x = -(mine.length + theirs.beam) * 0.5f;
            heading = 90.0f + slant;
            break;
        case Tangle::SideBySide:
            x = -(mine.beam + theirs.beam) * 0.5f;
            heading = slant * 0.2f;
            break;
        case Tangle::BowToBow:
            z = (mine.length + theirs.length) * 0.5f;
            x = 0.25f * mine.beam;
            heading = 180.0f + slant * 0.5f;
            break;
        default:
            z = -(mine.length + theirs.length) * 0.5f;
            heading = slant * 0.5f;
            break;
    }
    t.add(bot_kind, 1, true, x, z, heading, 0.5f);
    t.ships()[0].motion.sail_level_percent = 75.0f;
    t.add(other_kind, other_friendly ? 1 : 0, other_bot, 0.0f, 0.0f, 0.0f);
    // The bot's enemy lies beyond the hull it is stuck on.
    const float beyond = tangle == Tangle::BowInSide || tangle == Tangle::SideBySide ? 90.0f
                         : tangle == Tangle::BowToBow ? 180.0f : 0.0f;
    if (other_friendly) {
        const float radians = beyond * 3.14159265f / 180.0f;
        t.add(3, 0, false, std::sin(radians) * 700.0f, std::cos(radians) * 700.0f, 0.0f);
    }
    t.begin();
    StuckResult result;
    for (int step = 0; step < static_cast<int>(seconds / BattleServerTest::kStep); ++step) {
        t.step();
        if (step % 4 != 0) continue;
        if (hulls_touch(t.ships()[0], t.ships()[1])) result.touching += 4 * BattleServerTest::kStep;
        if (result.clear_at < 0.0f && gap_between(t.ships()[0], t.ships()[1]) >= 15.0f) {
            result.clear_at = t.time;
            break;
        }
    }
    return result;
}

// ---- Whole battles -----------------------------------------------------------

struct BattleStats {
    int collisions = 0;         // a pair of hulls that came to touch
    float touching = 0.0f;      // pair-seconds touching
    float longest = 0.0f;       // the longest one pair stayed in touch
    int stuck = 0;              // pairs in touch for over 20 s
    int broadsides = 0;
    double in_range = 0.0;      // share of the bots' time a loaded or loading broadside bears in range
    double range = 0.0;         // mean distance to the nearest enemy, m
    double speed = 0.0;         // the bots' mean speed, m/s
    double aground = 0.0;       // seconds aground a bot
    double step_ms = 0.0;       // mean step
    int bots = 0;
    float minutes = 0.0f;
    void add(const BattleStats& other) {
        collisions += other.collisions;
        touching += other.touching;
        longest = std::max(longest, other.longest);
        stuck += other.stuck;
        broadsides += other.broadsides;
        in_range += other.in_range;
        range += other.range;
        speed += other.speed;
        aground += other.aground;
        step_ms += other.step_ms;
        bots += other.bots;
        minutes += other.minutes;
    }
};

// Six islands of some 100 m radius with shelving shores, in a ring round the
// middle of the battle.
naval::BattleTerrain islands() {
    naval::BattleTerrain land;
    land.active = true;
    land.units_per_pixel = 10.0;
    land.window.map_width = land.window.map_height = 4096;
    land.window.width = land.window.height = 400;
    land.window.left = land.window.top = 2048 - 200;
    land.window.alpha.assign(400 * 400, 0);
    for (int island = 0; island < 6; ++island) {
        const float bearing = static_cast<float>(island) * 1.0472f, out = island % 2 == 0 ? 35.0f : 60.0f;
        const float row0 = 200.0f + out * std::sin(bearing), column0 = 200.0f + out * std::cos(bearing);
        for (int row = 0; row < 400; ++row) {
            for (int column = 0; column < 400; ++column) {
                const float off = std::hypot(static_cast<float>(row) - row0, static_cast<float>(column) - column0);
                if (off < 14.0f) land.window.alpha[row * 400 + column] = static_cast<unsigned char>(std::min(200.0f, 200.0f * (14.0f - off) / 6.0f));
            }
        }
    }
    land.index_blocks();
    return land;
}

// `players` ships of each side are captains': the first lies stopped, the
// second sails straight on under battle sails.
BattleStats fight(int a_side, int players, unsigned seed, float minutes, bool coastal = false) {
    std::mt19937 draws(seed);
    const float wind = std::uniform_real_distribution<float>(-180.0f, 180.0f)(draws);
    BattleServerTest t(std::round(wind), seed);
    SpawnLimits limits;
    float longest = 0.0f;
    std::vector<std::size_t> kinds;
    for (int i = 0; i < a_side; ++i) kinds.push_back(1 + draws() % (kHullCount - 1));
    for (const std::size_t kind : kinds) longest = std::max(longest, kHulls[kind].length);
    const auto size = static_cast<std::size_t>(a_side);
    const auto spots = mirrored_spawns({size, size}, longest, std::round(wind), limits, draws, 0.0f, 0.0f);
    for (int team = 0; team < 2; ++team) {
        for (int i = 0; i < a_side; ++i) {
            const auto& spot = spots[team][i];
            t.add(kinds[i], team, i >= players, spot.x, spot.z, spot.heading);
        }
    }
    if (coastal) {
        t.naval_land(islands());
        place_on_water(t.ships(), t.land());
    }
    t.begin();
    BattleStats stats;
    std::map<std::pair<std::size_t, std::size_t>, std::pair<float, float>> touching;  // pair -> since, last
    const int steps = static_cast<int>(minutes * 60.0f / BattleServerTest::kStep);
    long samples = 0;
    auto& ships = t.ships();
    for (int step = 0; step < steps; ++step) {
        for (std::size_t i = 0; i < ships.size(); ++i) {
            if (!ships[i].bot && i % size == 1) ships[i].control.sail = naval::SailState::Battle;
        }
        t.step();
        if (step % 4 != 0) continue;
        for (std::size_t i = 0; i < ships.size(); ++i) {
            for (std::size_t j = i + 1; j < ships.size(); ++j) {
                const float dx = ships[i].motion.x - ships[j].motion.x, dz = ships[i].motion.z - ships[j].motion.z;
                if (dx * dx + dz * dz > 80.0f * 80.0f || !(ships[i].bot || ships[j].bot)) continue;
                if (!hulls_touch(ships[i], ships[j])) continue;
                stats.touching += 4 * BattleServerTest::kStep;
                const auto found = touching.find({i, j});
                // Bumping off and on again within 5 s is the same collision.
                if (found == touching.end() || t.time - found->second.second > 5.0f) {
                    ++stats.collisions;
                    touching[{i, j}] = {t.time, t.time};
                } else {
                    const float before = found->second.second - found->second.first;
                    found->second.second = t.time;
                    const float lasted = t.time - found->second.first;
                    stats.longest = std::max(stats.longest, lasted);
                    if (before <= 20.0f && lasted > 20.0f) ++stats.stuck;
                }
            }
        }
        if (step % 20 != 0) continue;
        for (std::size_t i = 0; i < ships.size(); ++i) {
            if (!ships[i].bot) continue;
            ++samples;
            stats.speed += ships[i].motion.speed_mps;
            float nearest = 1e9f;
            bool bears = false;
            for (std::size_t j = 0; j < ships.size(); ++j) {
                if (ships[j].team == ships[i].team) continue;
                nearest = std::min(nearest, std::hypot(ships[j].motion.x - ships[i].motion.x, ships[j].motion.z - ships[i].motion.z));
                for (const unsigned char side : {1, 2}) bears = bears || plan_bot_shot(ships[i], ships[i].motion, side, ships[j]).fires;
            }
            stats.range += nearest;
            stats.in_range += bears ? 1.0 : 0.0;
        }
    }
    for (const auto& ship : ships) {
        if (!ship.bot) continue;
        stats.broadsides += ship.broadsides;
        stats.aground += ship.aground_seconds;
        ++stats.bots;
    }
    stats.in_range /= samples;
    stats.range /= samples;
    stats.speed /= samples;
    stats.step_ms = 1000.0 * t.cpu_seconds / t.steps;
    stats.minutes = minutes;
    return stats;
}

// ---- A captain who steers straight at a bot ----------------------------------

struct ChargeResult {
    int broadsides = 0;
    float bears = 0.0f;     // share of the time a broadside of the bot's bears
    float touching = 0.0f;
    float away = 0.0f;      // share of the time the bot shows its stern (within 45 degrees)
};

// One player, one bot, 600 m apart; the player steers for the bot's middle
// under full sails, all the time.
ChargeResult charged(std::size_t bot_kind, std::size_t player_kind, float bearing, float wind, unsigned seed, float seconds) {
    BattleServerTest t(wind, seed);
    const float way = hull_of(bot_kind).loadout.motion.max_speed_mps * 0.6f;
    const float radians = bearing * 3.14159265f / 180.0f;
    t.add(bot_kind, 1, true, 0.0f, 0.0f, 0.0f, way);
    t.add(player_kind, 0, false, std::sin(radians) * 600.0f, std::cos(radians) * 600.0f, bearing + 180.0f, way);
    t.begin();
    ChargeResult result;
    int samples = 0;
    for (int step = 0; step < static_cast<int>(seconds / BattleServerTest::kStep); ++step) {
        BattleShip &bot = t.ships()[0], &player = t.ships()[1];
        player.control.sail = naval::SailState::Full;
        player.control.rudder = std::clamp(bearing_off_bow(player, bot.motion.x, bot.motion.z) / 25.0f, -1.0f, 1.0f);
        t.step();
        if (step % 4 != 0) continue;
        ++samples;
        if (hulls_touch(bot, player)) result.touching += 4 * BattleServerTest::kStep;
        result.bears += plan_bot_shot(bot, bot.motion, 1, player).fires || plan_bot_shot(bot, bot.motion, 2, player).fires;
        result.away += std::fabs(bearing_off_bow(bot, player.motion.x, player.motion.z)) > 135.0f;
    }
    result.broadsides = t.ships()[0].broadsides;
    result.bears /= samples;
    result.away /= samples;
    return result;
}

// Runs `count` jobs over this machine's cores; results in job order.
template <typename Result>
std::vector<Result> in_parallel(int count, const std::function<Result(int)>& job) {
    std::vector<Result> results(static_cast<std::size_t>(count));
    std::atomic<int> next{0};
    std::vector<std::thread> workers;
    for (std::size_t kind = 0; kind < kHullCount; ++kind) hull_of(kind);  // made before the threads read them
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    for (unsigned worker = 0; worker < cores; ++worker) {
        workers.emplace_back([&] {
            for (int at; (at = next.fetch_add(1)) < count;) results[static_cast<std::size_t>(at)] = job(at);
        });
    }
    for (auto& worker : workers) worker.join();
    return results;
}

struct PassCase {
    std::size_t bot, stopped;
    float distance, off, heading, wind;
};

std::vector<PassCase> pass_cases(int count, unsigned seed) {
    std::mt19937 draws(seed);
    std::vector<PassCase> cases;
    const auto real = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(draws); };
    for (int i = 0; i < count; ++i) {
        cases.push_back({draws() % kHullCount, draws() % kHullCount, real(300.0f, 600.0f), real(-40.0f, 40.0f),
                         45.0f * (i % 8), std::round(real(-120.0f, 120.0f))});  // never sailing into the wind's eye
    }
    return cases;
}

struct PassSummary {
    int runs = 0, hits = 0, close = 0;
    float touching = 0.0f, broadsides = 0.0f, median_gap = 0.0f;
};

PassSummary summarise_passes(bool friendly, int count, unsigned seed) {
    const auto cases = pass_cases(count, seed);
    const auto results = in_parallel<PassResult>(count, [&](int at) {
        const PassCase& c = cases[static_cast<std::size_t>(at)];
        return pass_stopped(c.bot, c.stopped, friendly, c.distance, c.off, c.heading, c.wind, 100u + at, friendly ? 150.0f : 240.0f);
    });
    PassSummary summary;
    std::vector<float> gaps;
    for (const PassResult& result : results) {
        ++summary.runs;
        summary.hits += result.hit;
        summary.close += result.least_gap < 5.0f;
        summary.touching += result.touching;
        summary.broadsides += result.broadsides;
        gaps.push_back(std::min(result.least_gap, 150.0f));
    }
    std::sort(gaps.begin(), gaps.end());
    summary.median_gap = gaps[gaps.size() / 2];
    return summary;
}

struct StuckSummary {
    int runs = 0, never = 0;
    float median = 0.0f, worst_tenth = 0.0f, touching = 0.0f;
};

StuckSummary summarise_stuck(Tangle tangle, bool other_bot, bool friendly, int count, unsigned seed, float seconds) {
    std::mt19937 draws(seed);
    struct Case { std::size_t bot, other; float wind, slant; };
    std::vector<Case> cases;
    for (int i = 0; i < count; ++i) {
        cases.push_back({draws() % kHullCount, draws() % kHullCount, -180.0f + 45.0f * (i % 8),
                         std::uniform_real_distribution<float>(-40.0f, 40.0f)(draws)});
    }
    const auto results = in_parallel<StuckResult>(count, [&](int at) {
        const Case& c = cases[static_cast<std::size_t>(at)];
        return work_free(tangle, c.bot, c.other, other_bot, friendly, c.wind, c.slant, 300u + at, seconds);
    });
    StuckSummary summary;
    std::vector<float> times;
    for (const StuckResult& result : results) {
        ++summary.runs;
        summary.never += result.clear_at < 0.0f;
        summary.touching += result.touching / count;
        times.push_back(result.clear_at < 0.0f ? seconds : result.clear_at);
    }
    std::sort(times.begin(), times.end());
    summary.median = times[times.size() / 2];
    summary.worst_tenth = times[times.size() * 9 / 10];
    return summary;
}

void print_battles(int a_side, int players, int rounds, float minutes, unsigned seed, bool coastal = false) {
    const auto results = in_parallel<BattleStats>(rounds, [&](int at) { return fight(a_side, players, seed + at, minutes, coastal); });
    BattleStats total;
    for (const BattleStats& stats : results) total.add(stats);
    const double n = rounds;
    std::printf("%2dv%-2d %d captains a side%s, %2d x %.0f min | collisions %6.1f a battle | touching %7.1f s a battle | "
                "over 20 s %5.1f | longest %4.0f s | broadsides %5.2f a bot | bears %4.1f %% | nearest enemy %4.0f m | "
                "speed %4.2f m/s | aground %5.1f s a bot | step %.3f ms\n",
                a_side, a_side, players, coastal ? ", islands" : "", rounds, minutes, total.collisions / n, total.touching / n, total.stuck / n,
                total.longest, static_cast<double>(total.broadsides) / total.bots, 100.0 * total.in_range / n,
                total.range / n, total.speed / n, total.aground / total.bots, total.step_ms / n);
    std::fflush(stdout);
}

int measure() {
    for (const bool friendly : {false, true}) {
        const PassSummary s = summarise_passes(friendly, 240, 11);
        std::printf("one bot, stopped %-21s | hulls touched %3d of %d | under 5 m (bowsprits in) %3d | median least gap %5.1f m | "
                    "touching %5.1f s a run | broadsides %.2f\n",
                    friendly ? "mate in its way" : "player as its enemy", s.hits, s.runs, s.close, s.median_gap,
                    s.touching / s.runs, s.broadsides / s.runs);
        std::fflush(stdout);
    }
    for (int tangle = 0; tangle < static_cast<int>(Tangle::Count); ++tangle) {
        for (const auto& [other_bot, friendly, name] :
             {std::tuple{false, false, "stopped enemy"}, std::tuple{false, true, "stopped mate"},
              std::tuple{true, false, "enemy bot"}, std::tuple{true, true, "bot mate"}}) {
            const StuckSummary s = summarise_stuck(static_cast<Tangle>(tangle), other_bot, friendly, 48, 21, 180.0f);
            std::printf("touching, %-16s %-13s | free (15 m) median %5.1f s, worst tenth %5.1f s | never in 180 s %2d of %d | touching %5.1f s\n",
                        kTangleNames[tangle], name, s.median, s.worst_tenth, s.never, s.runs, s.touching);
            std::fflush(stdout);
        }
    }
    {
        const auto results = in_parallel<ChargeResult>(96, [&](int at) {
            return charged(at % kHullCount, (at / 7 + 2) % kHullCount, 45.0f * (at % 8), -170.0f + 37.0f * (at % 9), 700u + at, 300.0f);
        });
        ChargeResult total;
        for (const auto& r : results) {
            total.broadsides += r.broadsides;
            total.bears += r.bears / 96.0f;
            total.touching += r.touching / 96.0f;
            total.away += r.away / 96.0f;
        }
        std::printf("a player who steers at the bot, 96 x 5 min | broadsides %.2f | bears %4.1f %% | stern shown %4.1f %% | touching %5.1f s\n",
                    total.broadsides / 96.0, 100.0 * total.bears, 100.0 * total.away, total.touching);
        std::fflush(stdout);
    }
    print_battles(5, 0, 24, 8.0f, 1000);
    print_battles(5, 2, 24, 8.0f, 2000);
    print_battles(5, 1, 16, 8.0f, 5000, true);
    print_battles(13, 0, 8, 8.0f, 3000);
    print_battles(25, 0, 4, 8.0f, 4000);
    return 0;
}

TEST_CASE("a ship takes up its bowsprit as well as its hull") {
    for (std::size_t kind = 0; kind < kHullCount; ++kind) {
        const auto& reach = ship_reach(hull_of(kind));
        CHECK(reach.bow == doctest::Approx(kHulls[kind].length * 0.5f + kHulls[kind].bowsprit));
        CHECK(reach.stern == doctest::Approx(kHulls[kind].length * 0.5f));
        CHECK(reach.beam == doctest::Approx(kHulls[kind].beam * 0.5f));
    }
}

TEST_CASE("a bot leaves water round the bowsprit of a stopped ship across its course") {
    // A brig sailing for the enemy beyond, a stopped Constitution's bowsprit
    // in its way, from ahead and from either side.
    for (const float heading : {90.0f, -90.0f, 180.0f}) {
        for (const float wind : {0.0f, 60.0f, -60.0f}) {
            CAPTURE(heading);
            CAPTURE(wind);
            const float ahead = kHulls[4].length * 0.5f + kHulls[4].bowsprit * 0.5f;
            const float off = heading == 180.0f ? 0.0f : heading > 0.0f ? -ahead : ahead;
            const PassResult result = pass_stopped(1, 4, true, 450.0f, off, heading, wind, 5, 100.0f);
            CHECK_FALSE(result.hit);
            CHECK(result.least_gap > 5.0f);
        }
    }
}

// Before: 12 of 240 and 3 of 240 hit the ship, 21 and 12 came within 5 m.
TEST_CASE("bots of every size pass a stopped ship, enemy or mate, without touching it") {
    for (const bool friendly : {false, true}) {
        CAPTURE(friendly);
        const PassSummary summary = summarise_passes(friendly, 80, 11);
        CHECK(summary.hits <= 1);
        CHECK(summary.close <= 4);
        if (!friendly) CHECK(summary.broadsides / summary.runs > 3.0f);  // and still fight it
    }
}

// Before: with the bow in a stopped mate's side, 15 of 48 were still foul
// after three minutes, and half took over 100 s.
TEST_CASE("a bot foul of another ship works itself free") {
    for (int tangle = 0; tangle < static_cast<int>(Tangle::Count); ++tangle) {
        for (const bool other_bot : {false, true}) {
            for (const bool friendly : {false, true}) {
                CAPTURE(kTangleNames[tangle]);
                CAPTURE(other_bot);
                CAPTURE(friendly);
                const StuckSummary summary = summarise_stuck(static_cast<Tangle>(tangle), other_bot, friendly, 24, 21, 180.0f);
                CHECK(summary.never <= 1);
                CHECK(summary.median < 45.0f);
            }
        }
    }
}

// Before: 8.6 collisions a battle and 140 s in touch, over 8 minutes.
TEST_CASE("bots fight a battle without running into each other") {
    const auto results = in_parallel<BattleStats>(8, [&](int at) { return fight(5, 0, 1000u + at, 5.0f); });
    BattleStats total;
    for (const BattleStats& stats : results) total.add(stats);
    CHECK(total.collisions <= 8);
    CHECK(total.touching < 80.0f);
    CHECK(static_cast<double>(total.broadsides) / total.bots > 4.0);
    CHECK(total.in_range / 8.0 > 0.6);
}

TEST_CASE("a captain who takes a bot's ship while it works free finds the yards and the jibs as usual") {
    BattleServerTest t(90.0f, 3);
    t.add(2, 1, true, 0.0f, 0.0f, 90.0f, 0.5f);
    t.add(4, 0, false, (kHulls[2].length + kHulls[4].beam) * 0.5f, 0.0f, 0.0f);
    t.begin();
    for (int step = 0; step < 200 && !(t.ships()[0].bot_breaking_away && t.ships()[0].depower_sails); ++step) t.step();
    REQUIRE(t.ships()[0].bot_breaking_away);
    CHECK((t.ships()[0].yards.front_manual || t.ships()[0].yards.rear_manual));
    t.take(0);
    CHECK_FALSE(t.ships()[0].bot_breaking_away);
    CHECK_FALSE(t.ships()[0].yards.front_manual);
    CHECK_FALSE(t.ships()[0].yards.rear_manual);
    CHECK_FALSE(t.ships()[0].depower_sails);
}

}  // namespace

TEST_CASE("each ball is sent where the round's luck says, whoever has the ship, and no draw comes twice") {
    BattleServerTest t(0.0f, 1);
    t.add(2, 0, false, 0.0f, 0.0f, 0.0f);
    t.add(1, 1, true, 0.0f, 900.0f, 0.0f);
    const auto spread = [&](int index) {
        for (auto& module : t.ships()[index].loadout.modules) module.cannon_dispersion_per100m = module.cannon_dispersion_vertical_per100m = 5.0f;
        t.ships()[index].loadout.modules.back().cannon_bullets_per_shot = index == 1 ? 3 : 1;
    };
    spread(0);
    spread(1);
    t.begin();
    const naval::luck::Shots luck(naval::luck::round_key("round", std::string(64, 'a')));
    const auto fits = [&](const std::vector<PlannedBullet>& plans, int ship, int shot) {
        int right = 0;
        for (const PlannedBullet& plan : plans) {
            const naval::luck::Draw draw = luck.ball(ship, shot, plan.deck, plan.cannon, plan.shot_index);
            const Vec3 spot = plan.aim + plan.across * (draw.across - 0.5f) + plan.along * (draw.along - 0.5f);
            right += length_xz(spot - plan.ship_space_target) < 0.01f;
        }
        return !plans.empty() && right == static_cast<int>(plans.size());
    };
    CHECK_FALSE(fits(t.fire(0, 1), 0, 1));  // no luck from the lobby (an older one): this server's own chance
    t.settle(luck);
    CHECK(fits(t.fire(0, 1), 0, 1));
    CHECK(fits(t.fire(0, 2), 0, 2));  // the other side is the ship's next shot
    const auto grape = t.fire(1, 2);
    CHECK(grape.size() == 30);
    CHECK(fits(grape, 1, 1));  // another ship's are its own, and each pellet's
    // A captain is let onto a bot's ship: another ship on that slot, and the slot's shots go on.
    const int broadsides = t.ships()[1].broadsides;
    CHECK(broadsides == 1);
    BattleShip fresh = hull_of(1);
    fresh.scene_id = 101;
    fresh.team = 1;
    t.ships()[1] = fresh;
    spread(1);
    CHECK(fits(t.fire(1, 2), 1, 2));
}

TEST_CASE("the round's luck is read from the roster, whole or not at all") {
    const std::string path = "/tmp/promod-luck-" + std::to_string(getpid()), key(64, 'c');
    const auto read = [&](const std::string& text) {
        std::ofstream(path, std::ios::trunc) << text;
        return read_roster_luck(path);
    };
    CHECK(read("#battle a\n#luck " + key + "\n#token 0 b\nbot\t0\t2\tSurprise\tX\n") == key);
    CHECK(read("#luck " + key + "\r\n") == key);
    CHECK(read("#battle a\nbot\t0\t2\tSurprise\tX\n").empty());
    CHECK(read("#luck " + key.substr(1) + "\n").empty());
    CHECK(read("#luck " + key.substr(1) + "g\n").empty());
    CHECK(read("bot\t0\t2\tSurprise\tX\n#luck " + key + "\n").empty());  // never past the ships: a name can't bring one
    std::remove(path.c_str());
    CHECK(read_roster_luck(path).empty());
}

int main(int argc, char** argv) {
    static Quiet quiet;
    naval::log::set_sink(&quiet);
    bool measuring = false;
    std::vector<char*> rest{argv[0]};
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--table" && i + 1 < argc) table_path = argv[++i];
        else if (argument == "--measure") measuring = true;
        else rest.push_back(argv[i]);
    }
    if (measuring) return measure();
    doctest::Context context(static_cast<int>(rest.size()), rest.data());
    return context.run();
}
