/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: Modtopia mods (.pkmod, the mods Recompia and Pokopia Native run) on the PS5: gfx-bridge/mods.c is the host
 * (third_party/modtopia's core does the rest), gfx-bridge/mod_elf.c loads a mod's linux-x64 library. Game 3.0.0 only: its
 * main is built with the mods' hook points (ps5/builder/mods300.sites, gfx-bridge/mod_hooks300.inc). */
#ifndef POKOPIA_MODS_H
#define POKOPIA_MODS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hid.h"

typedef struct Ctx Ctx;

#define POKOPIA_MODS_DIR "/data/pokopia/mods"

/* True while a mod hides the game's 2D (Modtopia's ui_visible; loader_native.c leaves those draws out). */
extern volatile bool pokopia_mods_ui_hidden;
/* True while mods run (set by pokopia_mods_start); everything below is cheap and does nothing while false. */
extern volatile bool pokopia_mods_active;

/* Scans POKOPIA_MODS_DIR and starts the mods for this game version (before the game runs). The log says what ran. */
void pokopia_mods_start(const char *game_version, const char *build_id);
/* Whether game 3.0.0's main has a mods' stop at this address: 0 no, POKOPIA_MODS_POINT_SHARED (one of the port's own sites
 * is there too) or POKOPIA_MODS_POINT_OWN (none is: the port's hook checks can be skipped). */
enum { POKOPIA_MODS_POINT_SHARED = 1, POKOPIA_MODS_POINT_OWN = 2 };
int pokopia_mods_point(uint64_t address);
/* At a stop the game reaches (nx_site_midhook / nx_hook_entry, the 3.0.0 address): 1 when a mod handled it and the game
 * function must return now. */
int pokopia_mods_hook(Ctx *context, uint64_t address);
/* The registers of the game thread that is in the runtime now (dispatch_graphics), for guest calls from events. */
void pokopia_mods_note_thread(Ctx *context);
/* Once a game frame, at its present, on the game's thread. */
void pokopia_mods_frame(void);
/* The player's input on its way to the game: kept for pad_read, then the mods' blocks and added input applied. */
void pokopia_mods_pad(HznHidPad *pad);

/* Questions mods ask (yes / no): loader_native.c shows one when the player is free and passes the answer. */
bool pokopia_mods_question_take(char *title, size_t title_room, char *message, size_t message_room);
void pokopia_mods_question_answer(int yes);
/* A mod asked for the game to end (and the player agreed, when asked): the present loop ends it. */
bool pokopia_mods_quit_requested(void);
/* loader_native.c: the on-screen keyboard for a mod's question, from any thread but the game's; blocks until closed.
 * True with the text when the player confirmed. */
bool pokopia_mods_keyboard(const char *title, const char *initial, unsigned max_length, char *out, size_t room);

/* Port settings > Game > Mods: copies .pkmod files from a USB drive (the top or a Pokopia or Pokopia/mods folder) into
 * POKOPIA_MODS_DIR, checking each is a mod for this port. Returns how many were imported (0: none found, -1: none usable);
 * message says what happened, or where to put them. */
int pokopia_mods_import(char *message, size_t room);
/* How many .pkmod files are in POKOPIA_MODS_DIR, and how many run now. */
unsigned pokopia_mods_installed(void);
unsigned pokopia_mods_running(void);
/* Link Play: the mods that change gameplay (scope "all") as they started, "id@version" in sorted order; NULL past the
 * last. Everyone in a room must run the same ones. */
const char *pokopia_mods_gameplay(unsigned i);

/* --- Port settings > Game > Mods: the Mods page (osk.c). Rows are the mods the loader found at this start, in its order.
 * Calls from the menu's thread; setting changes reach a running mod on the game's thread at its next frame. --- */
typedef struct {
    char name[64], version[24];
    char status[32];   /* On, Off, Needs your OK, Not for this game, Error, On next start, Off next start */
    char detail[300];  /* the description, then why it is off or broken */
    bool on;           /* the player's switch */
    bool new_code;     /* held: its code was not allowed yet */
    unsigned settings; /* how many settings it shows */
} PokopiaModRow;
unsigned pokopia_mods_list_count(void);
bool pokopia_mods_list_row(unsigned i, PokopiaModRow *row);
/* Switches a mod on or off (from the next start). message says what happened; true when it changed. */
bool pokopia_mods_list_switch(unsigned i, char *message, size_t room);
/* Allows a held mod's new code and switches it on (from the next start). */
bool pokopia_mods_list_allow(unsigned i);
/* A switch or allowed code differs from what runs now: the game needs a restart to apply it. */
bool pokopia_mods_restart_pending(void);
/* A mod's settings: label and value as shown; kind is 1 bool, 2 number, 3 choice, 4 text, 5 key, 6 button. */
bool pokopia_mods_setting_row(unsigned mod, unsigned i, char *label, size_t label_room, char *value, size_t value_room,
                              int *kind, bool *restart);
/* Left (-1), Right (+1), or A (0: a bool flips, a choice moves on, a button is pressed, text opens the keyboard). */
void pokopia_mods_setting_change(unsigned mod, unsigned i, int step);
/* A setting's description (for the line under the list), "" when none. */
const char *pokopia_mods_setting_description(unsigned mod, unsigned i);
/* The game version mods run for ("3.0.0" or "2.0.1"). */
const char *pokopia_mods_game(void);
/* Restarts the game (the title starts again); false when it could not. */
bool pokopia_mods_relaunch(void);

/* --- the mod hub (the Modtopia hub's list, the mods this port can run for this game version) --- */
typedef struct {
    char name[80], version[32];
    char status[24];  /* Get, Update, Installed, Downloading..., Next start, Failed: retry */
    char detail[600]; /* description, authors, size, what it can do, why the download failed */
} PokopiaHubRow;
void pokopia_hub_open(void);                         /* fetches the list (again, after a failure) */
int pokopia_hub_state(char *message, size_t room);    /* 0 not asked, 1 loading, 2 ready, 3 failed (message: why) */
unsigned pokopia_hub_count(void);
bool pokopia_hub_row(unsigned i, PokopiaHubRow *row);
void pokopia_hub_get(unsigned i);                     /* downloads and installs it, on a thread */
bool pokopia_hub_downloaded(void);                    /* a mod was installed from the hub in this run */
extern unsigned pokopia_hub_seq;                      /* counts the list's and downloads' changes (the menu redraws) */

#endif
