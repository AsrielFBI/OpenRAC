// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "assets/geometry/rac5_silhouette.h"

#include <algorithm>
#include <cmath>

namespace openrac::assets::rac5 {
namespace {

constexpr int kSide = Silhouette::kSide;
constexpr f32 kScale = static_cast<f32>(kSide) / static_cast<f32>(Silhouette::kGameSide);

// The part of the picture that each copy adds to it, in 128ths (seen in game code: the colour
// 0xFF6F6F6F, halved).
constexpr int kCopied = 0x6F >> 1;
// The alpha of what is there, the game's 1.0.
constexpr int kOpaque = 0x80;

// Where the pixel across `x` and down `y` is in a plane.
constexpr std::size_t at(int x, int y) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(kSide)
           + static_cast<std::size_t>(x);
}

// Twice the area of the triangle a, b, (x, y), with its sign.
f32 side_of(const std::array<f32, 2>& a, const std::array<f32, 2>& b, f32 x, f32 y) {
    return (b[0] - a[0]) * (y - a[1]) - (x - a[0]) * (b[1] - a[1]);
}

// The pixels whose middles lie from `low` to `high`, first and last, in the picture.
std::array<int, 2> pixels_between(f32 low, f32 high) {
    constexpr f32 kMost = static_cast<f32>(kSide);

    return {
        static_cast<int>(std::ceil(std::clamp(low, 0.0f, kMost) - 0.5f)),
        std::min(static_cast<int>(std::floor(std::clamp(high, 0.0f, kMost) - 0.5f)), kSide - 1)
    };
}

}  // namespace

Silhouette::Silhouette(int bits) : m_cover(at(0, kSide)), m_mask(0xFF << (8 - bits) & 0xFF) {
    m_colour.fill(Plane(at(0, kSide)));
}

void Silhouette::clear() {
    // An empty one is clear already.
    if (!m_empty) {
        std::ranges::fill(m_cover, u8{0});

        for (Plane& part : m_colour) {
            std::ranges::fill(part, u8{0});
        }

        m_empty = true;
    }
}

void Silhouette::fill(const std::array<std::array<f32, 2>, 3>& corners, const Colour& colour) {
    std::array<std::array<f32, 2>, 3> c = corners;

    for (auto& corner : c) {
        // A corner that is no place on the picture: the triangle has none either.
        if (!std::isfinite(corner[0]) || !std::isfinite(corner[1])) {
            return;
        }

        corner = {corner[0] * kScale, corner[1] * kScale};
    }

    // Both ways round are drawn: from here on the inside is where the sides are positive.
    if (side_of(c[0], c[1], c[2][0], c[2][1]) < 0.0f) {
        std::swap(c[1], c[2]);
    }

    const auto [left, right] = std::minmax({c[0][0], c[1][0], c[2][0]});
    const auto [top, bottom] = std::minmax({c[0][1], c[1][1], c[2][1]});
    const std::array<int, 2> columns = pixels_between(left, right);
    const std::array<int, 2> rows = pixels_between(top, bottom);

    for (int row = rows[0]; row <= rows[1]; row++) {
        const f32 y = static_cast<f32>(row) + 0.5f;

        for (int column = columns[0]; column <= columns[1]; column++) {
            const f32 x = static_cast<f32>(column) + 0.5f;

            // The pixel's middle is inside all three sides, or on one.
            if (side_of(c[0], c[1], x, y) >= 0.0f && side_of(c[1], c[2], x, y) >= 0.0f
                && side_of(c[2], c[0], x, y) >= 0.0f) {
                m_cover[at(column, row)] = 1;
                m_empty = false;

                for (std::size_t part = 0; part < colour.size(); part++) {
                    m_colour[part][at(column, row)] = static_cast<u8>(colour[part] & m_mask);
                }
            }
        }
    }
}

void Silhouette::spread(int pixels) {
    const int reach = pixels * kSide / kGameSide;
    const std::array<std::array<int, 2>, 4> moves{
        {{-reach, 0}, {reach, 0}, {0, -reach}, {0, reach}}
    };

    for (Plane& part : m_colour) {
        // Each copy is of the picture that the one before it left.
        for (const auto& [across, down] : moves) {
            const Plane before = part;

            for (int y = std::max(0, down); y < std::min(kSide, kSide + down); y++) {
                for (int x = std::max(0, across); x < std::min(kSide, kSide + across); x++) {
                    const int added = before[at(x - across, y - down)] * kCopied / 128;
                    u8& value = part[at(x, y)];

                    value = static_cast<u8>(std::min(value + added, 0xFF) & m_mask);
                }
            }
        }
    }
}

std::vector<u8> Silhouette::rgba() const {
    // Three pixels by three, each as much as the others.
    constexpr int kWindow = 9;
    std::vector<u8> out(at(0, kSide) * 4);

    const auto sum_around = [](const Plane& plane, int x, int y) {
        int sum = 0;

        for (int row = y - 1; row <= y + 1; row++) {
            for (int column = x - 1; column <= x + 1; column++) {
                sum += plane[at(column, row)];
            }
        }

        return sum;
    };

    // Not the outermost pixels.
    for (int y = 1; y + 1 < kSide; y++) {
        for (int x = 1; x + 1 < kSide; x++) {
            u8* const to = &out[at(x, y) * 4];

            for (std::size_t part = 0; part < m_colour.size(); part++) {
                to[part] = static_cast<u8>(sum_around(m_colour[part], x, y) / kWindow);
            }

            to[3] = static_cast<u8>(sum_around(m_cover, x, y) * kOpaque / kWindow);
        }
    }

    return out;
}

}  // namespace openrac::assets::rac5
