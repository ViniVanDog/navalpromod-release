// Unit tests for the battle server's pieces that need no game data
// (battle_wind.h, battle_water.h, battle_log.h); built with guard_tests.cpp
// by run.sh.
#include "doctest.h"

#include "../battle_log.h"
#include "../battle_terrain.h"
#include "../file_snapshot.h"
#include "../flooding.h"
#include "../keep_in_order.h"
#include "../result_writer.h"
#include "../battle_water.h"
#include "../battle_wind.h"
#include "../damage.h"
#include "../common/shot_luck.h"
#include "../common/wind_schedule.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using naval::wind::follow_heading;
using naval::wind::signed_heading;

TEST_CASE("shot luck: HMAC-SHA256 as RFC 4231 has it") {
    using naval::luck::Hmac;
    using naval::luck::hex;
    CHECK(hex(Hmac(std::string(20, '\x0b'))("Hi There")) == "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(hex(Hmac("Jefe")("what do ya want for nothing?")) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    CHECK(hex(Hmac(std::string(131, '\xaa'))("Test Using Larger Than Block-Size Key - Hash Key First")) ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    CHECK(hex(Hmac(std::string(131, '\xaa'))("This is a test using a larger than block-size key and a larger than block-size data. "
                                             "The key needs to be hashed before being used by the HMAC algorithm.")) ==
          "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2");
}

// The same numbers in tests/test_fair_play.py: whatever this server draws, the players' checker has to draw too.
TEST_CASE("shot luck: what is drawn is the same on every build, and as tools/fair_play.py draws it") {
    const std::string secret(64, 'a');
    CHECK(naval::luck::commitment("round1", secret) == "b8d0b9085651140bd372a15544019e30ce9b3b9a3cc724a7722d14f22d8f785e");
    const std::string key = naval::luck::round_key("round1", secret);
    CHECK(key == "d5c56d14811035de553f7daf13f723a0d26b3e7d6992e6d6656fc1986d173454");
    const naval::luck::Shots luck(key);
    CHECK(luck.ready());
    CHECK_FALSE(naval::luck::Shots().ready());
    CHECK(luck.ball(0, 1, 0, 0, 0).across == 0.8285791873931885f);
    CHECK(luck.ball(0, 1, 0, 0, 0).along == 0.5642321109771729f);
    CHECK(luck.ball(49, 312, 7, 31, 5).across == 0.04456120729446411f);
    CHECK(luck.ball(49, 312, 7, 31, 5).along == 0.4918515682220459f);
}

TEST_CASE("shot luck: every ball its own, evenly over the spread") {
    const naval::luck::Shots luck(naval::luck::round_key("round1", std::string(64, 'b')));
    std::set<std::pair<float, float>> seen;
    std::array<std::array<int, 20>, 2> bins{};
    double sums[2] = {}, both = 0.0, next = 0.0;
    float last = 0.5f;
    int balls = 0;
    for (int ship = 0; ship < 10; ++ship)
        for (int shot = 1; shot <= 50; ++shot)
            for (int deck = 0; deck < 4; ++deck)
                for (int gun = 0; gun < 25; ++gun)
                    for (int pellet = 0; pellet < 2; ++pellet) {
                        const naval::luck::Draw draw = luck.ball(ship, shot, deck, gun, pellet);
                        REQUIRE((draw.across >= 0.0f && draw.across < 1.0f && draw.along >= 0.0f && draw.along < 1.0f));
                        ++bins[0][static_cast<std::size_t>(draw.across * 20)];
                        ++bins[1][static_cast<std::size_t>(draw.along * 20)];
                        sums[0] += draw.across - 0.5, sums[1] += draw.along - 0.5;
                        both += (draw.across - 0.5) * (draw.along - 0.5);
                        next += (draw.across - 0.5) * (last - 0.5);
                        last = draw.across;
                        seen.insert({draw.across, draw.along});
                        ++balls;
                    }
    CHECK(seen.size() == static_cast<std::size_t>(balls));  // 100,000 of 2^48 places: none twice
    for (const auto& way : bins) {
        double chi = 0.0;
        const double each = balls / 20.0;
        for (const int count : way) chi += (count - each) * (count - each) / each;
        CHECK(chi < 43.8);  // 19 degrees of freedom: 1 in 1000
    }
    const double deviation = std::sqrt(1.0 / 12.0 / balls);
    for (const double sum : sums) CHECK(std::fabs(sum / balls) < 4 * deviation);
    CHECK(std::fabs(both / balls) < 4.0 / 12.0 / std::sqrt(balls));  // along says nothing of across,
    CHECK(std::fabs(next / balls) < 4.0 / 12.0 / std::sqrt(balls));  // nor a gun of the next
}

TEST_CASE("signed_heading folds any degree count into -179..180") {
    CHECK(signed_heading(0) == 0);
    CHECK(signed_heading(180) == 180);
    CHECK(signed_heading(181) == -179);
    CHECK(signed_heading(359) == -1);
    CHECK(signed_heading(360) == 0);
    CHECK(signed_heading(-90) == -90);
    CHECK(signed_heading(-181) == 179);
    CHECK(signed_heading(725) == 5);
}

TEST_CASE("follow_heading turns the short way and keeps counting past a turn") {
    CHECK(follow_heading(350, 10) == 370);     // 350 -> 10 is +20, not -340
    CHECK(follow_heading(370, 350) == 350);    // and back
    CHECK(follow_heading(10, 350) == -10);
    CHECK(follow_heading(-10, 170) == -190);   // 350 -> 170 is -180: the short way
    CHECK(follow_heading(0, 180) == 180);
    CHECK(follow_heading(90, 90) == 90);
    // Where the count would leave an int16, back to the short heading.
    CHECK(follow_heading(32760, 20) == 20);
    CHECK(follow_heading(-32760, 340) == -20);
}

TEST_CASE("WaterKeyframes blends the two keyframes around the water time") {
    const naval::WaterParams params = naval::battle_ocean_params();
    naval::WaterKeyframes frames(params);
    naval::WaterSim from(params), to(params), expected(params);
    const std::uint32_t k = naval::WaterKeyframes::kKeyframeMs;
    from.update(k);
    to.update(2 * k);
    // First keyframes, then the step into the next pair (built on the worker),
    // then a clock jump rebuilt in place: each matches a direct blend.
    for (const std::uint32_t ms : {0u, k + k / 4, k + k / 2, 2 * k + 10, 10 * k + 3}) {
        frames.advance(ms);
        const std::uint32_t base = ms - ms % k;
        from.update(base);
        to.update(base + k);
        expected.blend(from, to, static_cast<float>(ms - base) / static_cast<float>(k));
        for (const float x : {0.0f, 13.5f, -250.0f})
            for (const float z : {0.0f, 7.25f, 400.0f}) {
                CAPTURE(ms);
                CHECK(frames.water().height_at(x, z) == doctest::Approx(expected.height_at(x, z)).epsilon(1e-6));
            }
    }
    frames.restart();
    frames.advance(k / 2);
    from.update(0);
    to.update(k);
    expected.blend(from, to, 0.5f);
    CHECK(frames.water().height_at(5.0f, 5.0f) == doctest::Approx(expected.height_at(5.0f, 5.0f)).epsilon(1e-6));
}

TEST_CASE("blend_lazily reads blend's very heights, and its highest is no lower") {
    const naval::WaterParams params = naval::battle_ocean_params();
    naval::WaterSim from(params), to(params), eager(params), lazy(params);
    from.update(4000);
    to.update(4400);
    std::mt19937 random(5);
    std::uniform_real_distribution<float> coordinate(-3000.0f, 3000.0f);
    for (const float fraction : {0.0f, 0.125f, 0.5f, 0.7f, 1.0f}) {
        eager.blend(from, to, fraction);
        lazy.blend_lazily(from, to, fraction);
        CAPTURE(fraction);
        for (int sample = 0; sample < 4000; ++sample) {
            const float x = coordinate(random), z = coordinate(random);
            const float a = eager.height_at(x, z), b = lazy.height_at(x, z);
            REQUIRE(std::memcmp(&a, &b, sizeof(float)) == 0);
        }
        // Every grid point too: the cells the bilinear lookup reads at a cell corner.
        for (int cell = 0; cell < 256; cell += 3) {
            const float x = static_cast<float>(cell) / (params.uv_scale_x * 256.0f);
            const float z = static_cast<float>(cell) / (params.uv_scale_z * 256.0f);
            const float a = eager.height_at(x, z), b = lazy.height_at(x, z);
            REQUIRE(std::memcmp(&a, &b, sizeof(float)) == 0);
        }
        CHECK(lazy.max_height() >= eager.max_height());
        CHECK(lazy.max_height() == std::max(from.max_height(), to.max_height()));
    }
    // update() and blend() end the lazy view: the grid is the object's own again.
    lazy.blend_lazily(from, to, 0.5f);
    lazy.update(4000);
    CHECK(lazy.height_at(12.0f, 34.0f) == from.height_at(12.0f, 34.0f));
    lazy.blend_lazily(from, to, 0.5f);
    lazy.blend(to, to, 0.0f);
    CHECK(lazy.height_at(12.0f, 34.0f) == to.height_at(12.0f, 34.0f));
    CHECK(lazy.max_height() == to.max_height());
    // A shell's step above both grids is still never taken for a crossing.
    eager.blend(from, to, 0.3f);
    lazy.blend_lazily(from, to, 0.3f);
    for (int shot = 0; shot < 200; ++shot) {
        const float x = coordinate(random), z = coordinate(random);
        const float y0 = std::uniform_real_distribution<float>(-2.0f, 6.0f)(random);
        const float y1 = std::uniform_real_distribution<float>(-2.0f, 6.0f)(random);
        CHECK(naval::first_water_crossing(x, y0, z, x + 30.0f, y1, z - 12.0f, lazy) ==
              naval::first_water_crossing(x, y0, z, x + 30.0f, y1, z - 12.0f, eager, false));
    }
}

TEST_CASE("modules are found by a slot name as a literal, a std::string or a std::string_view alike") {
    naval::ShipLoadout loadout;
    const auto add = [&](const char* slot, const char* template_name, float base, float current) {
        naval::ModuleSlot module{};
        module.slot_name = slot;
        module.template_name = template_name;
        module.base_hp = base;
        module.current_hp = current;
        loadout.modules.push_back(module);
    };
    add("INTERNAL_STRUCTURE", "", 10.0f, 10.0f);  // an empty slot is passed over
    add("INTERNAL_STRUCTURE", "Hull", 400.0f, 100.0f);
    add("ARMOR_LEFT", "Planks", 200.0f, 50.0f);
    const std::string name = "INTERNAL_STRUCTURE";
    const naval::ModuleSlot* by_literal = naval::find_module(std::as_const(loadout), "INTERNAL_STRUCTURE");
    CHECK(by_literal == &loadout.modules[1]);
    CHECK(naval::find_module(std::as_const(loadout), name) == by_literal);
    CHECK(naval::find_module(loadout, std::string_view(name)) == &loadout.modules[1]);
    CHECK(naval::find_module(loadout, "INTERNAL_STRUCTURE_X") == nullptr);
    CHECK(naval::find_module(loadout, "INTERNAL") == nullptr);
    CHECK(naval::module_ratio(loadout, "INTERNAL_STRUCTURE") == 0.25f);
    CHECK(naval::module_ratio(loadout, "NO_SUCH_SLOT") == 1.0f);
    CHECK(naval::damage_module(loadout, "ARMOR_LEFT", 20.0f) == 30.0f);
    CHECK(naval::damage_module(loadout, std::string("ARMOR_LEFT"), 100.0f) == 0.0f);
    CHECK(naval::board_of_slot("ARMOR_LEFT") == naval::kBoardLeft);
    CHECK(naval::board_of_slot(std::string("ARMOR_BALCONY")) == naval::kBoardBack);
    CHECK(naval::board_of_slot("INTERNAL_STRUCTURE") == -1);
}

namespace {

// Counts what reaches the log: each write() a chunk, each flush() a sync.
struct CountingSink : naval::log::Sink {
    std::vector<std::string> chunks;
    int flushes = 0;
    void write(const std::string& text) override { chunks.push_back(text); }
    void flush() override { ++flushes; }
};

struct SinkSwap {
    CountingSink sink;
    naval::log::Sink* previous = naval::log::set_sink(&sink);
    ~SinkSwap() { naval::log::set_sink(previous); }
};

}  // namespace

TEST_CASE("a log line goes out as one chunk, flushed only when asked") {
    SinkSwap swap;
    naval::log::flush();
    swap.sink.flushes = 0;
    naval::log::Line() << "HIT scene=" << 7 << " zone=" << std::string("hull") << " angle=" << 12.5f << "\n";
    REQUIRE(swap.sink.chunks.size() == 1);
    CHECK(swap.sink.chunks[0] == "HIT scene=7 zone=hull angle=12.5\n");
    CHECK(swap.sink.flushes == 0);
    {
        // Built up over a loop: still one chunk, written when it ends.
        naval::log::Line line;
        line << "t=1";
        for (int scene = 1; scene <= 3; ++scene) line << " [scene=" << scene << "]";
        CHECK(swap.sink.chunks.size() == 1);
        line << "\n";
    }
    REQUIRE(swap.sink.chunks.size() == 2);
    CHECK(swap.sink.chunks[1] == "t=1 [scene=1] [scene=2] [scene=3]\n");
    CHECK(swap.sink.flushes == 0);
    naval::log::Line(naval::log::Flush::kNow) << "Join: Ada -> scene 1\n";
    CHECK(swap.sink.chunks.size() == 3);
    CHECK(swap.sink.flushes == 1);
    naval::log::Line() << "notice" << std::endl;  // std::endl flushes, as on std::cout
    CHECK(swap.sink.chunks.back() == "notice\n");
    CHECK(swap.sink.flushes == 2);
    naval::log::Line() << "audio=0x" << std::hex << 255 << std::dec << " " << 10 << "\n";
    CHECK(swap.sink.chunks.back() == "audio=0xff 10\n");
    naval::log::Line();  // nothing to write: no chunk, no flush
    CHECK(swap.sink.chunks.size() == 5);
}

TEST_CASE("buffered log lines are flushed at most once per interval") {
    SinkSwap swap;
    naval::log::flush();
    swap.sink.flushes = 0;
    const auto now = std::chrono::steady_clock::now();
    naval::log::flush_if_due(now + std::chrono::seconds(5));
    CHECK(swap.sink.flushes == 0);  // nothing written since the flush
    for (int i = 0; i < 800; ++i) naval::log::Line() << "Hole: scene=" << i << "\n";
    CHECK(swap.sink.chunks.size() == 800);
    CHECK(swap.sink.flushes == 0);
    naval::log::flush_if_due(now + std::chrono::seconds(5));
    CHECK(swap.sink.flushes == 1);
    naval::log::Line() << "more\n";
    naval::log::flush_if_due(std::chrono::steady_clock::now());  // within the second: held
    CHECK(swap.sink.flushes == 1);
}

TEST_CASE("SHIP_SINKING is due only when the underwater hole counts change") {
    naval::FloodingState flooding;
    std::array<std::uint8_t, 4> sent{};
    CHECK_FALSE(naval::take_hole_counts(flooding, sent));  // nothing yet
    flooding.underwater_holes[naval::kBoardLeft] = 1;
    flooding.underwater_holes[naval::kBoardLeft] = 2;      // two holes in one step
    CHECK(naval::take_hole_counts(flooding, sent));        // one message for both
    CHECK(sent[naval::kBoardLeft] == 2);
    CHECK_FALSE(naval::take_hole_counts(flooding, sent));
    flooding.board_holes[naval::kBoardRight] = 3;          // above the water: not in the message
    CHECK_FALSE(naval::take_hole_counts(flooding, sent));
    flooding.underwater_holes.fill(0);                     // plugged
    CHECK(naval::take_hole_counts(flooding, sent));
    CHECK(sent == std::array<std::uint8_t, 4>{});
}

TEST_CASE("a control file is read again only when it changes, and kept while it cannot be read") {
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / ("promod-snapshot-" + std::to_string(std::random_device{}()));
    const auto write = [&](const std::string& text, int seconds_ago) {
        std::ofstream(path, std::ios::binary) << text;
        fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::seconds(seconds_ago));
    };
    naval::FileSnapshot snapshot;
    CHECK_FALSE(snapshot.refresh(path.string()));  // no file yet
    CHECK_FALSE(snapshot.readable());
    CHECK_FALSE(snapshot.read_once());
    write("#battle one\n#allow 10.0.0.1\n", 60);
    CHECK(snapshot.refresh(path.string()));
    CHECK(snapshot.text() == "#battle one\n#allow 10.0.0.1\n");
    CHECK(snapshot.reads() == 1);
    for (int pass = 0; pass < 30; ++pass) CHECK_FALSE(snapshot.refresh(path.string()));  // 3 s of 100 ms checks
    CHECK(snapshot.reads() == 1);
    CHECK(snapshot.readable());
    write("#battle two\n#allow 10.0.0.1\n", 50);  // the same size, another time stamp
    CHECK(snapshot.refresh(path.string()));
    CHECK(snapshot.text() == "#battle two\n#allow 10.0.0.1\n");
    CHECK(snapshot.reads() == 2);
    // Written just now: read each time, as a second write in the same tick
    // of the file system's clock could keep the stamp and the size.
    std::ofstream(path, std::ios::binary) << "#battle six\n#allow 10.0.0.1\n";
    CHECK(snapshot.refresh(path.string()));
    std::ofstream(path, std::ios::binary) << "#battle ten\n#allow 10.0.0.1\n";
    CHECK(snapshot.refresh(path.string()));
    CHECK(snapshot.text() == "#battle ten\n#allow 10.0.0.1\n");
    CHECK_FALSE(snapshot.refresh(path.string()));  // read, the same text
    fs::remove(path);
    CHECK_FALSE(snapshot.refresh(path.string()));
    CHECK_FALSE(snapshot.readable());
    CHECK(snapshot.read_once());
    CHECK(snapshot.text() == "#battle ten\n#allow 10.0.0.1\n");  // the last text read is kept
    write("#battle ten\n#allow 10.0.0.1\n", 40);
    CHECK_FALSE(snapshot.refresh(path.string()));  // read again, unchanged
    CHECK(snapshot.readable());
    fs::remove(path);
}

TEST_CASE("a new round's reads of the roster run again while the lobby replaces it") {
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / ("promod-steady-" + std::to_string(std::random_device{}()));
    std::ofstream(path, std::ios::binary) << "#battle one\n";
    int runs = 0, again = 0;
    std::string seen;
    // The lobby writes the next roster while the first read is under way: read once more, all of it.
    CHECK(naval::read_steady(path.string(), [&] {
        ++runs;
        seen = naval::file_text(path.string());
        if (runs == 1) std::ofstream(path, std::ios::binary) << "#battle two\n";
        return true;
    }, [&] { ++again; }));
    CHECK(runs == 2);
    CHECK(again == 1);
    CHECK(seen == "#battle two\n");
    // A file that keeps changing: given up after three runs, with the last run's answer.
    runs = 0;
    CHECK_FALSE(naval::read_steady(path.string(), [&] {
        std::ofstream(path, std::ios::binary) << "#battle " << ++runs << "\n";
        return false;
    }, [] {}));
    CHECK(runs == 3);
    // A steady file: read once.
    runs = 0;
    CHECK(naval::read_steady(path.string(), [&] { ++runs; return true; }, [] {}));
    CHECK(runs == 1);
    fs::remove(path);
    CHECK(naval::file_text(path.string()).empty());
}

namespace {

// land_near's former loop: every point of the square through alpha().
bool land_in_square_by_pixel(const naval::BattleTerrain& terrain, float x, float z, float radius) {
    if (!terrain.active) return false;
    const double step = terrain.units_per_pixel;
    const int cells = static_cast<int>(std::ceil(radius / step)) + 1;
    for (int i = -cells; i <= cells; ++i)
        for (int j = -cells; j <= cells; ++j)
            if (terrain.alpha(x + i * step, z + j * step) >= naval::height_map::kLandAlpha) return true;
    return false;
}

}  // namespace

TEST_CASE("land_in_square answers as reading every pixel of the square does") {
    std::mt19937 random(4804);
    int all_lands = 0, all_clear = 0;
    for (int map = 0; map < 12; ++map) {
        naval::BattleTerrain terrain;
        terrain.active = true;
        terrain.units_per_pixel = std::uniform_real_distribution<double>(1.5, 12.0)(random);
        terrain.centre_x = std::uniform_real_distribution<double>(-3000.0, 3000.0)(random);
        terrain.centre_z = std::uniform_real_distribution<double>(-3000.0, 3000.0)(random);
        auto& window = terrain.window;
        window.map_width = 4096;
        window.map_height = 4096;
        window.width = std::uniform_int_distribution<int>(50, 300)(random);
        window.height = std::uniform_int_distribution<int>(50, 300)(random);
        // The window around the centre, as load() places it.
        window.left = static_cast<int>(window.map_width / 2.0 + terrain.centre_x / terrain.units_per_pixel) -
                      window.width / 2;
        window.top = static_cast<int>(window.map_height / 2.0 - terrain.centre_z / terrain.units_per_pixel) -
                     window.height / 2;
        window.alpha.assign(static_cast<std::size_t>(window.width) * window.height, 0);
        // Shelf (alpha 1..3, never land) almost everywhere, a few islands.
        for (auto& pixel : window.alpha) pixel = static_cast<std::uint8_t>(random() % 4);
        const int islands = std::uniform_int_distribution<int>(0, 6)(random);
        for (int island = 0; island < islands; ++island) {
            const int cx = static_cast<int>(random() % window.width), cy = static_cast<int>(random() % window.height);
            const int size = static_cast<int>(random() % 4);
            for (int dy = -size; dy <= size; ++dy)
                for (int dx = -size; dx <= size; ++dx)
                    if (cx + dx >= 0 && cx + dx < window.width && cy + dy >= 0 && cy + dy < window.height)
                        window.alpha[static_cast<std::size_t>(cy + dy) * window.width + cx + dx] =
                            static_cast<std::uint8_t>(4 + random() % 200);
        }
        naval::BattleTerrain unindexed = terrain;  // no block_max: reads every pixel
        terrain.index_blocks();
        const double reach = std::max(window.width, window.height) * terrain.units_per_pixel * 0.7;
        int lands = 0, clear = 0;
        for (int probe = 0; probe < 400; ++probe) {
            const float x = static_cast<float>(std::uniform_real_distribution<double>(-reach, reach)(random));
            const float z = static_cast<float>(std::uniform_real_distribution<double>(-reach, reach)(random));
            const float radius = std::uniform_real_distribution<float>(0.0f, 450.0f)(random);
            const double step = terrain.units_per_pixel;
            const int cells = static_cast<int>(std::ceil(radius / step)) + 1;
            const bool want = land_in_square_by_pixel(terrain, x, z, radius);
            CAPTURE(map);
            CAPTURE(probe);
            CHECK(terrain.land_in_square(x, z, step, cells) == want);
            CHECK(unindexed.land_in_square(x, z, step, cells) == want);
            (want ? lands : clear) += 1;
        }
        CHECK(lands + clear == 400);
        all_lands += lands;
        all_clear += clear;
    }
    CHECK(all_lands > 400);  // both answers well exercised
    CHECK(all_clear > 400);
    naval::BattleTerrain inactive;
    CHECK_FALSE(inactive.land_in_square(0.0, 0.0, 1.0, 10));
}

TEST_CASE("first_water_crossing skips a step above every wave with the same answer as sampling it") {
    const naval::WaterParams params = naval::battle_ocean_params();
    naval::WaterSim water(params);
    std::mt19937 random(11912);
    int skipped = 0, crossed = 0;
    for (const std::uint32_t ms : {0u, 1234u, 98765u}) {
        water.update(ms);
        const float top = water.max_height();
        REQUIRE(std::isfinite(top));
        std::uniform_real_distribution<float> where(-600.0f, 600.0f), move(-45.0f, 45.0f);
        std::uniform_real_distribution<float> height(-3.0f, top + 6.0f);
        for (int shot = 0; shot < 4000; ++shot) {
            const float x = where(random), z = where(random);
            // Most steps near the crests: just above the highest, just below it, through it.
            const float y0 = shot % 4 == 0 ? top + 0.02f : height(random);
            const float y1 = shot % 4 == 1 ? top + 0.0101f : height(random);
            const float dx = move(random), dz = move(random);
            const float fast = naval::first_water_crossing(x, y0, z, x + dx, y1, z + dz, water);
            const float full = naval::first_water_crossing(x, y0, z, x + dx, y1, z + dz, water, false);
            CAPTURE(shot);
            CHECK(std::memcmp(&fast, &full, sizeof(float)) == 0);
            skipped += std::min(y0, y1) > top + 0.01f + 1e-5f * std::fabs(top);
            crossed += full >= 0.0f;
        }
    }
    CHECK(skipped > 1000);
    CHECK(crossed > 1000);
    // No step skips below the highest wave: one that dips under a crest is found.
    naval::WaterSim flat(params);
    CHECK(flat.max_height() == 0.0f);
    CHECK(naval::first_water_crossing(0.0f, 1.0f, 0.0f, 10.0f, -1.0f, 0.0f, flat) == doctest::Approx(0.5f).epsilon(1e-3));
    CHECK(naval::first_water_crossing(0.0f, 0.5f, 0.0f, 10.0f, 0.5f, 0.0f, flat) == -1.0f);
}

TEST_CASE("keep_in_order visits each element once, in order, and keeps the survivors in order") {
    // As launch_due_bullets: due balls (odd launch times here) go to the
    // flying list in their order; the others wait, in theirs.
    std::vector<int> scheduled{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    std::vector<int> visited, flying;
    naval::keep_in_order(scheduled, [&](int ball) {
        visited.push_back(ball);
        if (ball % 2 == 0) return true;
        flying.push_back(ball);
        return false;
    });
    CHECK(visited == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11});
    CHECK(scheduled == std::vector<int>{2, 4, 6, 8, 10});
    CHECK(flying == std::vector<int>{1, 3, 5, 7, 9, 11});
    // Elements that only move (a shell's strings and vectors), all dropped, none dropped.
    std::vector<std::unique_ptr<std::string>> shells;
    for (const char* name : {"a", "b", "c", "d"}) shells.push_back(std::make_unique<std::string>(name));
    naval::keep_in_order(shells, [](std::unique_ptr<std::string>& shell) {
        *shell += "!";  // the visit may change what it keeps
        return *shell != "b!" && *shell != "c!";
    });
    REQUIRE(shells.size() == 2);
    CHECK(*shells[0] == "a!");
    CHECK(*shells[1] == "d!");
    naval::keep_in_order(shells, [](const std::unique_ptr<std::string>&) { return true; });
    CHECK(shells.size() == 2);
    naval::keep_in_order(shells, [](const std::unique_ptr<std::string>&) { return false; });
    CHECK(shells.empty());
    naval::keep_in_order(shells, [](const std::unique_ptr<std::string>&) { return true; });
    CHECK(shells.empty());
}

namespace {

// A writer function that records what it writes and, while held, waits
// inside the write (a slow disk, or Windows retrying the rename).
struct RecordingWriter {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> written;
    bool held = false;
    int in_write = 0;
    std::thread::id thread;

    void write(const std::string&, const std::string& text) {
        std::unique_lock<std::mutex> lock(mutex);
        thread = std::this_thread::get_id();
        ++in_write;
        changed.notify_all();
        changed.wait(lock, [&] { return !held; });
        written.push_back(text);
        --in_write;
        changed.notify_all();
    }
    void hold() {
        std::lock_guard<std::mutex> lock(mutex);
        held = true;
    }
    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            held = false;
        }
        changed.notify_all();
    }
    void wait_in_write() {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return in_write > 0; });
    }
    std::vector<std::string> texts() {
        std::lock_guard<std::mutex> lock(mutex);
        return written;
    }
};

naval::ResultWriter::Write recording(RecordingWriter& recorder) {
    return [&recorder](const std::string& path, const std::string& text) { recorder.write(path, text); };
}

}  // namespace

TEST_CASE("the result writer writes only the newest text posted while a write is under way") {
    RecordingWriter recorder;
    naval::ResultWriter writer(recording(recorder), nullptr);
    recorder.hold();
    writer.post("x.result", "g", "1");
    recorder.wait_in_write();  // "1" is being written
    writer.post("x.result", "g", "2");
    writer.post("x.result", "g", "3");
    writer.post("x.result", "g", "4");
    CHECK(writer.busy());
    recorder.release();
    writer.flush();
    CHECK(recorder.texts() == std::vector<std::string>{"1", "4"});
    const auto counts = writer.counts();
    CHECK(counts.posted == 4);
    CHECK(counts.written == 2);
    CHECK(counts.replaced == 2);
    CHECK(counts.refused == 0);
    CHECK_FALSE(writer.busy());
    CHECK(recorder.thread != std::this_thread::get_id());  // written off the posting thread
}

TEST_CASE("the result writer writes texts in the order they were posted, the last one last") {
    std::mutex mutex;
    std::vector<int> written;
    naval::ResultWriter writer(
        [&](const std::string&, const std::string& text) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            std::lock_guard<std::mutex> lock(mutex);
            written.push_back(std::stoi(text));
        },
        nullptr);
    for (int i = 1; i <= 500; ++i) {
        writer.post("x.result", "g", std::to_string(i));
        if (i % 7 == 0) std::this_thread::sleep_for(std::chrono::microseconds(150));
    }
    writer.flush();
    std::lock_guard<std::mutex> lock(mutex);
    REQUIRE_FALSE(written.empty());
    CHECK(written.back() == 500);
    for (std::size_t i = 1; i < written.size(); ++i) CHECK(written[i - 1] < written[i]);
    const auto counts = writer.counts();
    CHECK(counts.written == written.size());
    CHECK(counts.written + counts.replaced == 500);
}

TEST_CASE("the result writer writes the last text before it is destroyed") {
    RecordingWriter recorder;
    std::thread release;
    {
        naval::ResultWriter writer(recording(recorder), nullptr);
        recorder.hold();
        writer.post("x.result", "g", "running");
        recorder.wait_in_write();
        writer.post("x.result", "g", "final");
        release = std::thread([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            recorder.release();
        });
        // Leaving the scope joins the writer: it waits for the slow write,
        // then writes the pending final text.
    }
    release.join();
    CHECK(recorder.texts() == std::vector<std::string>{"running", "final"});

    // And on a real file, through a temporary file and a rename as the
    // battle server writes it.
    const auto folder = std::filesystem::temp_directory_path() /
                        ("promod-result-writer-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(folder);
    const std::string path = (folder / "x.result").string();
    {
        naval::ResultWriter writer(
            [](const std::string& target, const std::string& text) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                {
                    std::ofstream out(target + ".tmp", std::ios::trunc | std::ios::binary);
                    out << text;
                }
                std::filesystem::rename(target + ".tmp", target);
            },
            nullptr);
        writer.post(path, "g", "battle\t0\t-1\t10\n");
        writer.post(path, "g", "battle\t1\t0\t99\n");
    }
    std::ifstream input(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    CHECK(text == "battle\t1\t0\t99\n");
    CHECK_FALSE(std::filesystem::exists(path + ".tmp"));
    input.close();
    std::filesystem::remove_all(folder);
}

TEST_CASE("the result writer refuses a text whose battle generation the roster no longer names") {
    RecordingWriter recorder;
    std::mutex mutex;
    std::string roster_generation = "7";
    std::vector<std::thread::id> asked_on;
    naval::ResultWriter writer(recording(recorder), [&](const std::string& generation) {
        std::lock_guard<std::mutex> lock(mutex);
        asked_on.push_back(std::this_thread::get_id());
        return generation == roster_generation;
    });
    writer.post("x.result", "7", "current");
    writer.flush();
    writer.post("x.result", "6", "old battle");
    writer.flush();
    CHECK(recorder.texts() == std::vector<std::string>{"current"});

    // Asked at the write, not at the post: a roster replaced while the
    // text waited refuses it.
    recorder.hold();
    writer.post("x.result", "7", "written");
    recorder.wait_in_write();
    writer.post("x.result", "7", "posted before the new roster");
    {
        std::lock_guard<std::mutex> lock(mutex);
        roster_generation = "8";
    }
    recorder.release();
    writer.flush();
    CHECK(recorder.texts() == std::vector<std::string>{"current", "written"});
    const auto counts = writer.counts();
    CHECK(counts.written == 2);
    CHECK(counts.refused == 2);
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& id : asked_on) CHECK(id != std::this_thread::get_id());
}

TEST_CASE("posting a result does not wait for a slow write") {
    RecordingWriter recorder;
    naval::ResultWriter writer(recording(recorder), nullptr);
    recorder.hold();  // the disk hangs until released
    writer.post("x.result", "g", "first");
    recorder.wait_in_write();
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) writer.post("x.result", "g", "tick " + std::to_string(i));
    const auto took = std::chrono::steady_clock::now() - started;
    CHECK(took < std::chrono::milliseconds(100));  // 1,000 posts while one write hangs
    CHECK(recorder.texts().empty());
    recorder.release();
    writer.flush();
    CHECK(recorder.texts() == std::vector<std::string>{"first", "tick 999"});
}

TEST_CASE("the Promod state file on a writer of its own never drops a result waiting to be written") {
    // As the battle server writes them: x.result on result_writer, x.state
    // (every 100 ms, the command acks) on state_writer.
    RecordingWriter results, states;
    naval::ResultWriter result_writer(recording(results), nullptr);
    naval::ResultWriter state_writer(recording(states), nullptr);
    results.hold();
    states.hold();
    result_writer.post("x.result", "g", "result 1");
    results.wait_in_write();
    result_writer.post("x.result", "g", "result 2");  // waits behind the slow write
    state_writer.post("x.state", "g", "ack 0");
    states.wait_in_write();
    for (int ack = 1; ack <= 50; ++ack) state_writer.post("x.state", "g", "ack " + std::to_string(ack));
    states.release();
    state_writer.flush();
    CHECK(states.texts() == std::vector<std::string>{"ack 0", "ack 50"});  // the newest ack, written
    CHECK(results.texts().empty());  // a hung result write does not hold the state back
    results.release();
    result_writer.flush();
    CHECK(results.texts() == std::vector<std::string>{"result 1", "result 2"});
    CHECK(result_writer.counts().replaced == 0);
}

TEST_CASE("the wind's base heading is the walk from 1970 for any cycle asked in any order") {
    // Cycles asked for, from the epoch to past today's (about 1.29 million),
    // with the checkpoint edges and their neighbours.
    std::mt19937 random(11);
    std::uniform_int_distribution<std::uint32_t> any(0, 1400000);
    std::vector<std::uint32_t> asked{0, 1, naval::wind::kCheckpointCycles - 1, naval::wind::kCheckpointCycles,
                                     naval::wind::kCheckpointCycles + 1, 1290000, 1290001};
    for (int i = 0; i < 300; ++i) asked.push_back(any(random));
    for (int i = 0; i < 30; ++i) asked.push_back(any(random) / naval::wind::kCheckpointCycles * naval::wind::kCheckpointCycles);
    // The walk from 1970, as base_degrees did on every call for an earlier cycle.
    std::vector<std::uint32_t> sorted = asked;
    std::sort(sorted.begin(), sorted.end());
    std::map<std::uint32_t, double> expected;
    double degrees = naval::wind::kEpochDegrees;
    std::uint32_t cycle = 0;
    for (const std::uint32_t target : sorted) {
        for (; cycle < target; ++cycle) {
            degrees = naval::wind::wrap360(degrees + naval::wind::steered_shift_degrees(cycle, degrees));
        }
        expected[target] = degrees;
    }
    std::shuffle(asked.begin(), asked.end(), random);
    for (int pass = 0; pass < 2; ++pass) {
        for (const std::uint32_t target : asked) {
            const double got = naval::wind::base_degrees(target);
            CHECK(std::memcmp(&got, &expected[target], sizeof got) == 0);  // bit for bit
        }
        std::reverse(asked.begin(), asked.end());
    }
    // And a sample a few seconds back from one ahead of it (the battle's
    // phase offset): the same wind as asked on its own.
    const double now = 1290000.0 * naval::wind::kCycleSeconds + 5.0;
    naval::wind::base_degrees(1300000);
    CHECK(naval::wind::sample_at(now).degrees ==
          naval::wind::wrap360(expected.at(1290000) + naval::wind::flutter_degrees(now)));
}
