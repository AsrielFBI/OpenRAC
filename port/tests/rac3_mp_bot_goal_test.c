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
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "mp_bot_mind.h"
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

/* ---- The rest of the game and of the bot ---- */

int openrac_game_loaded_overlay(void) {
    return MAP;
}

gaddr openrac_relocate_level_data(int from, gaddr address) {
    (void)from;
    return address;
}

gaddr mp_map_moby(int map, unsigned index, int cls) {
    assert(map == MAP && cls == 0);
    return index < 2 * NODES ? moby_of((int)index) : 0;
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

void mp_nav_avoid(const float place[3], float radius) {
    (void)place;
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
int mp_nav_way(const float from[3], const float to[3], struct mp_nav_point* out) {
    int length = 0;

    memset(out, 0, 2 * sizeof *out);

    /* The way ends at the foot of the wall, where the bot stands. */
    if (wall.on && to[2] > from[2] + 1) {
        return 0;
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
    mind.tick = MIND_SECOND;
    mind.hero = HERO;
    mind.slot = SLOT;
    mind.team = team;
    mind.mode = MODE_SIEGE;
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

int main(void) {
    openrac_guest_base = calloc(1, MEMORY);
    assert(openrac_guest_base != NULL);

    for (int team = 0; team < 2; team++) {
        check_turns(team);
        check_stuck(team);
    }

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
