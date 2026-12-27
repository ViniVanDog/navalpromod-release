// Arena land the pack does not hold: players' games send it (land.h).
#include "doctest.h"

#include "../../native/common/height_map.h"
#include "../land.h"
#include "../log.h"
#include "../sys.h"
#include "../web.h"
#include "lobby_fixture.h"

#include <thread>

using namespace promod;
using namespace promod::test;

namespace {

std::string base64(const std::string& data) {
    const char* letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t at = 0; at < data.size(); at += 3) {
        std::uint32_t bits = 0;
        for (std::size_t i = 0; i < 3; ++i) bits = bits << 8 | (at + i < data.size() ? static_cast<unsigned char>(data[at + i]) : 0);
        for (std::size_t i = 0; i < 4; ++i) out += at + i > data.size() ? '=' : letters[(bits >> (18 - 6 * i)) & 63];
    }
    return out;
}

std::string heights(int count, char value) { return std::string(static_cast<std::size_t>(count), value); }

// Two pieces on a 256 canvas: "one" 4 x 3 at (10, 20), "two" 2 x 2 at (100, 0).
json manifest() {
    return {{"profile", "promod-ocean-test"},
            {"land",
             {{"canvas", 256},
              {"pieces",
               {{{"id", 0}, {"x", 10}, {"y", 20}, {"w", 4}, {"h", 3}, {"arena", "one"}, {"sha256", sha256_hex(heights(12, 9))}},
                {{"id", 1}, {"x", 100}, {"y", 0}, {"w", 2}, {"h", 2}, {"arena", "two"}, {"sha256", sha256_hex(heights(4, 7))}}}}}}};
}

int height_at(const fs::path& file, int column, int row) {
    naval::height_map::AlphaWindow window;
    std::string error;
    REQUIRE_MESSAGE(naval::height_map::read_alpha_window(file.string(), column - 5, row - 5, 11, 11, window, error), error);
    CHECK(window.map_width == 256);
    return window.at(column, row);
}

}  // namespace

TEST_CASE("land: base64") {
    CHECK(base64_decode("aGVsbG8=") == "hello");
    CHECK(base64_decode("aGVsbA==") == "hell");
    CHECK(base64_decode("") == "");
    for (const char* bad : {"a", "aGVsbG8", "aG=s", "=aaa", "a===", "aGV!", "aGVs\nbG8", "aGVsbA==aGVs"}) CHECK(!base64_decode(bad));
}

TEST_CASE("land: a piece is taken only with the pack's hash, kept, and read by the battle server") {
    TempDir dir;
    const fs::path kept = dir.path / "kept";
    {
        Land land(manifest(), dir.path / "server", kept);
        CHECK(land.wanted() == std::vector<int>{0, 1});
        CHECK(!land.ready("one"));
        CHECK(land.ready("another arena"));
        CHECK(height_at(land.file(), 11, 21) == 0);  // a battle server started now reads open sea
        CHECK(!land.add(0, heights(12, 8)));         // another coast
        CHECK(!land.add(0, heights(11, 9)));
        CHECK(!land.add(5, heights(12, 9)));
        CHECK(land.wanted() == std::vector<int>{0, 1});
        CHECK(land.add(0, heights(12, 9)));
        CHECK(land.add(0, "anything"));  // here already
        CHECK(height_at(land.file(), 10, 20) == 0);  // not in the battle server's file yet
        land.save();
        CHECK(land.ready("one"));
        CHECK(!land.ready("two"));
        CHECK(height_at(land.file(), 10, 20) == 9);
        CHECK(height_at(land.file(), 13, 22) == 9);
        CHECK(height_at(land.file(), 14, 22) == 0);
        CHECK(height_at(land.file(), 13, 23) == 0);
        CHECK(height_at(land.file(), 9, 20) == 0);
        CHECK(height_at(land.file(), 100, 0) == 0);
    }
    {
        Land land(manifest(), dir.path / "server", kept);  // after a restart
        CHECK(land.ready("one"));
        CHECK(land.wanted() == std::vector<int>{1});
        std::ofstream(kept / (sha256_hex(heights(12, 9)) + ".alpha"), std::ios::binary) << heights(12, 1);
    }
    Land damaged(manifest(), dir.path / "server", kept);
    CHECK(damaged.wanted() == std::vector<int>{0, 1});
    // Land the pack ships itself needs no player.
    dir.write("server/land/" + sha256_hex(heights(4, 7)) + ".alpha", heights(4, 7));
    CHECK(Land(manifest(), dir.path / "server", kept).ready("two"));
}

TEST_CASE("land: a pack with bad pieces is refused; one with its own height map asks for nothing") {
    TempDir dir;
    const auto refused = [&](auto change) {
        json bad = manifest();
        change(bad["land"]["pieces"][0], bad);
        CHECK_THROWS_AS(Land(bad, dir.path / "server", dir.path / "kept"), PromodError);
    };
    refused([](json& piece, json&) { piece["x"] = 253; });
    refused([](json& piece, json&) { piece["w"] = 0; });
    refused([](json& piece, json&) { piece["y"] = -1; });
    refused([](json& piece, json&) { piece["sha256"] = "../../etc/passwd"; });
    refused([](json& piece, json&) { piece["id"] = 1; });
    refused([](json&, json& all) { all["profile"] = "../up"; });
    refused([](json& piece, json& all) { all["land"]["canvas"] = 1024, piece["w"] = 300, piece["h"] = 300; });  // no request holds it
    const fs::path map = dir.write("server/height_terrain_navigation.png", "png");
    json old = manifest();
    old.erase("land");
    Land whole(old, dir.path / "server", dir.path / "kept");
    CHECK(whole.file() == map);
    CHECK(whole.wanted().empty());
    CHECK(whole.ready("one"));
}

TEST_CASE("land: the last pack's height map, left there by an update, is not used") {
    TempDir dir;
    const fs::path map = dir.write("server/height_terrain_navigation.png", "png");
    Land land(manifest(), dir.path / "server", dir.path / "kept");
    CHECK(land.file() != map);
    CHECK(land.wanted() == std::vector<int>{0, 1});
    CHECK(!land.ready("one"));
}

TEST_CASE("land: while pieces come in, the battle server's file is written now and then, and once all are here") {
    TempDir dir;
    json many = manifest();
    std::vector<std::string> pieces;
    json& list = many["land"]["pieces"] = json::array();
    for (int id = 0; id < 60; ++id) {
        pieces.push_back(heights(100, static_cast<char>(id + 1)));
        list.push_back({{"id", id}, {"x", 20 * (id % 10)}, {"y", 20 * (id / 10)}, {"w", 10}, {"h", 10},
                        {"arena", "port-" + std::to_string(id)}, {"sha256", sha256_hex(pieces.back())}});
    }
    Land land(many, dir.path / "server", dir.path / "kept");
    double now = 100;
    land.clock = [&now] { return now; };
    std::set<std::uintmax_t> sizes{fs::file_size(land.file())};
    for (int id = 0; id < 60; ++id) {  // ten a second
        CHECK(land.add(id, pieces[static_cast<std::size_t>(id)]));
        land.save();
        sizes.insert(fs::file_size(land.file()));
        if (id == 0) CHECK(land.ready("port-0"));  // the first arena at once: a round can start
        if (id == 5) {
            CHECK(!land.ready("port-5"));  // here, and not in the file yet
            CHECK(land.wanted().front() == 6);
        }
        now += 0.1;
    }
    CHECK(sizes.size() == 5);  // the empty one, at 0, 2 and 4 s, and the last
    for (int id = 0; id < 60; ++id) CHECK(land.ready("port-" + std::to_string(id)));
    CHECK(height_at(land.file(), 185, 105) == 60);
}

TEST_CASE("land: a piece that waits for the file is written when a round asks for its arena") {
    TempDir dir;
    json three = manifest();
    three["land"]["pieces"].push_back({{"id", 2}, {"x", 0}, {"y", 100}, {"w", 2}, {"h", 1}, {"arena", "three"}, {"sha256", sha256_hex(heights(2, 5))}});
    Land land(three, dir.path / "server", dir.path / "kept");
    double now = 100;
    land.clock = [&now] { return now; };
    land.add(0, heights(12, 9));
    land.save();
    land.add(1, heights(4, 7));
    land.save();  // too soon
    CHECK(!land.ready("two"));
    now += kLandWriteSeconds;
    CHECK(land.ready("two"));  // no player sends anything more
    CHECK(height_at(land.file(), 100, 0) == 7);
}

TEST_CASE("land: a file that could not be written is tried again, with no player's help") {
    TempDir dir;
    Land land(manifest(), dir.path / "server", dir.path / "kept");
    double now = 100;
    land.clock = [&now] { return now; };
    fs::remove(land.file());
    fs::create_directories(land.file() / "in the way");  // as a full disk or an antivirus would
    CHECK(land.add(0, heights(12, 9)));
    CHECK(land.add(1, heights(4, 7)));
    land.save();
    CHECK(!land.ready("one"));
    CHECK(land.wanted().empty());  // what is here is not asked for again
    fs::remove_all(land.file());
    CHECK(!land.ready("one"));  // not at every step of the round loop
    now += kLandRetrySeconds;
    CHECK(land.ready("one"));
    CHECK(land.ready("two"));
    CHECK(height_at(land.file(), 10, 20) == 9);
}

TEST_CASE("land: players who send the same piece at once leave it whole, and the log quiet") {
    TempDir dir;
    json big = manifest();
    const std::string piece = heights(200 * 200, 3);
    big["land"]["pieces"][0].update({{"x", 0}, {"y", 0}, {"w", 200}, {"h", 200}, {"sha256", sha256_hex(piece)}});
    big["land"]["pieces"][1].update({{"x", 210}, {"y", 210}});
    big["land"]["canvas"] = 256;
    std::string log;
    copy_log_to(&log);
    for (int round = 0; round < 20; ++round) {
        const fs::path kept = dir.path / ("kept" + std::to_string(round));
        Land land(big, dir.path / "server", kept);
        std::vector<std::thread> players;
        std::atomic<int> taken{0};
        for (int player = 0; player < 8; ++player) players.emplace_back([&] { taken += land.add(0, piece); });
        for (std::thread& player : players) player.join();
        CHECK(taken == 8);
        CHECK(read_file(kept / (sha256_hex(piece) + ".alpha")) == piece);
    }
    copy_log_to(nullptr);
    CHECK(log.find("arena land:") != std::string::npos);  // it is copied
    CHECK(log.find("could not be kept") == std::string::npos);
}

TEST_CASE("land: the battle server refuses a damaged land file") {
    TempDir dir;
    Land land(manifest(), dir.path / "server", dir.path / "kept");
    land.add(0, heights(12, 9));
    land.save();
    const std::string good = read_file(land.file());
    naval::height_map::AlphaWindow window;
    std::string error;
    for (std::size_t length : {std::size_t(8), std::size_t(20), good.size() - 1})
        CHECK(!naval::height_map::read_alpha_window(dir.write("cut", good.substr(0, length)).string(), 0, 0, 1, 1, window, error));
    std::string outside = good;
    outside[16] = static_cast<char>(253);  // x: past the canvas with its width of 4
    CHECK(!naval::height_map::read_alpha_window(dir.write("outside", outside).string(), 0, 0, 1, 1, window, error));
}

TEST_CASE("land: rounds wait for land, and sail only the arenas that have it") {
    MadeUpLobby lobby;
    json maps = json::parse(read_file(lobby.options.catalogue));
    for (const char* id : {"b", "c", "d"}) {
        json more = maps["maps"][0];
        more["id"] = id;
        maps["maps"].push_back(more);
    }
    std::ofstream(lobby.options.catalogue, std::ios::binary) << maps.dump();
    auto here = std::make_shared<std::set<std::string>>();
    lobby.options.arena_ready = [here](const std::string& id) { return here->count(id) != 0; };
    lobby.options.bots = true;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    const std::string token = service->connect("ana", "Ana", 0, "10.0.0.1", 1000.0, ordered_json::object()).first;
    service->request(token, {{"action", "seat"}, {"team", 0}});
    service->step(*lobby.now);
    CHECK(service->phase == "waiting");
    CHECK(service->failure_text.id == "waiting_for_land");
    here->insert("c");
    service->step(*lobby.now);
    CHECK(service->arena().at("id") == "c");
    CHECK(service->phase == "draft");
    CHECK(service->failure.empty());
    here->insert("made-up");
    std::string sailed;
    for (int i = 0; i < 4; ++i) {
        service->advance();
        sailed += service->arena().at("id").get<std::string>() + " ";
    }
    CHECK(sailed == "made-up c made-up c ");
    *here = {"made-up", "b", "c", "d"};
    sailed.clear();
    for (int i = 0; i < 4; ++i) {
        service->advance();
        sailed += service->arena().at("id").get<std::string>() + " ";
    }
    CHECK(sailed == "d made-up b c ");
}

TEST_CASE("land: a player is told what is missing and sends it") {
    MadeUpLobby lobby;
    auto service = lobby.make<Scripted>();
    service->advance();
    service->phase = "waiting";
    Config config;
    double now = 5;
    Gate gate("", false, nullptr, std::make_shared<Bans>(lobby.dir.path / "bans.json"));
    App app(config, *service, gate, lobby.dir.write("pack.zip", "pack"), [&] { return now; });
    Land land(manifest(), lobby.dir.path / "server", lobby.dir.path / "kept");
    app.land = &land;
    Request request;
    request.method = "POST";
    request.ip = "198.51.100.7";
    request.path = "/promod/land";
    const auto send = [&](const json& pieces) {
        request.body = json{{"pieces", pieces}}.dump();
        request.content_length = std::to_string(request.body.size());
        return app.handle(request);
    };
    const json right = {{{"id", 0}, {"heights", base64(heights(12, 9))}}};
    CHECK(send(right).status == 401);  // not without a session
    CHECK(land.wanted().size() == 2);
    Request join = request;
    join.path = "/promod/join";
    join.body = json{{"name", "Ana"}, {"key", "ana-key-000000001"}, {"protocol", kProtocol}, {"battleSizes", true}}.dump();
    join.content_length = std::to_string(join.body.size());
    json reply = json::parse(app.handle(join).body);
    REQUIRE_MESSAGE(reply.at("ok") == true, reply.dump());
    CHECK(reply.at("landWanted") == json({0, 1}));
    request.session = reply.at("token").get<std::string>();
    reply = json::parse(send({{{"id", 0}, {"heights", base64(heights(12, 8))}}, {{"id", 1}, {"heights", "?"}}, {{"id", "x"}}, 7}).body);
    CHECK(reply.at("taken") == 0);
    CHECK(reply.at("landWanted") == json({0, 1}));
    // A player who keeps sending wrong land does not fill the host's log.
    std::string log;
    copy_log_to(&log);
    for (int i = 0; i < 20; ++i) CHECK(send({{{"id", 0}, {"heights", "AAAA"}}}).status == 200);
    CHECK_MESSAGE(log.empty(), log);
    now += 61;
    for (int i = 0; i < 20; ++i) CHECK(send({{{"id", 0}, {"heights", "AAAA"}}}).status == 200);
    copy_log_to(nullptr);
    CHECK_MESSAGE(std::count(log.begin(), log.end(), '\n') == 1, log);
    CHECK(send(json::array()).status == 400);
    CHECK(send(json::object()).status == 400);
    reply = json::parse(send(right).body);
    CHECK(reply.at("landWanted") == json({1}));
    CHECK(land.ready("one"));  // and written for the battle server
    CHECK(json::parse(send({{{"id", 1}, {"heights", base64(heights(4, 7))}}}).body).at("landWanted").empty());
    join.body = json{{"name", "Bea"}, {"key", "bea-key-000000001"}, {"protocol", kProtocol}, {"battleSizes", true}}.dump();
    join.content_length = std::to_string(join.body.size());
    CHECK(!json::parse(app.handle(join).body).contains("landWanted"));
}
