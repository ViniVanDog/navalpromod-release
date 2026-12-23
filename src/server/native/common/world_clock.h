// The battle's time of day.
//
// Every scene's DayCycleAndWeather serializes TimeScale = 72, so
// WorldTime.Time is in base seconds and a full 24-hour game day is 1,200 real
// seconds. A battle sends it as EnvironmentContent.ChakaTime, read from the
// host clock like the wind schedule, so a restart does not reset the day.

#pragma once

#include <chrono>
#include <cmath>

namespace naval::world_clock {

constexpr double kDayRealSeconds = 1200.0;

inline double unix_seconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// WorldTime.Time for a moment given as Unix seconds.
inline double world_time(double unix_time) {
    return std::fmod(unix_time, kDayRealSeconds);
}

inline double world_time_now() { return world_time(unix_seconds()); }

}  // namespace naval::world_clock
