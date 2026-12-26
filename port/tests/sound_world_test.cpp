// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Lines through a level's walls (game/common/level_walls.h) and what the effects on the sound are told of the world
// (game/common/sound_world.h), on a small room made up in the games' own layout.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "game/common/level_walls.h"
#include "game/common/sound_slots.h"
#include "game/common/sound_world.h"
#include "tests/check.h"

using namespace openrac;
using namespace openrac::host;
using renderer::Vec3;

namespace {

// Where the root's address is, and the tree.
constexpr std::uint32_t kRoot = 0x100;
constexpr std::uint32_t kTree = 0x1000;
// The word for the water.
constexpr std::uint32_t kWater = 0x200;

// Puts `value` at `at`.
template <typename T>
void put(std::vector<std::uint8_t>& ram, std::uint32_t at, T value) {
    std::memcpy(ram.data() + at, &value, sizeof value);
}

// A face of the made-up level: three corners, and a fourth for a quad.
struct Face {
    std::vector<Vec3> corners;
    std::uint8_t type = 0;
};

// Returns the three corners of the ones packed in the tree, from the middle of a cell.
std::uint32_t pack(const Vec3& corner, const std::array<int, 3>& cell) {
    const auto part = [&](std::size_t axis, float scale) {
        const float middle = (static_cast<float>(cell[axis]) + 0.5f) * 4.0f;

        return static_cast<std::uint32_t>(std::lround((corner[axis] - middle) * scale));
    };

    return (part(0, 16.0f) & 0x3FFu) | (part(1, 16.0f) & 0x3FFu) << 10 | part(2, 64.0f) << 20;
}

// Returns a memory with a tree of `faces`, each listed in every cell its corners span, as the games' tools do.
std::vector<std::uint8_t> level(std::span<const Face> faces) {
    std::map<std::array<int, 3>, std::vector<Face>> cells;  // By z, y and x.

    for (const Face& face : faces) {
        std::array<int, 3> low{};
        std::array<int, 3> high{};

        for (std::size_t axis = 0; axis < 3; ++axis) {
            const auto [least, most] =
                std::ranges::minmax(face.corners, {}, [axis](const Vec3& corner) {
                    return corner[axis];
                });

            low[axis] = static_cast<int>(least[axis] / 4.0f);
            high[axis] = static_cast<int>(most[axis] / 4.0f);
        }

        for (int z = low[2]; z <= high[2]; ++z) {
            for (int y = low[1]; y <= high[1]; ++y) {
                for (int x = low[0]; x <= high[0]; ++x) {
                    cells[{z, y, x}].push_back(face);
                }
            }
        }
    }

    // Every row and layer whole, 32 cells each way.
    constexpr std::uint32_t kSide = 32;
    std::vector<std::uint8_t> ram(0x200000);
    const std::uint32_t layers = kTree + 4 + kSide * 2;
    std::uint32_t leaf = kTree + 0x20000;

    put(ram, kRoot, kTree);
    put<std::uint16_t>(ram, kTree + 2, kSide);

    for (std::uint32_t z = 0; z < kSide; ++z) {
        const std::uint32_t layer = ((layers + 3) & ~3u) + z * (4 + kSide * 4);

        put(ram, kTree + 4 + z * 2, static_cast<std::uint16_t>((layer - kTree) / 4));
        put<std::uint16_t>(ram, layer + 2, kSide);

        for (std::uint32_t y = 0; y < kSide; ++y) {
            const std::uint32_t row = kTree + 0x4000 + (z * kSide + y) * (4 + kSide * 4);

            put(ram, layer + 4 + y * 4, row - kTree);
            put<std::uint16_t>(ram, row + 2, kSide);
        }
    }

    for (const auto& [place, here] : cells) {
        const std::array<int, 3> cell{place[2], place[1], place[0]};
        const std::uint32_t row =
            kTree + 0x4000
            + (static_cast<std::uint32_t>(place[0]) * kSide + static_cast<std::uint32_t>(place[1]))
                  * (4 + kSide * 4);
        std::vector<std::uint32_t> corners;
        std::vector<std::array<std::uint8_t, 4>> list;
        std::vector<std::uint8_t> fourths;

        // Quads first: their second halves are counted from the first face.
        std::vector<Face> sorted = here;
        std::ranges::stable_sort(sorted, {}, [](const Face& face) {
            return face.corners.size() == 4 ? 0 : 1;
        });

        for (const Face& face : sorted) {
            const auto first = static_cast<std::uint8_t>(corners.size());

            for (const Vec3& corner : face.corners) {
                corners.push_back(pack(corner, cell));
            }

            list.push_back(
                {first,
                 static_cast<std::uint8_t>(first + 1),
                 static_cast<std::uint8_t>(first + 2),
                 face.type}
            );

            if (face.corners.size() == 4) {
                fourths.push_back(static_cast<std::uint8_t>(first + 3));
            }
        }

        put(ram, row + 4 + static_cast<std::uint32_t>(place[2]) * 4, (leaf - kTree) << 8);
        put(ram, leaf, static_cast<std::uint16_t>(list.size()));
        put(ram, leaf + 2, static_cast<std::uint8_t>(corners.size()));
        put(ram, leaf + 3, static_cast<std::uint8_t>(fourths.size()));
        leaf += 4;

        for (const std::uint32_t corner : corners) {
            put(ram, leaf, corner);
            leaf += 4;
        }

        for (const auto& face : list) {
            put(ram, leaf, face);
            leaf += 4;
        }

        for (const std::uint8_t fourth : fourths) {
            put(ram, leaf++, fourth);
        }

        leaf = (leaf + 3) & ~3u;
    }

    return ram;
}

// Returns a box's six sides between `low` and `high`, of `type`.
std::vector<Face> box(const Vec3& low, const Vec3& high, std::uint8_t type = 0) {
    std::vector<Face> faces;

    for (std::size_t axis = 0; axis < 3; ++axis) {
        for (const float at : {low[axis], high[axis]}) {
            const std::size_t u = (axis + 1) % 3;
            const std::size_t v = (axis + 2) % 3;
            Face face{.corners = std::vector<Vec3>(4), .type = type};

            for (std::size_t c = 0; c < 4; ++c) {
                face.corners[c][axis] = at;
                face.corners[c][u] = c == 1 || c == 2 ? high[u] : low[u];
                face.corners[c][v] = c >= 2 ? high[v] : low[v];
            }

            faces.push_back(face);
        }
    }

    return faces;
}

// Lines in and out of a box, from either side, along the axes and across.
void lines() {
    // Its walls are not on the cells' own sides.
    const std::vector<std::uint8_t> ram = level(box({21.0f, 21.0f, 21.0f}, {41.0f, 41.0f, 35.0f}));
    const LevelWalls walls(ram, kRoot);
    const Vec3 middle{31.0f, 31.0f, 28.0f};
    const auto near = [](const std::optional<float>& t, float wanted) {
        return t && std::abs(*t - wanted) < 0.01f;
    };

    CHECK(walls.there());
    CHECK(near(walls.first(middle, {51.0f, 31.0f, 28.0f}), 0.5f));
    CHECK(near(walls.first({51.0f, 31.0f, 28.0f}, middle), 0.5f));
    CHECK(near(walls.first(middle, {31.0f, 11.0f, 28.0f}), 0.5f));
    CHECK(near(walls.first(middle, {31.0f, 31.0f, 42.0f}), 0.5f));
    CHECK(near(walls.first(middle, {51.0f, 51.0f, 28.0f}), 0.5f));
    CHECK(!walls.first(middle, {39.0f, 38.0f, 33.0f}));
    CHECK(!walls.first({10.0f, 10.0f, 10.0f}, {10.0f, 60.0f, 60.0f}));
    // Out of the tree, and to what is no place.
    CHECK(!walls.first({-50.0f, -50.0f, -50.0f}, {-10.0f, -9.0f, -8.0f}));
    CHECK(near(walls.first({31.0f, 31.0f, -20.0f}, {31.0f, 31.0f, 62.0f}), 0.5f));
    CHECK(!walls.first(middle, {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}));

    // The open sort lets it through; without a tree there is nothing.
    const std::vector<std::uint8_t> open =
        level(box({21.0f, 21.0f, 21.0f}, {41.0f, 41.0f, 35.0f}, 0x80));

    CHECK(!LevelWalls(open, kRoot).first(middle, {51.0f, 31.0f, 28.0f}));
    CHECK(!LevelWalls(ram, 0).there() && !LevelWalls({}, kRoot).there());
}

// What the effects are told: walls before a sound, no more lines than there may be, the nearest player.
void walls_before_sounds() {
    std::vector<std::uint8_t> ram = level(box({21.0f, 21.0f, 21.0f}, {41.0f, 41.0f, 35.0f}));
    const SoundWorldPlaces places{.walls = kRoot, .underwater = kWater};
    const std::array<Vec3, 1> ear{{{31.0f, 31.0f, 28.0f}}};
    const Vec3 inside{38.0f, 31.0f, 28.0f};
    const Vec3 outside{51.0f, 31.0f, 28.0f};
    HeardWorld world;

    world.begin(ram, places, ear, 1.0f / 60.0f);
    CHECK(world.walls(1, inside) == 0.0f && world.walls(2, outside) == 1.0f);
    // At a wall, but on this side of it.
    CHECK(world.walls(3, {40.9f, 31.0f, 28.0f}) == 0.0f);
    CHECK(!world.world().underwater && world.world().stun == 0.0f);

    // Many at once: eight get a line now, and all the others in the next ticks.
    world.clear();
    world.begin(ram, places, ear, 1.0f / 60.0f);

    for (std::uint64_t key = 0; key < 20; ++key) {
        CHECK(world.walls(key, outside) == (key < HeardWorld::kLines ? 1.0f : 0.0f));
    }

    for (int tick = 0; tick < 6; ++tick) {
        world.begin(ram, places, ear, 1.0f / 60.0f);

        for (std::uint64_t key = 0; key < 20; ++key) {
            (void)world.walls(key, outside);
        }
    }

    for (std::uint64_t key = 0; key < 20; ++key) {
        CHECK(world.walls(key, outside) == 1.0f);
    }

    // One that comes in is heard as such at its next turn.
    int ticks = 0;

    for (; world.walls(4, inside) == 1.0f; ++ticks) {
        CHECK(ticks < 10);
        world.begin(ram, places, ear, 1.0f / 60.0f);

        for (std::uint64_t key = 5; key < 20; ++key) {
            (void)world.walls(key, outside);
        }
    }

    // Two players: the one outside is the nearer, and hears it freely.
    const std::array<Vec3, 2> both{ear[0], {60.0f, 31.0f, 28.0f}};

    world.clear();
    world.begin(ram, places, both, 1.0f / 60.0f);
    CHECK(world.walls(1, outside) == 0.0f);
    CHECK(std::abs(world.from_nearest(outside)[0] + 9.0f) < 0.01f);

    // The water.
    put(ram, kWater, 1);
    world.begin(ram, places, ear, 1.0f / 60.0f);
    CHECK(world.world().underwater);
}

// A room, a yard and open land.
void rooms() {
    const auto look = [](std::span<const Face> faces) {
        const std::vector<std::uint8_t> ram = level(faces);
        const std::array<Vec3, 1> ear{{{31.0f, 31.0f, 26.0f}}};
        HeardWorld world;

        for (int tick = 0; tick < 13; ++tick) {
            world.begin(ram, {.walls = kRoot}, ear, 1.0f / 60.0f);
            world.look_around();
        }

        return world.world();
    };
    const std::vector<Face> room = box({26.0f, 26.0f, 22.0f}, {36.0f, 36.0f, 30.0f});
    // A corner is no further than 32 units from the cells its face is in.
    const std::vector<Face> hall = box({17.0f, 17.0f, 17.0f}, {45.0f, 45.0f, 45.0f});
    // Without its roof, which is the last side.
    const std::vector<Face> yard(room.begin(), room.end() - 1);

    CHECK(look(room).closed == 1.0f && look(room).size > 4.0f && look(room).size < 7.0f);
    CHECK(look(hall).closed == 1.0f && look(hall).size > 14.0f);
    CHECK(look(yard).closed < 0.5f);
    CHECK(look({}).closed == 0.0f && look({}).size == 0.0f);
}

// A blast stuns by how near it is, for a while, and is known by its place when its sound begins.
void blasts() {
    const std::array<Vec3, 1> ear{{{0.0f, 0.0f, 0.0f}}};
    HeardWorld world;

    world.blast({1.0f, 0.0f, 0.0f}, 1.0f);
    world.begin({}, {}, ear, 0.1f);
    CHECK(world.world().stun == 0.0f);
    world.blast({30.0f, 0.0f, 0.0f}, 1.0f);
    CHECK(world.world().stun == 0.0f);
    world.blast({5.0f, 0.0f, 0.0f}, 1.0f);
    CHECK(std::abs(world.world().stun - 0.5f) < 0.01f);
    CHECK(
        world.blast_at({5.0f, 1.0f, 0.0f}) == 1.0f && world.blast_at({15.0f, 0.0f, 0.0f}) == 0.0f
    );

    // The same one, as it spreads.
    world.blast({5.5f, 0.0f, 0.0f}, 0.5f);
    CHECK(world.blast_at({5.0f, 1.0f, 0.0f}) == 1.0f);

    float before = world.world().stun;

    for (int tick = 0; tick < 7; ++tick) {
        world.begin({}, {}, ear, 0.1f);
        CHECK(world.world().stun < before || before == 0.0f);
        before = world.world().stun;
    }

    CHECK(world.world().stun == 0.0f && world.blast_at({5.0f, 1.0f, 0.0f}) == 0.0f);
}

// The slot of a sound that is asked for now, by its number: each once, in their order.
void starting_sounds() {
    const SoundSlots slots{0x1000, 4, 0x70, 0x05, 0x04, 0x08};
    std::vector<std::uint8_t> ram(0x2000);
    GameState state;

    // The first plays; the second and the third are asked for, as number 7; the last one from the middle.
    for (std::uint32_t n = 0; n < 4; ++n) {
        const std::uint32_t slot = slots.address + n * slots.stride;

        put(ram, slot, n == 0 ? 5u : 0xFFFFFFFFu);
        put(ram, slot + slots.state, static_cast<std::uint8_t>(n == 0 ? 2 : 1));
        put(ram, slot + slots.flags, static_cast<std::uint8_t>(n == 3 ? 1 : 0));
        put(ram, slot + slots.definition, 0x1800u);
        put(ram, slot + 0x20, static_cast<float>(n));
    }

    put<std::int16_t>(ram, 0x1800 + 0x1A, 7);
    put<std::uint8_t>(ram, 0x1800 + 0x19, 2);
    std::vector<std::uint32_t> taken;

    CHECK(!find_starting_sound(ram, slots, state, 6, taken) && taken.empty());
    const std::optional<HeardSound> first = find_starting_sound(ram, slots, state, 7, taken);
    const std::optional<HeardSound> second = find_starting_sound(ram, slots, state, 7, taken);

    CHECK(first && first->position[0] == 1.0f && first->handle == 0 && first->through_walls);
    CHECK(second && second->position[0] == 2.0f);
    CHECK(!find_starting_sound(ram, slots, state, 7, taken) && taken.size() == 3);
    CHECK(!find_starting_sound(ram, slots, state, 7, taken));
}

}  // namespace

int main() {
    lines();
    walls_before_sounds();
    rooms();
    blasts();
    starting_sounds();

    return 0;
}
