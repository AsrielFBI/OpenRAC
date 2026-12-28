// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Effect strips between two of the game's pictures (picture_motion.h).

#include "game/common/frontend/picture_motion.h"

#include <cstddef>

namespace openrac::frontend {

void move_vertices(
    std::span<renderer::EffectVertex> vertices, std::span<const renderer::Vec3> before, float t
) {
    // Each vertex moves by the display's fraction, as the camera does.
    for (std::size_t n = 0; n < vertices.size() && n < before.size(); ++n) {
        renderer::EffectVertex& v = vertices[n];

        v.x = before[n][0] + (v.x - before[n][0]) * t;
        v.y = before[n][1] + (v.y - before[n][1]) * t;
        v.z = before[n][2] + (v.z - before[n][2]) * t;
    }
}

}  // namespace openrac::frontend
