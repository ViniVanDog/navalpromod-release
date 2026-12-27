// The server's demos and the seals that go round (demos.h).
#include "doctest.h"

#include "../config.h"
#include "../../native/common/shot_luck.h"
#include "../demos.h"
#include "../sys.h"
#include "support.h"

#include <fstream>

using namespace promod;
using namespace promod::test;

namespace {

// A demo as the lobby hears of it: which file, and each block's hash.
struct File {
    std::string start;
    std::vector<std::string> blocks;
    explicit File(const std::string& what) : start(sha256_hex(what)) {}
    std::string id() const { return start.substr(0, 16); }
    void grow(int count, const std::string& what = "block") {
        while (count-- > 0) blocks.push_back(sha256_hex(what + std::to_string(blocks.size())));
    }
    std::string seal(std::size_t n) const {
        std::string at = start;
        for (std::size_t i = 0; i < n; ++i) at = sha256_hex(at + blocks[i]);
        return at;
    }
    json told(const std::string& generation, long long from, long long n) const {
        json out = {{"generation", generation}, {"id", id()}, {"from", from}, {"n", n}, {"seal", seal(static_cast<std::size_t>(n))}, {"blocks", json::array()}};
        for (long long i = from; i < n; ++i) out["blocks"].push_back(blocks[static_cast<std::size_t>(i)]);
        if (from == 0) out["start"] = start;
        return out;
    }
};

// A whole demo of n blocks, told at once.
json said(const std::string& generation, char id, long long n) {
    File file(std::string(1, id));
    file.grow(static_cast<int>(n));
    return file.told(generation, 0, n);
}

void put(const fs::path& path, std::size_t bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << std::string(bytes, 'x');
}

// The seals of an answer, whose text is what was signed.
json seals(const json& answer) { return json::parse(answer.at("text").get<std::string>()).at("seals"); }

std::string name_of(int day) { return "2026-01-0" + std::to_string(day) + "_120000_0a1b2c3d.napdemo"; }

}  // namespace

TEST_CASE("demos: what is signed names the rules of the round and the caller's own ship") {
    TempDir dir;
    DemoSettings settings;
    settings.rules = {{"id", "public"}, {"hash", "abc"}, {"values", {{"battle.repairUses", 3}}}};
    Demos demos(settings, dir.path);
    demos.begin("round1", {{"mode", "line"}, {"itemScales", {{"1100", {{"*", 0.5}}}}}});
    const json ship = {{"slot", 4}, {"line", "player\t0\t2\tOcean\tAna"}};
    const json answer = demos.seal("key:Ana", "Ana", said("round1", 'a', 1), ship);
    const json text = json::parse(answer.at("text").get<std::string>());
    CHECK(text.at("ship") == ship);
    CHECK(text.at("rules") == json({{"id", "public"}, {"hash", "abc"}, {"values", {{"battle.repairUses", 3}}}, {"set", "line"}, {"items", {{"1100", {{"*", 0.5}}}}}}));
    // Another captain is told the same rules, and nothing of Ana's ship.
    const std::string other = demos.seal("key:Bea", "Bea", said("round1", 'b', 1)).at("text").get<std::string>();
    CHECK(json::parse(other).at("rules") == text.at("rules"));
    CHECK(!json::parse(other).contains("ship"));
    CHECK(other.find("Ocean") == std::string::npos);
    // The next round's are its own.
    demos.begin("round2", {{"mode", "coastal"}});
    const json next = json::parse(demos.seal("key:Ana", "Ana", said("round2", 'c', 1)).at("text").get<std::string>());
    CHECK(next.at("rules").at("set") == "coastal");
    CHECK(next.at("rules").at("items") == json::object());
}

TEST_CASE("demos: the shots' luck is settled at the start and shown when the round is over, never before") {
    TempDir dir;
    double clock = 100;
    DemoSettings settings;
    settings.clock = [&] { return clock; };
    Demos demos(settings, dir.path);
    CHECK(demos.luck("round1").empty());
    CHECK(demos.luck("").empty());
    demos.begin("round1", {{"mapId", "santos"}});
    const std::string key = demos.luck("round1");
    CHECK(key.size() == 64);
    CHECK(demos.luck("round1") == key);  // as often as the roster is written
    CHECK(demos.luck("round2").empty());
    const auto told = [](const json& answer) { return json::parse(answer.at("text").get<std::string>()); };
    const json first = told(demos.seal("key:Ana", "Ana", said("round1", 'a', 1)));
    const std::string commit = first.at("luck").at("commit");
    CHECK(first.at("luck").size() == 1);
    CHECK_FALSE(first.contains("luckBefore"));
    demos.started();
    clock += 60;
    const json second = told(demos.seal("key:Ana", "Ana", said("round1", 'a', 2)));
    CHECK(second.at("luck") == first.at("luck"));
    CHECK(second.dump().find(key) == std::string::npos);  // it draws every shot still to come
    CHECK(told(demos.seal("key:Bea", "Bea", said("round1", 'b', 1))).at("luck") == first.at("luck"));

    demos.over();
    // Within the two seconds an answer is given again: not the one without it.
    const json last = told(demos.seal("key:Ana", "Ana", said("round1", 'a', 2)));
    const std::string secret = last.at("luck").at("secret");
    CHECK(last.at("luck").at("commit") == commit);
    CHECK(commit == naval::luck::commitment("round1", secret));
    CHECK(key == naval::luck::round_key("round1", secret));

    // The next round has its own, and tells the last one's to who had left it.
    demos.begin("round2", {{"mapId", "santos"}});
    const json next = told(demos.seal("key:Ana", "Ana", said("round2", 'c', 1)));
    CHECK(next.at("luck").at("commit") != commit);
    CHECK_FALSE(next.at("luck").contains("secret"));
    CHECK(next.at("luckBefore") == json({{"battle", "round1"}, {"commit", commit}, {"secret", secret}}));
    CHECK(demos.luck("round2") != key);
    // A round that broke off is sailed again with the same ships: its secret stays untold.
    demos.begin("round3", {{"mapId", "santos"}});
    CHECK(told(demos.seal("key:Ana", "Ana", said("round3", 'd', 1))).at("luckBefore").at("battle") == "round1");
}

TEST_CASE("demos: seals go round, and a seal once said stands") {
    TempDir dir;
    Demos demos(DemoSettings{}, dir.path);
    CHECK(demos.seal("key:Ana", "Ana", said("", 'a', 1)).is_null());  // no round yet
    demos.begin("round1", json::object());
    CHECK(!fs::exists(demos.order()));
    CHECK(seals(demos.seal("key:Ana", "Ana", said("round1", 'a', 1))).size() == 1);
    const json both = seals(demos.seal("key:Bea", "Bea", said("round1", 'b', 2)));
    REQUIRE(both.size() == 2);
    CHECK(both[0].at("name") == "Bea");  // one's own first
    CHECK(both[1] == json{{"name", "Ana"}, {"who", 1}, {"id", File("a").id()}, {"n", 1}, {"seal", said("round1", 'a', 1).at("seal")}, {"at", 0}, {"file", 1}});
    CHECK(both[0].at("marks") == json::parse("[[2, 0]]"));
    // An earlier block again: the later one stands.
    CHECK(seals(demos.seal("key:Ana", "Ana", said("round1", 'a', 5)))[0].at("n") == 5);
    CHECK(seals(demos.seal("key:Ana", "Ana", said("round1", 'a', 4)))[0].at("n") == 5);
    // The captain came back: a new file.
    CHECK(seals(demos.seal("key:Ana", "Ana", said("round1", 'c', 1)))[0].at("n") == 1);
    demos.begin("round2", json::object());
    CHECK(demos.seal("key:Ana", "Ana", said("round1", 'a', 6)).is_null());  // the last round's
    CHECK(seals(demos.seal("key:Ana", "Ana", said("round2", 'a', 1))).size() == 1);
}

TEST_CASE("demos: what is not a seal is not taken") {
    TempDir dir;
    Demos demos(DemoSettings{}, dir.path);
    demos.begin("g", json::object());
    std::vector<json> bad = {json(), json(7), json::array(), json::object(), said("g", 'a', 0), said("g", 'a', 513), said("h", 'a', 1)};
    const auto with = [&](const char* key, json value) {
        json one = said("g", 'a', 2);
        one[key] = std::move(value);
        bad.push_back(one);
    };
    with("id", "A123456789abcdef"), with("id", File("b").id()), with("id", nullptr), with("seal", std::string(64, 'g')), with("seal", std::string(64, '1'));
    with("n", 1), with("n", 3), with("n", -1), with("n", 9223372036854775807), with("from", 1), with("from", -1), with("from", "0"), with("from", 0.5);
    with("blocks", nullptr), with("blocks", json::array()), with("blocks", {1, 2}), with("blocks", {std::string(64, 'a'), "x"}), with("blocks", json::object());
    with("start", nullptr), with("start", File("b").start), with("start", 5);
    json odd = said("g", 'a', 1);
    odd["n"] = 1.5;
    bad.push_back(odd);
    odd = said("g", 'a', 1);
    odd["seal"] = std::string(65, 'a');
    bad.push_back(odd);
    odd["seal"] = 5;
    bad.push_back(odd);
    for (const json& each : bad) CHECK_MESSAGE(demos.seal("key:Ana", "Ana", each).is_null(), each.dump());
}

TEST_CASE("demos: the battle server's order and its own seal") {
    TempDir dir;
    DemoSettings settings;
    settings.record = true;
    settings.server = "Mine";
    double now = 0;
    settings.clock = [&] { return now += 10; };  // no answer is given twice
    Demos demos(settings, dir.path);
    demos.begin("0123456789ab", {{"map", "Santos"}});
    std::ifstream order(demos.order());
    std::string generation, file, arena, header;
    std::getline(order, generation), std::getline(order, file), std::getline(order, arena), std::getline(order, header);
    CHECK(generation == "0123456789ab");
    CHECK(fs::u8path(file).parent_path().filename() == "demos");
    CHECK(file.substr(file.size() - 17) == "_01234567.napdemo");
    const json head = json::parse(header);
    CHECK(head.at("map") == "Santos");
    CHECK(head.at("kind") == "server");
    CHECK(head.at("battle") == "0123456789ab");
    CHECK(head.at("server") == "Mine");
    const auto own = [&](const std::string& text) {
        std::ofstream(demos.order().u8string() + ".seal") << text;
        const json all = seals(demos.seal("key:Ana", "Ana", said("0123456789ab", 'a', 1)));
        return all.size() > 1 && all[1].contains("server") ? all[1].at("n").get<long long>() : 0;
    };
    const std::string rest = " " + std::string(16, 'e') + " 7 " + std::string(64, 'f') + "\n";
    CHECK(own("0123456789ab" + rest) == 7);
    CHECK(own("another" + rest) == 0);  // the last round's
    CHECK(own("0123456789ab") == 0);
    CHECK(own("0123456789ab x 7 y\n") == 0);
    // Each new seal is written beside the demo, once.
    fs::create_directories(fs::u8path(file).parent_path());
    demos.seal("key:Ana", "Ana", said("0123456789ab", 'a', 2));
    demos.seal("key:Ana", "Ana", said("0123456789ab", 'a', 2));
    std::ifstream beside(file + ".seals");
    std::string line;
    int lines = 0;
    while (std::getline(beside, line)) {
        CHECK(json::parse(line).at("n") == 2);
        ++lines;
    }
    CHECK(lines == 1);
}

TEST_CASE("demos: telling of ever new files does not fill the host's disk") {
    TempDir dir;
    DemoSettings settings;
    settings.record = true;
    Demos demos(settings, dir.path);
    demos.begin("0123456789ab", json::object());
    std::ifstream order(demos.order());
    std::string file;
    std::getline(order, file), std::getline(order, file);
    fs::create_directories(fs::u8path(file).parent_path());
    // Ever new files, as fast as the lobby lets one call.
    int answered = 0;
    for (int call = 0; call < 5000; ++call) {
        File file(std::to_string(call));
        file.grow(1 + call % 7);
        answered += !demos.seal("key:Ana", "Ana", file.told("0123456789ab", 0, 1 + call % 7)).is_null();
    }
    CHECK(answered == 5000);
    CHECK(seals(demos.seal("key:Bea", "Bea", said("0123456789ab", 'c', 1))).size() == 2);  // the others' still go round
    CHECK(fs::file_size(fs::u8path(file + ".seals")) < 32 * 1024);
}

TEST_CASE("demos: what goes back is signed, with the time each seal was told") {
    if (!DemoKey::supported()) return;
    TempDir dir;
    double now = 100;
    DemoSettings settings;
    settings.key = DemoKey::open(dir.path / "demo.key");
    settings.clock = [&] { return now; };
    settings.server = "Mine <\u00e9>";
    REQUIRE(settings.key);
    Demos demos(settings, dir.path);
    demos.begin("round1", {{"mapId", "santos"}});
    now = 110;
    demos.started();
    now = 115.25;
    demos.seal("key:Ana", "Ana", said("round1", 'a', 1));
    now = 130;
    const json answer = demos.seal("key:Bea", "Bea", said("round1", 'b', 3));
    const json text = json::parse(answer.at("text").get<std::string>());
    CHECK(text.at("battle") == "round1");
    CHECK(text.at("map") == "santos");
    CHECK(text.at("server") == settings.server);
    CHECK(text.at("at") == 20000);
    CHECK(text.at("seals")[0].at("at") == 20000);
    CHECK(text.at("seals")[1].at("at") == 5250);
    CHECK(answer.at("key") == settings.key->modulus());
    CHECK(answer.at("signature") == settings.key->sign(Demos::kSigned + answer.at("text").get<std::string>()));  // PKCS#1 v1.5: always the same
    CHECK(answer.at("signature") != settings.key->sign(answer.at("text").get<std::string>()));
    CHECK(demos.fingerprint() == settings.key->fingerprint());
}

TEST_CASE("demos: nobody has two demos of a battle sealed side by side") {
    TempDir dir;
    Demos demos(DemoSettings{}, dir.path);
    demos.begin("g", json::object());
    CHECK(seals(demos.seal("key:Ana", "Ana", said("g", 'a', 3)))[0].at("file") == 1);
    CHECK(seals(demos.seal("key:Ana", "Ana", said("g", 'b', 1)))[0].at("file") == 2);  // she came back: the first is closed
    CHECK(seals(demos.seal("key:Ana", "Ana", said("g", 'b', 1)))[0].at("since") == 0);
    CHECK(demos.seal("key:Ana", "Ana", said("g", 'a', 4)).is_null());
    const json after = seals(demos.seal("key:Ana", "Ana", said("g", 'b', 2)));
    CHECK(after[0].at("id") == File("b").id());
    CHECK(after[0].at("file") == 2);
}

TEST_CASE("demos: a seal has to continue what was told of the file before") {
    TempDir dir;
    double now = 0;
    DemoSettings settings;
    settings.clock = [&] { return now; };
    Demos demos(settings, dir.path);
    demos.begin("g", json::object());
    demos.started();
    const auto told = [&](const File& file, long long from, long long n) { return demos.seal("1", "Ana", file.told("g", from, n)); };
    File ana("ana"), changed("ana");
    ana.grow(6);
    changed.grow(2), changed.grow(1, "another"), changed.grow(5);  // the same but for its third block
    now = 5;
    CHECK(!told(ana, 0, 1).is_null());
    now = 20;
    CHECK(!told(ana, 1, 4).is_null());
    // Told once, it can't be another any more: from the start, from a mark, or past it.
    now = 100;
    CHECK(told(changed, 0, 8).is_null());
    CHECK(told(changed, 1, 8).is_null());
    json jumped = changed.told("g", 4, 8);  // from a mark, where the seals already differ
    CHECK(demos.seal("1", "Ana", jumped).is_null());
    CHECK(told(ana, 2, 6).is_null());  // from where it told nothing
    CHECK(seals(told(changed, 0, 3))[0].at("n") == 4);  // nothing new in it: nothing changes
    // The true one goes on, from an older mark too (the answer to the last was lost), and from the start (the game doesn't know).
    CHECK(!told(ana, 1, 5).is_null());
    now = 110;
    const json last = seals(told(ana, 0, 6))[0];
    CHECK(last.at("seal") == ana.seal(6));
    CHECK(last.at("marks") == json::parse("[[1, 5000], [4, 20000], [5, 100000], [6, 110000]]"));
}

TEST_CASE("demos: the last seal closes the file, and once the battle is over no new demo is taken") {
    TempDir dir;
    Demos demos(DemoSettings{}, dir.path);
    demos.begin("g", json::object());
    File ana("ana"), bea("bea"), late("late");
    ana.grow(3), bea.grow(3), late.grow(3);
    const auto told = [&](const std::string& who, const File& file, long long from, long long n, json last = nullptr) {
        json one = file.told("g", from, n);
        if (!last.is_null()) one["last"] = last;
        return demos.seal(who, who, one);
    };
    CHECK(!seals(told("Ana", ana, 0, 1))[0].contains("last"));
    CHECK(!seals(told("Ana", ana, 1, 2, "yes"))[0].contains("last"));
    CHECK(!seals(told("Ana", ana, 0, 1, true))[0].contains("last"));  // an older part of it is not the whole
    told("Bea", bea, 0, 1);
    demos.over();
    const json last = seals(told("Ana", ana, 2, 3, true));
    CHECK(last[0].at("last") == true);
    CHECK(last[0].at("n") == 3);
    ana.grow(1);
    CHECK(seals(told("Ana", ana, 3, 4))[0].at("n") == 3);  // whole is whole
    CHECK(told("Bea", late, 0, 3, true).is_null());        // another file now
    CHECK(told("Cid", late, 0, 3, true).is_null());
    CHECK(seals(told("Bea", bea, 1, 3, true))[0].at("last") == true);
    demos.begin("h", json::object());
    CHECK(!demos.seal("Cid", "Cid", late.told("h", 0, 3)).is_null());
}

TEST_CASE("demos: a call that says nothing new is not signed again") {
    TempDir dir;
    double now = 0;
    DemoSettings settings;
    settings.clock = [&] { return now; };
    Demos demos(settings, dir.path);
    demos.begin("g", json::object());
    demos.started();
    File ana("ana");
    ana.grow(3);
    const auto at = [&](long long n, bool last = false) {
        json one = ana.told("g", 0, n);
        if (last) one["last"] = true;
        return json::parse(demos.seal("1", "Ana", one).at("text").get<std::string>()).at("at").get<long long>();
    };
    CHECK(at(1) == 0);
    now = 1;
    CHECK(at(1) == 0);     // the same words
    CHECK(at(2) == 1000);  // something new
    now = 1.5;
    CHECK(at(2, true) == 1500);
    now = 2;
    CHECK(at(2, true) == 1500);
    now = 4;
    CHECK(at(2) == 4000);  // others may have told of theirs since
}

TEST_CASE("demos: a file stays its captain's under the name it began with") {
    TempDir dir;
    Demos demos(DemoSettings{}, dir.path);
    demos.begin("g", json::object());
    File first("first"), second("second");
    first.grow(2), second.grow(1);
    demos.seal("1", "Ana", first.told("g", 0, 1));
    CHECK(seals(demos.seal("1", "Ana 2", first.told("g", 1, 2)))[0].at("name") == "Ana");
    CHECK(seals(demos.seal("1", "Ana 2", second.told("g", 0, 1)))[0].at("name") == "Ana 2");
}

TEST_CASE("demos: a game that tells ever more stops at its marks") {
    TempDir dir;
    Demos demos(DemoSettings{}, dir.path);
    demos.begin("g", json::object());
    File file("ana");
    file.grow(1000);
    json last;
    for (int n = 1; n <= 1000; ++n) last = demos.seal("1", "Ana", file.told("g", n - 1 < 600 ? n - 1 : 600, n));
    CHECK(seals(last)[0].at("n") == 600);
    CHECK(last.dump(-1, ' ', true).size() < 65535);
}

TEST_CASE("demos: another player under a captain's name neither closes their demo nor passes for them") {
    TempDir dir;
    Demos demos(DemoSettings{}, dir.path);
    demos.begin("g", json::object());
    demos.seal("key:1", "Ana", said("g", 'a', 3));
    const json eve = demos.seal("key:2", "Ana", said("g", 'e', 1));  // Ana's connection dropped, and Eve took the name to watch
    CHECK(seals(eve)[0].at("who") == 2);
    CHECK(seals(eve)[0].at("file") == 1);
    CHECK(eve.dump().find("key:") == std::string::npos);
    const json ana = seals(demos.seal("key:1", "Ana", said("g", 'a', 4)));
    REQUIRE(ana.size() == 2);
    CHECK(ana[0].at("who") == 1);
    CHECK(ana[0].at("n") == 4);
}

TEST_CASE("demos: a full server's seals still fit a demo's record") {
    TempDir dir;
    DemoSettings settings;
    settings.key = DemoKey::open(dir.path / "demo.key");
    Demos demos(settings, dir.path);
    demos.begin("0123456789abcdef01234567", {{"mapId", "santos"}});
    const std::string name = "\u00c1\u00c9\u00cd\u00d3\u00da\u00c1\u00c9\u00cd\u00d3\u00da\u00c1\u00c9\u00cd\u00d3\u00da\u00c1\u00c9";  // 17 letters, six bytes each once written
    json all;
    for (int i = 0; i < 400; ++i)
        all = demos.seal(std::to_string(i), name + std::to_string(i), said("0123456789abcdef01234567", 'a', 1));
    CHECK(all.dump(-1, ' ', true).size() < 65535);
    CHECK(seals(all)[0].at("name") == name + "399");
    CHECK(seals(all).size() > 90);
}

TEST_CASE("demos: the server's key is made once, for its owner alone, and never replaced") {
    if (!DemoKey::supported()) return;
    TempDir dir;
    const fs::path file = dir.path / "state" / "demo.key";
    const auto first = DemoKey::open(file), again = DemoKey::open(file);
    REQUIRE(first);
    REQUIRE(again);
    CHECK(first->modulus() == again->modulus());
    CHECK(first->sign("x") == again->sign("x"));
    CHECK(first->sign("x") != first->sign("y"));
    CHECK(first->fingerprint().size() == 19);
#ifndef _WIN32
    CHECK((fs::status(file).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
#endif
    for (const std::string broken : {"", "not a key", "-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n"}) {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << broken;
        CHECK(!DemoKey::open(file));
        CHECK(read_file(file) == broken);
    }
}

TEST_CASE("demos: the oldest go, by number and by size, and nothing else") {
    for (const bool by_size : {false, true}) {
        TempDir dir;
        const fs::path folder = dir.path / "demos";
        for (int day = 1; day <= 4; ++day) put(folder / name_of(day), 600 * 1024);
        put(folder / (name_of(1) + ".seals"), 10);
        const std::vector<fs::path> others = {folder / "mine.napdemo", folder / "kept" / name_of(1),
                                              folder / "2026-01-01_120000_0a1b2c3X.napdemo", folder / (name_of(2) + ".zip")};
        for (const fs::path& other : others) put(other, 600 * 1024);
        DemoSettings settings;
        settings.record = true;
        settings.most = by_size ? 0 : 3;  // room for the next: two stay
        settings.megabytes = by_size ? 2 : 0;
        Demos(settings, dir.path).clean();
        CHECK(!fs::exists(folder / name_of(1)));
        CHECK(!fs::exists(folder / (name_of(1) + ".seals")));
        CHECK(fs::exists(folder / name_of(2)) == by_size);
        CHECK(fs::exists(folder / name_of(3)));
        CHECK(fs::exists(folder / name_of(4)));
        for (const fs::path& other : others) CHECK_MESSAGE(fs::exists(other), other.u8string());
        settings.most = settings.megabytes = 0;  // no limit
        Demos(settings, dir.path).clean();
        CHECK(fs::exists(folder / name_of(3)));
    }
}
