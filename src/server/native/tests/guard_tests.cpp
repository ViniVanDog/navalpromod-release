// Unit tests for battle_guard.h (the battle server's chat filter, text
// cleaning, name checks and rate limits) and captain_guns.h. No game data needed:
//   bash src/server/native/tests/run.sh
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "../battle_guard.h"
#include "../captain_guns.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <random>
#include <string>
#include <vector>

using namespace naval::guard;
using std::chrono::milliseconds;

TEST_CASE("contains_link flags links, spelled-out dots and look-alikes") {
    // Each of these was flagged by the former std::regex filter too.
    for (const char* text : {"https://x.y", "veja discord.gg/abc", "www.google", "site.com.br",
                             "discord[.]gg/x", "discord dot com", "meusite ponto xyz", "discord . gg / abc",
                             "192.168.0.1", "\xef\xbd\x84iscord\xef\xbc\x8egg", "disc\xe2\x80\x8bord.gg",
                             "youtube\xe3\x80\x82" "com", "bit.ly", "STEAM://run/1", "discord (dot) gg",
                             "discord {ponto} gg", "x dot com", "ts3server://a", "mailto:x", "a.b.c.org",
                             "\tsite\t.\tcom\t/\tx"}) {
        CAPTURE(text);
        CHECK(contains_link(text));
    }
}

TEST_CASE("contains_link leaves ordinary chat alone") {
    for (const char* text : {"estou no porto. com ele", "um ponto com certeza", "ok.vamos", "1.5 n\xc3\xb3s",
                             "pontos: 3/5", "Atacar em 5 min", "ponto de encontro", "/ship Constitution",
                             "a.b", "x . y", ""}) {
        CAPTURE(text);
        CHECK_FALSE(contains_link(text));
    }
}

TEST_CASE("contains_link is linear on long input") {
    // The filter must stay well under a millisecond per kilobyte.
    const std::string spaces(65000, ' ');
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE(contains_link(spaces));
    std::string pairs;
    while (pairs.size() < 65000) pairs += "a ";
    CHECK_FALSE(contains_link(pairs));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}

TEST_CASE("chat_display_text strips controls and markup brackets") {
    CHECK(chat_display_text("<b>hi</b>") == "\xC2\xAB" "b\xC2\xBB" "hi\xC2\xAB/b\xC2\xBB");
    CHECK(chat_display_text("  a \n\t b  ") == "a b");
    CHECK(chat_display_text("a\xE2\x80\xAE" "b\x01" "c\x7F") == "abc");  // RLO, SOH, DEL
    CHECK(chat_display_text("ol\xC3\xA1") == "ol\xC3\xA1");            // ordinary UTF-8 kept
}

TEST_CASE("field_text keeps one field on one line") {
    CHECK(field_text("x\nbattle\t1\t1") == "x battle 1 1");
    CHECK(field_text("a\r\nb") == "a  b");
    CHECK(field_text("Kayo Silva") == "Kayo Silva");
}

TEST_CASE("joined names") {
    CHECK(valid_joined_name("Kayo Silva"));
    CHECK(valid_joined_name(std::string(kMaxJoinedNameBytes, 'a')));
    CHECK_FALSE(valid_joined_name(std::string(kMaxJoinedNameBytes + 1, 'a')));
    CHECK_FALSE(valid_joined_name(""));
    CHECK_FALSE(valid_joined_name("*"));
    CHECK_FALSE(valid_joined_name("a\tb"));
    CHECK(names_equal("kayo silva", "Kayo Silva"));
    CHECK_FALSE(names_equal("Kayo", "Kayo Silva"));
    std::string name, token;
    split_join_token(std::string("Kayo\x1f") + "0123456789abcdef", name, token);
    CHECK(name == "Kayo");
    CHECK(token == "0123456789abcdef");
    split_join_token("Kayo", name, token);
    CHECK(name == "Kayo");
    CHECK(token.empty());
}

TEST_CASE("TokenBucket: burst, then the steady rate") {
    const auto t0 = Clock::now();
    TokenBucket chat(1.0, 5.0);
    int taken = 0;
    for (int i = 0; i < 10; ++i) taken += chat.take(t0);
    CHECK(taken == 5);
    CHECK_FALSE(chat.take(t0 + milliseconds(500)));
    CHECK(chat.take(t0 + milliseconds(1001)));
}

TEST_CASE("PeerBudget closes a peer that stays over its budget") {
    const auto t0 = Clock::now();
    PeerBudget budget(300, 600, 2000, milliseconds(5000));
    bool abusive = false;
    int admitted = 0;
    for (int i = 0; i < 600; ++i) admitted += budget.admit(1, t0, &abusive);
    CHECK(admitted == 600);
    for (int i = 0; i < 2000; ++i) budget.admit(1, t0, &abusive);
    CHECK_FALSE(abusive);
    budget.admit(1, t0, &abusive);
    CHECK(abusive);
    CHECK(budget.admit(2, t0, &abusive));  // another peer is unaffected
    budget.forget(1);
    CHECK(budget.tracked() == 1);
}

TEST_CASE("LogThrottle counts what it held back") {
    const auto t0 = Clock::now();
    LogThrottle log(5, milliseconds(10000));
    std::uint64_t held = 0;
    int shown = 0;
    for (int i = 0; i < 20; ++i) shown += log.allow(7, t0, &held);
    CHECK(shown == 5);
    CHECK(log.allow(7, t0 + milliseconds(10001), &held));
    CHECK(held == 15);
}

TEST_CASE("JoinDeadline expires only peers that never joined") {
    const auto t0 = Clock::now();
    JoinDeadline deadline(milliseconds(5000));
    deadline.connected(1, t0);
    deadline.connected(2, t0);
    deadline.joined(2);
    CHECK(deadline.expired(t0 + milliseconds(4000)).empty());
    const std::vector<std::uint64_t> late = deadline.expired(t0 + milliseconds(5001));
    REQUIRE(late.size() == 1);
    CHECK(late[0] == 1);
    CHECK(deadline.expired(t0 + milliseconds(9000)).empty());  // reported once
}

TEST_CASE("JoinDeadline times a join and the pings before it") {
    const auto t0 = Clock::now();
    JoinDeadline deadline(milliseconds(5000));
    deadline.connected(1, t0);
    deadline.connected(2, t0);
    deadline.pinged(1, t0 + milliseconds(1200));
    deadline.pinged(1, t0 + milliseconds(3200));
    deadline.pinged(7, t0 + milliseconds(3200));  // never connected: ignored
    JoinDeadline::Timing timing;
    REQUIRE(deadline.joined(1, t0 + milliseconds(4100), &timing));
    CHECK(timing.to_join == milliseconds(4100));
    CHECK(timing.pings == 2);
    CHECK(timing.to_first_ping == milliseconds(1200));
    REQUIRE(deadline.joined(2, t0 + milliseconds(300), &timing));
    CHECK(timing.pings == 0);
    CHECK(timing.to_first_ping == milliseconds(-1));
    CHECK_FALSE(deadline.joined(2, t0 + milliseconds(400), &timing));  // a second join
    deadline.pinged(1, t0 + milliseconds(5000));  // after the join: not tracked
    CHECK(deadline.expired(t0 + milliseconds(9000)).empty());
}

TEST_CASE("crew focus: one change per wait") {
    CHECK(crew_focus_wait(0.0f) == kCrewFocusWaitSeconds);     // no data: the stock wait
    CHECK(crew_focus_wait(-3.0f) == kCrewFocusWaitSeconds);
    CHECK(crew_focus_wait(500.0f) == kCrewFocusWaitSeconds);   // nonsense data
    CHECK(crew_focus_wait(6.0f) == 6.0f);
    CHECK(crew_focus_change_allowed(-1.0f, 0.0f, 10.0f));      // the first change
    CHECK_FALSE(crew_focus_change_allowed(5.0f, 14.9f, 10.0f));
    CHECK(crew_focus_change_allowed(5.0f, 15.0f, 10.0f));
}

TEST_CASE("single shots: the hull's cooldown over time, not per packet") {
    // A stock client at its fastest, for a minute, each shot 0 to 0.4 s late.
    float due = 0.0f;
    for (int shot = 0; shot < 60; ++shot) {
        const float now = 100.0f + 0.9f * static_cast<float>(shot) + 0.1f * static_cast<float>(shot % 5);
        CHECK(single_shot_allowed(due, now));
        due = after_single_shot(due, now, 1.0f);
    }
    // Three shots held up by a slow line and delivered at once.
    due = 0.0f;
    for (int shot = 0; shot < 3; ++shot) {
        CHECK(single_shot_allowed(due, 50.0f));
        due = after_single_shot(due, 50.0f, 1.0f);
    }
    // A client without the cooldown, ten tries a second for 20 s: no more
    // than the cooldown gives, and that early allowance once.
    due = 0.0f;
    int fired = 0;
    for (int attempt = 0; attempt < 200; ++attempt) {
        const float now = 10.0f + 0.1f * static_cast<float>(attempt);
        if (!single_shot_allowed(due, now)) continue;
        due = after_single_shot(due, now, 1.0f);
        ++fired;
    }
    CHECK(fired >= 20);
    CHECK(fired <= 26);
    CHECK(after_single_shot(0.0f, 5.0f, 0.0f) == 5.0f);  // a hull without a cooldown
}

// The stock client's aim (FireZone.UpdateZone, FireZoneManager): one side
// turns at a time, at the guns' speed, toward where the captain looks; a side
// left keeps its angle; the "full broadside" keys put a side to 0 and to the
// height it was last aimed at.
using Aim = CaptainGuns::Aim;
struct StockAim {
    Aim at[5] = {}, look[5] = {};  // each side's guns, and the look they last followed
    Aim target;
    bool aiming = true;            // the aiming view: outside it the guns stay
    std::size_t side = 1;
    float speed = 2.0f;
    StockAim() { at[4].up = look[4].up = 90.0f; }
    Aim rate() const { return side == CaptainGuns::kMortars ? Aim{speed * 4.0f, 1.25f} : Aim{speed, 10.0f}; }
    void frame(float seconds) {
        if (!aiming) return;
        look[side] = target;
        const bool round = side == CaptainGuns::kMortars;
        Aim& guns = at[side];
        const float way = round ? std::remainder(target.across - guns.across, 360.0f) : target.across - guns.across;
        guns.across += std::copysign(std::min(std::fabs(way), rate().across * seconds), way);
        if (round) guns.across = std::remainder(guns.across, 360.0f);
        const float rise = target.up - guns.up;
        guns.up += std::copysign(std::min(std::fabs(rise), rate().up * seconds), rise);
    }
    // GunAim's report: of the side being aimed, or of one the keys were pressed for.
    CaptainGuns::Report report(float sent, bool shot = false) const { return {side, at[side], target, aiming, false, shot, sent}; }
    CaptainGuns::Report keys(std::size_t of, float sent, bool shot) {
        at[of] = {0.0f, look[of].up};
        look[of] = {0.0f, target.up};
        return {of, at[of], {0.0f, target.up}, false, true, shot, sent};
    }
};

TEST_CASE("captain's guns: an honest captain's shots are never moved") {
    // 200 captains for ten minutes each, on 20 lines from good to bad: uneven
    // delays, reports lost, out of order or held up for up to 1.4 s and then
    // delivered together; a shot and the report before it are sent again until
    // they arrive. A line that loses 8 % or more may have a rare shot moved a
    // little when the captain turned back in what was lost.
    struct Sent { float at; bool fire; CaptainGuns::Report report; Aim speed; };
    int shots = 0, cut = 0, cut_on_bad_lines = 0, turned_far = 0;
    float worst = 0.0f;
    for (int captain = 0; captain < 200; ++captain) {
        std::mt19937 random(static_cast<unsigned>(captain) + 1);
        const auto draw = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
        StockAim aim;
        const int line = captain % 20, guns_of = (captain + captain / 20) % 3;
        aim.speed = guns_of == 0 ? 1.0f : guns_of == 1 ? 2.0f : 5.75f;
        const float jitter = 0.01f * static_cast<float>(line), lost = 0.01f * static_cast<float>(line);
        const float frame = 1.0f / (captain % 2 ? 144.0f : 25.0f);
        std::vector<Sent> sent;
        float look = 0.0f, fire = 3.0f, keys = 5.0f, stall = 20.0f, stalled_until = 0.0f, last_reliable = 0.0f;
        for (float now = 0.0f; now < 600.0f; now += frame) {
            if (now >= look) {
                look = now + draw(0.2f, 12.0f);
                const std::size_t was = aim.side;
                if (draw(0.0f, 1.0f) < 0.4f) aim.side = std::uniform_int_distribution<std::size_t>(0, 4)(random);
                aim.aiming = aim.side != was || draw(0.0f, 1.0f) < 0.8f;
                if (aim.aiming) {
                    aim.target = aim.side == CaptainGuns::kMortars ? Aim{draw(-180.0f, 180.0f), draw(45.0f, 80.0f)} : Aim{draw(-30.0f, 30.0f), draw(-3.0f, 8.0f)};
                }
            }
            if (now >= stall) {
                stall = now + draw(10.0f, 40.0f);
                stalled_until = now + draw(0.2f, 1.4f);
            }
            // What was held up comes out all at once, but in the order sent.
            const auto arrives = [&] {
                return now < stalled_until ? stalled_until + 0.05f + 0.001f * (now - stalled_until)
                                           : now + 0.05f + draw(0.0f, jitter);
            };
            // Reliable and in order: none overtakes another.
            const auto reliable = [&](const CaptainGuns::Report& report, Aim speed, bool shot) {
                last_reliable = std::max(last_reliable, arrives() + (draw(0.0f, 1.0f) < lost ? 0.15f : 0.0f));
                sent.push_back({last_reliable, false, report, speed});
                if (shot) sent.push_back({last_reliable, true, report, speed});
            };
            if (now >= keys) {  // the full broadside right, whatever side is being aimed; often nothing is loaded
                keys = now + draw(3.0f, 20.0f);
                const bool loaded = draw(0.0f, 1.0f) < 0.5f;
                reliable(aim.keys(1, now, loaded), {aim.speed, 10.0f}, loaded);
            }
            aim.frame(frame);
            if (now >= fire) {
                fire = now + draw(0.5f, 8.0f);
                reliable(aim.report(now + 0.3f * frame, true), aim.rate(), true);
            }
            if (draw(0.0f, 1.0f) >= lost) sent.push_back({arrives(), false, aim.report(now + 0.5f * frame), aim.rate()});
        }
        std::stable_sort(sent.begin(), sent.end(), [](const Sent& a, const Sent& b) { return a.at < b.at; });
        CaptainGuns guns;
        for (const Sent& message : sent) {
            if (!message.fire) {
                guns.report(message.report, message.speed, message.at);
                continue;
            }
            const Aim got = guns.shot(message.report.side, message.at);
            ++shots;
            turned_far += std::fabs(message.report.guns.across) > 10.0f;
            const float across = std::fabs(std::remainder(got.across - message.report.guns.across, 360.0f));
            const float gap = std::max(across, std::fabs(got.up - message.report.guns.up));
            (line < 8 ? cut : cut_on_bad_lines) += gap > 0.01f;
            if (line < 8) worst = std::max(worst, gap);
        }
    }
    INFO("shots ", shots, ", cut ", cut, " and ", cut_on_bad_lines, " on bad lines, on the others by at most ", worst, " degrees; ", turned_far, " far off the beam");
    CHECK(shots > 1000);
    CHECK(turned_far > 200);
    CHECK(cut * 1000 < shots);
    CHECK(cut_on_bad_lines * 100 < shots);
    CHECK(worst < 1.0f);
}

TEST_CASE("captain's guns: how settled they are") {
    // FireZone on the same turn, frame by frame: every frame settles, then turns.
    const naval::guard::GunSpread::Rate rate{0.3f, 0.6f};
    naval::guard::GunSpread spread;
    float real = 1.0f, now = 0.0f, across = 0.0f;
    for (; now < 4.0f; now += 0.05f) {
        spread.at(1, {across, 0.0f}, rate, now, false);
        real = std::min(3.0f, std::max(1.0f, real - 0.3f * 0.05f) + (now >= 1.0f && now < 3.0f ? 1.0f * 0.05f * 0.6f : 0.0f));
        if (now >= 1.0f && now < 3.0f) across += 0.05f;
        CHECK(spread.least(1, rate, now) <= real + 1e-4f);  // never more than an honest game has
    }
    CHECK(real > 1.2f);
    CHECK(spread.least(1, rate, now) > real - 0.25f);
    CHECK(spread.least(2, rate, now) == 1.0f);
    spread.at(1, {across, 5.0f}, rate, now, false);  // height unsettles too, 0.3 as much
    CHECK(spread.least(1, rate, now) > real + 0.6f);
    spread.fired(1);
    CHECK(spread.least(1, rate, now) == doctest::Approx(2.85f));
    CHECK(spread.least(1, rate, now + 7.0f) == 1.0f);
    spread.at(1, {0.0f, 0.0f}, rate, now + 7.0f, true);  // the keys jump
    CHECK(spread.least(1, rate, now + 7.0f) == 1.0f);
    CHECK(spread.least(9, rate, now) == 1.0f);
}

TEST_CASE("zone distance: the game's own arithmetic") {
    // From BallisticEx.GetExTrajectoryDistance itself, run on these figures.
    const ZoneGuns guns{0.5, 1.4, -10.0, 4.0, 300.0};
    CHECK(zone_distance_at(guns, 0.0) == doctest::Approx(300.0 * (0.6 + std::sqrt(0.8))).epsilon(1e-6));
    // As drawn in the running game: an Ocean's upper deck of 9-pounders, level and raised.
    const ZoneGuns ocean{0.45, 1.0 / 0.415, -12.0, 7.405457, 215.8};
    CHECK(zone_distance_at(ocean, 0.0) == doctest::Approx(405.301).epsilon(0.00001));
    CHECK(zone_distance_at(ocean, 2.0) == doctest::Approx(647.879).epsilon(0.0002));
    double last = 0.0;
    for (double up = -20.0; up <= 12.0; up += 0.01) {
        const double at = zone_distance_at(guns, up);
        CHECK(at >= last - 1e-6);
        last = at;
    }
    for (const double up : {-8.0, -3.0, -1.0, -0.2}) CHECK(zone_height_for(guns, zone_distance_at(guns, up)) == doctest::Approx(up).epsilon(0.001));
    CHECK(zone_height_for(guns, 5000.0) == 0.0);
    CHECK(zone_distance_at({}, 3.0) == 0.0);
    CHECK(zone_distance_at(guns, std::nan("")) == 0.0);
}

TEST_CASE("rescale_remaining: reloads follow the crew share") {
    // Fired at 0 with a 20 s reload at full gun crew; at 1 s the crew goes
    // elsewhere (share 1 -> 0.25): the 19 s left take four times as long.
    std::vector<float> until{20.0f, 0.5f};
    rescale_remaining(until, 1.0f, 4.0f);
    CHECK(until[0] == doctest::Approx(77.0f));
    CHECK(until[1] == doctest::Approx(0.5f));  // already loaded: unchanged
    // Back to gunnery at 11 s: 66 s left at the old share is 16.5 s now.
    rescale_remaining(until, 11.0f, 0.25f);
    CHECK(until[0] == doctest::Approx(27.5f));
}
