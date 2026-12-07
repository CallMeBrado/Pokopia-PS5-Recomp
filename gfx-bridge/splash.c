/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The launch splash: one frame on the game's display as soon as it opens, which stays on screen until the game
 * draws its first frame (the boot spends several seconds before that). The picture is built in from
 * splash_qoi.inc (ps5/title/splash/make-splash.py): 1920x1080, QOI (https://qoiformat.org), base64. */
#include "splash.h"

#include <stdlib.h>
#include <string.h>

static const char splash_base64[] =
#include "splash_qoi.inc"
    ;

/* base64 to bytes; the length written, 0 on a bad character. */
static size_t from_base64(const char *in, size_t n, uint8_t *out)
{
    static int8_t value[256];
    if (!value['B']) {
        memset(value, -1, sizeof value);
        const char *alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i)
            value[(uint8_t)alphabet[i]] = (int8_t)i;
    }
    size_t written = 0;
    uint32_t bits = 0;
    int have = 0;
    for (size_t i = 0; i < n && in[i] != '='; ++i) {
        const int v = value[(uint8_t)in[i]];
        if (v < 0)
            return 0;
        bits = bits << 6 | (uint32_t)v;
        have += 6;
        if (have >= 8) {
            have -= 8;
            out[written++] = (uint8_t)(bits >> have);
        }
    }
    return written;
}

/* QOI to RGBA (alpha ignored); false on a bad stream. */
static bool qoi_decode(const uint8_t *in, size_t n, uint8_t *out, uint32_t width, uint32_t height)
{
    if (n < 22 || memcmp(in, "qoif", 4))
        return false;
    const uint32_t w = (uint32_t)in[4] << 24 | in[5] << 16 | in[6] << 8 | in[7];
    const uint32_t h = (uint32_t)in[8] << 24 | in[9] << 16 | in[10] << 8 | in[11];
    if (w != width || h != height)
        return false;
    uint8_t index[64][4] = {{0}};
    uint8_t px[4] = {0, 0, 0, 255};
    size_t at = 14, run = 0;
    const size_t end = n - 8, total = (size_t)w * h;
    for (size_t i = 0; i < total; ++i) {
        if (run) {
            --run;
        } else if (at < end) {
            const uint8_t b = in[at++];
            if (b == 0xfe) {
                if (at + 3 > end)
                    return false;
                px[0] = in[at], px[1] = in[at + 1], px[2] = in[at + 2];
                at += 3;
            } else if (b == 0xff) {
                if (at + 4 > end)
                    return false;
                memcpy(px, in + at, 4);
                at += 4;
            } else if ((b & 0xc0) == 0x00) {
                memcpy(px, index[b], 4);
            } else if ((b & 0xc0) == 0x40) {
                px[0] += (uint8_t)(((b >> 4) & 3) - 2);
                px[1] += (uint8_t)(((b >> 2) & 3) - 2);
                px[2] += (uint8_t)((b & 3) - 2);
            } else if ((b & 0xc0) == 0x80) {
                if (at >= end)
                    return false;
                const int dg = (b & 0x3f) - 32, c = in[at++];
                px[0] += (uint8_t)(dg - 8 + (c >> 4));
                px[1] += (uint8_t)dg;
                px[2] += (uint8_t)(dg - 8 + (c & 0x0f));
            } else {
                run = b & 0x3f;
            }
            memcpy(index[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64], px, 4);
        } else {
            return false;
        }
        memcpy(out + i * 4, px, 4);
    }
    return true;
}

bool pokopia_splash_show(PokopiaLivePresent *live, FILE *log)
{
    enum { W = 1920, H = 1080 };
    const size_t text = sizeof splash_base64 - 1;
    uint8_t *qoi = malloc(text / 4 * 3 + 3);
    uint8_t *rgba = malloc((size_t)W * H * 4);
    bool shown = false;
    if (qoi && rgba) {
        const size_t n = from_base64(splash_base64, text, qoi);
        if (n && qoi_decode(qoi, n, rgba, W, H)) {
            /* The panel stays until the game draws; the loader presents it again every 200 ms meanwhile (one frame,
             * or four at once, were never seen on the TV: 12-06). */
            VkResult result = pokopia_live_present_splash_open(live, rgba, W, H);
            if (result == VK_SUCCESS)
                result = pokopia_live_present_splash_show(live, UINT64_C(2000000000));
            shown = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
            if (!shown)
                pokopia_live_present_splash_close(live);
            /* The PS5's own launch screen (the same picture, sce_sys/pic0.dds) is dismissed by the loader once the
             * game draws steadily; this one fills in under it meanwhile. */
            if (log)
                fprintf(log, "Launch splash %s (%d)\n", shown ? "shown" : "not shown", (int)result);
        } else if (log) {
            fputs("Launch splash: the built-in picture did not decode\n", log);
        }
    }
    free(qoi);
    free(rgba);
    return shown;
}
