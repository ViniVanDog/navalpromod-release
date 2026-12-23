// Unit tests for battle_guard.h (the battle server's chat filter, text
// cleaning, name checks and rate limits). No game data needed:
//   bash src/server/native/tests/run.sh
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "../battle_guard.h"

#include <chrono>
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
