/* SPDX-License-Identifier: GPL-3.0-or-later */
/* R92: the port's own settings (not the game's), changed in the port menu
 * (hold the touch pad) and kept in /data/pokopia/port-settings.ini. */
#ifndef POKOPIA_PORT_SETTINGS_H
#define POKOPIA_PORT_SETTINGS_H

#include <stdatomic.h>
#include <stdbool.h>

enum { POKOPIA_PROMPTS_PLAYSTATION, POKOPIA_PROMPTS_NINTENDO, POKOPIA_PROMPTS_XBOX }; /* Xbox: 1.5.1, issue #16 */
enum { POKOPIA_CONFIRM_CIRCLE, POKOPIA_CONFIRM_CROSS };
enum { POKOPIA_UPSCALER_FSR, POKOPIA_UPSCALER_BILINEAR };
enum { POKOPIA_SHARPNESS_LEVELS = 5 };
enum { POKOPIA_RUMBLE_HIGH, POKOPIA_RUMBLE_MEDIUM, POKOPIA_RUMBLE_LOW, POKOPIA_RUMBLE_LEVELS };

enum { POKOPIA_FRAMEGEN_OFF, POKOPIA_FRAMEGEN_MIHAWK, POKOPIA_FRAMEGEN_LOSSLESS, POKOPIA_FRAMEGEN_KINDS };

typedef struct {
    bool fps_counter;   /* FPS counter, top right */
    bool debug_info;    /* the developer box, top left */
    unsigned prompts;   /* button glyphs: PlayStation, the game's Nintendo ones, or Xbox (labelled by position) */
    unsigned confirm;   /* the PlayStation button that acts as A: Circle (right) or Cross (bottom) */
    unsigned frame_cap; /* 60, 30, or 0: uncapped (up to the display's refresh, 120 Hz where it runs at 120) */
    unsigned upscaler;  /* FSR 1 or bilinear */
    unsigned sharpness; /* FSR sharpening, 0 (soft) to 4 (sharpest) */
    unsigned render_height; /* the game's internal render height: 720, 900, 1080 (native), 1296 or 1440
                             * (experimental); read at boot, so a change applies after a restart. 1296p holds
                             * 60 fps where 1440p is GPU-limited (55-57 fps outdoors, 2026-12-03) */
    bool anonymous_logs; /* send anonymous status, logs and thumbnails (gfx-bridge/telemetry.c); on by default */
    bool link_play;      /* Link Play over the internet through Recompia's public relay (gfx-bridge/linkplay.c); on
                          * by default (internet_link_play in the ini; Port settings > Link Play) */
    unsigned frame_generation; /* 1.3.3: a frame made between every two (gfx-bridge/live_present.c): 60 fps shown as
                                * 120, 30 as 60; with FSR, on a display at least twice the cap. Off by default.
                                * POKOPIA_FRAMEGEN_MIHAWK (1, the 1.3.3 "on") or, since 1.5.0, POKOPIA_FRAMEGEN_LOSSLESS:
                                * Lossless Scaling's LSFG 3.1 with the player's own Lossless.dll (lsfg_glue.cpp) */
    unsigned speaker_volume; /* 1.3.12: Pokémon sounds (their cry when you talk to them, the "talk to" chime, the call
                              * for attention) on the DualSense speaker instead of the TV: 0 off, 25, 50, 75 or 100
                              * (percent; default 100) */
    unsigned rumble;         /* 1.3.12: vibration strength, POKOPIA_RUMBLE_HIGH (as before, default), MEDIUM or LOW */
} PokopiaSettings;

extern PokopiaSettings pokopia_settings;
/* Set while Lossless frame generation is chosen but could not start (no usable Lossless.dll; gfx-bridge/live_present.c). */
extern bool pokopia_lsfg_missing;
/* The render height this run actually uses (set at boot). */
extern unsigned pokopia_render_height_running;
bool pokopia_settings_render_height_valid(unsigned height);
bool pokopia_settings_speaker_valid(unsigned volume);
/* Advanced whenever the prompts or confirm setting changes: the textures
 * carrying button glyphs are uploaded again with the matching patch. */
extern atomic_uint pokopia_glyph_generation;

void pokopia_settings_defaults(PokopiaSettings *settings);
/* Missing or unreadable file: defaults. Unknown keys and bad values are ignored. */
void pokopia_settings_load(PokopiaSettings *settings, const char *path);
bool pokopia_settings_save(const PokopiaSettings *settings, const char *path);
/* FSR RCAS sharpness in stops below the maximum for a level. */
float pokopia_settings_rcas_stops(unsigned level);

#endif
