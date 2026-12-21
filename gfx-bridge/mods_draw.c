/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: mods' shapes over the picture (mods_draw.h). Shapes are kept as a list while the frame is made (any game thread)
 * and drawn into the present slot's layer when it is presented: the layer is cleared where it held something before,
 * so the cost follows what mods actually draw. */
#include "mods_draw.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

int pokopia_font_draw(const char *text, int x, int y, float height,
                      void (*plot)(void *user, int x, int y, unsigned coverage), void *user); /* osk.c */

enum { SHAPE_LINE, SHAPE_RECT, SHAPE_TEXT, MAX_SHAPES = 4096, TEXT_BYTES = 256 };
typedef struct {
    int kind;
    float a, b, c, d, width;
    uint32_t rgba;
    char text[TEXT_BYTES];
} Shape;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Shape *shapes;  /* this frame's */
static size_t shape_count;
static float matrix[12];
static bool matrix_on;
static uint32_t slot_rect[8][4]; /* what each present slot's layer holds (x0, y0, x1, y1; x1 = 0: nothing) */

static int add(const Shape *s)
{
    pthread_mutex_lock(&lock);
    if (!shapes)
        shapes = malloc(sizeof *shapes * MAX_SHAPES);
    const bool room = shapes && shape_count < MAX_SHAPES;
    if (room)
        shapes[shape_count++] = *s;
    pthread_mutex_unlock(&lock);
    return room ? 0 : -1;
}

int pokopia_mods_draw_line(float x0, float y0, float x1, float y1, float width, uint32_t rgba)
{
    return add(&(Shape){SHAPE_LINE, x0, y0, x1, y1, width > 0 ? width : 1, rgba, ""});
}

int pokopia_mods_draw_rect(float x, float y, float w, float h, uint32_t rgba)
{
    return add(&(Shape){SHAPE_RECT, x, y, w, h, 0, rgba, ""});
}

int pokopia_mods_draw_text(float x, float y, float size, uint32_t rgba, const char *text)
{
    Shape s = {SHAPE_TEXT, x, y, size > 1 ? size : 1, 0, 0, rgba, ""};
    strncpy(s.text, text, TEXT_BYTES - 1);
    return add(&s);
}

void pokopia_mods_set_color_matrix(const float *m12)
{
    pthread_mutex_lock(&lock);
    matrix_on = m12 != NULL;
    if (m12)
        memcpy(matrix, m12, sizeof matrix);
    pthread_mutex_unlock(&lock);
}

bool pokopia_mods_color_matrix(float m12[12])
{
    pthread_mutex_lock(&lock);
    const bool on = matrix_on;
    if (on)
        memcpy(m12, matrix, sizeof matrix);
    pthread_mutex_unlock(&lock);
    return on;
}

/* --- drawing into the layer (premultiplied RGBA8, little-endian: r in the low byte) --- */

typedef struct {
    uint32_t *layer;
    uint32_t r, g, b, a; /* the colour, 0..255, not premultiplied */
    int x0, y0, x1, y1;  /* what was touched */
} Pen;

static void touch(Pen *p, int x, int y)
{
    if (x < p->x0) p->x0 = x;
    if (y < p->y0) p->y0 = y;
    if (x + 1 > p->x1) p->x1 = x + 1;
    if (y + 1 > p->y1) p->y1 = y + 1;
}

/* "over": the colour at coverage (0..255) on what is there */
static void blend(Pen *p, int x, int y, unsigned coverage)
{
    if (x < 0 || y < 0 || x >= POKOPIA_MODS_LAYER_WIDTH || y >= POKOPIA_MODS_LAYER_HEIGHT || !coverage)
        return;
    const uint32_t a = p->a * coverage / 255;
    if (!a)
        return;
    uint32_t *d = &p->layer[(size_t)y * POKOPIA_MODS_LAYER_WIDTH + (size_t)x];
    const uint32_t old = *d, ia = 255 - a;
    const uint32_t r = (p->r * a + (old & 0xff) * ia + 127) / 255;
    const uint32_t g = (p->g * a + (old >> 8 & 0xff) * ia + 127) / 255;
    const uint32_t b = (p->b * a + (old >> 16 & 0xff) * ia + 127) / 255;
    const uint32_t na = a + ((old >> 24) * ia + 127) / 255;
    *d = r | g << 8 | b << 16 | (na > 255 ? 255 : na) << 24;
    touch(p, x, y);
}

static void plot_text(void *user, int x, int y, unsigned coverage) { blend(user, x, y, coverage); }

static void draw_rect(Pen *p, float x, float y, float w, float h)
{
    if (w < 0) {
        x += w;
        w = -w;
    }
    if (h < 0) {
        y += h;
        h = -h;
    }
    const int ix0 = (int)floorf(x), iy0 = (int)floorf(y), ix1 = (int)ceilf(x + w), iy1 = (int)ceilf(y + h);
    for (int j = iy0 < 0 ? 0 : iy0; j < iy1 && j < POKOPIA_MODS_LAYER_HEIGHT; ++j)
        for (int i = ix0 < 0 ? 0 : ix0; i < ix1 && i < POKOPIA_MODS_LAYER_WIDTH; ++i)
            blend(p, i, j, 255);
}

/* a line as a rectangle of `width` along it, with soft edges a pixel wide */
static void draw_line(Pen *p, float x0, float y0, float x1, float y1, float width)
{
    const float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, half = width * 0.5f;
    const int bx0 = (int)floorf(fminf(x0, x1) - half - 1), by0 = (int)floorf(fminf(y0, y1) - half - 1);
    const int bx1 = (int)ceilf(fmaxf(x0, x1) + half + 1), by1 = (int)ceilf(fmaxf(y0, y1) + half + 1);
    for (int j = by0 < 0 ? 0 : by0; j <= by1 && j < POKOPIA_MODS_LAYER_HEIGHT; ++j)
        for (int i = bx0 < 0 ? 0 : bx0; i <= bx1 && i < POKOPIA_MODS_LAYER_WIDTH; ++i) {
            const float px = (float)i + 0.5f - x0, py = (float)j + 0.5f - y0;
            float t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            const float ex = px - t * dx, ey = py - t * dy, dist = sqrtf(ex * ex + ey * ey);
            const float cover = half + 0.5f - dist;
            if (cover > 0)
                blend(p, i, j, cover >= 1 ? 255 : (unsigned)(cover * 255));
        }
}

void pokopia_mods_draw_take(uint32_t *layer, unsigned slot, unsigned slots, uint32_t rect[4])
{
    (void)slots;
    slot &= 7;
    /* clear what this layer held */
    uint32_t *held = slot_rect[slot];
    if (held[2])
        for (uint32_t y = held[1]; y < held[3]; ++y)
            memset(layer + (size_t)y * POKOPIA_MODS_LAYER_WIDTH + held[0], 0, (size_t)(held[2] - held[0]) * 4);
    const uint32_t old[4] = {held[0], held[1], held[2], held[3]};
    pthread_mutex_lock(&lock);
    Shape *list = shapes;
    const size_t n = shape_count;
    shapes = NULL; /* the next frame's list starts empty */
    shape_count = 0;
    pthread_mutex_unlock(&lock);
    Pen p = {layer, 0, 0, 0, 0, POKOPIA_MODS_LAYER_WIDTH, POKOPIA_MODS_LAYER_HEIGHT, 0, 0};
    for (size_t i = 0; i < n; ++i) {
        const Shape *s = &list[i];
        p.r = s->rgba >> 24;
        p.g = s->rgba >> 16 & 0xff;
        p.b = s->rgba >> 8 & 0xff;
        p.a = s->rgba & 0xff;
        if (s->kind == SHAPE_RECT)
            draw_rect(&p, s->a, s->b, s->c, s->d);
        else if (s->kind == SHAPE_LINE)
            draw_line(&p, s->a, s->b, s->c, s->d, s->width);
        else
            pokopia_font_draw(s->text, (int)s->a, (int)s->b, s->c, plot_text, &p);
    }
    free(list);
    if (p.x1 > p.x0) {
        held[0] = (uint32_t)p.x0;
        held[1] = (uint32_t)p.y0;
        held[2] = (uint32_t)p.x1;
        held[3] = (uint32_t)p.y1;
    } else {
        held[0] = held[1] = held[2] = held[3] = 0;
    }
    /* blend over what changed: the new shapes and where the old ones were (now clear) */
    if (!old[2] && !held[2]) {
        rect[0] = rect[1] = rect[2] = rect[3] = 0;
        return;
    }
    if (!old[2] || !held[2]) {
        memcpy(rect, held[2] ? held : old, sizeof old);
        if (!held[2])
            rect[2] = 0; /* nothing left to blend: the cleared part needs no pass */
        return;
    }
    rect[0] = held[0];
    rect[1] = held[1];
    rect[2] = held[2];
    rect[3] = held[3];
}
