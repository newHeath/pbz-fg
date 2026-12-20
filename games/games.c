/* games.c - the list of game profiles. SPDX-License-Identifier: GPL-3.0-or-later */
#include "../common/ng_game.h"

extern const struct ng_game ng_game_pbz;

const struct ng_game *const ng_games[] = { &ng_game_pbz };
const unsigned ng_game_count = sizeof ng_games / sizeof ng_games[0];
