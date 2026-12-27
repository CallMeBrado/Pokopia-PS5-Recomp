/* SPDX-License-Identifier: GPL-3.0-or-later */
/* R86: on-screen keyboard in the style of the Switch's software keyboard,
 * drawn by the port and driven by the pad. It stands in for the swkbd library
 * applet (horizon/applet.c) when the game asks for text. */
#ifndef POKOPIA_OSK_H
#define POKOPIA_OSK_H

#include <stdbool.h>
#include <stdint.h>

enum { POKOPIA_OSK_TEXT = 128, POKOPIA_OSK_TITLE = 128 };

typedef struct {
    char text[POKOPIA_OSK_TEXT + 1]; /* ASCII */
    unsigned length, max_length, min_length;
    char title[POKOPIA_OSK_TITLE + 1];
    unsigned row, key;
    bool shift;
    /* auto-repeat of the held direction */
    int held_dx, held_dy;
    uint64_t next_repeat_ms;
} PokopiaOsk;

/* Pad buttons as Switch bits (horizon/hid_ps4.c): A=Circle, B=Cross,
 * X=Triangle, Y=Square, Plus=OPTIONS, Minus=touch pad, d-pad bits 12-15. */
enum {
    POKOPIA_OSK_A = 1u << 0, POKOPIA_OSK_B = 1u << 1, POKOPIA_OSK_X = 1u << 2, POKOPIA_OSK_Y = 1u << 3,
    POKOPIA_OSK_PLUS = 1u << 10, POKOPIA_OSK_MINUS = 1u << 11,
    POKOPIA_OSK_LEFT = 1u << 12, POKOPIA_OSK_UP = 1u << 13, POKOPIA_OSK_RIGHT = 1u << 14, POKOPIA_OSK_DOWN = 1u << 15,
};

typedef enum { POKOPIA_OSK_OPEN, POKOPIA_OSK_DONE, POKOPIA_OSK_CANCELLED } PokopiaOskState;

void pokopia_osk_init(PokopiaOsk *osk, const char *title, unsigned max_length, unsigned min_length);
/* One pad sample (buttons held now, left stick, -32767..32767 with up positive).
 * Sets *changed when the picture must be redrawn. */
PokopiaOskState pokopia_osk_input(PokopiaOsk *osk, uint64_t buttons, uint64_t previous, int lx, int ly,
                                  uint64_t now_ms, bool *changed);

/* Draws the title band (width x top rows) followed by the keyboard panel
 * (width x bottom rows) into one buffer of 4-byte pixels, B,G,R,A when bgra. */
void pokopia_osk_draw(const PokopiaOsk *osk, uint8_t *pixels, unsigned width, unsigned top, unsigned bottom,
                      bool bgra, uint64_t now_ms);

/* R92: the port settings menu (opened by holding the touch pad), drawn in the
 * keyboard's style. It edits a copy of the settings; the caller applies them. */
#include "port_settings.h"
#include "../horizon/save_backup.h"

enum {
    POKOPIA_MENU_FPS, POKOPIA_MENU_DEBUG, POKOPIA_MENU_PROMPTS, POKOPIA_MENU_CONFIRM, POKOPIA_MENU_SPEAKER,
    POKOPIA_MENU_RUMBLE, POKOPIA_MENU_CAP,
    POKOPIA_MENU_FRAMEGEN,
    POKOPIA_MENU_UPSCALER, POKOPIA_MENU_SHARPNESS, POKOPIA_MENU_RESOLUTION, POKOPIA_MENU_LOGS, POKOPIA_MENU_LINKPLAY, POKOPIA_MENU_DLC, POKOPIA_MENU_GAMEFILES, POKOPIA_MENU_UPDATES,
    POKOPIA_MENU_LOSSLESS, /* 1.5.0: import the player's Lossless.dll (gfx-bridge/lsfg_glue.cpp) */
    POKOPIA_MENU_MODS,     /* 1.5.0: import Modtopia mods (.pkmod, gfx-bridge/mods.c) */
    POKOPIA_MENU_DATA,     /* 1.5.1: the data folder, /data/pokopia or the title's own (gfx-bridge/data_root.c) */
    POKOPIA_MENU_SAVES,    /* 1.5.1: go back to a backup of the save (horizon/save_backup.c) */
    POKOPIA_MENU_EMUSAVE,  /* 1.5.3: copy the save of an emulator on this PS5 (horizon/save_backup.c) */
    POKOPIA_MENU_CLOSE, POKOPIA_MENU_ROWS
};
/* 1.5.0: the rows are shown a tab at a time (L1/R1 switch): Graphics, Controls, System, Game. */
enum { POKOPIA_MENU_TABS = 4 };

typedef struct {
    PokopiaSettings values;
    unsigned tab; /* the tab showing; row is one of its rows (or Close) */
    unsigned row;
    int held_dx, held_dy;
    uint64_t next_repeat_ms;
    bool notice;       /* a pop-up is showing (notice_title / notice_text); any button closes it */
    char notice_title[40];
    char notice_text[300]; /* wrapped to the pop-up's width */
    bool notice_shown; /* it was shown in this opening of the menu (once is enough) */
    bool updates;      /* the Updates page is showing (A on Updates); B goes back to the list */
    unsigned scroll;   /* the Updates page's first line of notes */
    bool ask_restart;  /* the pop-up asks to restart into the setup screen (Game files): confirm restarts */
    /* 1.5.0: the Mods page (A on Mods): its list (mods_row, mods_scroll), or one mod's settings (mods_settings: the mod
     * + 1, 0 for the list). B goes back. */
    bool mods;
    unsigned mods_row, mods_scroll;
    unsigned mods_settings, setting_row, setting_scroll;
    bool ask_allow;    /* the pop-up asks to allow mod ask_mod's code: confirm allows it */
    bool ask_relaunch; /* the pop-up asks to restart the game (mods' changes): confirm restarts */
    bool ask_data;     /* with ask_relaunch: confirm also asks for the other data folder at the restart */
    bool ask_save;     /* with ask_relaunch: confirm also asks for the backup save_pick at the restart */
    unsigned save_pick; /* 0: the newest */
    char save_name[24]; /* the one the pop-up asks about */
    bool ask_import;   /* with ask_relaunch: confirm also copies the emulator's save import_save for the restart */
    unsigned import_pick; /* 0: the last played */
    HznFoundSave import_save; /* the one the pop-up asks about */
    unsigned ask_mod;
    bool hub; /* the Mods page's hub list (Get mods): B goes back to the Mods page */
    unsigned hub_row, hub_scroll;
} PokopiaMenu;

/* RESTART_SETUP: the player chose Game files > restart: save the settings, then restart into the setup screen. */
/* 1.5.0: RESTART: the player chose to restart the game (the Mods page): save the settings, then restart it. */
typedef enum { POKOPIA_MENU_OPEN, POKOPIA_MENU_CLOSED, POKOPIA_MENU_RESTART_SETUP, POKOPIA_MENU_RESTART } PokopiaMenuState;
/* The version of the game files in use ("2.0.1", "3.0.0"), set by the store title after the game loads; NULL in a
 * full title, which has no setup screen (the Game files row then does nothing). */
extern const char *pokopia_game_files_version;
/* The game runs from a PC Builder package (no exefs/romfs for the setup screen to check): Game files says to
 * build again instead of restarting into setup. */
extern bool pokopia_game_files_from_package;

void pokopia_menu_init(PokopiaMenu *menu, const PokopiaSettings *settings);
/* Same pad conventions as pokopia_osk_input. A changes the selected value, B,
 * OPTIONS or the touch pad close; *changed is set when values or the
 * selection moved. */
PokopiaMenuState pokopia_menu_input(PokopiaMenu *menu, uint64_t buttons, uint64_t previous, int lx, int ly,
                                    uint64_t now_ms, bool *changed);
/* Draws the whole panel (width x height, 4-byte pixels, B,G,R,A when bgra). */
void pokopia_menu_draw(const PokopiaMenu *menu, uint8_t *pixels, unsigned width, unsigned height, bool bgra);
/* A notice band (width x height, for the top of the screen), text in ASCII. */
void pokopia_notice_draw(const char *text, uint8_t *pixels, unsigned width, unsigned height, bool bgra);
/* 1.3.9: the save request prompt (telemetry.h): the maintainer's message and two buttons, "Send my save" (choice 0)
 * and "Don't send" (choice 1, the one selected first). cross: Cross is the confirm button. */
void pokopia_save_prompt_draw(const char *message, int choice, bool cross, uint8_t *pixels, unsigned width,
                              unsigned height, bool bgra);
/* 1.5.0: the same dialog for any yes/no question (a mod's, Modtopia's ask): choice 0 is `yes`, 1 is `no`. */
void pokopia_question_draw(const char *title, const char *message, const char *yes, const char *no, int choice,
                           bool cross, uint8_t *pixels, unsigned width, unsigned height, bool bgra);

/* The first-launch setup screen (gfx-bridge/setup_screen.c), drawn full screen. */
typedef struct {
    const char *version;
    bool exefs, romfs, ok;      /* the game files found, and whether they are the right ones */
    const char *why;            /* what is wrong with them, or "" */
    const char *address, *code; /* the web page and its code ("" address: no network) */
    bool connected, uploading;
    const char *current;        /* the file being received */
    uint64_t file_done, file_size, batch_done, batch_size;
    unsigned files_done, files_total;
    double speed;               /* bytes a second, averaged; 0 while unknown */
    const char *message;
    bool confirm_cross;         /* the confirm button is Cross (else Circle) */
    bool starting;              /* Start was pressed: "Starting..." */
    const char *save_offer;     /* 1.5.3: a line on an emulator's save found on this PS5, or "" */
    const char *save_button;    /* what Triangle does with it, or "" */
} PokopiaSetupView;
void pokopia_setup_draw(const PokopiaSetupView *view, uint8_t *pixels, unsigned width, unsigned height, bool bgra);

#endif
