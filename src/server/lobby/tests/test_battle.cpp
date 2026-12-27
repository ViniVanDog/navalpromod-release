// Battle results, scoreboard, careers and rosters: unit tests.
#include "../battle.h"
#include "support.h"

#include <cmath>
#include <cstdlib>

using namespace promod;
using promod::test::TempDir;

TEST_CASE("battle: results parse like the listener writes them") {
    const auto result = parse_result(
        "battle\t1\t0\t612.5\n"
        "ship\tAna\t0\t0\tPandora\talive\t300\t10\t1\t200\t220\t1\t1\t1\t1\t1\t1\t1\t1.5\t1,0,2\n"
        "ship\tBot\t1\t1\tPandora\tsunk\t10\t300\t0\t0\t220\t0\t0\t0\t0\t0\t0\t0\t-1\t0,0,0\n"
        "hp\t1\t2000\t0\nhit\t1\t0\t300\t12\nnan line\n");
    REQUIRE(result);
    CHECK(result->over);
    CHECK(result->ships.size() == 2);
    CHECK(result->ships[0].health.at("Pump") == 1.0);
    CHECK(result->ships[1].lost());
    CHECK(rewards(*result, 0) == std::pair<long long, long long>{static_cast<long long>((300 * 3.0 + 12 * 17.55) * 4.0), 6});
    CHECK_FALSE(parse_result("battle\t1\t0\t1\n"));
    const auto nan = parse_result("ship\tA\t0\t0\tP\talive\tnan\t0\t0\t0\t0\t1\t1\t1\t1\t1\t1\t1\t1\t0,0,0\n");
    REQUIRE(nan);
    CHECK(std::isnan(nan->ships[0].damage_dealt));
}

TEST_CASE("battle: aim accuracy reaches the scoreboard as a player stat") {
    const std::string ana = "ship\tAna\t0\t0\tPandora\talive\t300\t10\t1\t200\t220\t1\t1\t1\t1\t1\t1\t1\t1.5\t1,0,2\n";
    const std::string bo = "ship\tBo\t0\t1\tPandora\tsunk\t10\t300\t0\t0\t220\t0\t0\t0\t0\t0\t0\t0\t0\t0,0,0\n";
    const auto result = parse_result("battle\t1\t0\t612.5\n" + ana + bo + "aim\t0\t12\t0.0314\naim\t1\tx\t1\n");
    REQUIRE(result);
    CHECK(result->ships[0].aim_shots == 12);
    CHECK(result->ships[0].aim_gap == doctest::Approx(0.0314));
    CHECK(result->ships[1].aim_shots == 0);  // a malformed aim line is ignored
    const json summary = round_summary(result, "g1", 0, {});
    CHECK(summary.at("rows").at(0).at("aimShots") == 12);
    CHECK(summary.at("rows").at(0).at("aimGap").get<double>() == doctest::Approx(3.1));
    CHECK_FALSE(summary.at("rows").at(1).contains("aimShots"));  // none measured: no stat
}

TEST_CASE("battle: the shots' luck goes into the roster whole, or not at all") {
    RosterEntry entry;
    entry.preset = "Surprise";
    entry.name = "Ana";
    RosterHead head;
    CHECK(roster_text({entry}, head).find("#luck") == std::string::npos);
    head.luck = std::string(64, 'a');
    CHECK(roster_text({entry}, head).find("#luck " + head.luck + "\n") != std::string::npos);
    for (const std::string& wrong : {std::string(63, 'a'), std::string(65, 'a'), std::string(63, 'a') + "\n", std::string(63, 'a') + " "}) {
        head.luck = wrong;
        CHECK_THROWS_AS(roster_text({entry}, head), PromodError);
    }
}

TEST_CASE("battle: a malformed result is refused or does not match the roster") {
    const std::string ana = "ship\tAna\t0\t0\tPandora\talive\t300\t10\t1\t200\t220\t1\t1\t1\t1\t1\t1\t1\t1.5\t1,0,2\n";
    const std::string bo = "ship\tBo\t0\t1\tPandora\tsunk\t10\t300\t0\t0\t220\t0\t0\t0\t0\t0\t0\t0\t0\t0,0,0\n";
    // A second battle line voids the file.
    CHECK_FALSE(parse_result("battle\t1\t0\t612.5\n" + ana + bo + "battle\t1\t1\t1\n"));
    const auto result = parse_result("battle\t1\t0\t612.5\n" + ana + bo);
    REQUIRE(result);
    const auto entry = [](int team, const std::string& name) {
        RosterEntry e;
        e.team = team;
        e.preset = "Pandora";
        e.name = name;
        return e;
    };
    CHECK(result_matches_roster(*result, {entry(0, "Ana"), entry(1, "Bo")}));
    CHECK_FALSE(result_matches_roster(*result, {entry(0, "Ana"), entry(1, "Cy")}));  // another captain
    CHECK_FALSE(result_matches_roster(*result, {entry(0, "Ana"), entry(0, "Bo")}));  // another team
    CHECK_FALSE(result_matches_roster(*result, {entry(0, "Ana")}));                  // an extra ship line
    const auto extra = parse_result("battle\t1\t0\t612.5\n" + ana + bo + ana);
    REQUIRE(extra);
    CHECK_FALSE(result_matches_roster(*extra, {entry(0, "Ana"), entry(1, "Bo")}));
    // The roster writer refuses wildcard names (the battle server's "*").
    CHECK_THROWS_AS(entry(0, "*").validate(), PromodError);
    CHECK_THROWS_AS(entry(0, "a?b").validate(), PromodError);
    entry(0, "Ana").validate();
}

TEST_CASE("battle: casefold") {
    CHECK(casefold("ÁLVARO Straße") == "álvaro strasse");
    CHECK(casefold("ΣΟΦΙΑ") == "σοφια");
    CHECK(casefold(std::string("\xff\xc3")) == std::string("\xff\xc3"));
}
