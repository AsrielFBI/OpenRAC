/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A bot at the wheels of two Siege nodes, on guest memory with a small stand-in for the wheels. It
 * takes a node whose wheel turns, however slowly, and lets go of one that does not. Then one whose
 * way leads through a teleporter: it goes through once, whatever the tick it comes at. And one on
 * top of a wall that no way goes up: it does not run into the wall, and takes the other node. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_bot_mind.h"
#include "mp_log.h"
#include "mp_map_tables.h"
#include "mp_wide.h"
#include "openrac/game_host.h"

#define MEMORY 0x10000u
#define MAP 40
#define SLOT 1
#define NODES 2

/* Where the game's things are: the mode, its teams, and the mobys with their variables. */
#define MODE 0x1000u
#define TEAMS 0x2000u
#define HERO 0x3000u
#define MOBYS 0x4000u
#define VARIABLES 0x8000u
#define MODE_TEAMS 0x20Cu
#define TEAMS_BASE 0x40u
#define TEAMS_OWNERS 0xA8u
#define MOBY_POSITION 0x10u
#define MOBY_VARIABLES 0x68u
#define MOBY_CLASS 0xAAu
#define NODE_CLASS 0x1A47
#define CRANK_CLASS 0x1A27
#define NODE_INDEX 0x2Cu
#define NODE_CRANK 0x3Cu
#define CRANK_HOLDER 0x50u

/* How near a hero has to be for the wheel, the ticks a free wheel waits for the next hero, the ticks
 * a full one keeps its hero, and the ticks after which the wrench's button lets go (seen in game
 * code: crank_update). */
#define REACH 3.0f
#define WAIT_TICKS 76
#define FULL_TICKS 50
#define FREE_TICKS 51
#define WALK (7.0f / MIND_SECOND)
#define SECONDS(n) ((n) * MIND_SECOND)

/* The ticks a teleporter takes, those between two presses of a bot, and how near the hero has to be
 * (seen in game code: hero_update_state_mp, vehicle_pad_update). */
#define HERO_TELEPORTS 0x13D4u
#define TRIP_TICKS 60
#define PRESS_TICKS 30
#define PAD_REACH 1.0f

uint8_t* openrac_guest_base;
struct mind mind;

static struct {
    float speed;  /* What a tick turns the wheel by, 0 for a stuck one. */
    int captures; /* A full wheel gives the node to the team. */
    int free, held, full;
    int grabs, holds; /* How often and how long the bot had it. */
} wheels[NODES];

/* The two teleporters, and the place the bot goes to from the second one. */
static const float ends[2][3] = {{100, 100, 70}, {110, 100, 35}};
static const float beyond[3] = {140, 100, 35};

static struct {
    int on;    /* The way of this match leads through it. */
    int left;  /* The ticks until the hero is at the other end. */
    int trips; /* How often it went through. */
    int now, before;
} trip;

/* The wall under the first node, where it is in the way. */
#define WALL_X 6.0f
#define WALL_HEIGHT 20.0f

static struct {
    int on;
    int pushes; /* The ticks the bot ran into it. */
} wall;

/* The mobys: the nodes first, then their wheels. */
static gaddr moby_of(int index) {
    return MOBYS + (gaddr)index * MP_MOBY_BYTES;
}

static gaddr variables_of(int index) {
    return VARIABLES + (gaddr)index * 0x100u;
}

static gaddr wheel_of(int node) {
    return variables_of(NODES + node);
}

static int32_t* owner_of(int node) {
    return &GREF(int32_t, TEAMS + TEAMS_OWNERS + 4u * (unsigned)node);
}

/* A single vehicle on a flat map, visible unless behind a wall. */
#define CAR 0x9000u
#define CAR_COUNT 0x9400u
#define DRIVER 0xA000u
static int hidden;
static int corner;
static int crossing; /* Straight grid cells on the way to the flag. */
static char last_line[256];
static int events;

void rac3_mp_log(const char* format, ...) {
    va_list args;

    va_start(args, format);
    vsnprintf(last_line, sizeof last_line, format, args);
    va_end(args);
    events++;
}

const struct mp_map_tables* mp_map_tables_of(int map) {
    static const struct mp_map_tables row = {.map = MAP, .vehicles = CAR, .vcount = CAR_COUNT};

    assert(map == MAP);
    return &row;
}

int mp_nav_clear_past(const float from[3], const float to[3], uint32_t skip) {
    (void)from;
    (void)to;
    assert(skip == moby_of(0));
    return !hidden;
}

void mind_judge(int slot, float ahead, float out[3]) {
    (void)ahead;
    memcpy(out, mind.foes[slot].place, 3 * sizeof(float));
}

/* ---- The rest of the game and of the bot ---- */

int openrac_game_loaded_overlay(void) {
    return MAP;
}

gaddr openrac_relocate_level_data(int from, gaddr address) {
    (void)from;
    return address;
}

gaddr mp_map_moby(int map, unsigned index, int cls) {
    assert(map == MAP);

    /* Space for two flags, two nodes and two wheels. */
    if (index >= 3 * NODES) {
        return 0;
    }

    const int kind = GREF(uint16_t, moby_of((int)index) + MOBY_CLASS);

    /* The last two slots exist only on the flag map with nodes. */
    if ((index >= 2 * NODES && !kind) || (cls && kind != cls)) {
        return 0;
    }

    return moby_of((int)index);
}

gaddr rac3_mp_wide_mode(void) {
    return MODE;
}

int mp_bot_number(void) {
    return 0;
}

float mind_chance(void) {
    return 0.5f;
}

unsigned mind_ticks(float least, float most) {
    return (unsigned)((least + most) / 2 * MIND_SECOND);
}

float mind_distance(const float a[3], const float b[3]) {
    return hypotf(hypotf(a[0] - b[0], a[1] - b[1]), a[2] - b[2]);
}

void mind_read_place(gaddr from, float out[3]) {
    memcpy(out, G(from), 3 * sizeof *out);
}

float mind_wrap(float angle) {
    return remainderf(angle, 2.0f * (float)M_PI);
}

float mind_whim(gaddr object) {
    (void)object;
    return 1;
}

void mind_lay_mine(void) {}

void mind_shoot_at(const float place[3]) {
    (void)place;
}

int mind_turret_hostile(gaddr turret) {
    (void)turret;
    return 0;
}

void mind_turret_place(gaddr turret, float out[3]) {
    mind_read_place(turret, out);
}

float mind_turret_reach(gaddr turret) {
    (void)turret;
    return 0;
}

int mind_turret_walks(gaddr turret) {
    (void)turret;
    return 0;
}

/* An unusable teleporter makes its entrance expensive. */
static int avoided_pad;

void mp_nav_avoid(const float place[3], float radius) {
    avoided_pad |= trip.on && mind_distance(place, ends[0]) < PAD_REACH;
    (void)radius;
}

int mp_nav_clear(const float from[3], const float to[3]) {
    (void)from;
    (void)to;
    return 1;
}

int mp_nav_grown(void) {
    return 1;
}

void mp_nav_links(const struct mp_nav_link* links, int count) {
    (void)links;
    (void)count;
}

int mp_nav_random(unsigned number, float out[3]) {
    (void)number;
    (void)out;
    return 0;
}

void mp_nav_watch(const struct mp_nav_watcher* watchers, int count) {
    (void)watchers;
    (void)count;
}

/* Returns 1 for a place on the floor of the first teleporter. */
static int upstairs(const float place[3]) {
    return place[2] > (ends[0][2] + ends[1][2]) / 2;
}

/* The map is flat and empty, so the way is a straight line, but from the first teleporter's floor
 * it goes through that. */
int mp_nav_way(
    const float from[3],
    const float to[3],
    struct mp_nav_point* out,
    const struct mp_nav_route* route,
    int slider
) {
    (void)route;
    int length = 0;

    memset(out, 0, 2 * sizeof *out);

    /* The way ends at the foot of the wall, where the bot stands. */
    if (wall.on && to[2] > from[2] + 1) {
        return 0;
    }

    /* Six straight walking steps with the first beside the runner.
     * The second fixture puts a jump halfway along the same stretch. */
    if (crossing) {
        /* The first step is offset by less than a unit from straight ahead. */
        for (int i = 0; i < 6; i++) {
            out[length++] = (struct mp_nav_point){.at = {1.5f * (i + 1), 0.7f, 0}};
        }

        /* A gap must rule out a charge. */
        if (crossing == 2) {
            out[3].step = MP_NAV_JUMP;
        }

        out[length] = (struct mp_nav_point){0};
    }

    /* A slider must turn before it can head east. */
    if (slider && corner) {
        out[length++].at[1] = 10;
    }

    if (trip.on && upstairs(from)) {
        memcpy(out[length].at, ends[1], sizeof out->at);
        memcpy(out[length].pad, ends[0], sizeof out->pad);
        out[length++].step = MP_NAV_TELEPORT;
    }

    memcpy(out[length++].at, to, sizeof out->at);

    return length;
}

/* ---- The match ---- */

/* Lets go of the hero. */
static void release(int node) {
    GREF(int32_t, wheel_of(node) + CRANK_HOLDER) = -1;
    wheels[node].free = 0;
    wheels[node].held = 0;
    wheels[node].full = 0;
}

/* One tick of a wheel (seen in game code: crank_update). */
static void turn(int node, int pressed) {
    const gaddr wheel = wheel_of(node);
    float place[3];

    mind_read_place(moby_of(NODES + node) + MOBY_POSITION, place);

    /* A free wheel takes the hero who presses the button next to it. */
    if (GREF(int32_t, wheel + CRANK_HOLDER) != SLOT) {
        wheels[node].free++;

        if (pressed && wheels[node].free >= WAIT_TICKS && mind_distance(mind.at, place) < REACH) {
            GREF(int32_t, wheel + CRANK_HOLDER) = SLOT;
            wheels[node].grabs++;
        }

        return;
    }

    wheels[node].held++;
    wheels[node].holds++;

    if (pressed && wheels[node].held >= FREE_TICKS) {
        release(node);
        return;
    }

    /* Only a stick that is held turns it. */
    if (hypotf(mind.move[0], mind.move[1]) > 0.5f) {
        const float way = mind.team == 0 ? -wheels[node].speed : wheels[node].speed;

        GREF(float, wheel) = fmaxf(0, fminf(1, GREF(float, wheel) + way));
    }

    /* A full wheel gives the node away and lets go. */
    if (GREF(float, wheel) == (mind.team == 0 ? 0.0f : 1.0f)) {
        if (wheels[node].captures) {
            *owner_of(node) = mind.team;
        }

        if (++wheels[node].full > FULL_TICKS) {
            release(node);
        }
    }
}

/* Plays one tick. */
static void tick(void) {
    int holds = 0;

    mind.tick++;
    mind.move[0] = 0;
    mind.move[1] = 0;
    mind.wrench = 0;
    mind.look_tense = 0;
    mind_goal();

    for (int i = 0; i < NODES; i++) {
        turn(i, mind.wrench);
        holds |= GREF(int32_t, wheel_of(i) + CRANK_HOLDER) == SLOT;
    }

    /* A hero at a wheel stays there. */
    if (!holds) {
        mind.at[0] += mind.move[0] * WALK;
        mind.at[1] += mind.move[1] * WALK;

        /* It stops the hero, but the ground beside it leads past. */
        if (wall.on && mind.goal[2] > mind.at[2] + 1 && mind.at[0] > WALL_X) {
            mind.at[0] = WALL_X;
            wall.pushes++;
        }
    }
}

static void play(int ticks) {
    for (int i = 0; i < ticks; i++) {
        tick();
    }
}

/* Begins a match of `team` against the owner of both nodes. The bot stands near the first one. */
static void begin(int team) {
    memset(openrac_guest_base, 0, MEMORY);
    memset(&mind, 0, sizeof mind);
    memset(wheels, 0, sizeof wheels);
    mind_goal_reset();
    events = hidden = corner = crossing = 0;
    static const struct mind_traits traits = {0};

    mind.traits = &traits;
    mind.tick = MIND_SECOND;
    mind.hero = HERO;
    mind.slot = SLOT;
    mind.team = team;
    mind.mode = MODE_SIEGE;
    mind.nodes = 1;
    mind.health = 15;
    mind.daring = 0.5f;
    mind.foe = -1;
    GREF(gaddr, MODE + MODE_TEAMS) = TEAMS;
    /* No base stands. */
    GREF(int32_t, TEAMS + TEAMS_BASE) = -1;
    GREF(int32_t, TEAMS + TEAMS_BASE + 4) = -1;

    for (int i = 0; i < NODES; i++) {
        const float place[3] = {10.0f + 60.0f * (float)i, 0, 0};

        for (int moby = i; moby < 2 * NODES; moby += NODES) {
            memcpy(G(moby_of(moby) + MOBY_POSITION), place, sizeof place);
            GREF(gaddr, moby_of(moby) + MOBY_VARIABLES) = variables_of(moby);
            GREF(uint16_t, moby_of(moby) + MOBY_CLASS) = moby < NODES ? NODE_CLASS : CRANK_CLASS;
        }

        GREF(int32_t, variables_of(i) + NODE_INDEX) = i;
        GREF(int32_t, variables_of(i) + NODE_CRANK) = NODES + i;
        GREF(float, wheel_of(i)) = team == 0 ? 1.0f : 0.0f;
        GREF(int32_t, wheel_of(i) + CRANK_HOLDER) = -1;
        *owner_of(i) = 1 - team;
        wheels[i].speed = 1.0f / SECONDS(5);
        wheels[i].captures = 1;
    }
}

/* Both teams take both nodes, each with one grab. */
static void check_turns(int team) {
    begin(team);
    play(SECONDS(40));

    for (int i = 0; i < NODES; i++) {
        assert(*owner_of(i) == team);
        assert(wheels[i].grabs == 1);
    }
}

/* A wheel that takes a minute still turns, so the bot stays. */
static void check_slow(void) {
    begin(1);
    wheels[0].speed = 1.0f / SECONDS(60);
    play(SECONDS(75));
    assert(*owner_of(0) == 1);
    assert(wheels[0].grabs == 1);
}

/* The bot leaves a wheel that does not turn, takes the other node, and comes back later. */
static void check_stuck(int team) {
    begin(team);
    wheels[0].speed = 0;
    play(SECONDS(40));
    assert(wheels[0].grabs == 1);
    assert(wheels[0].holds < SECONDS(5));
    assert(*owner_of(1) == team);

    wheels[0].speed = 1.0f / SECONDS(5);
    play(SECONDS(60));
    assert(*owner_of(0) == team);
}

/* A wheel that stops half way is left as well. */
static void check_stops(void) {
    begin(1);
    play(SECONDS(5));
    assert(wheels[0].grabs == 1 && GREF(float, wheel_of(0)) > 0.1f);
    wheels[0].speed = 0;
    play(SECONDS(5));
    assert(GREF(int32_t, wheel_of(0) + CRANK_HOLDER) == -1);
}

/* A wheel at its end lets go by itself, but the node stays the foe's: the bot does not take it again
 * and again. */
static void check_no_capture(void) {
    begin(1);
    wheels[0].captures = 0;
    play(SECONDS(40));
    assert(wheels[0].grabs <= 5);
    assert(*owner_of(1) == 1);
}

/* A foe who turned the wheel back costs the bot nothing: it starts again. */
static void check_turned_back(void) {
    begin(1);
    play(SECONDS(5));
    assert(wheels[0].grabs == 1 && GREF(float, wheel_of(0)) > 0.1f);
    release(0);
    GREF(float, wheel_of(0)) = 0;
    wheels[0].speed = 1.0f / SECONDS(20);
    play(SECONDS(30));
    assert(*owner_of(0) == 1);
}

/* A bot that has to run lets go of the wheel, even of one that does not turn. */
static void check_flees(void) {
    const float foe[3] = {20, 0, 0};

    begin(1);
    wheels[0].speed = 0;
    play(SECONDS(4));
    assert(GREF(int32_t, wheel_of(0) + CRANK_HOLDER) == SLOT);
    mind_flee(foe);
    play(SECONDS(2));
    assert(GREF(int32_t, wheel_of(0) + CRANK_HOLDER) == -1);
}

/* One tick of the teleporters. A press is seen a tick late, wherever the hero is by then. */
static void teleport(void) {
    const int end = !upstairs(mind.at);
    const int pressed = trip.now && !trip.before;

    trip.before = trip.now;
    trip.now = mind.use;

    if (trip.left > 0) {
        if (--trip.left == 0) {
            memcpy(mind.at, ends[!end], sizeof mind.at);
            GREF(int32_t, HERO + HERO_TELEPORTS) = 0;
            trip.trips++;
        }
    } else if (pressed && mind_distance(mind.at, ends[end]) < PAD_REACH) {
        trip.left = TRIP_TICKS - 1;
        GREF(int32_t, HERO + HERO_TELEPORTS) = 1;
    }
}

/* A bot that stands on a teleporter at tick `start` goes through it once and walks on. */
static void check_teleporter(unsigned start) {
    begin(1);
    memset(&trip, 0, sizeof trip);
    trip.on = 1;
    mind.tick = start;
    mind.task_until = start + SECONDS(100);
    memcpy(mind.goal, beyond, sizeof mind.goal);
    memcpy(mind.at, ends[0], sizeof mind.at);

    for (int i = 0; i < SECONDS(15); i++) {
        mind.use = 0;
        tick();
        teleport();

        /* The goal ends the walk. */
        if (mind_distance(mind.at, beyond) < 4) {
            break;
        }
    }

    assert(trip.trips == 1);
    assert(mind_distance(mind.at, beyond) < 4);
    trip.on = 0;
}

/* A node on top of a wall that no way goes up is given up at once. */
static void check_wall(void) {
    const float height = WALL_HEIGHT;

    begin(1);
    wall.on = 1;
    wall.pushes = 0;
    mind.at[0] = WALL_X;

    /* The node and its wheel. */
    for (int moby = 0; moby < 2 * NODES; moby += NODES) {
        GREF(float, moby_of(moby) + MOBY_POSITION + 8) = height;
    }

    play(SECONDS(30));
    assert(wall.pushes < PRESS_TICKS);
    assert(wheels[0].grabs == 0);
    assert(*owner_of(1) == 1);
    wall.on = 0;
}

/* Runs the next planning pass with the same positions, as for a standing hero. */
static void decide(void) {
    /* The first bot plans every 45 ticks. */
    mind.tick += 45 - mind.tick % 45;
    mind.task_until = 0;
    mind_goal();
}

/* The teleporter never answers. The bot must stop waiting and mark the entrance. */
static void test_broken_pad(void) {
    begin(0);
    trip.on = 1;
    avoided_pad = 0;
    memcpy(mind.at, ends[0], sizeof mind.at);
    memcpy(mind.goal, beyond, sizeof mind.goal);
    /* The original task could hold the bot here for much longer than the timeout. */
    mind.task_until = mind.tick + SECONDS(100);
    play(SECONDS(7));
    assert(avoided_pad);
    assert(mind.task == TASK_CRANK);
    trip.on = 0;
}

/* Two bots starting halfway between the nodes should go to different cranks. */
static void test_spread(void) {
    for (int rank = 0; rank < NODES; rank++) {
        begin(0);
        mind.team_size = NODES;
        mind.rank = rank;
        /* The nodes are at 10 and 70. */
        mind.at[0] = 40;
        decide();
        assert(mind.task == TASK_CRANK && mind.object == moby_of(rank + NODES));
    }
}

/* Checks that a base light directs an attack and only its unlocked generator takes fire. */
static void test_generator(void) {
    begin(0);
    mind.nodes = 0;
    /* The two first objects stand in for mp_node_send_events' light and its generator. */
    GREF(int32_t, TEAMS + TEAMS_BASE) = 0;
    GREF(int32_t, TEAMS + 0x88u) = 1;
    GREF(uint16_t, moby_of(0) + MOBY_CLASS) = 0x0CBE;
    GREF(int32_t, variables_of(0) + 0xB4u) = 1;
    GREF(uint16_t, moby_of(1) + MOBY_CLASS) = 0x1C57;
    GREF(float, variables_of(1) + 0x30u) = 100;
    decide();
    assert(mind.task == TASK_CORE && mind.object == moby_of(0));

    /* The structure group fell. */
    GREF(int32_t, variables_of(0) + 0x40u) = 1;
    decide();
    assert(mind.task == TASK_CORE && mind.object == moby_of(1));
}

/* Checks the guard's response to the home bar falling during an errand. */
static void test_base_alarm(void) {
    begin(0);
    mind.team_size = 2;
    mind.rank = 1;
    GREF(int32_t, TEAMS + TEAMS_BASE) = 0;
    GREF(uint16_t, moby_of(0) + MOBY_CLASS) = 0x0CBE;
    /* mp_node_update publishes the base bars in the team record. */
    GREF(float, TEAMS + 0x148u) = 100;
    decide();
    assert(mind.task == TASK_CRANK);
    GREF(float, TEAMS + 0x148u) = 80;
    mind.tick += 45;
    mind_goal();
    assert(mind.task == TASK_GUARD && mind.object == moby_of(0));
}

/* Places both flags on their stands, without nodes. */
static void flags(void) {
    begin(0);
    mind.mode = MODE_CTF;
    GREF(uint16_t, moby_of(0) + MOBY_CLASS) = 0x1C31;
    GREF(uint16_t, moby_of(1) + MOBY_CLASS) = 0x1C2F;

    /* flag_is_at_home checks the stand position and the carrier slot. */
    for (int i = 0; i < 2; i++) {
        memcpy(G(variables_of(i)), G(moby_of(i) + MOBY_POSITION), 3 * sizeof(float));
        GREF(int32_t, variables_of(i) + 0x10u) = -1;
    }
}

/* Checks both roles for every team size, including a lone raider. */
static void test_flag_roles(void) {
    /* Half a full room can have twelve bots. */
    for (int size = 1; size <= 12; size++) {
        int guards = 0;
        int groups[3] = {0};

        /* Give each bot the same view from the start. */
        for (int rank = 0; rank < size; rank++) {
            flags();
            mind.team_size = size;
            mind.rank = rank;
            decide();
            assert(
                (mind.task == TASK_GUARD && mind.object == moby_of(0))
                || (mind.task == TASK_FETCH && mind.object == moby_of(1))
            );
            guards += mind.task == TASK_GUARD;
            assert(mind.route.raid == (mind.task == TASK_FETCH));

            if (mind.route.raid) {
                assert(mind.route.flank >= -1 && mind.route.flank <= 1);
                groups[mind.route.flank + 1]++;
            }
        }

        assert(guards <= size / 3 && (size < 3 || guards > 0));

        /* No solo trip unless there is only one bot. */
        for (int group = 0; group < 3; group++) {
            assert(groups[group] <= 3 && (size == 1 || groups[group] != 1));
        }
    }
}

/* A drop waits for a possible delayed scoreboard update. */
static void test_flag_log(void) {
    flags();
    GREF(gaddr, MODE + 0x210u) = TEAMS;
    GREF(gaddr, HERO + HERO_FLAG) = moby_of(1);
    mind_flag_events();
    mind_flag_events();
    assert(events == 1 && strstr(last_line, "flag taken"));
    GREF(gaddr, HERO + HERO_FLAG) = 0;
    mind_flag_events();
    mind.tick += SECONDS(1);
    mind_flag_events();
    assert(events == 2 && strstr(last_line, "flag dropped"));

    GREF(gaddr, HERO + HERO_FLAG) = moby_of(1);
    mind_flag_events();
    GREF(gaddr, HERO + HERO_FLAG) = 0;
    mind_flag_events();
    GREF(int32_t, TEAMS + 8)++;
    mind.tick++;
    mind_flag_events();
    assert(events == 4 && strstr(last_line, "flag captured"));
}

/* Checks escort, theft beside the stand, a dropped flag and its return. */
static void test_flag_carrier(void) {
    flags();
    GREF(int32_t, variables_of(1) + 0x10u) = SLOT + 1;
    decide();
    assert(mind.task == TASK_GUARD && mind.object == moby_of(1));

    GREF(gaddr, HERO + HERO_FLAG) = moby_of(1);
    GREF(int32_t, variables_of(1) + 0x10u) = SLOT;
    mind_goal();
    assert(mind.task == TASK_CARRY);
    GREF(int32_t, variables_of(0) + 0x10u) = SLOT + 1;
    mind_goal();
    assert(mind.task == TASK_GUARD);

    /* The thief dropped it well outside the stand. */
    GREF(int32_t, variables_of(0) + 0x10u) = -1;
    GREF(float, moby_of(0) + MOBY_POSITION) += 5;
    decide();
    assert(mind.task == TASK_FETCH && mind.object == moby_of(0));
    GREF(float, moby_of(0) + MOBY_POSITION) -= 5;
    mind_goal();
    assert(mind.task == TASK_CARRY && mind.goal[0] == GREF(float, variables_of(0)));
}

/* Checks that the retreat leaves a tempting gun alone to reach health. */
static void test_deathmatch(void) {
    begin(0);
    mind.mode = MODE_DEATHMATCH;
    /* A weapon box and a health box in pickup_update's open state. */
    GREF(uint16_t, moby_of(0) + MOBY_CLASS) = 0x1ABA;
    GREF(int32_t, variables_of(0) + 0x7Cu) = WEAPON_ROCKET;
    GREF(uint16_t, moby_of(1) + MOBY_CLASS) = 0x1AF2;
    GREF(uint8_t, moby_of(0) + 0x20u) = 4;
    GREF(uint8_t, moby_of(1) + 0x20u) = 4;
    decide();
    assert(mind.task == TASK_FETCH && mind.object == moby_of(0));

    /* One fifth of full health. */
    mind.health = 3;
    mind_flee(beyond);
    assert(mind.task == TASK_FETCH && mind.object == moby_of(1));
}

/* Puts a vehicle in reach of a healthy bot at the beginning of a long trip. */
static void offer_vehicle(int type) {
    static const struct mind_traits skilled = {.boots = 1, .half_view = 1};

    begin(0);
    mind.traits = &skilled;
    mind.teams_play = 1;
    mind.team_size = 2;
    mind.goal[0] = 80;
    mind.task_until = mind.tick + SECONDS(20);
    GREF(int32_t, CAR_COUNT) = 1;
    /* vehicle_update_seats offers a live vehicle within a few steps. */
    GREF(gaddr, CAR + 0x2D0u) = moby_of(0);
    GREF(int16_t, CAR + 0x2FCu) = (int16_t)type;
    GREF(float, CAR + 0x308u) = 100;
    GREF(float, moby_of(0) + MOBY_POSITION) = 2;
}

/* Puts another player on foot at x, visible to the team on radar. */
static void teammate(int slot, float x) {
    struct mind_foe* f = &mind.foes[slot];

    f->hero = DRIVER;
    f->friend_of = f->alive = 1;

    /* This player stays still. */
    for (int i = 0; i < MIND_TRAIL; i++) {
        f->trail[i][0] = x;
    }
}

/* Use the map 40 pass-by and stand positions on the test's flat floor. The
 * slider is outside the old ten-unit scan, off to the side of the flag route. */
static void test_pass_by(void) {
    const float stands[2][3] = {{219, 254, 200}, {580, 275, 200}};
    const float slider[3] = {341, 305, 200};
    const float player[3] = {337, 318, 200};

    flags();
    mind.teams_play = 1;
    mind.team_size = 12;
    mind.rank = 4;
    memcpy(mind.at, player, sizeof player);

    for (int i = 0; i < 2; i++) {
        memcpy(G(variables_of(i)), stands[i], sizeof stands[i]);
        memcpy(G(moby_of(i) + MOBY_POSITION), stands[i], sizeof stands[i]);
    }

    GREF(int32_t, CAR_COUNT) = 1;
    GREF(gaddr, CAR + 0x2D0u) = moby_of(2);
    GREF(float, CAR + 0x308u) = 100;
    GREF(uint32_t, CAR + 0x2F8u) = 0x8000508;
    GREF(uint16_t, moby_of(2) + MOBY_CLASS) = 0x107C;
    GREF(uint8_t, moby_of(2) + 0x20u) = 1;
    memcpy(G(moby_of(2) + MOBY_POSITION), slider, sizeof slider);
    memcpy(G(CAR + 0x290u), slider, sizeof slider);
    decide();
    assert(mind.route.raid && mind.goal[0] == stands[1][0]);
    assert(mind.ride.seat == CAR && mind.move[1] < -0.9f);

    /* The same stop would lose time if the flag were already close. */
    mind.goal[0] = 360;
    mind.goal[1] = 318;
    assert(!mind_board());
}

/* Places one captured node on the flag road and one neutral node on a flank.
 * The two original node slots hold flags, so the wheels follow the new nodes. */
static void forward_spawn(int rank) {
    flags();
    mind.team_size = 4;
    mind.rank = rank;
    mind.daring = 0;
    mind.teams_play = 1;
    mind.at[0] = 60;
    GREF(float, variables_of(1)) = GREF(float, moby_of(1) + MOBY_POSITION) = 260;

    /* The second node is a hundred units off the road. */
    for (int i = 0; i < NODES; i++) {
        const int node = NODES + i, crank = 2 * NODES + i;
        const float place[3] = {60, i ? 100 : 0, 0};

        GREF(uint16_t, moby_of(node) + MOBY_CLASS) = NODE_CLASS;
        GREF(int32_t, variables_of(node) + NODE_INDEX) = i;
        GREF(int32_t, variables_of(node) + NODE_CRANK) = crank;
        GREF(uint16_t, moby_of(crank) + MOBY_CLASS) = CRANK_CLASS;
        GREF(gaddr, moby_of(crank) + MOBY_VARIABLES) = variables_of(crank);
        GREF(int32_t, variables_of(crank) + CRANK_HOLDER) = -1;
        memcpy(G(moby_of(node) + MOBY_POSITION), place, sizeof place);
        memcpy(G(moby_of(crank) + MOBY_POSITION), place, sizeof place);
        *owner_of(i) = i ? -1 : mind.team;
    }
}

/* Checks that a partner, a threat or the five-second deadline releases a respawn wave. */
static void test_wave(void) {
    forward_spawn(1);
    assert(mind_spawn_node() == 0);
    decide();
    assert(mind.route.raid && mind.route.flank == -1 && mind.move[0] == 0);
    /* A new arrival releases the pair. */
    teammate(2, 61);
    mind.foes[2].here_since = mind.tick + 1;
    tick();
    assert(mind.move[0] > 0);

    forward_spawn(1);
    assert(mind_spawn_node() == 0);
    /* The sentry already at the post is no reason to set out alone. */
    teammate(3, 62);
    decide();
    play(SECONDS(5) - 1);
    assert(mind.at[0] == 60);
    tick();
    assert(mind.at[0] > 60);

    forward_spawn(1);
    assert(mind_spawn_node() == 0);
    decide();
    mind.foe = 0;
    tick();
    assert(mind.move[0] > 0);

    /* A teammate running ahead can be caught without waiting for a third. */
    forward_spawn(1);
    assert(mind_spawn_node() == 0);
    teammate(2, 68);
    decide();
    assert(mind.move[0] == 0);
    mind.foes[2].trail[(mind.tick + 1) % MIND_TRAIL][0] = 70;
    tick();
    assert(mind.move[0] > 0);
}

/* Checks that a guard moves out, escorts a carrier and pursues a thief.
 * During a double theft the scout helps recover the flag and the carrier waits off the stand. */
static void test_support(void) {
    forward_spawn(3);
    assert(mind_spawn_node() == -1);
    decide();
    assert(mind.task == TASK_GUARD && mind.object == moby_of(NODES));
    GREF(int32_t, variables_of(1) + 0x10u) = SLOT + 1;
    decide();
    assert(mind.task == TASK_GUARD && mind.object == moby_of(1));
    GREF(int32_t, variables_of(0) + 0x10u) = SLOT + 2;
    decide();
    assert(mind.task == TASK_FETCH && mind.object == moby_of(0));
    mind.rank = 0;
    decide();
    assert(mind.task == TASK_FETCH && mind.object == moby_of(0));

    GREF(gaddr, HERO + HERO_FLAG) = moby_of(1);
    GREF(int32_t, variables_of(1) + 0x10u) = SLOT;
    decide();
    assert(mind.task == TASK_GUARD && mind.goal[0] == 60);
    GREF(int32_t, variables_of(0) + 0x10u) = -1;
    mind_goal();
    assert(mind.task == TASK_CARRY && mind.goal[0] == 10);
}

/* Checks the scout's second trip to a side node and its newly available ship. */
static void test_ship_route(void) {
    forward_spawn(0);
    mind.fallen[mind.slot].tick = mind.tick;
    decide();
    assert(mind.route.raid);

    /* A ship pad close to the side node, currently locked to the enemy. */
    const float pad[3] = {62, 100, 0};
    GREF(int32_t, CAR_COUNT) = 1;
    GREF(gaddr, CAR + 0x2D0u) = moby_of(6);
    GREF(int16_t, CAR + 0x2FCu) = 1;
    GREF(float, CAR + 0x308u) = 100;
    GREF(uint32_t, CAR + 0x2F8u) = 0x600;
    memcpy(G(CAR + 0x290u), pad, sizeof pad);
    memcpy(G(moby_of(6) + MOBY_POSITION), pad, sizeof pad);
    decide();
    assert(mind.task == TASK_CRANK && mind.goal[1] == 100 && !mind.ride.seat);

    /* When the node changes hands the normal seat planner can press Triangle. */
    *owner_of(1) = mind.team;
    mind.at[1] = 100;
    GREF(uint32_t, CAR + 0x2F8u) = 0x500;
    decide();
    assert(mind.route.raid && mind.use && mind.ride.seat == CAR);
}

/* Checks that a straight crossing permits a boot charge and a gap forbids it. */
static void test_charge(void) {
    static const struct mind_traits skilled = {.boots = 1};

    /* Compare the same stretch with and without the gap. */
    for (int path = 1; path <= 2; path++) {
        flags();
        mind.traits = &skilled;
        crossing = path;
        /* Equipped Charge Boots (seen in game code: hero_attack_input_mp). */
        GREF(int32_t, HERO + 0x18D4u) = 15;
        decide();
        assert(mind.route.raid && mind.charge == (path == 1));
    }
}

/* The leading raider waits near home for a partner, with a hard deadline. */
static void test_rally(void) {
    flags();
    mind.team_size = 3;
    mind.at[0] = 15;
    teammate(2, 0);
    decide();
    assert(mind.route.raid && mind.move[0] == 0);
    teammate(2, 12);
    tick();
    assert(mind.move[0] > 0);

    /* Even if the partner goes back, the group cannot wait forever. */
    teammate(2, 0);
    play(SECONDS(2));
    assert(mind.move[0] > 0);
}

/* Replay the same team from each slot. Even the nearest player has a walk of
 * over sixty units to a slider hidden behind a wall on its spawn pad. */
static void test_team_ride(void) {
    int takers = 0;

    for (int slot = 0; slot < 12; slot++) {
        offer_vehicle(0);
        mind.slot = mind.rank = slot;
        mind.team_size = 12;
        mind.at[0] = (float)slot;
        mind.goal[0] = 240;
        mind.yaw = (float)M_PI;
        hidden = 1;
        /* Map 40's idle slider. st=1 is the moby state at 0x20. */
        GREF(uint16_t, moby_of(0) + MOBY_CLASS) = 0x107C;
        GREF(uint8_t, moby_of(0) + 0x20u) = 1;
        GREF(uint32_t, CAR + 0x2F8u) = 0x8000508;
        GREF(float, CAR + 0x290u) = GREF(float, moby_of(0) + MOBY_POSITION) = 80;

        for (int i = 0; i < 12; i++) {
            if (i != slot) {
                teammate(i, (float)i);
            }
        }

        mind_goal();

        /* Everyone else continues towards the original objective. */
        if (!mind.ride.seat) {
            assert(!mind.use && slot != 11);
            continue;
        }

        assert(mind.move[0] > 0 && !mind.use && slot == 11);
        mind.task_until = mind.tick + 1;

        /* Walk through ordinary planning ticks, even past a task expiry. */
        for (int i = 0; i < SECONDS(12) && !mind.use; i++) {
            tick();
        }

        assert(mind.use && mind.at[0] > 75 && mind.goal[0] == 240);
        GREF(gaddr, CAR + 0x2D8u) = HERO;
        GREF(gaddr, HERO + HERO_VEHICLE) = CAR;
        assert(mind_drive() && mind.ride.current == CAR);
        assert(events == 1 && strstr(last_line, "vehicle enter index=0 type=0 seat=driver"));
        takers++;
    }

    assert(takers == 1);
}

/* Checks the actual seat exclusions, a nearer human and a friendly driver's gun. */
static void test_seats(void) {
    offer_vehicle(0);
    /* A moved vehicle behind a wall is unknown. */
    GREF(float, CAR + 0x290u) = 50;
    hidden = 1;
    assert(!mind_board());
    hidden = 0;
    GREF(gaddr, HERO + HERO_FLAG) = moby_of(1);
    assert(!mind_board());
    GREF(gaddr, HERO + HERO_FLAG) = 0;
    GREF(uint32_t, CAR + 0x2F8u) = 0x8000608;
    assert(!mind_board());
    GREF(uint32_t, CAR + 0x2F8u) = 0x8000000;
    teammate(0, 1);
    assert(!mind_board());
    teammate(0, 0);
    assert(!mind_board());
    teammate(0, -1);

    /* Only these class bytes skip the game's seat update. */
    const int blocked[] = {7, 8, 10};

    for (int i = 0; i < 3; i++) {
        GREF(uint8_t, moby_of(0) + 0xBCu) = (uint8_t)blocked[i];
        assert(!mind_board());
    }

    GREF(uint8_t, moby_of(0) + 0xBCu) = 1;
    /* A teleporter has the prompt until the hero steps off it. */
    GREF(gaddr, HERO + 0x2CCu) = moby_of(1);
    GREF(uint16_t, moby_of(1) + MOBY_CLASS) = 0x10C3;
    assert(mind_board() && !mind.use);
    GREF(gaddr, HERO + 0x2CCu) = 0;
    assert(mind_board() && mind.use);

    /* Yield to a human who arrived before the game accepted the request. */
    mind.use = 0;
    teammate(0, 1);
    assert(!mind_board() && !mind.use && !mind.ride.seat);

    offer_vehicle(1);
    mind.rank = 1;
    mind.task_until = 0;
    /* A gunner joins a friendly driver without waiting to see a foe. */
    GREF(gaddr, CAR + 0x2D8u) = DRIVER;
    GREF(int32_t, DRIVER + 0x2548u) = 1;
    assert(!mind_board());
    GREF(int32_t, DRIVER + 0x2548u) = 0;
    GREF(uint32_t, CAR + 0x2F8u) = 0x100000;
    assert(!mind_board());
    GREF(uint32_t, CAR + 0x2F8u) = 0x1000000;
    GREF(float, moby_of(0) + MOBY_POSITION) = 4;
    assert(mind_board() && mind.use);
}

/* Checks acceleration, climb, one reverse attempt and the actual exit. */
static void test_ride(void) {
    for (int type = 0; type <= 1; type++) {
        offer_vehicle(type);
        corner = hidden = 1;
        mind.at[2] = 10;
        GREF(gaddr, CAR + 0x2D8u) = HERO;
        GREF(gaddr, HERO + HERO_VEHICLE) = CAR;
        assert(mind_drive() && mind.jump);
        assert(type == 1 ? mind.move[1] < 0 : mind.move[0] < 0);
        mind.tick += SECONDS(3);
        mind.jump = 0;
        assert(mind_drive() && !mind.use && !mind.jump);
        assert(type == 1 ? mind.move[1] > 0 : mind.wrench);
        mind.tick += SECONDS(4);
        assert(mind_drive() && mind.use);
        GREF(gaddr, HERO + HERO_VEHICLE) = 0;
        mind.use = 0;
        assert(!mind_drive() && !mind_board());
        assert(events == 2 && strstr(last_line, "reason=stuck"));
    }

    offer_vehicle(0);
    GREF(gaddr, CAR + 0x2D8u) = HERO;
    GREF(gaddr, HERO + HERO_VEHICLE) = CAR;
    assert(mind_drive());
    mind.tick += SECONDS(1);
    GREF(float, moby_of(0) + MOBY_POSITION) = mind.at[0] = 74;
    assert(mind_drive() && mind.use);
    GREF(gaddr, HERO + HERO_VEHICLE) = 0;
    assert(!mind_drive() && strstr(last_line, "reason=goal distance=72.0"));
}

/* A gunner or turret operator fires on sight, then leaves a damaged seat. */
static void test_mounted_gun(void) {
    /* The two passenger seats and the manned turret. */
    for (int type = 0; type <= 2; type++) {
        offer_vehicle(type);
        GREF(gaddr, CAR + 0x2D8u) = type == 2 ? HERO : DRIVER;
        GREF(gaddr, CAR + 0x2DCu) = type == 2 ? 0 : HERO;
        GREF(gaddr, HERO + HERO_VEHICLE) = CAR;
        mind.foe = 0;
        mind.foes[0].place[0] = 10;
        assert(mind_drive() && !mind.fire);
        mind.foes[0].visible = 1;
        mind.tick++;
        assert(mind_drive() && mind.fire && !mind.jump);
        /* Only a tenth of the original health remains. */
        GREF(float, CAR + 0x308u) = 10;
        mind.tick += MIND_SECOND - 1;
        assert(mind_drive() && mind.use);
    }
}

int main(void) {
    openrac_guest_base = calloc(1, MEMORY);
    assert(openrac_guest_base != NULL);

    for (int team = 0; team < 2; team++) {
        check_turns(team);
        check_stuck(team);
    }

    test_seats();
    test_team_ride();
    test_pass_by();
    test_ride();
    test_mounted_gun();
    test_broken_pad();
    test_spread();
    test_generator();
    test_base_alarm();
    test_flag_roles();
    test_rally();
    test_wave();
    test_support();
    test_ship_route();
    test_charge();
    test_flag_log();
    test_flag_carrier();
    test_deathmatch();
    check_slow();
    check_stops();
    check_no_capture();
    check_turned_back();
    check_flees();
    check_wall();

    for (unsigned start = 0; start < PRESS_TICKS; start++) {
        check_teleporter(SECONDS(10) + start);
    }

    free(openrac_guest_base);

    return 0;
}
