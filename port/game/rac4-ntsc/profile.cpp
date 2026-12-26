// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Deadlocked (NTSC-U) for the window (game/common/profile.h): which sound library it came with. Nothing else of its
// memory is known to the host yet.

#include "game/common/profile.h"

#include <string_view>

namespace openrac::host {
namespace {

// The game.
class Rac4Profile final : public GameProfile {
public:
    [[nodiscard]] taunter::GameSound sound() const override {
        return {.library = taunter::LibraryVersion::Third};
    }
};

}  // namespace

const GameProfile& game_profile(std::string_view /*game*/) {
    static const Rac4Profile profile;

    return profile;
}

}  // namespace openrac::host
