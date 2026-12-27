// How a captain's guns turn, settle and range, as the game's own aiming does it,
// so that a shot leaves from where the guns are. Header-only and free of game
// data, as battle_guard.h is; local_battle.cpp uses it (take_aim_report,
// enforce_aim).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <sstream>
#include <string>
#include <vector>

namespace naval::guard {

// Where a captain's guns point, side by side (Naval's SIDE: front 0, right 1,
// left 2, back 3, mortars 4), as the server has it: across, in degrees from
// straight out, and up, above the horizon. The client turns the guns itself
// (FireZone.UpdateZone) and tells with every helm message the side it is
// turning, where those guns have got to and where the captain looks. The
// server follows: toward the look, as fast as those guns turn. A shot leaves
// from where the report just before it, on the same ordered channel, put them.
//
// An honest captain's shots are never moved, whatever the line does to the
// reports (tests/guard_tests.cpp); the constants below are what that takes.
class CaptainGuns {
public:
    static constexpr std::size_t kSides = 5;
    static constexpr std::size_t kMortars = 4;  // turn all the way round
    static constexpr float kSlack = 1.01f;
    static constexpr float kSpare = 0.5f;
    static constexpr float kLongestGap = 1.5f;
    static constexpr float kStaleSeconds = 5.0f;
    static constexpr float kLag = 0.3f;
    static constexpr float kFrame = 0.35f;     // Unity's longest step, 1/3 s
    static constexpr float kFrozen = 3.0f;     // seconds
    static constexpr float kBehind = 1.5f;     // seconds
    static constexpr float kOldShot = 1.5f;    // seconds
    static constexpr std::size_t kPast = 512;  // reports kept

    struct Aim {
        float across = 0.0f;
        float up = 0.0f;
    };
    struct Report {
        std::size_t side = 0;
        Aim guns;            // where they have got to
        Aim look;            // where the captain looks, as an aim
        bool turning = false;  // the guns follow the look; else it is not an aim
        bool keys = false;     // the full broadside keys, this side
        bool shot = false;     // sent just before a shot from this side
        float sent = 0.0f;     // the client's own seconds
    };

    Aim guns(std::size_t side) const { return sides_[side].guns; }
    // The height last looked for, whatever the side: where the game's keys next put one.
    float last_height() const { return height_; }
    // A side starts at 0 and 0, mortars straight up.
    CaptainGuns() { sides_[kMortars].guns.up = sides_[kMortars].look.up = 90.0f; }

    // `speed`: degrees per second (0: unknown, not limited). `now`: the
    // server's seconds. Helm messages are unreliable: one overtaken by a later
    // one is dropped.
    void report(const Report& r, Aim speed, float now) {
        for (const float value : {r.guns.across, r.guns.up, r.look.across, r.look.up, r.sent}) {
            if (!std::isfinite(value)) return;
        }
        if (r.side >= kSides) return;
        const bool late = clocked_ && r.sent <= sent_ && r.sent > sent_ - kStaleSeconds;
        if (late && !r.shot && !r.keys) return;
        // The time the guns had to turn.
        const float slow = late ? 0.0f : behind(r.sent, now);
        const float passed = late || !clocked_ ? 0.0f : std::max(0.0f, r.sent - sent_) + slow;
        if (!late) sent_ = r.sent;
        clocked_ = true;
        refill(now);
        Side& side = sides_[r.side];
        const bool round = r.side == kMortars;
        if (r.keys) {
            // Guns already there cost nothing; what they do to the height is
            // where this side was last aimed.
            float free = kFree;
            side.guns = {0.0f, moved(side.guns.up, r.guns.up, side.look.up, side.look.up, 0.0f, free, false)};
            side.look = {0.0f, r.look.up};
            side.before = side.look;
            if (r.shot) pledge(r.side, side.guns, true);
            // Reports sent after the keys may have come first: once more, from here.
            if (late) again(r, side, speed);
            keep(r, side);
            return;
        }
        if (late) {
            const Past* from = r.sent < sent_ - kOldShot ? nullptr : when(r.side, r.sent);
            pledge(r.side, from == nullptr ? side.guns : after(from->side, late_turn(r.sent - from->told.sent, last_ - from->got + kLag), r, speed).guns);
            return;
        }
        const bool followed = r.turning && side.turning && last_side_ == r.side;
        last_side_ = r.side;
        side.turning = r.turning;
        side.before = side.look;
        if (r.turning) {
            side.look = r.look;
            height_ = r.look.up;
        }
        const Aim from = side.guns;
        side.guns.across = moved(side.guns.across, r.guns.across, side.look.across, side.before.across, speed.across, across_, round);
        side.guns.up = moved(side.guns.up, r.guns.up, side.look.up, side.before.up, speed.up, up_, false);
        if (followed) {
            const float turned = turning_time(passed);
            side.guns.across = kept_up(from.across, side.guns.across, side.look.across, side.before.across, speed.across, turned, side.lag.across, across_, round);
            side.guns.up = kept_up(from.up, side.guns.up, side.look.up, side.before.up, speed.up, turned, side.lag.up, up_, false);
        } else {
            side.lag = {};
        }
        keep(r, side);
        if (r.shot) pledge(r.side, side.guns);
    }

    // Where a shot from `side` leaves: as the report sent before it said.
    Aim shot(std::size_t side, float now) {
        if (side >= kSides) return {};
        const bool told = pledged_ == side && now <= pledged_at_ + kOldShot;
        by_keys_ = told && pledged_keys_;
        pledged_ = kSides;
        return told ? pledge_ : sides_[side].guns;
    }

    // Whether the shot just asked about was the broadside keys'.
    bool by_keys() const { return by_keys_; }

private:
    static constexpr float kFree = 1e6f;
    static constexpr float kStep = 0.05f;  // seconds: a frame between two reports
    struct Side {
        Aim guns;
        Aim look;    // the last look these guns followed
        Aim before;  // and the one in the report before
        Aim lag;     // seconds of turning they are behind
        bool turning = false;
    };
    struct Past {
        Past() { told.side = kSides; }  // none yet
        Report told;
        Side side;  // what the server made of it
        float got = 0.0f;  // when, by our clock
    };

    static float wrapped(float degrees) { return std::remainder(degrees, 360.0f); }

    // As near `claimed` as the way to a look and `budget` seconds allow.
    static float moved(float at, float claimed, float look, float before, float speed, float& budget, bool round) {
        const auto way = [&](float to) { return round ? wrapped(to - at) : to - at; };
        const float a = way(look), b = way(before), wanted = way(claimed);
        float step = std::clamp(wanted, std::min({0.0f, a, b}), std::max({0.0f, a, b}));
        if (speed > 0.0f) {
            const float needed = std::fabs(step) / speed;
            if (needed > budget) step = std::copysign(budget * speed, step);
            budget = std::max(0.0f, budget - needed);
        }
        if (step == wanted) return round ? wrapped(claimed) : claimed;
        return round ? wrapped(at + step) : at + step;
    }

    // Seconds the client's clock has fallen behind ours, each counted once.
    float behind(float sent, float now) {
        const float ahead = sent - now;
        if (clocked_ && sent <= sent_ - kStaleSeconds) {  // a new client's
            past_.fill({});
            lead_ = ahead;
            return std::max(0.0f, now - last_);
        }
        if (!clocked_ || ahead > lead_) lead_ = ahead;
        else lead_ -= 0.001f * std::max(0.0f, now - last_);
        const float missing = std::max(0.0f, lead_ - ahead - kBehind);
        lead_ -= missing;
        return missing;
    }

    // How long the game turned the guns since the last report.
    float turning_time(float passed) {
        frozen_ = std::min(kFrozen, frozen_ + 0.01f * passed);
        const float over = std::clamp(passed - kFrame, 0.0f, frozen_);
        frozen_ -= over;
        return passed - over;
    }

    // `at`, or further on toward the look when the guns, after `seconds` of
    // turning from `from`, are more than kLag behind.
    static float kept_up(float from, float at, float look, float before, float speed, float seconds, float& lag, float& budget, bool round) {
        const auto way = [&](float to) { return round ? wrapped(to - from) : to - from; };
        const float a = way(look), b = way(before);
        const float due = a * b <= 0.0f ? 0.0f : std::copysign(std::min({std::fabs(a), std::fabs(b), speed * seconds}), a);
        if (speed <= 0.0f || due == 0.0f) {
            lag = 0.0f;
            return at;
        }
        const float gone = round ? wrapped(at - from) : at - from;
        lag = std::max(0.0f, lag + (due - gone) * std::copysign(1.0f, due) / speed);
        if (lag <= kLag) return at;
        const float more = std::min(lag - kLag, budget);
        budget -= more;
        lag -= more;
        const float further = at + std::copysign(more * speed, due);
        return round ? wrapped(further) : further;
    }

    void refill(float now) {
        const float passed = started_ ? std::max(0.0f, now - last_) : 0.0f;
        last_ = started_ ? std::max(last_, now) : now;
        started_ = true;
        room_ = std::max(room_ - passed, kSpare + std::min(passed, kLongestGap));
        across_ = std::min(across_ + passed * kSlack, room_);
        up_ = std::min(up_ + passed * kSlack, room_);
    }

    void pledge(std::size_t side, Aim aim, bool keys = false) {
        pledged_keys_ = keys;
        pledged_ = side;
        pledge_ = aim;
        pledged_at_ = last_;
    }
    void keep(const Report& told, const Side& side) {
        Past& past = past_[next_++ % kPast];
        past.told = told;
        past.side = side;
        past.got = last_;
    }
    // Seconds of turning for a report that came late.
    static float late_turn(float passed, float most) {
        return std::clamp(std::max(0.0f, passed) * kSlack, 0.0f, std::max(0.0f, most)) + kStep;
    }
    // The side one report on, after so many seconds of turning.
    static Side after(const Side& from, float seconds, const Report& r, Aim speed) {
        float across = seconds;
        float up = seconds;
        return after(from, r, speed, across, up);
    }
    // The same with this much time to turn and to raise, less what it took.
    static Side after(const Side& from, const Report& r, Aim speed, float& across, float& up) {
        Side to = from;
        to.before = from.look;
        if (r.turning) to.look = r.look;
        to.guns.across = moved(from.guns.across, r.guns.across, to.look.across, to.before.across, speed.across, across, r.side == kMortars);
        to.guns.up = moved(from.guns.up, r.guns.up, to.look.up, to.before.up, speed.up, up, false);
        return to;
    }
    // Late keys: the side's reports sent after them, taken again in their order.
    void again(const Report& keys, Side& side, Aim speed) {
        std::array<std::size_t, kPast> later;
        std::size_t count = 0;
        for (std::size_t index = 0; index < kPast; ++index) {
            if (past_[index].told.side == keys.side && past_[index].told.sent > keys.sent && !past_[index].told.keys) later[count++] = index;
        }
        std::sort(later.begin(), later.begin() + static_cast<std::ptrdiff_t>(count),
                  [&](std::size_t a, std::size_t b) { return past_[a].told.sent < past_[b].told.sent; });
        float sent = keys.sent, across = kStep, up = kStep, ours = kSpare;
        float got = count == 0 ? 0.0f : past_[later[0]].got;
        for (std::size_t n = 0; n < count; ++n) {
            Past& past = past_[later[n]];
            const float real = std::max(0.0f, past.got - got);
            got = std::max(got, past.got);
            ours += real;
            const float step = std::min(std::max(0.0f, past.told.sent - sent), ours);
            ours -= step;
            across += step * kSlack;
            up += step * kSlack;
            past.side = side = after(side, past.told, speed, across, up);
            sent = past.told.sent;
        }
    }
    // The last report of that side sent no later than `sent`.
    const Past* when(std::size_t of, float sent) const {
        const Past* found = nullptr;
        for (const Past& past : past_) {
            if (past.told.side == of && past.told.sent <= sent && (found == nullptr || past.told.sent >= found->told.sent)) found = &past;
        }
        return found;
    }

    std::array<Side, kSides> sides_{};
    std::array<Past, kPast> past_{};
    std::size_t next_ = 0;
    std::size_t pledged_ = kSides;  // the side the last shot report was for
    Aim pledge_;
    float pledged_at_ = 0.0f;
    bool pledged_keys_ = false, by_keys_ = false;
    float lead_ = 0.0f;  // the client's clock less ours, at the quickest
    float across_ = kSpare;  // seconds of turning, and of raising
    float up_ = kSpare;
    float room_ = kSpare;    // the most either may hold now
    float last_ = 0.0f;
    float sent_ = 0.0f;      // the client's own clock, any number, once clocked_
    bool clocked_ = false;
    float height_ = 0.0f;
    float frozen_ = kFrozen;
    std::size_t last_side_ = kSides;
    bool started_ = false;
};

// Each aimed shot's miss from the perfect one, along and across the line of
// fire, in shares of the range. too_perfect: laid as no hand lays them, for the
// host to look into; no proof.
struct AimMiss {
    float along = 0.0f;
    float across = 0.0f;
};
inline constexpr std::size_t kPerfectShots = 12;
inline constexpr float kPerfect = 0.004f;

inline bool too_perfect(const std::vector<AimMiss>& misses) {
    if (misses.size() < kPerfectShots) return false;
    const auto middle = [&](const auto& value) {
        std::vector<float> all;
        for (const AimMiss& miss : misses) all.push_back(value(miss));
        std::nth_element(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(all.size() / 2), all.end());
        return all[all.size() / 2];
    };
    const auto within = [&](float along, float across) {
        return middle([&](const AimMiss& miss) { return std::hypot(miss.along - along, miss.across - across); }) <= kPerfect;
    };
    return within(0.0f, 0.0f) || within(middle([](const AimMiss& miss) { return miss.along; }),
                                        middle([](const AimMiss& miss) { return miss.across; }));
}

// For the log: each part's middle miss, and how far the middle shot is from that.
inline std::string describe(const std::vector<AimMiss>& misses) {
    if (misses.empty()) return {};
    std::ostringstream text;
    text << ", " << misses.size() << " aimed:";
    for (const bool across : {false, true}) {
        std::vector<float> all;
        for (const AimMiss& miss : misses) all.push_back((across ? miss.across : miss.along) * 100.0f);
        const auto middle = [&] {
            std::nth_element(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(all.size() / 2), all.end());
            return all[all.size() / 2];
        };
        const float off = middle();
        for (float& value : all) value = std::fabs(value - off);
        text << (across ? ", across " : " along ") << off << "% +-" << middle();
    }
    return text.str();
}

// How far a captain's broadsides are from settled (FireZone's dispersion
// modifier), kept from where the server has the guns: turning them and firing
// unsettles them, `settle` a second brings them back. least(): the smallest an
// honest client can have.
class GunSpread {
public:
    static constexpr float kMost = 3.0f;  // GLOBAL_MAX_DISPERSION_MODIFIER
    static constexpr float kSpare = 0.5f;
    static constexpr float kHeight = 0.3f;
    struct Rate {
        float settle = 0.0f;      // CANNON_DISPERSION_REDUCTION_SPEED
        float per_degree = 0.0f;  // what one degree adds, settle already in it
    };

    // The guns of `side` are there now. `jump`: the broadside keys, which
    // unsettle nothing.
    void at(std::size_t side, CaptainGuns::Aim aim, Rate rate, float now, bool jump) {
        if (side >= sides_.size()) return;
        Side& s = sides_[side];
        if (s.known && !jump) {
            const float across = side == CaptainGuns::kMortars ? std::remainder(aim.across - s.aim.across, 360.0f) : aim.across - s.aim.across;
            s.spread = std::min(kMost, s.spread + (std::fabs(across) + kHeight * std::fabs(aim.up - s.aim.up)) * rate.per_degree);
        }
        settle(s, rate, now);
        s.aim = aim;
        s.known = true;
    }
    float least(std::size_t side, Rate rate, float now) {
        if (side >= sides_.size()) return 1.0f;
        settle(sides_[side], rate, now);
        return std::max(1.0f, sides_[side].spread - kSpare * rate.settle);
    }
    void fired(std::size_t side) {
        if (side < sides_.size()) sides_[side].spread = kMost;
    }

private:
    struct Side {
        CaptainGuns::Aim aim;
        float spread = 1.0f;
        float time = 0.0f;
        bool known = false;
    };
    static void settle(Side& s, Rate rate, float now) {
        s.spread = std::max(1.0f, s.spread - rate.settle * std::max(0.0f, now - s.time));
        s.time = std::max(s.time, now);
    }
    std::array<Side, CaptainGuns::kSides> sides_{};
};

// The zone distance the game draws and fires at for guns held at `up` degrees
// (BallisticEx.GetExTrajectoryDistance): where the shot of a gun `altitude`
// metres above a flat sea comes down. 0 when it never does. The game aims
// with a gravity of 10; its shells fall with 9.81.
struct ZoneGuns {
    double fly_time = 0.0;  // seconds before gravity takes hold
    double boost = 1.0;     // the speed it starts at, times `speed`
    double gravity = -10.0;
    double altitude = 0.0;
    double speed = 0.0;
};
constexpr double kAimGravity = -10.0;

inline double zone_distance_at(const ZoneGuns& guns, double up) {
    constexpr double kTiny = 1e-6;
    if (std::fabs(guns.gravity) < kTiny || std::fabs(guns.speed) < kTiny || !std::isfinite(up)) return 0.0;
    const double carried = (guns.boost + 1.0) * 0.5 * guns.fly_time;
    const double angle = up * 3.14159265358979323846 / 180.0;
    const double forward = guns.speed * std::cos(angle);
    const double rise = guns.speed * std::sin(angle);
    if (std::fabs(forward) < kTiny) return 0.0;
    const double a = 1.0 / (forward * forward);
    const double b = 2.0 * std::tan(angle) / guns.gravity - 2.0 * carried / forward;
    const double c = 2.0 * guns.altitude / guns.gravity + carried * carried;
    const double inside = b * b - 4.0 * a * c;
    if (inside >= 0.0) {
        const double far = (-b + std::sqrt(inside)) / (2.0 * a);
        if (far > 0.0 && far / forward - carried >= 0.0) return far;
    }
    // Aimed so low that it is in the sea before gravity takes hold.
    if (rise < -kTiny && -rise * carried * 1.1 >= guns.altitude) return std::max(0.0, guns.altitude / std::tan(-angle));
    return 0.0;
}

// The height for a distance, below the horizon: GetExTrajectoryAngle as the
// aiming view uses it, never above 0.
inline double zone_height_for(const ZoneGuns& guns, double distance) {
    if (distance >= zone_distance_at(guns, 0.0)) return 0.0;
    double low = -89.0, high = 0.0;
    for (int step = 0; step < 40; ++step) {
        const double middle = (low + high) * 0.5;
        (zone_distance_at(guns, middle) < distance ? low : high) = middle;
    }
    return high;
}

}  // namespace naval::guard
