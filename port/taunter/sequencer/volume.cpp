// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The arithmetic volume.h promises. The names of the numbers are the library's scales: 127 is a full
// volume of a sound or a tone, 0x7FFE of a side.

#include "taunter/sequencer/volume.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace openrac::taunter {
namespace {

// The largest value of the pan curve.
constexpr int kCurveTop = 0x3FFF;

// Returns the two sides' share, 0 to kCurveTop, at `angle` from 0, all of the first, to 180, all of
// the second. The library has a table of these; they are worked out here. Without `squares_pan` each is the
// root of that, for gain_of() to square.
std::array<int, 2> curve(int angle, bool squares_pan) noexcept {
    const double radians = angle * 0.5 * std::numbers::pi / 180.0;
    const double first = std::max(std::cos(radians), 0.0);
    const double second = std::max(std::sin(radians), 0.0);

    return {
        static_cast<int>(kCurveTop * (squares_pan ? first : std::sqrt(first))),
        static_cast<int>(kCurveTop * (squares_pan ? second : std::sqrt(second))),
    };
}

// Returns one side's gain in a group at `group`.
float gain_of(std::int16_t side, std::int32_t group) noexcept {
    const std::int32_t volume = std::min<std::int32_t>(side, 0x7FFE) * group / kFullVolume;
    // Squared, with its sign kept.
    const std::int32_t squared = volume * volume / 0x7FFE * (volume < 0 ? -1 : 1);

    return static_cast<float>(static_cast<std::int16_t>(squared)) / 32768.0f;
}

}  // namespace

int wrap_degrees(int pan) noexcept {
    pan %= 360;

    return pan < 0 ? pan + 360 : pan;
}

int narrowed(int pan, std::int32_t volume) noexcept {
    // The library's own numbers, in all three games.
    constexpr std::int32_t kPoint = 170;
    constexpr std::int32_t kWide = 854;

    // All or nothing.
    if (volume >= kWide) {
        return pan;
    }

    if (volume <= kPoint) {
        return 0;
    }

    const std::int32_t share = volume - kPoint;

    // Towards straight ahead, on the side it is on.
    return pan <= 180 ? pan * share / (kWide - kPoint)
                      : 360 - (360 - pan) * share / (kWide - kPoint);
}

std::array<std::int16_t, 2> sides_of(
    const Place& sound, const Place& tone, bool squares_pan
) noexcept {
    // Both volumes of 127 are 0x7FFE, which is 258 * 127; less is cut off to a whole number.
    const int volume = 258 * sound.volume * tone.volume / 127;

    // Silence has no place.
    if (volume == 0) {
        return {0, 0};
    }

    // The curve begins a quarter turn to the left of straight ahead, and comes back behind.
    const int from_left = wrap_degrees(sound.pan + tone.pan + 90);
    const bool behind = from_left >= 180;
    const std::array<int, 2> share = curve(behind ? from_left - 180 : from_left, squares_pan);
    const auto first = static_cast<std::int16_t>(share[0] * volume / kCurveTop);
    const auto second = static_cast<std::int16_t>(share[1] * volume / kCurveTop);

    return behind ? std::array{second, first} : std::array{first, second};
}

std::array<float, 2> gains_of(
    const std::array<std::int16_t, 2>& sides, std::int32_t group
) noexcept {
    return {gain_of(sides[0], group), gain_of(sides[1], group)};
}

}  // namespace openrac::taunter
