// The battle wind heading the listener sends (EnvironmentContent.Wind).
//
// The client lerps the raw degree number, so each update stays within 180°
// of the previous one: the heading keeps counting past 360 (or below 0)
// rather than wrapping. A new battle starts on the short heading.
#pragma once

#include <cstdint>

namespace naval::wind {

// degrees as -179..180.
inline std::int16_t signed_heading(int degrees) {
    degrees %= 360;
    if (degrees < 0) {
        degrees += 360;
    }
    if (degrees > 180) {
        degrees -= 360;
    }
    return static_cast<std::int16_t>(degrees);
}

// The heading after `current` that points at `degrees`, the short way round;
// back to the short heading where the count would leave an int16.
inline std::int16_t follow_heading(std::int16_t current, int degrees) {
    int base = current % 360;
    if (base < 0) {
        base += 360;
    }
    int delta = degrees - base;
    if (delta > 180) {
        delta -= 360;
    } else if (delta < -180) {
        delta += 360;
    }
    const long next = static_cast<long>(current) + delta;
    if (next > 32767 || next < -32768) {
        return signed_heading(degrees);
    }
    return static_cast<std::int16_t>(next);
}

}  // namespace naval::wind
