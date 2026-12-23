// Waiting on Valve without sleeping a whole second between looks.
// Header-only and free of Steamworks, so the lobby's tests can check it with
// a fake clock (lobby/tests/test_auth.cpp).
#pragma once

#include <chrono>
#include <type_traits>

namespace promod_steam {

constexpr std::chrono::milliseconds kPollStep{20};

// Calls pump() (SteamGameServer_RunCallbacks), then done(); returns true as
// soon as done() holds. Between looks it sleeps `step`, never past
// `total` after the first look; one last look is made at that deadline,
// so an answer that arrives in time is seen. clock() reads a steady clock,
// sleep(duration) waits.
template <class Clock, class Pump, class Done, class Sleep>
bool poll_until(Clock clock, Pump pump, Done done, Sleep sleep,
                typename std::invoke_result_t<Clock&>::duration total,
                typename std::invoke_result_t<Clock&>::duration step = kPollStep) {
    const auto deadline = clock() + total;
    for (;;) {
        pump();
        if (done()) return true;
        const auto now = clock();
        if (now >= deadline) return false;
        const auto left = deadline - now;
        sleep(left < step ? left : step);
    }
}

}  // namespace promod_steam
