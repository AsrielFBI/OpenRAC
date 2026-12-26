// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads the game's table of sounds (sound_slots.h).

#include "game/common/sound_slots.h"

#include <algorithm>
#include <cmath>

#include "game/common/guest_read.h"

namespace openrac::host {
namespace {

// Where every game's slot keeps the two.
constexpr std::uint32_t kHandle = 0x00;
constexpr std::uint32_t kPosition = 0x20;
// The handle of a sound the library was asked for and has not answered.
constexpr std::uint32_t kPending = 0xFFFF'FFFF;

// The bit of a slot's flags by which it comes from the middle, and the one by which it is as loud at any distance.
constexpr std::uint8_t kFromMiddle = 0x01;
constexpr std::uint8_t kFullVolume = 0x10;
// Where every game's definition of a sound keeps its flags, one of which has it heard through walls, and its number.
constexpr std::uint32_t kDefinitionFlags = 0x19;
constexpr std::uint8_t kThroughWalls = 0x02;
constexpr std::uint32_t kDefinitionNumber = 0x1A;
// A slot's state while the library is asked to start it.
constexpr std::uint8_t kStarting = 1;

// Reads the sound of the slot at `slot`, whatever its handle. Returns nothing for one without a place.
std::optional<HeardSound> read_slot(
    std::span<const std::uint8_t> ram,
    const SoundSlots& slots,
    const GameState& state,
    std::uint32_t slot
) {
    const auto flags = read_guest<std::uint8_t>(ram, slot + slots.flags);

    // Heard from the middle.
    if ((flags & kFromMiddle) != 0) {
        return std::nullopt;
    }

    const renderer::Vec3 position{
        read_guest<float>(ram, slot + kPosition),
        read_guest<float>(ram, slot + kPosition + 4),
        read_guest<float>(ram, slot + kPosition + 8),
    };
    const renderer::Vec3 way{
        position[0] - state.camera_position[0],
        position[1] - state.camera_position[1],
        position[2] - state.camera_position[2],
    };
    const float length = std::sqrt(renderer::dot(way, way));

    // The largest level is a few thousand units wide.
    if (!(length < 100'000.0f)) {
        return std::nullopt;
    }

    const auto definition = read_guest<std::uint32_t>(ram, slot + slots.definition);
    const auto kind = read_guest<std::uint8_t>(ram, definition + kDefinitionFlags);

    return HeardSound{
        .handle = read_guest<std::uint32_t>(ram, slot + kHandle),
        .position = position,
        .direction =
            {-renderer::dot(way, state.left),
             renderer::dot(way, state.up),
             renderer::dot(way, state.forward)},
        .through_walls = (flags & kFullVolume) != 0 || (kind & kThroughWalls) != 0,
    };
}

}  // namespace

void read_heard_sounds(
    std::span<const std::uint8_t> ram,
    const SoundSlots& slots,
    const GameState& state,
    std::vector<HeardSound>& sounds
) {
    sounds.clear();

    // Slot by slot; none for a game whose table is not known.
    for (std::uint32_t n = 0; n < slots.count; ++n) {
        const std::uint32_t slot = slots.address + n * slots.stride;
        const auto handle = read_guest<std::uint32_t>(ram, slot + kHandle);

        // Free, or not started yet.
        if (handle == 0 || handle == kPending) {
            continue;
        }

        if (const std::optional<HeardSound> sound = read_slot(ram, slots, state, slot)) {
            sounds.push_back(*sound);
        }
    }
}

std::optional<HeardSound> find_starting_sound(
    std::span<const std::uint8_t> ram,
    const SoundSlots& slots,
    const GameState& state,
    std::int32_t number,
    std::vector<std::uint32_t>& taken
) {
    // The game asks for them slot by slot.
    for (std::uint32_t n = 0; n < slots.count; ++n) {
        const std::uint32_t slot = slots.address + n * slots.stride;
        const auto definition = read_guest<std::uint32_t>(ram, slot + slots.definition);

        // Another's, or asked for before.
        if (read_guest<std::uint8_t>(ram, slot + slots.state) != kStarting
            || read_guest<std::uint32_t>(ram, slot + kHandle) != kPending || definition == 0
            || read_guest<std::int16_t>(ram, definition + kDefinitionNumber) != number
            || std::ranges::find(taken, slot) != taken.end()) {
            continue;
        }

        taken.push_back(slot);

        std::optional<HeardSound> sound = read_slot(ram, slots, state, slot);

        // The library gives it a handle only now.
        if (sound) {
            sound->handle = 0;
        }

        return sound;
    }

    return std::nullopt;
}

}  // namespace openrac::host
