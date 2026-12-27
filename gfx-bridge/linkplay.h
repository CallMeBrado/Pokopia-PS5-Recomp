/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Link Play over the internet: the process's co-op node (third_party/pokopia-coop), made the first time the
 * game opens Link Play while Port settings > Link Play is on. It goes through Recompia's public relay (with
 * Recompia's permission, https://github.com/Dittobyte/Recompia/issues/1180), whose room list is the game's
 * own Visit a Friend; the game's Link Code keeps a room private. horizon/ldn.c and horizon/bsd_ssl.c call it. */
#ifndef POKOPIA_LINKPLAY_H
#define POKOPIA_LINKPLAY_H

#include "coop.h"

typedef struct {
    void (*log)(const char *line);  /* one line, no newline; called from the module's thread too */
    void (*state_changed)(void);    /* signal ldn:u's state-change event */
    const char *(*build)(void);     /* the running game's main build ID (hex); peers must have the same one */
} PokopiaLinkPlayHooks;

void pokopia_linkplay_init(const PokopiaLinkPlayHooks *hooks);
/* The node, made on first call while Link Play is on in Port settings; NULL while it is off (and before). */
coop_node *pokopia_linkplay_node(void);
/* The node if one was made; never makes one (the game's sockets). */
coop_node *pokopia_linkplay_current(void);

#endif
