// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Effect anchors and quad history using synthetic captures without renderer instances. Expected
// positions come from a two-unit step or the current picture's texture boundaries.

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "game/common/frontend/effect_attachment.h"
#include "game/common/frontend/geometry.h"
#include "game/common/profile.h"
#include "polaris/core/renderer.h"
#include "tests/check.h"

namespace {

using openrac::renderer::EffectQuad;

// ---- Picture slices ----

// Makes a horizontal slice of a unit picture, with the same vertical bounds in space and texture.
// The left edge samples `left` across the image. The callback assigns `ordinal` in draw order.
EffectQuad picture_slice(float top, float bottom, float left, std::uint32_t ordinal) {
    EffectQuad quad{};

    quad.id = ordinal;
    quad.parent = 1;
    quad.texture = 1;

    // Each of the two rows has two vertices, with homogeneous coordinate at index 3.
    constexpr std::size_t kAcross = 2;

    // Each row samples the same horizontal interval, narrower in the tinted band.
    for (std::size_t n = 0; n < kAcross; ++n) {
        const std::size_t below = n + kAcross;

        quad.corner[n][0] = static_cast<float>(n);
        quad.corner[below][0] = quad.corner[n][0];
        quad.corner[n][1] = top;
        quad.corner[below][1] = bottom;
        quad.corner[n][3] = 1;
        quad.corner[below][3] = 1;
        // The two ends of a centred interval are equally far from the texture edges.
        quad.st[n][0] = n == 0 ? left : 1.0f - left;
        quad.st[below][0] = quad.st[n][0];
        quad.st[n][1] = top;
        quad.st[below][1] = bottom;
        // Give the inset band a different uniform tint.
        quad.rgba[n] = left == 0 || left == 1 ? 1u : 0u;
        quad.rgba[below] = quad.rgba[n];
    }

    return quad;
}

// Checks the start, halfway point and endpoint after the slot lookup and blend of set_effect_quads.
void check_slice(
    const EffectQuad& before,
    const EffectQuad& now,
    const openrac::frontend::QuadPlaces& previous_places,
    const openrac::frontend::QuadPlaces& places
) {
    // History holds four homogeneous coordinates for each of the four corners.
    using Corners = std::array<std::array<float, 4>, 4>;
    const auto last = std::bit_cast<Corners>(before.corner);

    // The cut must match the current texture at every fraction of the tick.
    for (const float alpha : {0.0f, 0.5f, 1.0f}) {
        EffectQuad drawn = now;

        // Only a moving quad with the same motion key can borrow corners.
        if (alpha < 1 && drawn.id != 0 && drawn.motion_key() == before.motion_key()
            && !openrac::frontend::keeps_place(drawn, last, previous_places, places)) {
            openrac::frontend::blend_effect_quad(drawn, last, alpha);
        }

        CHECK(std::bit_cast<Corners>(drawn.corner) == std::bit_cast<Corners>(now.corner));
    }
}

// Checks two consecutive captures in draw order, including any new slices.
void check_picture(std::span<EffectQuad> before, std::span<EffectQuad> now) {
    openrac::frontend::QuadPlaces previous_places;
    openrac::frontend::QuadPlaces places;

    openrac::frontend::prepare_quad_history(before, previous_places);
    openrac::frontend::prepare_quad_history(now, places);

    // The callback numbers the visible slices in order, even when it omits an end slice.
    for (std::size_t n = 0; n < now.size(); ++n) {
        CHECK(now[n].parent == 1);

        // Only an existing slot can move a slice.
        if (n < before.size()) {
            check_slice(before[n], now[n], previous_places, places);
        }
    }
}

// Keeps the current texture aligned when the inset band wraps from the bottom to the top.
void test_picture_band_wraps_in_one_tick() {
    // A six percent band centred at 94 percent wraps to 6 percent in one step. The three
    // slices take slots 1 to 3 from top to bottom, with a three percent inset in the band.
    std::array before{
        picture_slice(0, 0.91f, 0, 1),
        picture_slice(0.91f, 0.97f, 0.03f, 2),
        picture_slice(0.97f, 1, 0, 3)
    };
    std::array now{
        picture_slice(0, 0.03f, 0, 1),
        picture_slice(0.03f, 0.09f, 0.03f, 2),
        picture_slice(0.09f, 1, 0, 3)
    };

    check_picture(before, now);
}

// Keeps a mirrored picture together when the first visible slice changes and a new image is picked.
void test_picture_band_changes_slots() {
    // The band covers the last six percent then the first six, with a five percent inset.
    // The visible pair takes slots 1 and 2 in both pictures.
    std::array before{picture_slice(0, 0.94f, 1, 1), picture_slice(0.94f, 1, 0.95f, 2)};
    std::array now{picture_slice(0, 0.06f, 0.95f, 1), picture_slice(0.06f, 1, 1, 2)};

    // A second texture has its own crop.
    for (EffectQuad& quad : now) {
        quad.texture = 2;

        // Only the first eighty percent of that picture is visible.
        for (auto& point : quad.st) {
            point[1] *= 0.8f;
        }
    }

    check_picture(before, now);
}

// Keeps both passes of a clipped band together when another slice appears above it.
void test_picture_band_has_two_passes() {
    // A band centred at two percent starts clipped and advances ten percent. Each slot is
    // drawn twice except the last full picture overlay, which moves from slot 3 to 4.
    const EffectQuad band = picture_slice(0, 0.05f, 0.03f, 1);
    const EffectQuad lower = picture_slice(0.05f, 1, 0, 2);
    std::array before{band, band, lower, lower, picture_slice(0, 1, 0, 3)};
    const EffectQuad upper = picture_slice(0, 0.09f, 0, 1);
    const EffectQuad middle = picture_slice(0.09f, 0.15f, 0.03f, 2);
    const EffectQuad bottom = picture_slice(0.15f, 1, 0, 3);
    std::array now{upper, upper, middle, middle, bottom, bottom, picture_slice(0, 1, 0, 4)};

    check_picture(before, now);
    CHECK(before.back().id == 3);
    CHECK(now.back().id == 4);
}

// Preserves the motion of neighbours that share only some of a sliced picture's properties.
void test_other_shaped_quads_keep_their_slots() {
    // Two half pictures meet in the middle. Slot 2 samples the central half of the image.
    const EffectQuad top = picture_slice(0, 0.5f, 0, 1);
    const EffectQuad bottom = picture_slice(0.5f, 1, 0.25f, 2);
    EffectQuad other_owner = bottom;
    EffectQuad other_view = bottom;
    EffectQuad other_image = bottom;
    EffectQuad frame_copy = bottom;
    EffectQuad one_corner = bottom;
    EffectQuad full_width = picture_slice(0.5f, 1, 0, 2);

    // Each neighbour differs from the inset slice in one respect.
    other_owner.parent = 2;
    other_view.view = 1;
    other_image.image = 1;
    frame_copy.frame_copy = true;
    one_corner.corner[0][0] = 1;

    // Keep the band's tint while removing the inset.
    for (std::uint32_t& colour : full_width.rgba) {
        colour = bottom.rgba[0];
    }

    const std::array others{
        other_owner, other_view, other_image, frame_copy, one_corner, full_width
    };

    // A change of owner, view, image, edge or crop rules out a shared cut.
    for (const EffectQuad& other : others) {
        std::array pair{top, other};
        openrac::frontend::QuadPlaces places;

        openrac::frontend::prepare_quad_history(pair, places);
        CHECK(pair.front().id == top.id);
        CHECK(pair.back().id == bottom.id);
    }
}

// ---- Effect anchors ----

// Resolves a callback-only object and aligns geometry produced on different ticks.
void test_meshless_anchor_aligns_body_and_outline() {
    openrac::host::LiveMoby moby;

    moby.address = 1;
    moby.class_id = 1;
    const std::array previous{moby};

    moby.matrix[12] = 2;
    const std::array current{moby};
    const auto anchor = openrac::frontend::captured_effect_parent(previous, current, 1, 0.25f);

    CHECK(anchor.has_value());

    // Keep a missing result from being dereferenced after the failed check.
    if (!anchor) {
        return;
    }

    float body[3] = {0.5f, 0, 0};
    float outline[3] = {2.5f, 0, 0};

    openrac::frontend::follow_moby(anchor->previous, anchor->drawn, body);
    openrac::frontend::follow_moby(anchor->current, anchor->drawn, outline);
    const float expected = 2.0f * 0.25f + 0.5f;

    CHECK(std::fabs(body[0] - expected) < 0.0001f);
    CHECK(std::fabs(outline[0] - expected) < 0.0001f);
}

// Rejects missing captures and addresses absent from the captured moby lists.
void test_missing_anchors_have_no_transform() {
    openrac::host::LiveMoby moby;

    moby.address = 1;
    const std::array captured{moby};

    CHECK(!openrac::frontend::captured_effect_parent({}, captured, 1, 0.5f));
    CHECK(!openrac::frontend::captured_effect_parent(captured, {}, 1, 0.5f));
    CHECK(!openrac::frontend::captured_effect_parent(captured, captured, 0, 0.5f));
}

// Rejects slot reuse and teleports rather than moving old geometry with an unrelated anchor.
void test_discontinuous_anchors_are_not_interpolated() {
    openrac::host::LiveMoby moby;

    moby.address = 1;
    moby.class_id = 1;
    const std::array previous{moby};

    moby.class_id = 2;
    std::array current{moby};

    CHECK(!openrac::frontend::captured_effect_parent(previous, current, 1, 0.5f));
    current[0].class_id = 1;
    current[0].matrix[12] = 100;
    CHECK(!openrac::frontend::captured_effect_parent(previous, current, 1, 0.5f));
}

// Moves a delayed strip laid out on the hero by his move alone when position-only, keeping its
// world offset as he turns, and through his axes otherwise.
void test_position_only_strips_keep_their_offset() {
    // A quarter turn about z and two units along x between the strip's tick and the frame drawn.
    openrac::renderer::Mat4 turned = openrac::renderer::identity();

    turned[0] = 0;
    turned[1] = 1;
    turned[4] = -1;
    turned[5] = 0;
    turned[12] = 2;
    const openrac::frontend::EffectParent parent{openrac::renderer::identity(), turned, turned};
    float shield[3] = {1, 0, 0};

    openrac::frontend::follow_strip_parent(shield, parent, true);
    CHECK(std::fabs(shield[0] - 3.0f) < 0.0001f && std::fabs(shield[1]) < 0.0001f);
    float orb[3] = {1, 0, 0};

    openrac::frontend::follow_strip_parent(orb, parent, false);
    CHECK(std::fabs(orb[0] - 2.0f) < 0.0001f && std::fabs(orb[1] - 1.0f) < 0.0001f);
}

// Places a newborn sprite with its displayed anchor without requiring previous particle corners.
void test_newborn_sprites_follow_the_anchor_position() {
    const openrac::frontend::EffectParent parent{
        openrac::renderer::identity(),
        openrac::renderer::translation({2, 0, 0}),
        openrac::renderer::translation({0.5f, 0, 0})
    };
    openrac::renderer::EffectQuad sprite{};

    sprite.rigid = true;
    sprite.corner[0][0] = 2.25f;
    sprite.corner[3][0] = 2.75f;
    openrac::frontend::follow_effect_parent(sprite, parent);
    CHECK(sprite.id == 0);
    CHECK(sprite.corner[0][0] == 0.5f + 0.25f);
    CHECK(sprite.corner[3][0] == 0.5f + 0.75f);
}

// Keeps sprite shapes and world offsets unchanged when their position anchor rotates.
void test_attached_sprites_do_not_rotate_with_the_anchor() {
    openrac::frontend::EffectParent parent{
        openrac::renderer::identity(), openrac::renderer::identity(), openrac::renderer::identity()
    };
    // A quarter-turn around Z would rotate a mesh point from +X to +Y.
    parent.drawn[0] = 0;
    parent.drawn[1] = 1;
    parent.drawn[4] = -1;
    parent.drawn[5] = 0;
    parent.drawn[12] = 2;
    openrac::renderer::EffectQuad sprite{};

    sprite.rigid = true;
    sprite.corner[0][0] = 1;
    sprite.corner[3][0] = 3;
    openrac::frontend::follow_effect_parent(sprite, parent);
    CHECK(sprite.corner[0][0] == 1 + 2);
    CHECK(sprite.corner[0][1] == 0);
    CHECK(sprite.corner[3][0] == 3 + 2);
    CHECK(sprite.corner[3][1] == 0);
}

// Keeps shaped callback geometry attached through the anchor's axes.
void test_attached_mesh_quads_follow_rotation() {
    openrac::frontend::EffectParent parent{
        openrac::renderer::identity(), openrac::renderer::identity(), openrac::renderer::identity()
    };
    parent.drawn[0] = 0;
    parent.drawn[1] = 1;
    parent.drawn[4] = -1;
    parent.drawn[5] = 0;
    openrac::renderer::EffectQuad quad{};

    quad.corner[0][0] = 1;
    openrac::frontend::follow_effect_parent(quad, parent);
    CHECK(quad.corner[0][0] == 0);
    CHECK(quad.corner[0][1] == 1);
}

// Moves a shaped quad that asks for it (a shield's ring) by the anchor's place, never its axes.
void test_position_only_quads_keep_their_offset() {
    openrac::frontend::EffectParent parent{
        openrac::renderer::identity(), openrac::renderer::identity(), openrac::renderer::identity()
    };
    parent.drawn[0] = 0;
    parent.drawn[1] = 1;
    parent.drawn[4] = -1;
    parent.drawn[5] = 0;
    parent.drawn[12] = 2;
    openrac::renderer::EffectQuad quad{};

    quad.attachment_position_only = true;
    quad.corner[0][0] = 1;
    openrac::frontend::follow_effect_parent(quad, parent);
    CHECK(quad.corner[0][0] == 1 + 2);
    CHECK(quad.corner[0][1] == 0);
}

// Pins the existing history blend without shrinking sprites that change angle between ticks.
void test_quad_history_preserves_rigid_sprite_shape() {
    const std::array<std::array<float, 4>, 4> previous{
        {{-1, -1, 0, 1}, {1, -1, 0, 1}, {-1, 1, 0, 1}, {1, 1, 0, 1}}
    };
    openrac::renderer::EffectQuad current{};

    current.rigid = true;
    current.corner[0][0] = 3;
    current.corner[0][1] = -1;
    current.corner[3][0] = 1;
    current.corner[3][1] = 1;

    // The current sprite's centre moves from X=0 to X=2 while its current angle remains unchanged.
    for (const float alpha : {0.0f, 0.25f, 0.5f, 1.0f}) {
        auto quad = current;

        openrac::frontend::blend_effect_quad(quad, previous, alpha);
        CHECK(quad.corner[0][0] == 1 + 2 * alpha);
        CHECK(quad.corner[3][0] == -1 + 2 * alpha);
        CHECK(quad.corner[0][1] == -1);
        CHECK(quad.corner[3][1] == 1);
    }
}

// Pins the existing nonrigid history blend of all homogeneous corner coordinates.
void test_quad_history_blends_shaped_effects() {
    const std::array<std::array<float, 4>, 4> previous{
        {{0, 0, 0, 1}, {1, 0, 0, 1}, {0, 1, 0, 1}, {1, 1, 0, 1}}
    };
    openrac::renderer::EffectQuad quad{};

    // The same quad, two units along X and one along Y, its homogeneous coordinate doubled.
    for (std::size_t c = 0; c < previous.size(); ++c) {
        quad.corner[c][0] = previous[c][0] + 2;
        quad.corner[c][1] = previous[c][1] + 1;
        quad.corner[c][3] = 2;
    }

    openrac::frontend::blend_effect_quad(quad, previous, 0.25f);
    CHECK(quad.corner[0][0] == 2 * 0.25f);
    CHECK(quad.corner[0][1] == 0.25f);
    CHECK(quad.corner[0][3] == 1 + 0.25f);
    CHECK(quad.corner[3][0] == 1 + 2 * 0.25f);
}

// A shaped quad whose id last named its neighbour (an edge shared, corners in another order) is
// drawn where the tick has it, not twisted between the two.
void test_quad_history_rejects_another_quads_corners() {
    const std::array<std::array<float, 4>, 4> previous{
        {{0, 0, 0, 1}, {0, 1, 0, 1}, {1, 0, 0, 1}, {1, 1, 0, 1}}
    };
    const std::array<std::array<float, 4>, 4> neighbour{
        {{1, 0, 0, 1}, {1, 0, 1, 1}, {1, 1, 0, 1}, {1, 1, 1, 1}}
    };
    openrac::renderer::EffectQuad quad{};

    // The quad takes the neighbour's corners, a pane turned about their shared edge.
    for (std::size_t c = 0; c < neighbour.size(); ++c) {
        // Each coordinate, the homogeneous one too.
        for (std::size_t axis = 0; axis < neighbour[c].size(); ++axis) {
            quad.corner[c][axis] = neighbour[c][axis];
        }
    }

    openrac::frontend::blend_effect_quad(quad, previous, 0.5f);

    // Every corner stays where the tick put it.
    for (std::size_t c = 0; c < neighbour.size(); ++c) {
        CHECK(quad.corner[c][0] == neighbour[c][0]);
        CHECK(quad.corner[c][2] == neighbour[c][2]);
    }
}

// Pins the existing four-unit slot-reuse cutoff instead of blending unrelated particles.
void test_quad_history_rejects_reused_slots() {
    const std::array<std::array<float, 4>, 4> previous{};
    openrac::renderer::EffectQuad quad{};

    quad.corner[0][0] = 4;
    quad.corner[3][0] = 4;
    openrac::frontend::blend_effect_quad(quad, previous, 0.0f);
    CHECK(quad.corner[0][0] == 4);
    CHECK(quad.corner[3][0] == 4);
}

// A shaped quad whose id last named the next pane of a ring (a shared edge, a small turn) is
// drawn where the tick has it.
void test_quad_history_rejects_a_neighbour_on_a_ring() {
    const std::array<std::array<float, 4>, 4> previous{
        {{0, 0, 1, 1}, {0, 0.1f, 2, 1}, {6, 0, 1, 1}, {6, 0.1f, 2, 1}}
    };
    const std::array<std::array<float, 4>, 4> current{
        {{0, 0, 0, 1}, {0, 0, 1, 1}, {6, 0, 0, 1}, {6, 0, 1, 1}}
    };
    openrac::renderer::EffectQuad quad{};

    // The quad this tick, the pane below the one its id named last tick.
    for (std::size_t c = 0; c < current.size(); ++c) {
        // Each coordinate, the homogeneous one too.
        for (std::size_t axis = 0; axis < current[c].size(); ++axis) {
            quad.corner[c][axis] = current[c][axis];
        }
    }

    openrac::frontend::blend_effect_quad(quad, previous, 0.5f);

    // Every corner stays where the tick put it.
    for (std::size_t c = 0; c < current.size(); ++c) {
        CHECK(quad.corner[c][1] == current[c][1]);
        CHECK(quad.corner[c][2] == current[c][2]);
    }
}

// A pane of glass that stays still while its id moves to the pane two along (the game skipped one)
// is drawn where it is; a quad that moves on its own is still moved from its last corners.
void test_quads_in_place_keep_their_place() {
    const std::array<std::array<float, 4>, 4> pane{
        {{0, 0, 0, 1}, {0, 4, 0, 1}, {4, 0, 0, 1}, {4, 4, 0, 1}}
    };
    const std::array<std::array<float, 4>, 4> far_pane{
        {{0, 0, 3, 1}, {0, 4, 3, 1}, {4, 0, 3, 1}, {4, 4, 3, 1}}
    };
    openrac::renderer::EffectQuad quad{};

    // The pane this tick, at the place it had last tick.
    for (std::size_t c = 0; c < pane.size(); ++c) {
        // Each coordinate, the homogeneous one too.
        for (std::size_t axis = 0; axis < pane[c].size(); ++axis) {
            quad.corner[c][axis] = pane[c][axis];
        }
    }

    const openrac::frontend::QuadPlaces last{
        openrac::frontend::quad_place(pane), openrac::frontend::quad_place(far_pane)
    };
    const openrac::frontend::QuadPlaces now{openrac::frontend::quad_place(quad.corner)};
    const openrac::frontend::QuadPlaces moved_on{};

    CHECK(openrac::frontend::keeps_place(quad, far_pane, last, now));
    CHECK(openrac::frontend::keeps_place(quad, far_pane, {}, last));
    CHECK(!openrac::frontend::keeps_place(quad, far_pane, moved_on, now));

    quad.rigid = true;
    CHECK(!openrac::frontend::keeps_place(quad, far_pane, last, now));
}

}  // namespace

// Runs the captured-anchor regression cases without game data or a graphics device.
int main() {
    test_picture_band_wraps_in_one_tick();
    test_picture_band_changes_slots();
    test_picture_band_has_two_passes();
    test_other_shaped_quads_keep_their_slots();
    test_meshless_anchor_aligns_body_and_outline();
    test_missing_anchors_have_no_transform();
    test_discontinuous_anchors_are_not_interpolated();
    test_position_only_strips_keep_their_offset();
    test_newborn_sprites_follow_the_anchor_position();
    test_attached_sprites_do_not_rotate_with_the_anchor();
    test_attached_mesh_quads_follow_rotation();
    test_position_only_quads_keep_their_offset();
    test_quad_history_preserves_rigid_sprite_shape();
    test_quad_history_blends_shaped_effects();
    test_quad_history_rejects_another_quads_corners();
    test_quad_history_rejects_a_neighbour_on_a_ring();
    test_quad_history_rejects_reused_slots();
    test_quads_in_place_keep_their_place();

    return openrac::test::result();
}
