/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "osk.h"
#include "osk_font.h"
#include "telemetry.h"
#include "dlc.h"
#include "lsfg_glue.h"
#include "mods.h"
#include "data_root.h"
#include "../horizon/save_backup.h"
#include "../horizon/save_profile.h"
#include <stdio.h>

#include <string.h>

/* ------------------------------------------------------------------ layout */

typedef enum { KEY_CHAR, KEY_DELETE, KEY_SHIFT, KEY_SPACE, KEY_OK } KeyKind;
typedef struct {
    KeyKind kind;
    char normal, shifted;
    float weight;
} Key;

static const char *const char_rows[4][2] = {
    {"1234567890-", "!@#$%^&*()_"},
    {"qwertyuiop/", "QWERTYUIOP\\"},
    {"asdfghjkl:'", "ASDFGHJKL;\""},
    {"zxcvbnm,.?!", "ZXCVBNM<>=+"},
};
enum { ROWS = 5, MAX_KEYS = 12 };

static unsigned row_keys(unsigned row, Key *keys)
{
    if (row < 4) {
        unsigned count = 0;
        for (const char *c = char_rows[row][0], *s = char_rows[row][1]; *c; ++c, ++s)
            keys[count++] = (Key){KEY_CHAR, *c, *s, 1.0f};
        if (row == 0)
            keys[count++] = (Key){KEY_DELETE, 0, 0, 1.6f};
        return count;
    }
    keys[0] = (Key){KEY_SHIFT, 0, 0, 2.0f};
    keys[1] = (Key){KEY_SPACE, ' ', ' ', 6.5f};
    keys[2] = (Key){KEY_OK, 0, 0, 2.5f};
    return 3;
}

/* Key rectangles in panel coordinates. */
typedef struct {
    int x, y, w, h;
} Rect;

typedef struct {
    float scale;
    int margin, top, key_h, gap;
} Metrics;

static Metrics metrics(unsigned width)
{
    const float s = (float)width / 3840.0f;
    return (Metrics){s, (int)(150 * s), (int)(70 * s), (int)(150 * s), (int)(18 * s)};
}

static Rect key_rect(const Metrics *m, unsigned width, unsigned row, unsigned index)
{
    Key keys[MAX_KEYS];
    const unsigned count = row_keys(row, keys);
    float total = 0;
    for (unsigned i = 0; i < count; ++i)
        total += keys[i].weight;
    const float span = (float)(width - 2 * m->margin - (int)(count - 1) * m->gap);
    float x = (float)m->margin;
    for (unsigned i = 0; i < index; ++i)
        x += span * keys[i].weight / total + (float)m->gap;
    return (Rect){(int)x, m->top + (int)row * (m->key_h + m->gap), (int)(span * keys[index].weight / total),
                  m->key_h};
}

/* ------------------------------------------------------------------- input */

void pokopia_osk_init(PokopiaOsk *osk, const char *title, unsigned max_length, unsigned min_length)
{
    memset(osk, 0, sizeof *osk);
    osk->max_length = max_length && max_length <= POKOPIA_OSK_TEXT ? max_length : 16;
    osk->min_length = min_length <= osk->max_length ? min_length : 0;
    strncpy(osk->title, title && *title ? title : "Enter text", POKOPIA_OSK_TITLE);
    osk->row = 1;
}

static void move(PokopiaOsk *osk, int dx, int dy)
{
    Key keys[MAX_KEYS];
    if (dx) {
        const unsigned count = row_keys(osk->row, keys);
        osk->key = (osk->key + count + (unsigned)dx) % count;
    }
    if (dy) {
        const Metrics m = metrics(3840);
        const Rect from = key_rect(&m, 3840, osk->row, osk->key);
        const int center = from.x + from.w / 2;
        osk->row = (osk->row + ROWS + (unsigned)dy) % ROWS;
        const unsigned count = row_keys(osk->row, keys);
        unsigned best = 0;
        int best_distance = 1 << 30;
        for (unsigned i = 0; i < count; ++i) {
            const Rect r = key_rect(&m, 3840, osk->row, i);
            const int d = r.x + r.w / 2 - center;
            if ((d < 0 ? -d : d) < best_distance) {
                best_distance = d < 0 ? -d : d;
                best = i;
            }
        }
        osk->key = best;
    }
}

static void type_char(PokopiaOsk *osk, char c)
{
    if (osk->length < osk->max_length) {
        osk->text[osk->length++] = c;
        osk->text[osk->length] = 0;
    }
}

static void backspace(PokopiaOsk *osk)
{
    if (osk->length)
        osk->text[--osk->length] = 0;
}

PokopiaOskState pokopia_osk_input(PokopiaOsk *osk, uint64_t buttons, uint64_t previous, int lx, int ly,
                                  uint64_t now_ms, bool *changed)
{
    const uint64_t pressed = buttons & ~previous;
    *changed = false;
    /* Direction from the d-pad or the left stick, repeating while held. */
    int dx = 0, dy = 0;
    if ((buttons & POKOPIA_OSK_LEFT) || lx < -16000)
        dx = -1;
    else if ((buttons & POKOPIA_OSK_RIGHT) || lx > 16000)
        dx = 1;
    if ((buttons & POKOPIA_OSK_UP) || ly > 16000)
        dy = -1;
    else if ((buttons & POKOPIA_OSK_DOWN) || ly < -16000)
        dy = 1;
    if (dx || dy) {
        const bool fresh = dx != osk->held_dx || dy != osk->held_dy;
        if (fresh || now_ms >= osk->next_repeat_ms) {
            move(osk, dx, dy);
            osk->next_repeat_ms = now_ms + (fresh ? 380 : 90);
            *changed = true;
        }
    }
    osk->held_dx = dx;
    osk->held_dy = dy;

    if (pressed & POKOPIA_OSK_A) {
        Key keys[MAX_KEYS];
        row_keys(osk->row, keys);
        const Key *key = &keys[osk->key];
        switch (key->kind) {
        case KEY_CHAR:
        case KEY_SPACE:
            type_char(osk, osk->shift ? key->shifted : key->normal);
            break;
        case KEY_DELETE:
            backspace(osk);
            break;
        case KEY_SHIFT:
            osk->shift = !osk->shift;
            break;
        case KEY_OK:
            if (osk->length >= osk->min_length)
                return POKOPIA_OSK_DONE;
            break;
        }
        *changed = true;
    }
    if (pressed & POKOPIA_OSK_B) {
        backspace(osk);
        *changed = true;
    }
    if (pressed & POKOPIA_OSK_X) {
        osk->shift = !osk->shift;
        *changed = true;
    }
    if (pressed & POKOPIA_OSK_Y) {
        type_char(osk, ' ');
        *changed = true;
    }
    if ((pressed & POKOPIA_OSK_PLUS) && osk->length >= osk->min_length)
        return POKOPIA_OSK_DONE;
    if (pressed & POKOPIA_OSK_MINUS)
        return POKOPIA_OSK_CANCELLED;
    return POKOPIA_OSK_OPEN;
}

/* ----------------------------------------------------------------- drawing */

typedef struct {
    uint8_t *pixels;
    unsigned width, height;
    bool bgra;
} Canvas;

typedef struct {
    uint8_t r, g, b;
} Color;

static void put(const Canvas *c, int x, int y, Color color, unsigned alpha)
{
    if (x < 0 || y < 0 || (unsigned)x >= c->width || (unsigned)y >= c->height || !alpha)
        return;
    uint8_t *p = c->pixels + ((size_t)y * c->width + (size_t)x) * 4;
    const uint8_t r = c->bgra ? p[2] : p[0], b = c->bgra ? p[0] : p[2];
    const unsigned a = alpha > 255 ? 255 : alpha, ia = 255 - a;
    const uint8_t nr = (uint8_t)((color.r * a + r * ia + 127) / 255);
    const uint8_t ng = (uint8_t)((color.g * a + p[1] * ia + 127) / 255);
    const uint8_t nb = (uint8_t)((color.b * a + b * ia + 127) / 255);
    p[c->bgra ? 2 : 0] = nr;
    p[1] = ng;
    p[c->bgra ? 0 : 2] = nb;
    p[3] = 255;
}

static void fill(const Canvas *c, int x, int y, int w, int h, Color color)
{
    for (int j = y < 0 ? 0 : y; j < y + h && (unsigned)j < c->height; ++j) {
        uint8_t *row = c->pixels + (size_t)j * c->width * 4;
        for (int i = x < 0 ? 0 : x; i < x + w && (unsigned)i < c->width; ++i) {
            uint8_t *p = row + (size_t)i * 4;
            p[c->bgra ? 2 : 0] = color.r;
            p[1] = color.g;
            p[c->bgra ? 0 : 2] = color.b;
            p[3] = 255;
        }
    }
}

/* Rounded rectangle with antialiased corners. */
static void round_rect(const Canvas *c, int x, int y, int w, int h, int radius, Color color)
{
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i < w; ++i) {
            const int cx = i < radius ? radius - i : i >= w - radius ? i - (w - radius - 1) : 0;
            const int cy = j < radius ? radius - j : j >= h - radius ? j - (h - radius - 1) : 0;
            unsigned alpha = 255;
            if (cx && cy) {
                const float d = (float)(cx * cx + cy * cy);
                const float r2 = (float)(radius * radius);
                if (d > r2 + radius)
                    continue;
                if (d > r2 - radius)
                    alpha = (unsigned)(255.0f * (r2 + radius - d) / (2.0f * radius));
            }
            put(c, x + i, y + j, color, alpha);
        }
    }
}

static int text_width(const char *text, float scale)
{
    float w = 0;
    for (const char *t = text; *t; ++t)
        if (*t >= 32 && *t < 127)
            w += osk_glyphs[*t - 32].advance * scale;
    return (int)w;
}

/* Text with its baseline at y (scaled from the atlas by sampling). */
static void draw_text(const Canvas *c, int x, int y, const char *text, float scale, Color color)
{
    float pen = (float)x;
    for (const char *t = text; *t; ++t) {
        if (*t < 32 || *t >= 127)
            continue;
        const unsigned g = (unsigned)(*t - 32);
        const int cell_w = (int)(osk_glyphs[g].width * scale), cell_h = (int)(OSK_FONT_CELL * scale);
        const int left = (int)(pen - osk_glyphs[g].origin * scale);
        const int top = y - (int)(OSK_FONT_BASELINE * scale);
        for (int j = 0; j < cell_h; ++j) {
            const unsigned sy = (unsigned)((float)j / scale);
            for (int i = 0; i < cell_w; ++i) {
                const unsigned sx = (unsigned)((float)i / scale);
                if (sx >= osk_glyphs[g].width || sy >= OSK_FONT_CELL)
                    continue;
                put(c, left + i, top + j, color,
                    osk_font_atlas[sy * OSK_FONT_ATLAS_WIDTH + osk_glyphs[g].x + sx]);
            }
        }
        pen += osk_glyphs[g].advance * scale;
    }
}

/* 1.5.0: the menu font for other drawers (gfx-bridge/mods_draw.c): plot(user, x, y, coverage 0..255) for each pixel of
 * text whose top left is at x, y and whose line is `height` pixels high; returns the text's width. */
int pokopia_font_draw(const char *text, int x, int y, float height,
                      void (*plot)(void *user, int x, int y, unsigned coverage), void *user)
{
    const float scale = height / (float)OSK_FONT_CELL;
    float pen = (float)x;
    for (const char *t = text; *t; ++t) {
        if (*t < 32 || *t >= 127)
            continue;
        const unsigned g = (unsigned)(*t - 32);
        if (plot) {
            const int cell_w = (int)(osk_glyphs[g].width * scale), cell_h = (int)(OSK_FONT_CELL * scale);
            const int left = (int)(pen - osk_glyphs[g].origin * scale);
            for (int j = 0; j < cell_h; ++j) {
                const unsigned sy = (unsigned)((float)j / scale);
                for (int i = 0; i < cell_w; ++i) {
                    const unsigned sx = (unsigned)((float)i / scale);
                    if (sx >= osk_glyphs[g].width || sy >= OSK_FONT_CELL)
                        continue;
                    const unsigned coverage = osk_font_atlas[sy * OSK_FONT_ATLAS_WIDTH + osk_glyphs[g].x + sx];
                    if (coverage)
                        plot(user, left + i, y + j, coverage);
                }
            }
        }
        pen += osk_glyphs[g].advance * scale;
    }
    return (int)(pen - (float)x);
}

/* The confirm button's name in texts: Cross or Circle, A with Nintendo prompts, and with Xbox
 * prompts the Xbox letter at that button's place (A bottom, B right; 1.5.1, issue #16). */
static const char *confirm_name(unsigned prompts, unsigned confirm)
{
    const bool cross = confirm == POKOPIA_CONFIRM_CROSS;
    if (prompts == POKOPIA_PROMPTS_NINTENDO)
        return "A";
    if (prompts == POKOPIA_PROMPTS_XBOX)
        return cross ? "A" : "B";
    return cross ? "Cross" : "Circle";
}

/* A small dark disc with a white PlayStation symbol, for the button legend. The symbol names
 * the DualSense button: x Cross (bottom), o Circle (right), s Square (left), t Triangle (top).
 * 1.5.1: with Xbox prompts the disc shows that place's Xbox letter instead. */
static void button_icon(const Canvas *c, int cx, int cy, int r, char symbol)
{
    const Color dark = {60, 62, 72}, white = {255, 255, 255};
    for (int j = -r - 1; j <= r + 1; ++j)
        for (int i = -r - 1; i <= r + 1; ++i) {
            const float d = (float)(i * i + j * j);
            if (d <= (float)(r * r))
                put(c, cx + i, cy + j, dark, 255);
            else if (d <= (float)((r + 1) * (r + 1)))
                put(c, cx + i, cy + j, dark, 128);
        }
    if (pokopia_settings.prompts == POKOPIA_PROMPTS_XBOX) {
        static const struct { char symbol; const char *letter; Color color; } xbox[] = {
            {'x', "A", {110, 200, 80}}, {'o', "B", {240, 90, 85}}, {'s', "X", {90, 150, 240}}, {'t', "Y", {245, 200, 60}},
        };
        for (size_t i = 0; i < sizeof xbox / sizeof xbox[0]; ++i)
            if (xbox[i].symbol == symbol) {
                const float scale = (float)r / 46.0f; /* the font's capitals are about 46 px at scale 1 */
                draw_text(c, cx - text_width(xbox[i].letter, scale) / 2, cy + r / 2, xbox[i].letter, scale,
                          xbox[i].color);
                return;
            }
    }
    const int k = r / 2, w = r / 6 > 2 ? r / 6 : 2;
    for (int t = -k; t <= k; ++t)
        for (int s = -w / 2; s <= w / 2; ++s) {
            switch (symbol) {
            case 'x':
                put(c, cx + t + s, cy + t, white, 255);
                put(c, cx + t + s, cy - t, white, 255);
                break;
            case 's':
                put(c, cx + t, cy - k + s, white, 255);
                put(c, cx + t, cy + k + s, white, 255);
                put(c, cx - k + s, cy + t, white, 255);
                put(c, cx + k + s, cy + t, white, 255);
                break;
            default:
                break;
            }
        }
    if (symbol == 'o') {
        for (int j = -k - w; j <= k + w; ++j)
            for (int i = -k - w; i <= k + w; ++i) {
                const float d = (float)(i * i + j * j);
                if (d <= (float)((k + w / 2) * (k + w / 2)) && d >= (float)((k - w / 2) * (k - w / 2)))
                    put(c, cx + i, cy + j, white, 255);
            }
    }
    if (symbol == 't') {
        const int top = cy - k, base = cy + k * 3 / 4;
        for (int y = top; y <= base; ++y) {
            const int half = (y - top) * k / (base - top > 0 ? base - top : 1);
            for (int s = -w / 2; s <= w / 2; ++s) {
                put(c, cx - half + s, y, white, 255);
                put(c, cx + half + s, y, white, 255);
            }
        }
        for (int x = -k; x <= k; ++x)
            for (int s = -w / 2; s <= w / 2; ++s)
                put(c, cx + x, base + s, white, 255);
    }
}

void pokopia_osk_draw(const PokopiaOsk *osk, uint8_t *pixels, unsigned width, unsigned top, unsigned bottom,
                      bool bgra, uint64_t now_ms)
{
    const Metrics m = metrics(width);
    const float s = m.scale;
    const Color band = {38, 52, 128}, white = {255, 255, 255}, panel = {214, 217, 224}, key_bg = {247, 248, 250},
                special_bg = {196, 200, 210}, ink = {52, 54, 64}, select = {0, 168, 255}, ok_bg = {48, 112, 232},
                muted = {150, 154, 164};

    /* Title band: the prompt, the text field and its count. */
    const Canvas head = {pixels, width, top, bgra};
    fill(&head, 0, 0, (int)width, (int)top, band);
    draw_text(&head, (int)(140 * s), (int)(110 * s), osk->title, 0.8f * s, white);
    const int field_x = (int)(width / 2 - 900 * s), field_w = (int)(1800 * s), field_y = (int)(260 * s);
    draw_text(&head, field_x + (int)(20 * s), field_y - (int)(20 * s), osk->text, 1.0f * s, white);
    if ((now_ms / 500) % 2 == 0) {
        const int cursor_x = field_x + (int)(20 * s) + text_width(osk->text, s) + (int)(6 * s);
        fill(&head, cursor_x, field_y - (int)(80 * s), (int)(5 * s) + 1, (int)(90 * s), white);
    }
    fill(&head, field_x, field_y + (int)(10 * s), field_w, (int)(5 * s) + 1, white);
    char count[24];
    unsigned n = osk->length, digits[8], d = 0;
    do {
        digits[d++] = n % 10;
        n /= 10;
    } while (n && d < 8);
    unsigned at = 0;
    while (d)
        count[at++] = (char)('0' + digits[--d]);
    count[at++] = '/';
    n = osk->max_length;
    do {
        digits[d++] = n % 10;
        n /= 10;
    } while (n && d < 8);
    while (d)
        count[at++] = (char)('0' + digits[--d]);
    count[at] = 0;
    draw_text(&head, field_x + field_w - text_width(count, 0.6f * s), field_y + (int)(70 * s), count, 0.6f * s, white);

    /* Keyboard panel. */
    const Canvas kb = {pixels + (size_t)width * top * 4, width, bottom, bgra};
    fill(&kb, 0, 0, (int)width, (int)bottom, panel);
    const int radius = (int)(18 * s);
    for (unsigned row = 0; row < ROWS; ++row) {
        Key keys[MAX_KEYS];
        const unsigned count_keys = row_keys(row, keys);
        for (unsigned i = 0; i < count_keys; ++i) {
            const Rect r = key_rect(&m, width, row, i);
            const bool selected = row == osk->row && i == osk->key;
            const bool ok_enabled = osk->length >= osk->min_length;
            Color bg = keys[i].kind == KEY_CHAR || keys[i].kind == KEY_SPACE ? key_bg : special_bg;
            Color fg = ink;
            if (keys[i].kind == KEY_OK) {
                bg = ok_enabled ? ok_bg : special_bg;
                fg = ok_enabled ? white : muted;
            }
            if (keys[i].kind == KEY_SHIFT && osk->shift)
                bg = (Color){150, 190, 255};
            if (selected) {
                round_rect(&kb, r.x - (int)(8 * s), r.y - (int)(8 * s), r.w + (int)(16 * s), r.h + (int)(16 * s),
                           radius + (int)(8 * s), select);
            }
            round_rect(&kb, r.x, r.y, r.w, r.h, radius, bg);
            char label[8] = {0};
            const char *text = label;
            switch (keys[i].kind) {
            case KEY_CHAR:
                label[0] = osk->shift ? keys[i].shifted : keys[i].normal;
                break;
            case KEY_DELETE:
                text = "Del";
                break;
            case KEY_SHIFT:
                text = "Shift";
                break;
            case KEY_SPACE:
                text = "Space";
                break;
            case KEY_OK:
                text = "OK";
                break;
            }
            const float ts = (keys[i].kind == KEY_CHAR ? 0.95f : 0.75f) * s;
            draw_text(&kb, r.x + (r.w - text_width(text, ts)) / 2, r.y + r.h / 2 + (int)(24 * s), text, ts, fg);
        }
    }

    /* Button legend along the bottom. */
    const int legend_y = (int)bottom - (int)(95 * s), icon_r = (int)(30 * s);
    /* R92: the button acting as A (Circle, or Cross when swapped) selects. */
    const bool cross = pokopia_settings.confirm == POKOPIA_CONFIRM_CROSS;
    const struct {
        char symbol;
        const char *label;
    } legend[] = {{cross ? 'x' : 'o', "Select"}, {cross ? 'o' : 'x', "Delete"}, {'t', "Shift"}, {'s', "Space"},
                  {0, "OPTIONS  OK"}, {0, "Touch pad  Cancel"}};
    int x = m.margin;
    for (unsigned i = 0; i < sizeof legend / sizeof legend[0]; ++i) {
        if (legend[i].symbol) {
            button_icon(&kb, x + icon_r, legend_y, icon_r, legend[i].symbol);
            x += 2 * icon_r + (int)(16 * s);
        }
        draw_text(&kb, x, legend_y + (int)(20 * s), legend[i].label, 0.6f * s, ink);
        x += text_width(legend[i].label, 0.6f * s) + (int)(80 * s);
    }
}

/* ------------------------------------------------------------ R92: port menu */

/* L1 and R1 as Switch bits (horizon/hid_ps4.c: L and R) */
enum { MENU_PAD_L1 = 1u << 6, MENU_PAD_R1 = 1u << 7 };

/* 1.5.0: each tab's rows, in order, ending with Close (on every tab). */
static const char *const menu_tab_names[POKOPIA_MENU_TABS] = {"Graphics", "Controls", "System", "Game"};
static const unsigned char menu_tab_rows[POKOPIA_MENU_TABS][8] = {
    {POKOPIA_MENU_CAP, POKOPIA_MENU_RESOLUTION, POKOPIA_MENU_UPSCALER, POKOPIA_MENU_SHARPNESS, POKOPIA_MENU_FRAMEGEN,
     POKOPIA_MENU_LOSSLESS, POKOPIA_MENU_CLOSE},
    {POKOPIA_MENU_PROMPTS, POKOPIA_MENU_CONFIRM, POKOPIA_MENU_RUMBLE, POKOPIA_MENU_SPEAKER, POKOPIA_MENU_CLOSE},
    {POKOPIA_MENU_FPS, POKOPIA_MENU_DEBUG, POKOPIA_MENU_LINKPLAY, POKOPIA_MENU_DATA, POKOPIA_MENU_SAVES,
     POKOPIA_MENU_LOGS, POKOPIA_MENU_CLOSE},
    {POKOPIA_MENU_GAMEFILES, POKOPIA_MENU_EMUSAVE, POKOPIA_MENU_DLC, POKOPIA_MENU_MODS, POKOPIA_MENU_UPDATES,
     POKOPIA_MENU_CLOSE},
};

static unsigned menu_tab_count(unsigned tab)
{
    unsigned n = 0;
    while (menu_tab_rows[tab][n] != POKOPIA_MENU_CLOSE)
        ++n;
    return n + 1;
}

static unsigned menu_tab_index(const PokopiaMenu *menu)
{
    const unsigned count = menu_tab_count(menu->tab);
    for (unsigned i = 0; i < count; ++i)
        if (menu_tab_rows[menu->tab][i] == menu->row)
            return i;
    return 0;
}

void pokopia_menu_init(PokopiaMenu *menu, const PokopiaSettings *settings)
{
    *menu = (PokopiaMenu){.values = *settings, .row = menu_tab_rows[0][0]};
}

/* Moves a value by step (-1/+1); toggles flip either way. */
static void menu_change(PokopiaMenu *menu, int step)
{
    PokopiaSettings *v = &menu->values;
    switch (menu->row) {
    case POKOPIA_MENU_FPS:
        v->fps_counter = !v->fps_counter;
        break;
    case POKOPIA_MENU_DEBUG:
        v->debug_info = !v->debug_info;
        break;
    case POKOPIA_MENU_PROMPTS:
        /* PlayStation -> Nintendo -> Xbox -> PlayStation (Left goes the other way) */
        v->prompts = (v->prompts + (step < 0 ? 2u : 1u)) % 3u;
        break;
    case POKOPIA_MENU_CONFIRM:
        v->confirm = v->confirm == POKOPIA_CONFIRM_CIRCLE ? POKOPIA_CONFIRM_CROSS : POKOPIA_CONFIRM_CIRCLE;
        break;
    case POKOPIA_MENU_SPEAKER: {
        /* Off -> 25% -> 50% -> 75% -> 100% -> Off (Left goes the other way) */
        static const unsigned volumes[] = {0, 25, 50, 75, 100};
        enum { CHOICES = sizeof volumes / sizeof volumes[0] };
        unsigned at = CHOICES - 1;
        for (unsigned i = 0; i < CHOICES; ++i)
            if (volumes[i] == v->speaker_volume)
                at = i;
        v->speaker_volume = volumes[(at + (step < 0 ? CHOICES - 1u : 1u)) % CHOICES];
        break;
    }
    case POKOPIA_MENU_RUMBLE:
        /* Low -> Medium -> High -> Low (Left goes the other way) */
        v->rumble = (v->rumble + (step < 0 ? 1u : POKOPIA_RUMBLE_LEVELS - 1u)) % POKOPIA_RUMBLE_LEVELS;
        break;
    case POKOPIA_MENU_CAP:
        /* R96: 60 -> Uncapped -> 30 -> 60 (Left goes the other way) */
        v->frame_cap = step < 0 ? (v->frame_cap == 60 ? 30 : v->frame_cap == 30 ? 0 : 60)
                                : (v->frame_cap == 60 ? 0 : v->frame_cap == 0 ? 30 : 60);
        break;
    case POKOPIA_MENU_UPSCALER:
        v->upscaler = v->upscaler == POKOPIA_UPSCALER_FSR ? POKOPIA_UPSCALER_BILINEAR : POKOPIA_UPSCALER_FSR;
        break;
    case POKOPIA_MENU_SHARPNESS: {
        int level = (int)v->sharpness + step;
        if (level < 0)
            level = step < 0 ? 0 : POKOPIA_SHARPNESS_LEVELS - 1;
        if (level >= POKOPIA_SHARPNESS_LEVELS)
            level = 0; /* A cycles round; Right stops at the top below */
        v->sharpness = (unsigned)level;
        break;
    }
    case POKOPIA_MENU_RESOLUTION: {
        /* 720 -> 900 -> 1080 -> 1296 -> 1440 -> 720 (Left goes the other way) */
        static const unsigned heights[] = {720, 900, 1080, 1296, 1440};
        enum { CHOICES = sizeof heights / sizeof heights[0] };
        unsigned at = 2;
        for (unsigned i = 0; i < CHOICES; ++i)
            if (heights[i] == v->render_height)
                at = i;
        v->render_height = heights[(at + (step < 0 ? CHOICES - 1u : 1u)) % CHOICES];
        /* The first change in this opening of the menu: say it applies on the next launch. */
        if (!menu->notice_shown && v->render_height != pokopia_render_height_running) {
            menu->notice = true;
            menu->notice_shown = true;
            snprintf(menu->notice_title, sizeof menu->notice_title, "Restart required");
            snprintf(menu->notice_text, sizeof menu->notice_text,
                     "The new render resolution takes effect the next time you launch the game.");
        }
        break;
    }
    case POKOPIA_MENU_LOGS:
        v->anonymous_logs = !v->anonymous_logs;
        break;
    case POKOPIA_MENU_LINKPLAY:
        v->link_play = !v->link_play;
        break;
    case POKOPIA_MENU_FRAMEGEN:
        v->frame_generation = (v->frame_generation + (step < 0 ? POKOPIA_FRAMEGEN_KINDS - 1 : 1)) %
                              POKOPIA_FRAMEGEN_KINDS;
        break;
    case POKOPIA_MENU_DLC: /* A or Right: install the .nsp files in the DLC folder */
        if (step > 0) {
            char message[200];
            const int installed = pokopia_dlc_import(message, sizeof message);
            menu->notice = true;
            snprintf(menu->notice_title, sizeof menu->notice_title, "%s", installed > 0 ? "DLC installed" : "DLC");
            snprintf(menu->notice_text, sizeof menu->notice_text, "%s", message);
        }
        break;
    case POKOPIA_MENU_GAMEFILES: /* A or Right: ask to restart into the setup screen for newer game files */
        if (step > 0 && pokopia_game_files_version && pokopia_game_files_from_package) {
            menu->notice = true;
            snprintf(menu->notice_title, sizeof menu->notice_title, "Game files");
            snprintf(menu->notice_text, sizeof menu->notice_text,
                     "Your game was built with the Pokopia PS5 Builder. To update it, build it again from your "
                     "newer dump (2.0.1 or 3.0.0) and copy the new game package to the PS5.");
        } else if (step > 0 && pokopia_game_files_version) {
            menu->notice = menu->ask_restart = true;
            snprintf(menu->notice_title, sizeof menu->notice_title, "Update your game files?");
            snprintf(menu->notice_text, sizeof menu->notice_text,
                     "Pokopia restarts to the setup screen, where you can send newer game files (2.0.1 or 3.0.0). "
                     "Save in the game first: unsaved progress is lost. %s restarts, any other button cancels.",
                     confirm_name(v->prompts, v->confirm));
        }
        break;
    case POKOPIA_MENU_SAVES: { /* Left/Right: an older or newer one (A asks: saves_ask) */
        char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME];
        const unsigned count = hzn_save_backup_list(names);
        if (count)
            menu->save_pick = (menu->save_pick + (step > 0 ? 1u : count - 1u)) % count;
        break;
    }
    case POKOPIA_MENU_EMUSAVE: { /* Left/Right: another one (A asks: import_ask) */
        HznFoundSave found[HZN_IMPORTS_LISTED];
        const unsigned count = hzn_save_import_list(found);
        if (count)
            menu->import_pick = (menu->import_pick + (step > 0 ? 1u : count - 1u)) % count;
        break;
    }
    case POKOPIA_MENU_DATA: { /* 1.5.1, issue #17: ask to restart with the other data folder */
        const char *const name = confirm_name(v->prompts, v->confirm);
        menu->notice = menu->ask_relaunch = menu->ask_data = true;
        if (pokopia_data_in_title()) {
            snprintf(menu->notice_title, sizeof menu->notice_title, "Keep data on the console?");
            snprintf(menu->notice_text, sizeof menu->notice_text,
                     "The game restarts and copies your saves, settings and mods to %s. Save in the game first. %s "
                     "restarts, any other button cancels.", "/data/pokopia", name);
        } else {
            snprintf(menu->notice_title, sizeof menu->notice_title, "Keep data with the game?");
            snprintf(menu->notice_text, sizeof menu->notice_text,
                     "The game restarts and copies your saves, settings and mods to its own folder, on the drive it is "
                     "installed on. Deleting the game then deletes them too. Save first. %s restarts, any other button "
                     "cancels.", name);
        }
        break;
    }
    case POKOPIA_MENU_LOSSLESS: /* A or Right: import Lossless.dll from a USB drive or /data */
        if (step > 0) {
            char message[260];
            const int imported = pokopia_lsfg_import(message, sizeof message);
            menu->notice = true;
            snprintf(menu->notice_title, sizeof menu->notice_title, "%s",
                     imported > 0 ? "Lossless Scaling file imported" : "Lossless Scaling file");
            snprintf(menu->notice_text, sizeof menu->notice_text, "%s", message);
            if (imported > 0)
                pokopia_lsfg_missing = false;
        }
        break;
    case POKOPIA_MENU_MODS: /* A or Right: the Mods page (its list, Import, and each mod's settings) */
        if (step > 0) {
            menu->mods = true;
            menu->mods_row = menu->mods_scroll = 0;
            menu->mods_settings = menu->setting_row = menu->setting_scroll = 0;
        }
        break;
    case POKOPIA_MENU_UPDATES:
        if (step > 0) { /* A or Right opens the page */
            menu->updates = true;
            menu->scroll = 0;
        }
        break;
    default:
        break;
    }
}

/* --- the Updates page's release notes, word-wrapped. Laid out in the 1600-wide panel's units at
 * NOTES_SCALE and drawn scaled, so input (scrolling) and drawing agree on the lines. */
enum { NOTES_MAX_LINES = 160, NOTES_VISIBLE = 13 };
#define NOTES_SCALE 0.52f
#define NOTES_ROOM 1300

typedef struct {
    const char *start;
    unsigned length;
    bool indent; /* a list item's second and later lines */
} NotesLine;

static int span_width(const char *text, size_t length, float scale)
{
    float w = 0;
    for (size_t i = 0; i < length; ++i)
        if (text[i] >= 32 && text[i] < 127)
            w += osk_glyphs[text[i] - 32].advance * scale;
    return (int)w;
}

static unsigned notes_lines(NotesLine *lines)
{
    const char *notes = pokopia_update_notes;
    const int indent = span_width("- ", 2, NOTES_SCALE);
    unsigned count = 0;
    while (*notes && count < NOTES_MAX_LINES) {
        const char *end = strchr(notes, '\n');
        if (!end)
            end = notes + strlen(notes);
        if (end == notes) { /* a blank line between paragraphs */
            lines[count++] = (NotesLine){notes, 0, false};
        }
        const char *at = notes;
        bool first = true;
        while (at < end && count < NOTES_MAX_LINES) {
            const bool hanging = !first && notes[0] == '-' && notes[1] == ' ';
            const int room = NOTES_ROOM - (hanging ? indent : 0);
            const char *cut = at, *p = at;
            while (p < end) { /* take whole words while they fit */
                const char *word_end = p;
                while (word_end < end && *word_end != ' ')
                    ++word_end;
                if (span_width(at, (size_t)(word_end - at), NOTES_SCALE) > room && cut > at)
                    break;
                cut = word_end;
                p = word_end;
                while (p < end && *p == ' ')
                    ++p;
                if (span_width(at, (size_t)(cut - at), NOTES_SCALE) > room)
                    break; /* one word longer than the line: it gets the line to itself */
            }
            lines[count++] = (NotesLine){at, (unsigned)(cut - at), hanging};
            at = cut;
            while (at < end && *at == ' ')
                ++at;
            first = false;
        }
        notes = *end ? end + 1 : end;
    }
    return count;
}

static unsigned notes_last_scroll(void)
{
    if (__atomic_load_n(&pokopia_update_state, __ATOMIC_ACQUIRE) != POKOPIA_UPDATE_AVAILABLE)
        return 0;
    static NotesLine lines[NOTES_MAX_LINES];
    const unsigned count = notes_lines(lines);
    return count > NOTES_VISIBLE ? count - NOTES_VISIBLE : 0;
}

/* A thick antialiased-enough stroke from (x0, y0) to (x1, y1): discs along the line. */
static void stroke(const Canvas *c, int x0, int y0, int x1, int y1, int r, Color color)
{
    const int dx = x1 - x0, dy = y1 - y0;
    const int steps = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    for (int t = 0; t <= steps; ++t) {
        const int cx = x0 + (steps ? dx * t / steps : 0), cy = y0 + (steps ? dy * t / steps : 0);
        for (int j = -r; j <= r; ++j)
            for (int i = -r; i <= r; ++i)
                if (i * i + j * j <= r * r)
                    put(c, cx + i, cy + j, color, 255);
    }
}

static void disc(const Canvas *c, int cx, int cy, int r, Color color)
{
    for (int j = -r - 1; j <= r + 1; ++j)
        for (int i = -r - 1; i <= r + 1; ++i) {
            const float d = (float)(i * i + j * j);
            if (d <= (float)(r * r))
                put(c, cx + i, cy + j, color, 255);
            else if (d <= (float)((r + 1) * (r + 1)))
                put(c, cx + i, cy + j, color, 128);
        }
}

/* --- 1.5.0: the Mods page. Its rows: Import, Restart (while a change waits for it), then the mods the loader found. */
enum { MODS_ROW_IMPORT = -1, MODS_ROW_RESTART = -2, MODS_ROW_HUB = -3 };
enum { MODS_VISIBLE = 12, SETTINGS_VISIBLE = 12 };

static unsigned mods_rows(int *kinds, unsigned room)
{
    unsigned n = 0;
    kinds[n++] = MODS_ROW_HUB;
    kinds[n++] = MODS_ROW_IMPORT;
    if (pokopia_mods_restart_pending())
        kinds[n++] = MODS_ROW_RESTART;
    const unsigned mods = pokopia_mods_list_count();
    for (unsigned i = 0; i < mods && n < room; ++i)
        kinds[n++] = (int)i;
    return n;
}

static unsigned mods_setting_count(unsigned mod)
{
    PokopiaModRow row;
    return pokopia_mods_list_row(mod, &row) ? row.settings : 0;
}

/* keeps the selection in view */
static void follow(unsigned row, unsigned *scroll, unsigned visible)
{
    if (row < *scroll)
        *scroll = row;
    else if (row >= *scroll + visible)
        *scroll = row - visible + 1;
}

static void ask(PokopiaMenu *menu, const char *title, const char *text)
{
    menu->notice = true;
    snprintf(menu->notice_title, sizeof menu->notice_title, "%s", title);
    snprintf(menu->notice_text, sizeof menu->notice_text, "%s", text);
}

/* A on Save backups: ask to restart with the backup shown. */
static void saves_ask(PokopiaMenu *menu)
{
    char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME], when[32], text[sizeof menu->notice_text];
    const unsigned count = hzn_save_backup_list(names);
    if (!count) {
        ask(menu, "Save backups", "There are no backups yet. One is made each time the game starts and every half hour "
                                  "while you play.");
        return;
    }
    if (menu->save_pick >= count)
        menu->save_pick = 0;
    snprintf(menu->save_name, sizeof menu->save_name, "%s", names[menu->save_pick]);
    hzn_save_backup_label(menu->save_name, when, sizeof when);
    snprintf(text, sizeof text,
             "The game restarts with your save from %s. Your save as it is now is kept as a backup; progress "
             "since you last saved is lost. %s restarts, any other button cancels.", when, confirm_name(menu->values.prompts, menu->values.confirm));
    ask(menu, "Go back to this save?", text);
    menu->ask_relaunch = menu->ask_save = true;
}

/* A on Emulator save: ask to restart with a copy of the save shown. */
static void import_ask(PokopiaMenu *menu)
{
    HznFoundSave found[HZN_IMPORTS_LISTED];
    char title[sizeof menu->notice_title], text[sizeof menu->notice_text], when[32];
    const unsigned count = hzn_save_import_list(found);
    if (!count) {
        ask(menu, "Emulator save", "No Pokopia save from Mariachii or ProsperoEden was found on this PS5. Save in the "
                                   "game there first, then look here again.");
        return;
    }
    menu->import_save = found[menu->import_pick < count ? menu->import_pick : 0];
    hzn_save_import_when(&menu->import_save, when, sizeof when);
    snprintf(title, sizeof title, "Copy your emulator save?");
    snprintf(text, sizeof text,
             "The game restarts with your save from %s (%s). Your save here is kept in Save backups; progress since you "
             "last saved is lost. The emulator's save is not changed. %s restarts, any other button cancels.",
             menu->import_save.from, when, confirm_name(menu->values.prompts, menu->values.confirm));
    ask(menu, title, text);
    menu->ask_relaunch = menu->ask_import = true;
}

static PokopiaMenuState hub_page_input(PokopiaMenu *menu, uint64_t buttons, uint64_t pressed, int ly, uint64_t now_ms,
                                       bool *changed)
{
    if (pressed & (POKOPIA_OSK_PLUS | POKOPIA_OSK_MINUS))
        return POKOPIA_MENU_CLOSED;
    if (pressed & POKOPIA_OSK_B) {
        menu->hub = false;
        menu->next_repeat_ms = now_ms + 380;
        *changed = true;
        return POKOPIA_MENU_OPEN;
    }
    char message[160];
    const int state = pokopia_hub_state(message, sizeof message);
    if (state == 3 && (pressed & POKOPIA_OSK_A)) { /* try again */
        pokopia_hub_open();
        *changed = true;
        return POKOPIA_MENU_OPEN;
    }
    const unsigned count = pokopia_hub_count();
    int dy = 0;
    if ((buttons & POKOPIA_OSK_UP) || ly > 16000)
        dy = -1;
    else if ((buttons & POKOPIA_OSK_DOWN) || ly < -16000)
        dy = 1;
    if (dy && count) {
        const bool fresh = dy != menu->held_dy;
        if (fresh || now_ms >= menu->next_repeat_ms) {
            menu->hub_row = (menu->hub_row + count + (unsigned)dy) % count;
            menu->next_repeat_ms = now_ms + (fresh ? 380 : 120);
            *changed = true;
        }
    }
    menu->held_dx = 0;
    menu->held_dy = dy;
    if (menu->hub_row >= count)
        menu->hub_row = count ? count - 1 : 0;
    follow(menu->hub_row, &menu->hub_scroll, MODS_VISIBLE);
    PokopiaHubRow row;
    if (!count || !pokopia_hub_row(menu->hub_row, &row))
        return POKOPIA_MENU_OPEN;
    if (pressed & POKOPIA_OSK_Y) { /* Square: about it */
        char title[120];
        snprintf(title, sizeof title, "%s %s", row.name, row.version);
        ask(menu, title, row.detail);
        *changed = true;
    } else if ((pressed & POKOPIA_OSK_A) && strcmp(row.status, "Installed") && strcmp(row.status, "Next start")) {
        pokopia_hub_get(menu->hub_row);
        *changed = true;
    }
    return POKOPIA_MENU_OPEN;
}

static PokopiaMenuState mods_page_input(PokopiaMenu *menu, uint64_t buttons, uint64_t pressed, int lx, int ly,
                                        uint64_t now_ms, bool *changed)
{
    if (menu->hub)
        return hub_page_input(menu, buttons, pressed, ly, now_ms, changed);
    if (pressed & (POKOPIA_OSK_PLUS | POKOPIA_OSK_MINUS))
        return POKOPIA_MENU_CLOSED;
    const bool in_settings = menu->mods_settings > 0;
    const unsigned mod = menu->mods_settings - 1;
    if (pressed & POKOPIA_OSK_B) {
        if (in_settings)
            menu->mods_settings = 0;
        else
            menu->mods = false;
        menu->next_repeat_ms = now_ms + 380;
        *changed = true;
        return POKOPIA_MENU_OPEN;
    }
    static int kinds[512];
    const unsigned count = in_settings ? mods_setting_count(mod) : mods_rows(kinds, 512);
    unsigned *row = in_settings ? &menu->setting_row : &menu->mods_row;
    unsigned *scroll = in_settings ? &menu->setting_scroll : &menu->mods_scroll;
    if (*row >= count)
        *row = count ? count - 1 : 0;
    int dx = 0, dy = 0;
    if ((buttons & POKOPIA_OSK_LEFT) || lx < -16000)
        dx = -1;
    else if ((buttons & POKOPIA_OSK_RIGHT) || lx > 16000)
        dx = 1;
    if ((buttons & POKOPIA_OSK_UP) || ly > 16000)
        dy = -1;
    else if ((buttons & POKOPIA_OSK_DOWN) || ly < -16000)
        dy = 1;
    if ((dx || dy) && count) {
        const bool fresh = dx != menu->held_dx || dy != menu->held_dy;
        if (fresh || now_ms >= menu->next_repeat_ms) {
            if (dy)
                *row = (*row + count + (unsigned)dy) % count;
            else if (in_settings)
                pokopia_mods_setting_change(mod, *row, dx);
            menu->next_repeat_ms = now_ms + (fresh ? 380 : (dy ? 120 : 250));
            *changed = true;
        }
    }
    menu->held_dx = dx;
    menu->held_dy = dy;
    follow(*row, scroll, in_settings ? SETTINGS_VISIBLE : MODS_VISIBLE);
    if (!count || !(pressed & (POKOPIA_OSK_A | POKOPIA_OSK_X | POKOPIA_OSK_Y)))
        return POKOPIA_MENU_OPEN;
    *changed = true;
    if (in_settings) {
        if (pressed & POKOPIA_OSK_A)
            pokopia_mods_setting_change(mod, *row, 0);
        return POKOPIA_MENU_OPEN;
    }
    const int kind = kinds[*row];
    if (kind == MODS_ROW_HUB) {
        if (pressed & POKOPIA_OSK_A) {
            menu->hub = true;
            menu->hub_row = menu->hub_scroll = 0;
            pokopia_hub_open();
        }
        return POKOPIA_MENU_OPEN;
    }
    if (kind == MODS_ROW_IMPORT) {
        if (pressed & POKOPIA_OSK_A) {
            char message[300];
            const int imported = pokopia_mods_import(message, sizeof message);
            ask(menu, imported > 0 ? "Mods imported" : imported < 0 ? "Mods not imported" : "Import mods", message);
        }
        return POKOPIA_MENU_OPEN;
    }
    if (kind == MODS_ROW_RESTART) {
        if (pressed & POKOPIA_OSK_A) {
            char text[300];
            snprintf(text, sizeof text,
                     "The game closes and starts again with your mod changes. Save in the game first: unsaved "
                     "progress is lost. %s restarts, any other button cancels.",
                     confirm_name(menu->values.prompts, menu->values.confirm));
            ask(menu, "Restart the game?", text);
            menu->ask_relaunch = true;
        }
        return POKOPIA_MENU_OPEN;
    }
    PokopiaModRow info;
    if (!pokopia_mods_list_row((unsigned)kind, &info))
        return POKOPIA_MENU_OPEN;
    if (pressed & POKOPIA_OSK_Y) { /* Square (Switch Y, the left button): what it is, and why it is off */
        char title[90];
        snprintf(title, sizeof title, "%s %s", info.name, info.version);
        ask(menu, title, *info.detail ? info.detail : "No description.");
    } else if (pressed & POKOPIA_OSK_X) { /* Triangle (Switch X, the top button): its settings */
        if (info.settings) {
            menu->mods_settings = (unsigned)kind + 1;
            menu->setting_row = menu->setting_scroll = 0;
        } else {
            ask(menu, info.name, "This mod has no settings.");
        }
    } else if (info.new_code) {
        char text[300];
        snprintf(text, sizeof text,
                 "%s runs its own code inside the game, with the game's access to your saves and the network. Only "
                 "allow mods you trust. %s allows it, any other button cancels.",
                 info.name, confirm_name(menu->values.prompts, menu->values.confirm));
        ask(menu, "Allow this mod's code?", text);
        menu->ask_allow = true;
        menu->ask_mod = (unsigned)kind;
    } else {
        char message[200];
        if (!pokopia_mods_list_switch((unsigned)kind, message, sizeof message))
            ask(menu, info.name, message);
    }
    return POKOPIA_MENU_OPEN;
}

PokopiaMenuState pokopia_menu_input(PokopiaMenu *menu, uint64_t buttons, uint64_t previous, int lx, int ly,
                                    uint64_t now_ms, bool *changed)
{
    const uint64_t pressed = buttons & ~previous;
    *changed = false;
    if (menu->notice) {
        /* The pop-up takes the next press (or stick push) and only closes itself. */
        const bool pushed = lx < -16000 || lx > 16000 || ly < -16000 || ly > 16000;
        const bool was_pushed = menu->held_dx || menu->held_dy;
        menu->held_dx = lx < -16000 ? -1 : lx > 16000 ? 1 : 0;
        menu->held_dy = ly > 16000 ? -1 : ly < -16000 ? 1 : 0;
        if (menu->ask_restart && (pressed & POKOPIA_OSK_A)) {
            menu->notice = menu->ask_restart = false;
            *changed = true;
            return POKOPIA_MENU_RESTART_SETUP;
        }
        if (menu->ask_relaunch && (pressed & POKOPIA_OSK_A)) {
            menu->notice = menu->ask_relaunch = false;
            *changed = true;
            if (menu->ask_data) {
                char why[200];
                menu->ask_data = false;
                if (!pokopia_data_switch(why, sizeof why)) {
                    ask(menu, "Data folder", why);
                    menu->next_repeat_ms = now_ms + 380;
                    return POKOPIA_MENU_OPEN;
                }
            }
            if (menu->ask_save) {
                menu->ask_save = false;
                if (!hzn_save_backup_request(menu->save_name)) {
                    ask(menu, "Save backups", "The backup could not be asked for: the save folder can't be written.");
                    menu->next_repeat_ms = now_ms + 380;
                    return POKOPIA_MENU_OPEN;
                }
            }
            if (menu->ask_import) {
                char why[200];
                menu->ask_import = false;
                if (!hzn_save_import_request(pokopia_save_root(), &menu->import_save, why, sizeof why)) {
                    ask(menu, "Emulator save", why);
                    menu->next_repeat_ms = now_ms + 380;
                    return POKOPIA_MENU_OPEN;
                }
            }
            return POKOPIA_MENU_RESTART;
        }
        if (menu->ask_allow && (pressed & POKOPIA_OSK_A)) {
            menu->notice = menu->ask_allow = false;
            if (!pokopia_mods_list_allow(menu->ask_mod))
                ask(menu, "Mods", "The mod's code could not be allowed.");
            menu->next_repeat_ms = now_ms + 380;
            *changed = true;
            return POKOPIA_MENU_OPEN;
        }
        if (pressed || (pushed && !was_pushed)) {
            menu->notice = menu->ask_restart = menu->ask_allow = menu->ask_relaunch = menu->ask_data = menu->ask_save = false;
            menu->ask_import = false;
            menu->next_repeat_ms = now_ms + 380;
            *changed = true;
        }
        return POKOPIA_MENU_OPEN;
    }
    if (menu->mods)
        return mods_page_input(menu, buttons, pressed, lx, ly, now_ms, changed);
    if (menu->updates) {
        /* The Updates page: Up/Down scroll the notes, A or B goes back, OPTIONS or the touch pad close. */
        if (pressed & (POKOPIA_OSK_PLUS | POKOPIA_OSK_MINUS))
            return POKOPIA_MENU_CLOSED;
        if (pressed & (POKOPIA_OSK_A | POKOPIA_OSK_B)) {
            menu->updates = false;
            menu->next_repeat_ms = now_ms + 380;
            *changed = true;
            return POKOPIA_MENU_OPEN;
        }
        int dy = 0;
        if ((buttons & POKOPIA_OSK_UP) || ly > 16000)
            dy = -1;
        else if ((buttons & POKOPIA_OSK_DOWN) || ly < -16000)
            dy = 1;
        if (dy) {
            const bool fresh = dy != menu->held_dy;
            if (fresh || now_ms >= menu->next_repeat_ms) {
                const unsigned last = notes_last_scroll();
                const unsigned next = dy < 0 ? (menu->scroll ? menu->scroll - 1 : 0)
                                             : (menu->scroll < last ? menu->scroll + 1 : last);
                *changed = next != menu->scroll;
                menu->scroll = next;
                menu->next_repeat_ms = now_ms + (fresh ? 380 : 120);
            }
        }
        menu->held_dx = 0;
        menu->held_dy = dy;
        return POKOPIA_MENU_OPEN;
    }
    if (pressed & (POKOPIA_OSK_B | POKOPIA_OSK_PLUS | POKOPIA_OSK_MINUS))
        return POKOPIA_MENU_CLOSED;
    /* 1.5.0: L1/R1 switch tabs, starting at the new tab's first row */
    if (pressed & (MENU_PAD_L1 | MENU_PAD_R1)) {
        menu->tab = (menu->tab + ((pressed & MENU_PAD_R1) ? 1u : POKOPIA_MENU_TABS - 1u)) % POKOPIA_MENU_TABS;
        menu->row = menu_tab_rows[menu->tab][0];
        *changed = true;
        return POKOPIA_MENU_OPEN;
    }
    int dx = 0, dy = 0;
    if ((buttons & POKOPIA_OSK_LEFT) || lx < -16000)
        dx = -1;
    else if ((buttons & POKOPIA_OSK_RIGHT) || lx > 16000)
        dx = 1;
    if ((buttons & POKOPIA_OSK_UP) || ly > 16000)
        dy = -1;
    else if ((buttons & POKOPIA_OSK_DOWN) || ly < -16000)
        dy = 1;
    if (dx || dy) {
        const bool fresh = dx != menu->held_dx || dy != menu->held_dy;
        if (fresh || now_ms >= menu->next_repeat_ms) {
            if (dy)
            {
                const unsigned count = menu_tab_count(menu->tab);
                menu->row = menu_tab_rows[menu->tab][(menu_tab_index(menu) + count + (unsigned)(dy + (int)count)) % count];
            }
            else if (menu->row != POKOPIA_MENU_CLOSE &&
                     !(menu->row == POKOPIA_MENU_SHARPNESS &&
                       ((dx > 0 && menu->values.sharpness + 1 >= POKOPIA_SHARPNESS_LEVELS) ||
                        (dx < 0 && menu->values.sharpness == 0))))
                menu_change(menu, dx);
            menu->next_repeat_ms = now_ms + (fresh ? 380 : (dy ? 120 : 250));
            *changed = true;
        }
    }
    menu->held_dx = dx;
    menu->held_dy = dy;
    if (pressed & POKOPIA_OSK_A) {
        if (menu->row == POKOPIA_MENU_CLOSE)
            return POKOPIA_MENU_CLOSED;
        if (menu->row == POKOPIA_MENU_SAVES)
            saves_ask(menu);
        else if (menu->row == POKOPIA_MENU_EMUSAVE)
            import_ask(menu);
        else
            menu_change(menu, 1);
        *changed = true;
    }
    return POKOPIA_MENU_OPEN;
}

static const char *menu_value(const PokopiaSettings *v, unsigned row, char *buffer, size_t size)
{
    switch (row) {
    case POKOPIA_MENU_FPS:
        return v->fps_counter ? "On" : "Off";
    case POKOPIA_MENU_DEBUG:
        return v->debug_info ? "On" : "Off";
    case POKOPIA_MENU_PROMPTS:
        return v->prompts == POKOPIA_PROMPTS_PLAYSTATION ? "PlayStation"
               : v->prompts == POKOPIA_PROMPTS_XBOX      ? "Xbox"
                                                         : "Nintendo";
    case POKOPIA_MENU_CONFIRM:
        if (v->prompts == POKOPIA_PROMPTS_XBOX)
            return v->confirm == POKOPIA_CONFIRM_CIRCLE ? "B (right)" : "A (bottom)";
        return v->confirm == POKOPIA_CONFIRM_CIRCLE ? "Circle" : "Cross";
    case POKOPIA_MENU_SPEAKER:
        if (!v->speaker_volume)
            return "Off";
        snprintf(buffer, size, "%u%%", v->speaker_volume);
        return buffer;
    case POKOPIA_MENU_RUMBLE:
        return v->rumble == POKOPIA_RUMBLE_LOW ? "Low" : v->rumble == POKOPIA_RUMBLE_MEDIUM ? "Medium" : "High";
    case POKOPIA_MENU_CAP:
        return v->frame_cap == 30 ? "30 fps" : v->frame_cap == 0 ? "Uncapped" : "60 fps";
    case POKOPIA_MENU_UPSCALER:
        return v->upscaler == POKOPIA_UPSCALER_FSR ? "FSR 1" : "Bilinear";
    case POKOPIA_MENU_SHARPNESS: {
        static const char *const names[POKOPIA_SHARPNESS_LEVELS] = {"Soft", "Low", "Medium", "High", "Max"};
        (void)buffer;
        (void)size;
        return names[v->sharpness < POKOPIA_SHARPNESS_LEVELS ? v->sharpness : 3];
    }
    case POKOPIA_MENU_RESOLUTION:
        if (v->render_height == 1440)
            return "1440p (exp.)";
        snprintf(buffer, size, "%up%s", v->render_height, v->render_height == 1080 ? " native" : "");
        return buffer;
    case POKOPIA_MENU_LOGS:
        return v->anonymous_logs ? "On" : "Off";
    case POKOPIA_MENU_LINKPLAY:
        return v->link_play ? "Internet" : "Off";
    case POKOPIA_MENU_DATA:
        return pokopia_data_in_title() ? "Game's folder" : "Console";
    case POKOPIA_MENU_FRAMEGEN:
        if (v->frame_generation == POKOPIA_FRAMEGEN_LOSSLESS)
            return pokopia_lsfg_missing ? "Lossless: no file" : "Lossless";
        return v->frame_generation ? "MihawkGen" : "Off";
    case POKOPIA_MENU_LOSSLESS:
        return pokopia_lsfg_installed() ? "Installed" : "Import";
    case POKOPIA_MENU_MODS: {
        const unsigned running = pokopia_mods_running(), installed = pokopia_mods_installed();
        if (running)
            snprintf(buffer, size, "%u running", running);
        else if (installed)
            snprintf(buffer, size, "%u installed", installed);
        else
            return "Import";
        return buffer;
    }
    case POKOPIA_MENU_DLC:
        if (!pokopia_dlc_count())
            return "Install";
        snprintf(buffer, size, "%u installed", pokopia_dlc_count());
        return buffer;
    case POKOPIA_MENU_GAMEFILES: {
        if (!pokopia_game_files_version)
            return "-";
        size_t n = strcspn(pokopia_game_files_version, " ");
        snprintf(buffer, size, "Pokopia %.*s", (int)(n < 12 ? n : 12), pokopia_game_files_version);
        return buffer;
    }
    case POKOPIA_MENU_UPDATES:
        switch (__atomic_load_n(&pokopia_update_state, __ATOMIC_ACQUIRE)) {
        case POKOPIA_UPDATE_CURRENT:
            return "Up to date";
        case POKOPIA_UPDATE_AVAILABLE:
            snprintf(buffer, size, "%s available", pokopia_update_latest);
            return buffer;
        case POKOPIA_UPDATE_FAILED:
            return "Can't check";
        case POKOPIA_UPDATE_OFF:
            return "Off";
        default:
            return "Checking...";
        }
    default:
        return "";
    }
}

/* Port settings > Updates: a check mark when this is the newest version, else the new version and
 * its release notes (scrolled with Up/Down). Drawn below the header band, panel already filled. */
static void updates_page_draw(const PokopiaMenu *menu, const Canvas *c, float s, int border, int head)
{
    const Color white = {255, 255, 255}, ink = {52, 54, 64}, muted = {110, 114, 126}, box = {247, 248, 250},
                green = {38, 166, 91}, accent = {0, 140, 230}, band = {38, 52, 128};
    const int width = (int)c->width, height = (int)c->height;
    const int top = border + head, x = (int)(60 * s), w = width - 2 * x;
    const unsigned state = __atomic_load_n(&pokopia_update_state, __ATOMIC_ACQUIRE);
    char line[160];
    if (state == POKOPIA_UPDATE_AVAILABLE) {
        snprintf(line, sizeof line, "Version %s is available", pokopia_update_latest);
        draw_text(c, x, top + (int)(110 * s), line, 0.85f * s, band);
        snprintf(line, sizeof line, "You have %s. Update Pokopia (PS5) in RecompStore.", pokopia_port_version);
        draw_text(c, x, top + (int)(180 * s), line, 0.55f * s, ink);
        const int bx = x, by = top + (int)(230 * s), bw = w, bh = height - by - (int)(140 * s);
        round_rect(c, bx, by, bw, bh, (int)(16 * s), box);
        draw_text(c, bx + (int)(40 * s), by + (int)(70 * s), "What's new", 0.62f * s, accent);
        static NotesLine lines[NOTES_MAX_LINES];
        const unsigned count = notes_lines(lines);
        const unsigned last = count > NOTES_VISIBLE ? count - NOTES_VISIBLE : 0;
        const unsigned first = menu->scroll < last ? menu->scroll : last;
        const int line_h = (int)(66 * s), indent = (int)((float)span_width("- ", 2, NOTES_SCALE) * s);
        int y = by + (int)(150 * s);
        for (unsigned i = first; i < count && i < first + NOTES_VISIBLE; ++i, y += line_h) {
            const unsigned n = lines[i].length < sizeof line - 1 ? lines[i].length : (unsigned)sizeof line - 1;
            memcpy(line, lines[i].start, n);
            line[n] = '\0';
            draw_text(c, bx + (int)(40 * s) + (lines[i].indent ? indent : 0), y, line, NOTES_SCALE * s, ink);
        }
        if (!count)
            draw_text(c, bx + (int)(40 * s), y, "No notes for this version.", NOTES_SCALE * s, muted);
        if (first > 0)
            draw_text(c, bx + bw - (int)(40 * s) - text_width("More above", 0.45f * s), by + (int)(66 * s),
                      "More above", 0.45f * s, muted);
        if (first < last)
            draw_text(c, bx + bw - (int)(40 * s) - text_width("More below", 0.45f * s), by + bh - (int)(24 * s),
                      "More below", 0.45f * s, muted);
    } else {
        const int cy = top + (height - top) / 2 - (int)(150 * s), cx = width / 2;
        if (state == POKOPIA_UPDATE_CURRENT) {
            const int r = (int)(110 * s);
            disc(c, cx, cy, r, green);
            const int t = (int)(13 * s) + 1;
            stroke(c, cx - r * 45 / 100, cy + r * 2 / 100, cx - r * 12 / 100, cy + r * 36 / 100, t, white);
            stroke(c, cx - r * 12 / 100, cy + r * 36 / 100, cx + r * 50 / 100, cy - r * 32 / 100, t, white);
        }
        const char *title = state == POKOPIA_UPDATE_CURRENT  ? "You're up to date"
                            : state == POKOPIA_UPDATE_FAILED ? "Couldn't check for updates"
                            : state == POKOPIA_UPDATE_OFF    ? "Update checks are off"
                                                             : "Checking for updates...";
        if (state == POKOPIA_UPDATE_OFF)
            snprintf(line, sizeof line, "Turn on Send anonymous logs to check. You have version %s.",
                     pokopia_port_version);
        else if (state == POKOPIA_UPDATE_CURRENT)
            snprintf(line, sizeof line, "Version %s is the newest version.", pokopia_port_version);
        else if (state == POKOPIA_UPDATE_FAILED)
            snprintf(line, sizeof line, "The game tries again in a few minutes. You have version %s.",
                     pokopia_port_version);
        else
            snprintf(line, sizeof line, "You have version %s.", pokopia_port_version);
        const int ty = cy + (int)(210 * s);
        draw_text(c, cx - text_width(title, 0.85f * s) / 2, ty, title, 0.85f * s, ink);
        draw_text(c, cx - text_width(line, 0.55f * s) / 2, ty + (int)(80 * s), line, 0.55f * s, muted);
    }

    /* Legend: either button goes back. */
    const bool cross = menu->values.confirm == POKOPIA_CONFIRM_CROSS;
    const int legend_y = height - border - (int)(60 * s), icon_r = (int)(26 * s);
    int lx = x;
    button_icon(c, lx + icon_r, legend_y, icon_r, cross ? 'o' : 'x');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(c, lx, legend_y + (int)(18 * s), "Back", 0.55f * s, ink);
    lx += text_width("Back", 0.55f * s) + (int)(60 * s);
    if (notes_last_scroll() > 0) /* only when the notes are longer than the box */
        draw_text(c, lx, legend_y + (int)(18 * s), "Up/Down  Scroll", 0.55f * s, ink);
}

/* Word-wrapped text from (x, y), at most lines lines of room pixels; returns how many it drew. */
static int draw_wrapped(const Canvas *c, int x, int y, int room, int line_h, const char *text, float scale, Color color,
                        int lines)
{
    const char *p = text;
    int i = 0;
    for (; i < lines && *p; ++i) {
        char line[300];
        size_t n = 0, cut = 0;
        while (p[n] && n + 1 < sizeof line) {
            line[n] = p[n];
            line[n + 1] = '\0';
            if (text_width(line, scale) > room)
                break;
            if (p[n] == ' ')
                cut = n;
            ++n;
        }
        if (p[n] && cut)
            n = cut;
        memcpy(line, p, n);
        line[n] = '\0';
        draw_text(c, x, y + i * line_h, line, scale, color);
        p += n;
        while (*p == ' ')
            ++p;
    }
    return i;
}

/* 1.5.0: Mods > Get mods: the hub's list for this game, each with Get / Update / Installed; the selected one's
 * description, authors, size and what it can do below. */
static void hub_page_draw(const PokopiaMenu *menu, const Canvas *c, float s, int border, int head)
{
    const Color ink = {52, 54, 64}, muted = {110, 114, 126}, row_bg = {247, 248, 250}, select = {0, 168, 255},
                value_bg = {228, 231, 238}, green = {38, 140, 80}, orange = {200, 110, 20}, red = {190, 50, 40},
                box = {236, 238, 243}, accent = {48, 112, 232};
    const int width = (int)c->width, height = (int)c->height;
    const int x = (int)(60 * s), w = width - 2 * x, row_h = (int)(96 * s), gap = (int)(12 * s), radius = (int)(16 * s);
    char message[160];
    const int state = pokopia_hub_state(message, sizeof message);
    const unsigned count = pokopia_hub_count(), first = menu->hub_scroll;
    const int top = border + head + (int)(40 * s);
    char detail[600] = "";
    if (state != 2) {
        const char *title = state == 3 ? "Couldn't get the mod list" : "Getting the mod list...";
        draw_text(c, width / 2 - text_width(title, 0.8f * s) / 2, top + (int)(400 * s), title, 0.8f * s, ink);
        if (state == 3) {
            char line[220];
            snprintf(line, sizeof line, "%s Press the confirm button to try again.", message);
            draw_text(c, width / 2 - text_width(line, 0.52f * s) / 2, top + (int)(480 * s), line, 0.52f * s, muted);
        }
    }
    int y = top;
    for (unsigned i = first; state == 2 && i < count && i < first + MODS_VISIBLE; ++i, y += row_h + gap) {
        PokopiaHubRow row;
        if (!pokopia_hub_row(i, &row))
            continue;
        const bool selected = i == menu->hub_row;
        if (selected) {
            round_rect(c, x - (int)(8 * s), y - (int)(8 * s), w + (int)(16 * s), row_h + (int)(16 * s),
                       radius + (int)(8 * s), select);
            snprintf(detail, sizeof detail, "%s", row.detail);
        }
        round_rect(c, x, y, w, row_h, radius, row_bg);
        const int vw = (int)(420 * s), vx = x + w - vw - (int)(24 * s), vy = y + (int)(14 * s), vh = row_h - (int)(28 * s);
        const int text_y = y + row_h / 2 + (int)(20 * s);
        char label[96];
        snprintf(label, sizeof label, "%s", row.name);
        while (strlen(label) > 3 && x + (int)(36 * s) + text_width(label, 0.66f * s) > vx - (int)(140 * s))
            memcpy(label + strlen(label) - 4, "...", 4);
        draw_text(c, x + (int)(36 * s), text_y, label, 0.66f * s, ink);
        draw_text(c, x + (int)(36 * s) + text_width(label, 0.66f * s) + (int)(20 * s), text_y, row.version, 0.48f * s,
                  muted);
        const bool get = !strcmp(row.status, "Get") || !strcmp(row.status, "Update");
        const Color value_ink = get                                 ? (Color){255, 255, 255}
                                : !strcmp(row.status, "Installed")  ? green
                                : !strcmp(row.status, "Next start") ? orange
                                : !strncmp(row.status, "Failed", 6) ? red
                                                                    : ink;
        round_rect(c, vx, vy, vw, vh, (int)(12 * s), get ? accent : value_bg);
        draw_text(c, vx + (vw - text_width(row.status, 0.6f * s)) / 2, vy + vh / 2 + (int)(19 * s), row.status,
                  0.6f * s, value_ink);
    }
    if (first > 0)
        draw_text(c, x + w - text_width("More above", 0.45f * s), border + head + (int)(28 * s), "More above", 0.45f * s,
                  muted);
    const int list_end = top + MODS_VISIBLE * (row_h + gap);
    if (first + MODS_VISIBLE < count)
        draw_text(c, x + w - text_width("More below", 0.45f * s), list_end + (int)(6 * s), "More below", 0.45f * s,
                  muted);
    const int legend_y = height - border - (int)(60 * s), by = list_end + (int)(50 * s);
    const int bh = legend_y - (int)(70 * s) - by;
    if (*detail && bh > (int)(80 * s)) {
        round_rect(c, x, by, w, bh, radius, box);
        draw_wrapped(c, x + (int)(36 * s), by + (int)(62 * s), w - (int)(72 * s), (int)(54 * s), detail, 0.52f * s, ink,
                     (bh - (int)(40 * s)) / (int)(54 * s));
    }
    const bool cross = menu->values.confirm == POKOPIA_CONFIRM_CROSS;
    const int icon_r = (int)(26 * s);
    int lx = x;
    button_icon(c, lx + icon_r, legend_y, icon_r, cross ? 'x' : 'o');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(c, lx, legend_y + (int)(18 * s), "Get", 0.55f * s, ink);
    lx += text_width("Get", 0.55f * s) + (int)(50 * s);
    button_icon(c, lx + icon_r, legend_y, icon_r, cross ? 'o' : 'x');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(c, lx, legend_y + (int)(18 * s), "Back", 0.55f * s, ink);
    lx += text_width("Back", 0.55f * s) + (int)(50 * s);
    button_icon(c, lx + icon_r, legend_y, icon_r, 's');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(c, lx, legend_y + (int)(18 * s), "About", 0.55f * s, ink);
}

/* 1.5.0: Port settings > Game > Mods: the list (Import, Restart, the mods) or one mod's settings; the selected row's
 * description below; drawn below the header band, panel already filled. */
static void mods_page_draw(const PokopiaMenu *menu, const Canvas *c, float s, int border, int head)
{
    const Color ink = {52, 54, 64}, muted = {110, 114, 126}, row_bg = {247, 248, 250}, select = {0, 168, 255},
                value_bg = {228, 231, 238}, green = {38, 140, 80}, orange = {200, 110, 20}, red = {190, 50, 40},
                action_bg = {48, 112, 232}, white = {255, 255, 255}, box = {236, 238, 243};
    const int width = (int)c->width, height = (int)c->height;
    const int x = (int)(60 * s), w = width - 2 * x, row_h = (int)(96 * s), gap = (int)(12 * s), radius = (int)(16 * s);
    const bool in_settings = menu->mods_settings > 0;
    const unsigned mod = menu->mods_settings - 1;
    static int kinds[512];
    const unsigned count = in_settings ? mods_setting_count(mod) : mods_rows(kinds, 512);
    const unsigned row = in_settings ? menu->setting_row : menu->mods_row;
    const unsigned visible = in_settings ? SETTINGS_VISIBLE : MODS_VISIBLE;
    const unsigned first = in_settings ? menu->setting_scroll : menu->mods_scroll;
    int y = border + head + (int)(40 * s);
    const char *detail = "";
    char detail_buffer[300];
    for (unsigned i = first; i < count && i < first + visible; ++i, y += row_h + gap) {
        const bool selected = i == row;
        if (selected)
            round_rect(c, x - (int)(8 * s), y - (int)(8 * s), w + (int)(16 * s), row_h + (int)(16 * s),
                       radius + (int)(8 * s), select);
        round_rect(c, x, y, w, row_h, radius, row_bg);
        const int vw = (int)(420 * s), vx = x + w - vw - (int)(24 * s), vy = y + (int)(14 * s), vh = row_h - (int)(28 * s);
        const int text_y = y + row_h / 2 + (int)(20 * s);
        char label[96], value[96];
        Color value_ink = ink;
        bool arrows = false, button = false;
        if (in_settings) {
            int kind = 0;
            bool restart = false;
            if (!pokopia_mods_setting_row(mod, i, label, sizeof label, value, sizeof value, &kind, &restart))
                continue;
            arrows = kind == 1 || kind == 2 || kind == 3;
            button = kind == 6;
            if (selected) {
                snprintf(detail_buffer, sizeof detail_buffer, "%s%s", pokopia_mods_setting_description(mod, i),
                         restart ? "  (Applies after restarting the game.)" : "");
                detail = detail_buffer;
            }
        } else if (kinds[i] == MODS_ROW_HUB) {
            snprintf(label, sizeof label, "Get mods from the Modtopia hub");
            snprintf(value, sizeof value, "Browse");
            if (selected)
                detail = "The community's mods for your game version that run on the PS5, downloaded over the internet. "
                         "Nobody reviews them: only get mods you trust.";
        } else if (kinds[i] == MODS_ROW_IMPORT) {
            snprintf(label, sizeof label, "Import mods from USB");
            snprintf(value, sizeof value, "Import");
            if (selected) {
                static char text[260];
                snprintf(text, sizeof text,
                         "Copies .pkmod files from a USB drive (its top folder, Pokopia or Pokopia/mods) into the game's "
                         "mods folder, %s. You can also copy them there with FTP.",
                         pokopia_data_in_title() ? "pokopia-data/mods in the game's own folder" : "/data/pokopia/mods");
                detail = text;
            }
        } else if (kinds[i] == MODS_ROW_RESTART) {
            snprintf(label, sizeof label, "Restart the game to apply changes");
            snprintf(value, sizeof value, "Restart");
            value_ink = orange;
            if (selected)
                detail = "Mods are switched on and off when the game starts.";
        } else {
            PokopiaModRow info;
            if (!pokopia_mods_list_row((unsigned)kinds[i], &info))
                continue;
            snprintf(label, sizeof label, "%s", info.name);
            snprintf(value, sizeof value, "%s", info.status);
            value_ink = !strcmp(info.status, "On")              ? green
                        : !strcmp(info.status, "Needs your OK") ? orange
                        : !strcmp(info.status, "Error")         ? red
                        : !strcmp(info.status, "Off")           ? muted
                                                                : ink;
            const int lw = text_width(label, 0.66f * s);
            draw_text(c, x + (int)(36 * s) + lw + (int)(20 * s), text_y, info.version, 0.48f * s, muted);
            if (selected) {
                snprintf(detail_buffer, sizeof detail_buffer, "%s", *info.detail ? info.detail : "No description.");
                detail = detail_buffer;
            }
        }
        /* a long label stops short of the value */
        while (strlen(label) > 3 && x + (int)(36 * s) + text_width(label, 0.66f * s) > vx - (int)(24 * s))
            memcpy(label + strlen(label) - 4, "...", 4);
        draw_text(c, x + (int)(36 * s), text_y, label, 0.66f * s, ink);
        round_rect(c, vx, vy, vw, vh, (int)(12 * s), button ? action_bg : value_bg);
        /* a long value (text) keeps its start */
        char shown[40];
        snprintf(shown, sizeof shown, "%s", value);
        while (strlen(shown) > 3 && text_width(shown, 0.6f * s) > vw - (int)(80 * s))
            memcpy(shown + strlen(shown) - 4, "...", 4);
        draw_text(c, vx + (vw - text_width(shown, 0.6f * s)) / 2, vy + vh / 2 + (int)(19 * s), shown, 0.6f * s,
                  button ? white : value_ink);
        if (selected && arrows) {
            draw_text(c, vx + (int)(18 * s), vy + vh / 2 + (int)(19 * s), "<", 0.6f * s, value_ink);
            draw_text(c, vx + vw - (int)(18 * s) - text_width(">", 0.6f * s), vy + vh / 2 + (int)(19 * s), ">",
                      0.6f * s, value_ink);
        }
    }
    if (first > 0)
        draw_text(c, x + w - text_width("More above", 0.45f * s), border + head + (int)(28 * s), "More above", 0.45f * s,
                  muted);
    const int list_end = border + head + (int)(40 * s) + (int)visible * (row_h + gap);
    if (first + visible < count)
        draw_text(c, x + w - text_width("More below", 0.45f * s), list_end + (int)(6 * s), "More below", 0.45f * s,
                  muted);
    char none[260];
    snprintf(none, sizeof none,
             "No mods yet. Browse the Modtopia hub above, or put .pkmod files for your game version on a USB drive and "
             "choose Import, or copy them to %s with FTP.",
             pokopia_data_in_title() ? "pokopia-data/mods in the game's own folder" : "/data/pokopia/mods");
    if (!in_settings && count == 2)
        draw_wrapped(c, x + (int)(20 * s), border + head + (int)(40 * s) + row_h + gap + (int)(60 * s), w - (int)(40 * s),
                     (int)(56 * s),
                     none,
                     0.56f * s, ink, 4);

    /* the selected row's description */
    const int legend_y = height - border - (int)(60 * s), by = list_end + (int)(50 * s);
    const int bh = legend_y - (int)(70 * s) - by;
    if (*detail && bh > (int)(80 * s)) {
        round_rect(c, x, by, w, bh, radius, box);
        draw_wrapped(c, x + (int)(36 * s), by + (int)(62 * s), w - (int)(72 * s), (int)(54 * s), detail, 0.52f * s, ink,
                     (bh - (int)(40 * s)) / (int)(54 * s));
    }

    /* Legend */
    const bool cross = menu->values.confirm == POKOPIA_CONFIRM_CROSS;
    const int icon_r = (int)(26 * s);
    int lx = x;
    const char *const a_label = in_settings ? "Change" : "Choose / switch";
    button_icon(c, lx + icon_r, legend_y, icon_r, cross ? 'x' : 'o');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(c, lx, legend_y + (int)(18 * s), a_label, 0.55f * s, ink);
    lx += text_width(a_label, 0.55f * s) + (int)(50 * s);
    button_icon(c, lx + icon_r, legend_y, icon_r, cross ? 'o' : 'x');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(c, lx, legend_y + (int)(18 * s), "Back", 0.55f * s, ink);
    lx += text_width("Back", 0.55f * s) + (int)(50 * s);
    if (!in_settings) {
        button_icon(c, lx + icon_r, legend_y, icon_r, 't');
        lx += 2 * icon_r + (int)(14 * s);
        draw_text(c, lx, legend_y + (int)(18 * s), "Settings", 0.55f * s, ink);
        lx += text_width("Settings", 0.55f * s) + (int)(50 * s);
        button_icon(c, lx + icon_r, legend_y, icon_r, 's');
        lx += 2 * icon_r + (int)(14 * s);
        draw_text(c, lx, legend_y + (int)(18 * s), "About", 0.55f * s, ink);
    } else {
        draw_text(c, lx, legend_y + (int)(18 * s), "Left/Right  Change", 0.55f * s, ink);
    }
}

void pokopia_menu_draw(const PokopiaMenu *menu, uint8_t *pixels, unsigned width, unsigned height, bool bgra)
{
    /* Laid out for a 1600-pixel-wide panel and scaled. */
    const float s = (float)width / 1600.0f;
    const Color band = {38, 52, 128}, white = {255, 255, 255}, panel = {214, 217, 224}, row_bg = {247, 248, 250},
                ink = {52, 54, 64}, select = {0, 168, 255}, muted = {150, 154, 164}, value_bg = {228, 231, 238},
                close_bg = {48, 112, 232}, frame = {24, 32, 80};
    const Canvas c = {pixels, width, height, bgra};
    fill(&c, 0, 0, (int)width, (int)height, frame);
    const int border = (int)(6 * s) + 1, head = (int)(150 * s);
    fill(&c, border, border, (int)width - 2 * border, head, band);
    char page_title[96] = "Port settings";
    if (menu->updates) {
        snprintf(page_title, sizeof page_title, "Updates");
    } else if (menu->mods && menu->hub) {
        snprintf(page_title, sizeof page_title, "Modtopia hub");
    } else if (menu->mods && menu->mods_settings) {
        PokopiaModRow info;
        snprintf(page_title, sizeof page_title, "%s",
                 pokopia_mods_list_row(menu->mods_settings - 1, &info) ? info.name : "Mod settings");
    } else if (menu->mods) {
        snprintf(page_title, sizeof page_title, "Mods");
    }
    draw_text(&c, (int)(60 * s), (int)(100 * s), page_title, 0.9f * s, white);
    /* A render resolution change takes effect on the next start: say so while it differs. */
    const bool restart = menu->values.render_height != pokopia_render_height_running;
    char version_hint[64];
    snprintf(version_hint, sizeof version_hint, "Pokopia PS5 version %s", pokopia_port_version);
    const bool mods_restart = menu->mods && pokopia_mods_restart_pending();
    char mods_hint[64];
    snprintf(mods_hint, sizeof mods_hint, "Modtopia mods for Pokopia %s", pokopia_mods_game());
    const char *const hint = menu->updates ? version_hint
                             : mods_restart ? "Mod changes apply after restarting the game"
                             : menu->mods   ? mods_hint
                             : restart      ? "Render resolution applies after restarting the game"
                                            : "PS5 port only - the game's own settings are unchanged";
    draw_text(&c, (int)width - (int)(60 * s) - text_width(hint, 0.45f * s), (int)(98 * s), hint, 0.45f * s,
              (restart && !menu->updates && !menu->mods) || mods_restart ? (Color){255, 214, 120}
                                                                         : (Color){190, 200, 240});
    fill(&c, border, border + head, (int)width - 2 * border, (int)height - 2 * border - head, panel);
    if (menu->updates) {
        updates_page_draw(menu, &c, s, border, head);
        return;
    }
    if (menu->mods) {
        if (menu->hub)
            hub_page_draw(menu, &c, s, border, head);
        else
            mods_page_draw(menu, &c, s, border, head);
        if (!menu->notice)
            return;
    }

    if (!menu->mods) {
    static const char *const labels[POKOPIA_MENU_ROWS] = {
        "FPS counter", "Debug info", "Button prompts", "Confirm button", "Controller speaker", "Vibration",
        "Frame rate cap", "Frame generation",
        "Upscaler",
        "FSR sharpness", "Render resolution", "Send anonymous logs", "Link Play", "DLC", "Game files", "Updates",
        "Lossless Scaling file", "Mods", "Data folder", "Save backups", "Emulator save", "Close",
    };
    const int row_h = (int)(100 * s), gap = (int)(14 * s), x = (int)(60 * s), w = (int)width - 2 * x;
    const int radius = (int)(16 * s);
    /* 1.5.0: the tab strip, with L1 and R1 (Xbox prompts: LB and RB) at its ends */
    const bool xbox = menu->values.prompts == POKOPIA_PROMPTS_XBOX;
    {
        const Color tab_bg = {228, 231, 238}, tab_on = {48, 112, 232};
        const int ty = border + head + (int)(30 * s), th = (int)(84 * s), key_w = (int)(90 * s);
        const int tw = (w - 2 * key_w - (int)(40 * s)) / POKOPIA_MENU_TABS;
        int tx = x;
        round_rect(&c, tx, ty + (int)(14 * s), key_w, th - (int)(28 * s), (int)(12 * s), (Color){60, 62, 72});
        draw_text(&c, tx + (key_w - text_width(xbox ? "LB" : "L1", 0.55f * s)) / 2, ty + th / 2 + (int)(18 * s), xbox ? "LB" : "L1", 0.55f * s,
                  white);
        tx += key_w + (int)(20 * s);
        for (unsigned t = 0; t < POKOPIA_MENU_TABS; ++t, tx += tw) {
            const bool on = t == menu->tab;
            round_rect(&c, tx + (int)(6 * s), ty, tw - (int)(12 * s), th, (int)(14 * s), on ? tab_on : tab_bg);
            draw_text(&c, tx + (tw - text_width(menu_tab_names[t], 0.62f * s)) / 2, ty + th / 2 + (int)(20 * s),
                      menu_tab_names[t], 0.62f * s, on ? white : ink);
        }
        tx += (int)(20 * s);
        round_rect(&c, tx, ty + (int)(14 * s), key_w, th - (int)(28 * s), (int)(12 * s), (Color){60, 62, 72});
        draw_text(&c, tx + (key_w - text_width(xbox ? "RB" : "R1", 0.55f * s)) / 2, ty + th / 2 + (int)(18 * s), xbox ? "RB" : "R1", 0.55f * s,
                  white);
    }
    int y = border + head + (int)(150 * s);
    const unsigned tab_rows = menu_tab_count(menu->tab);
    for (unsigned at = 0; at < tab_rows; ++at) {
        const unsigned row = menu_tab_rows[menu->tab][at];
        const bool selected = row == menu->row;
        const bool closing = row == POKOPIA_MENU_CLOSE;
        const bool inactive = row == POKOPIA_MENU_SHARPNESS && menu->values.upscaler != POKOPIA_UPSCALER_FSR;
        if (closing) /* Close sits at the bottom of every tab */
            y = (int)height - border - (int)(130 * s) - row_h - (int)(16 * s);
        if (selected)
            round_rect(&c, x - (int)(8 * s), y - (int)(8 * s), w + (int)(16 * s), row_h + (int)(16 * s),
                       radius + (int)(8 * s), select);
        if (closing) {
            const int cw = (int)(360 * s), cx = x + (w - cw) / 2;
            round_rect(&c, cx, y, cw, row_h, radius, close_bg);
            draw_text(&c, cx + (cw - text_width(labels[row], 0.7f * s)) / 2, y + row_h / 2 + (int)(22 * s), labels[row],
                      0.7f * s, white);
            if (selected) /* the highlight is the button itself */
                ;
            y += row_h + gap;
            continue;
        }
        round_rect(&c, x, y, w, row_h, radius, row_bg);
        draw_text(&c, x + (int)(36 * s), y + row_h / 2 + (int)(22 * s), labels[row], 0.7f * s, inactive ? muted : ink);
        char buffer[32];
        const char *value = menu_value(&menu->values, row, buffer, sizeof buffer);
        if (row == POKOPIA_MENU_SAVES) {
            char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME];
            const unsigned count = hzn_save_backup_list(names);
            value = "None yet";
            if (count) {
                hzn_save_backup_label(names[menu->save_pick < count ? menu->save_pick : 0], buffer, sizeof buffer);
                value = buffer;
            }
        }
        if (row == POKOPIA_MENU_EMUSAVE) {
            HznFoundSave found[HZN_IMPORTS_LISTED];
            const unsigned count = hzn_save_import_list(found);
            value = "None found";
            if (count) { /* the name, or the date to tell two with the same name apart */
                const HznFoundSave *const save = &found[menu->import_pick < count ? menu->import_pick : 0];
                bool twice = false;
                for (unsigned i = 0; i < count; ++i)
                    twice = twice || (&found[i] != save && !strcmp(found[i].from, save->from));
                if (twice)
                    hzn_save_import_when(save, buffer, sizeof buffer);
                else
                    snprintf(buffer, sizeof buffer, "%s", save->from);
                value = buffer;
            }
        }
        const int vw = (int)(420 * s), vx = x + w - vw - (int)(24 * s), vy = y + (int)(14 * s), vh = row_h - (int)(28 * s);
        round_rect(&c, vx, vy, vw, vh, (int)(12 * s), value_bg);
        const Color value_ink = inactive ? muted : ink;
        draw_text(&c, vx + (vw - text_width(value, 0.65f * s)) / 2, vy + vh / 2 + (int)(20 * s), value, 0.65f * s,
                  value_ink);
        if (selected) {
            if (row != POKOPIA_MENU_UPDATES && row != POKOPIA_MENU_DLC && row != POKOPIA_MENU_GAMEFILES &&
                row != POKOPIA_MENU_LOSSLESS && row != POKOPIA_MENU_MODS) /* these only open or run */
                draw_text(&c, vx + (int)(18 * s), vy + vh / 2 + (int)(20 * s), "<", 0.65f * s, value_ink);
            draw_text(&c, vx + vw - (int)(18 * s) - text_width(">", 0.65f * s), vy + vh / 2 + (int)(20 * s), ">",
                      0.65f * s, value_ink);
        }
        y += row_h + gap;
    }

    /* Legend: the button acting as A changes, the one acting as B closes. */
    const bool cross = menu->values.confirm == POKOPIA_CONFIRM_CROSS;
    const int legend_y = (int)height - border - (int)(60 * s), icon_r = (int)(26 * s);
    int lx = x;
    button_icon(&c, lx + icon_r, legend_y, icon_r, cross ? 'x' : 'o');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(&c, lx, legend_y + (int)(18 * s), "Change", 0.55f * s, ink);
    lx += text_width("Change", 0.55f * s) + (int)(60 * s);
    button_icon(&c, lx + icon_r, legend_y, icon_r, cross ? 'o' : 'x');
    lx += 2 * icon_r + (int)(14 * s);
    draw_text(&c, lx, legend_y + (int)(18 * s), "Close", 0.55f * s, ink);
    lx += text_width("Close", 0.55f * s) + (int)(60 * s);
    draw_text(&c, lx, legend_y + (int)(18 * s), xbox ? "Left/Right  Change    Up/Down  Select    LB/RB  Tabs"
                   : "Left/Right  Change    Up/Down  Select    L1/R1  Tabs", 0.55f * s,
              ink);
    } /* !menu->mods */

    if (menu->notice) {
        /* Pop-up over the middle of the panel; 1.5.0: taller for a long message (the import directions), up to six lines */
        const int bw = (int)(1180 * s), room = bw - (int)(80 * s);
        const int text_lines = (menu->ask_restart || menu->ask_allow || menu->ask_relaunch) ? 4 : (text_width(menu->notice_text, 0.62f * s) + room - 1) / room + 1;
        const int shown_lines = text_lines < 3 ? 3 : text_lines > 6 ? 6 : text_lines;
        const int bh = (int)((430 + 70 * ((menu->ask_restart || menu->ask_allow || menu->ask_relaunch) ? 0 : shown_lines - 3)) * s);
        const int bx = ((int)width - bw) / 2, by = ((int)height - bh) / 2;
        round_rect(&c, bx - (int)(8 * s), by - (int)(8 * s), bw + (int)(16 * s), bh + (int)(16 * s), (int)(30 * s), frame);
        round_rect(&c, bx, by, bw, bh, (int)(24 * s), row_bg);
        round_rect(&c, bx, by, bw, (int)(110 * s), (int)(24 * s), band);
        fill(&c, bx, by + (int)(80 * s), bw, (int)(30 * s), band);
        const char *title = menu->notice_title;
        draw_text(&c, bx + (bw - text_width(title, 0.8f * s)) / 2, by + (int)(76 * s), title, 0.8f * s, white);
        /* the message, word-wrapped (four lines for a question, which has no "press any button" line) */
        const char *p = menu->notice_text;
        for (int i = 0; i < ((menu->ask_restart || menu->ask_allow || menu->ask_relaunch) ? 4 : shown_lines) && *p; ++i) {
            char line[300];
            size_t n = 0, cut = 0;
            while (p[n] && n + 1 < sizeof line) {
                line[n] = p[n];
                line[n + 1] = '\0';
                if (text_width(line, 0.62f * s) > room)
                    break;
                if (p[n] == ' ')
                    cut = n;
                ++n;
            }
            if (p[n] && cut)
                n = cut;
            memcpy(line, p, n);
            line[n] = '\0';
            draw_text(&c, bx + (bw - text_width(line, 0.62f * s)) / 2, by + (int)((180 + 70 * i) * s), line, 0.62f * s, ink);
            p += n;
            while (*p == ' ')
                ++p;
        }
        const char *const dismiss = (menu->ask_restart || menu->ask_allow || menu->ask_relaunch) ? "" : "Press any button to continue";
        draw_text(&c, bx + (bw - text_width(dismiss, 0.5f * s)) / 2, by + bh - (int)(40 * s), dismiss, 0.5f * s, muted);
    }
}

/* --- the first-launch setup screen ------------------------------------------------------------------------ */

static void check_mark(const Canvas *c, int cx, int cy, int r, bool ok)
{
    const Color green = {38, 166, 91}, red = {200, 70, 50}, white = {255, 255, 255};
    disc(c, cx, cy, r, ok ? green : red);
    const int t = r / 7 + 1;
    if (ok) {
        stroke(c, cx - r * 45 / 100, cy + r * 2 / 100, cx - r * 12 / 100, cy + r * 36 / 100, t, white);
        stroke(c, cx - r * 12 / 100, cy + r * 36 / 100, cx + r * 50 / 100, cy - r * 32 / 100, t, white);
    } else {
        stroke(c, cx - r * 35 / 100, cy - r * 35 / 100, cx + r * 35 / 100, cy + r * 35 / 100, t, white);
        stroke(c, cx - r * 35 / 100, cy + r * 35 / 100, cx + r * 35 / 100, cy - r * 35 / 100, t, white);
    }
}

static void bar(const Canvas *c, int x, int y, int w, int h, uint64_t done, uint64_t total)
{
    const Color track = {214, 219, 233}, fillc = {0, 168, 255};
    round_rect(c, x, y, w, h, h / 2, track);
    const int filled = total ? (int)((double)w * (double)(done > total ? total : done) / (double)total) : 0;
    if (filled > h)
        round_rect(c, x, y, filled, h, h / 2, fillc);
}

void pokopia_setup_draw(const PokopiaSetupView *v, uint8_t *pixels, unsigned width, unsigned height, bool bgra)
{
    /* Laid out for a 1600 x 900 screen and scaled. */
    const float s = (float)width / 1600.0f;
    const Color back = {27, 35, 80}, band = {38, 52, 128}, white = {255, 255, 255}, card = {243, 245, 250},
                ink = {46, 49, 64}, muted = {107, 113, 132}, soft = {190, 200, 240}, accent = {0, 140, 230},
                button = {47, 111, 232}, button_off = {154, 165, 196}, good = {31, 143, 78};
    const Canvas c = {pixels, width, height, bgra};
    fill(&c, 0, 0, (int)width, (int)height, back);
    fill(&c, 0, 0, (int)width, (int)(96 * s), band);
    draw_text(&c, (int)(60 * s), (int)(64 * s), "Pokopia PS5 setup", 0.9f * s, white);
    char line[220];
    snprintf(line, sizeof line, "Version %s", v->version ? v->version : "");
    draw_text(&c, (int)width - (int)(60 * s) - text_width(line, 0.45f * s), (int)(62 * s), line, 0.45f * s, soft);

    const int x = (int)(60 * s), w = (int)width - 2 * x, r = (int)(16 * s);
    /* card 1: the game files */
    int y = (int)(130 * s);
    round_rect(&c, x, y, w, (int)(200 * s), r, card);
    draw_text(&c, x + (int)(36 * s), y + (int)(56 * s), "Your game files (Pokopia 2.0.1 or 3.0.0)", 0.62f * s, ink);
    check_mark(&c, x + (int)(60 * s), y + (int)(110 * s), (int)(20 * s), v->exefs);
    draw_text(&c, x + (int)(96 * s), y + (int)(124 * s), v->exefs ? "exefs found" : "exefs missing", 0.55f * s, ink);
    check_mark(&c, x + (int)(400 * s), y + (int)(110 * s), (int)(20 * s), v->romfs);
    draw_text(&c, x + (int)(436 * s), y + (int)(124 * s), v->romfs ? "romfs found" : "romfs missing", 0.55f * s, ink);
    const char *state = v->ok ? "Ready to play." : (v->why && v->why[0] ? v->why : "Send your game files from a computer (below).");
    draw_text(&c, x + (int)(36 * s), y + (int)(172 * s), state, 0.5f * s, v->ok ? good : muted);

    /* card 2: the web page */
    y = (int)(356 * s);
    round_rect(&c, x, y, w, (int)(330 * s), r, card);
    draw_text(&c, x + (int)(36 * s), y + (int)(56 * s), "Send them from your computer", 0.62f * s, ink);
    if (v->address && v->address[0]) {
        draw_text(&c, x + (int)(36 * s), y + (int)(104 * s), "On a computer on the same network, open:", 0.5f * s, muted);
        draw_text(&c, x + (int)(36 * s), y + (int)(168 * s), v->address, 0.95f * s, accent);
        if (v->code && v->code[0]) {
            snprintf(line, sizeof line, "Code  %s", v->code);
            draw_text(&c, x + w - (int)(36 * s) - text_width(line, 0.95f * s), y + (int)(168 * s), line, 0.95f * s, ink);
        }
    } else {
        draw_text(&c, x + (int)(36 * s), y + (int)(130 * s), "The PS5 is not connected to a network.", 0.55f * s, muted);
    }
    if (v->uploading || (v->batch_size && v->batch_done < v->batch_size && v->connected)) {
        snprintf(line, sizeof line, "Receiving %s (%u of %u)", v->current ? v->current : "", v->files_done + 1,
                 v->files_total ? v->files_total : 1);
        draw_text(&c, x + (int)(36 * s), y + (int)(226 * s), line, 0.48f * s, ink);
        bar(&c, x + (int)(36 * s), y + (int)(244 * s), w - (int)(72 * s), (int)(16 * s), v->batch_done, v->batch_size);
        int at = snprintf(line, sizeof line, "%.2f of %.2f GB", (double)v->batch_done / 1073741824.0,
                          (double)v->batch_size / 1073741824.0);
        if (v->speed > 1.0 && at > 0 && at < (int)sizeof line) {
            const double left = v->batch_size > v->batch_done ? (double)(v->batch_size - v->batch_done) / v->speed : 0.0;
            at += snprintf(line + at, sizeof line - (size_t)at, "    %.1f MB/s", v->speed / 1048576.0);
            if (at > 0 && at < (int)sizeof line)
                snprintf(line + at, sizeof line - (size_t)at, left >= 90.0 ? "    about %.0f min left" : "    under 2 min left",
                         left / 60.0);
        }
        draw_text(&c, x + (int)(36 * s), y + (int)(300 * s), line, 0.45f * s, muted);
    } else {
        const char *text = v->message && v->message[0] ? v->message
                         : v->connected ? "A computer is connected."
                                        : "Waiting for a computer. You can also import a save there.";
        draw_text(&c, x + (int)(36 * s), y + (int)(240 * s), text, 0.5f * s, v->connected ? good : muted);
        draw_text(&c, x + (int)(36 * s), y + (int)(296 * s),
                  "Or copy the exefs and romfs folders by FTP to /data/homebrew/PPSA94011/game", 0.42f * s, muted);
    }

    /* 1.5.3: a save from an emulator on this PS5, between the card and the button */
    const bool offer = v->save_offer && v->save_offer[0];
    if (offer) {
        const int oy = (int)(698 * s), oh = (int)(66 * s), icon_r = (int)(20 * s);
        round_rect(&c, x, oy, w, oh, r, card);
        int right = x + w - (int)(36 * s);
        if (v->save_button && v->save_button[0]) {
            right -= text_width(v->save_button, 0.5f * s);
            draw_text(&c, right, oy + (int)(42 * s), v->save_button, 0.5f * s, accent);
            right -= (int)(14 * s) + icon_r;
            button_icon(&c, right, oy + oh / 2, icon_r, 't');
            right -= icon_r + (int)(20 * s);
        }
        const int left = x + (int)(36 * s);
        float scale = 0.5f * s;
        const int long_ = text_width(v->save_offer, scale);
        if (long_ > right - left && long_ > 0)
            scale = scale * (float)(right - left) / (float)long_;
        draw_text(&c, left, oy + (int)(42 * s), v->save_offer, scale, ink);
    }

    /* the button */
    const int bw = (int)(420 * s), bh = (int)((offer ? 66 : 84) * s), bx = ((int)width - bw) / 2,
              by = (int)((offer ? 780 : 730) * s);
    round_rect(&c, bx, by, bw, bh, (int)(18 * s), v->ok ? button : button_off);
    const char *label = v->starting ? "Restarting..." : "Restart game";
    draw_text(&c, bx + (bw - text_width(label, 0.72f * s)) / 2, by + bh / 2 + (int)((offer ? 15 : 22) * s), label, 0.72f * s, white);
    if (v->ok && !v->starting) {
        const int icon_r = (int)(24 * s), lx = bx + (bw - text_width("Restart game", 0.5f * s)) / 2 - icon_r;
        const int under = (int)((offer ? 26 : 40) * s);
        button_icon(&c, lx, by + bh + under, icon_r, v->confirm_cross ? 'x' : 'o');
        draw_text(&c, lx + icon_r + (int)(14 * s), by + bh + under + (int)(16 * s), "Restart game", 0.5f * s, soft);
    }
}

/* A notice from the maintainer's server (an update is available, or a message), drawn as a band for
 * the top of the screen: the accent bar, "Pokopia PS5" and the text, shrunk to fit. */
void pokopia_notice_draw(const char *text, uint8_t *pixels, unsigned width, unsigned height, bool bgra)
{
    const float s = (float)width / 1600.0f;
    const Color frame = {24, 32, 80}, band = {38, 52, 128}, accent = {0, 168, 255}, white = {255, 255, 255},
                soft = {190, 200, 240};
    const Canvas c = {pixels, width, height, bgra};
    fill(&c, 0, 0, (int)width, (int)height, frame);
    const int border = (int)(4 * s) + 1;
    fill(&c, border, border, (int)width - 2 * border, (int)height - 2 * border, band);
    fill(&c, border, border, (int)(14 * s) + 1, (int)height - 2 * border, accent);
    const int x = (int)(50 * s);
    draw_text(&c, x, (int)(52 * s), "Pokopia PS5", 0.45f * s, soft);
    float scale = 0.72f * s;
    const int room = (int)width - x - (int)(40 * s);
    const int w = text_width(text, scale);
    if (w > room && w > 0)
        scale = scale * (float)room / (float)w;
    draw_text(&c, x, (int)height - (int)(40 * s), text, scale, white);
}

/* --- the save request prompt ------------------------------------------------------------------------------- */

void pokopia_save_prompt_draw(const char *message, int choice, bool cross, uint8_t *pixels, unsigned width,
                              unsigned height, bool bgra)
{
    pokopia_question_draw("Help fix a bug",
                          message && *message ? message : "The developer would like a copy of your save to fix a bug.",
                          "Send my save", "Don't send", choice, cross, pixels, width, height, bgra);
}

void pokopia_question_draw(const char *title, const char *message, const char *yes, const char *no, int choice,
                           bool cross, uint8_t *pixels, unsigned width, unsigned height, bool bgra)
{
    /* Laid out for a 1400 x 600 panel and scaled. */
    const float s = (float)width / 1400.0f;
    const Color frame = {24, 32, 80}, band = {38, 52, 128}, white = {255, 255, 255}, panel = {247, 248, 250},
                ink = {52, 54, 64}, select = {0, 168, 255}, button = {228, 231, 238}, send = {48, 112, 232};
    const Canvas c = {pixels, width, height, bgra};
    fill(&c, 0, 0, (int)width, (int)height, frame);
    const int border = (int)(6 * s) + 1, head = (int)(110 * s);
    fill(&c, border, border, (int)width - 2 * border, head, band);
    draw_text(&c, (int)(50 * s), (int)(76 * s), title, 0.8f * s, white);
    static const char *const brand = "Pokopia PS5";
    draw_text(&c, (int)width - (int)(50 * s) - text_width(brand, 0.45f * s), (int)(72 * s), brand, 0.45f * s,
              (Color){190, 200, 240});
    fill(&c, border, border + head, (int)width - 2 * border, (int)height - 2 * border - head, panel);

    /* the message, word-wrapped to four lines */
    const char *p = message ? message : "";
    const float text_scale = 0.6f * s;
    const int room = (int)width - (int)(100 * s);
    for (int i = 0; i < 4 && *p; ++i) {
        char line[220];
        size_t n = 0, cut = 0;
        while (p[n] && n + 1 < sizeof line) {
            line[n] = p[n];
            line[n + 1] = '\0';
            if (text_width(line, text_scale) > room)
                break;
            if (p[n] == ' ')
                cut = n;
            ++n;
        }
        if (p[n] && cut)
            n = cut;
        memcpy(line, p, n);
        line[n] = '\0';
        draw_text(&c, (int)(50 * s), (int)((190 + 62 * i) * s), line, text_scale, ink);
        p += n;
        while (*p == ' ')
            ++p;
    }

    /* the two buttons */
    const char *const labels[2] = {yes, no};
    const int bw = (int)(470 * s), bh = (int)(96 * s), gap = (int)(60 * s), by = (int)height - (int)(200 * s);
    int bx = ((int)width - 2 * bw - gap) / 2;
    for (int i = 0; i < 2; ++i, bx += bw + gap) {
        const bool selected = i == choice;
        if (selected)
            round_rect(&c, bx - (int)(8 * s), by - (int)(8 * s), bw + (int)(16 * s), bh + (int)(16 * s), (int)(24 * s),
                       select);
        round_rect(&c, bx, by, bw, bh, (int)(16 * s), selected ? send : button);
        draw_text(&c, bx + (bw - text_width(labels[i], 0.62f * s)) / 2, by + bh / 2 + (int)(20 * s), labels[i],
                  0.62f * s, selected ? white : ink);
    }

    /* legend: the confirm button chooses, the other one never sends */
    const int legend_y = (int)height - border - (int)(44 * s), icon_r = (int)(22 * s);
    int lx = (int)(50 * s);
    button_icon(&c, lx + icon_r, legend_y, icon_r, cross ? 'x' : 'o');
    lx += 2 * icon_r + (int)(12 * s);
    draw_text(&c, lx, legend_y + (int)(16 * s), "Choose", 0.5f * s, ink);
    lx += text_width("Choose", 0.5f * s) + (int)(50 * s);
    button_icon(&c, lx + icon_r, legend_y, icon_r, cross ? 'o' : 'x');
    lx += 2 * icon_r + (int)(12 * s);
    draw_text(&c, lx, legend_y + (int)(16 * s), no, 0.5f * s, ink);
    lx += text_width(no, 0.5f * s) + (int)(50 * s);
    draw_text(&c, lx, legend_y + (int)(16 * s), "Left/Right  Select", 0.5f * s, ink);
}
