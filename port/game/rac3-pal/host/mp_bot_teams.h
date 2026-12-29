/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Bot placement in staging. Each entry is a player, including both players of a shared screen.
 * The room supplies the identities from its own pipes. A name never identifies a bot. */
#ifndef OPENRAC_RAC3_MP_BOT_TEAMS_H
#define OPENRAC_RAC3_MP_BOT_TEAMS_H

/* Team Deathmatch offers eight colours (seen in game code: func_L39_006C1730). */
enum {
    kBotTeams = 8
};

/* A staging seat. */
struct mp_bot_seat {
    int team; /* Zero based, negative for a hole. */
    int bot;  /* Only a confirmed copy can change teams. */
};

/* Fills the smallest side first, keeping the current colour on ties. Zero teams means solo play. */
static inline void mp_bot_balance(struct mp_bot_seat* seats, int width, int teams) {
    int sizes[kBotTeams] = {0};

    /* Solo Deathmatch keeps the individual slot numbers. */
    if (teams < 2 || teams > kBotTeams) {
        return;
    }

    /* Human choices are fixed, even when they leave a team larger than the others. */
    for (int i = 0; i < width; i++) {
        /* Empty and reserved seats have no team. */
        if (!seats[i].bot && (unsigned)seats[i].team < (unsigned)teams) {
            sizes[seats[i].team]++;
        }
    }

    /* Slot order makes a second pass over an unchanged roster a no-op. */
    for (int i = 0; i < width; i++) {
        /* A bot starts with a legal colour from the room. */
        if (!seats[i].bot || (unsigned)seats[i].team >= (unsigned)teams) {
            continue;
        }

        int best = seats[i].team;

        /* Count each bot on its new side before choosing the next one. */
        for (int team = 0; team < teams; team++) {
            /* Keep the current side when it is already a smallest one. */
            if (sizes[team] < sizes[best]) {
                best = team;
            }
        }

        seats[i].team = best;
        sizes[best]++;
    }
}

#endif /* OPENRAC_RAC3_MP_BOT_TEAMS_H */
