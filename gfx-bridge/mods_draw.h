/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: what Modtopia mods draw over the picture (draw_line / draw_rect / draw_text, API 0.10) and their colour matrix
 * (API 0.2). Mods add shapes on game threads during a frame; the present takes them once (shown with the next picture,
 * then forgotten) and blends them in with gfx-bridge/shaders/mods_overlay.comp. */
#ifndef POKOPIA_MODS_DRAW_H
#define POKOPIA_MODS_DRAW_H

#include <stdbool.h>
#include <stdint.h>

enum { POKOPIA_MODS_LAYER_WIDTH = 1920, POKOPIA_MODS_LAYER_HEIGHT = 1080 };

/* From mods.c's backend: coordinates in the game's 2D space of 1920 by 1080, colours 0xRRGGBBAA. 0 when taken. */
int pokopia_mods_draw_line(float x0, float y0, float x1, float y1, float width, uint32_t rgba);
int pokopia_mods_draw_rect(float x, float y, float w, float h, uint32_t rgba);
int pokopia_mods_draw_text(float x, float y, float size, uint32_t rgba, const char *text);
void pokopia_mods_set_color_matrix(const float *m12); /* NULL: none */

/* For the present (live_present.c): fills layer (POKOPIA_MODS_LAYER_WIDTH x _HEIGHT premultiplied RGBA8, the buffer of
 * this present slot, which kept what it last held) with the shapes drawn since the last call, and gives the part of the
 * layer that changed or holds anything (to blend) as x0, y0, x1, y1 (x1 = 0: nothing). slot: which of `slots` buffers. */
void pokopia_mods_draw_take(uint32_t *layer, unsigned slot, unsigned slots, uint32_t rect[4]);
/* The colour matrix to apply, if any. */
bool pokopia_mods_color_matrix(float m12[12]);

#endif
