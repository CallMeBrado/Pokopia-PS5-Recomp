/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Baseline JPEG (ITU T.81): YCbCr 4:2:0, the Annex K quantisation and Huffman tables scaled by
 * quality as libjpeg does, and the AAN fast DCT with the scale folded into the quantisation. */
#include "jpeg_encode.h"

#include <string.h>

static const unsigned char zigzag[64] = {
    0, 1, 5, 6, 14, 15, 27, 28, 2, 4, 7, 13, 16, 26, 29, 42, 3, 8, 12, 17, 25, 30, 41, 43, 9, 11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60, 21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63,
};
static const unsigned char base_luma[64] = {
    16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99,
};
static const unsigned char base_chroma[64] = {
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
};
static const unsigned char dc_luma_counts[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const unsigned char dc_chroma_counts[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const unsigned char dc_values[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const unsigned char ac_luma_counts[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
static const unsigned char ac_luma_values[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81,
    0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18,
    0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
    0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5,
    0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};
static const unsigned char ac_chroma_counts[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
static const unsigned char ac_chroma_values[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08,
    0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25,
    0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47,
    0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97,
    0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
    0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4,
    0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

typedef struct { unsigned short code[256]; unsigned char length[256]; } Huffman;

/* Canonical codes from the counts per length (Annex C). */
static void build(Huffman *h, const unsigned char counts[16], const unsigned char *values)
{
    unsigned code = 0, k = 0;
    memset(h, 0, sizeof *h);
    for (unsigned length = 1; length <= 16; ++length) {
        for (unsigned i = 0; i < counts[length - 1]; ++i, ++k) {
            h->code[values[k]] = (unsigned short)code++;
            h->length[values[k]] = (unsigned char)length;
        }
        code <<= 1;
    }
}

typedef struct {
    unsigned char *out;
    size_t size, used;
    unsigned bits, count;
    int overflow;
} Writer;

static void put_byte(Writer *w, unsigned char b)
{
    if (w->used < w->size)
        w->out[w->used++] = b;
    else
        w->overflow = 1;
}

static void put_bytes(Writer *w, const unsigned char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        put_byte(w, b[i]);
}

static void put_bits(Writer *w, unsigned value, unsigned length)
{
    w->bits = (w->bits << length) | (value & ((1u << length) - 1));
    w->count += length;
    while (w->count >= 8) {
        const unsigned char b = (unsigned char)(w->bits >> (w->count - 8));
        put_byte(w, b);
        if (b == 0xff)
            put_byte(w, 0);
        w->count -= 8;
    }
    w->bits &= (1u << w->count) - 1;
}

/* AAN forward DCT of one row or column (stride apart), unscaled. */
static void dct8(float *d, int stride)
{
    float *p0 = d, *p1 = d + stride, *p2 = d + 2 * stride, *p3 = d + 3 * stride;
    float *p4 = d + 4 * stride, *p5 = d + 5 * stride, *p6 = d + 6 * stride, *p7 = d + 7 * stride;
    const float t0 = *p0 + *p7, t7 = *p0 - *p7, t1 = *p1 + *p6, t6 = *p1 - *p6;
    const float t2 = *p2 + *p5, t5 = *p2 - *p5, t3 = *p3 + *p4, t4 = *p3 - *p4;
    float t10 = t0 + t3, t13 = t0 - t3, t11 = t1 + t2, t12 = t1 - t2;
    *p0 = t10 + t11;
    *p4 = t10 - t11;
    const float z1 = (t12 + t13) * 0.707106781f;
    *p2 = t13 + z1;
    *p6 = t13 - z1;
    t10 = t4 + t5;
    t11 = t5 + t6;
    t12 = t6 + t7;
    const float z5 = (t10 - t12) * 0.382683433f, z2 = t10 * 0.541196100f + z5, z4 = t12 * 1.306562965f + z5;
    const float z3 = t11 * 0.707106781f, z11 = t7 + z3, z13 = t7 - z3;
    *p5 = z13 + z2;
    *p3 = z13 - z2;
    *p1 = z11 + z4;
    *p7 = z11 - z4;
}

static void code_block(Writer *w, float block[64], const float scale[64], int *dc, const Huffman *dch, const Huffman *ach)
{
    for (int i = 0; i < 8; ++i)
        dct8(block + 8 * i, 1);
    for (int i = 0; i < 8; ++i)
        dct8(block + i, 8);
    int coef[64];
    for (int i = 0; i < 64; ++i) {
        const float v = block[i] * scale[i];
        coef[zigzag[i]] = (int)(v < 0 ? v - 0.5f : v + 0.5f);
    }
    /* DC: the difference to the previous block of this component */
    int diff = coef[0] - *dc;
    *dc = coef[0];
    unsigned magnitude = (unsigned)(diff < 0 ? -diff : diff), category = 0;
    while (magnitude >> category)
        ++category;
    put_bits(w, dch->code[category], dch->length[category]);
    if (category)
        put_bits(w, (unsigned)(diff < 0 ? diff - 1 : diff), category);
    /* AC: run lengths of zeros, 16-zero runs as 0xF0, end of block as 0x00 */
    int last = 63;
    while (last > 0 && !coef[last])
        --last;
    int run = 0;
    for (int i = 1; i <= last; ++i) {
        if (!coef[i]) {
            ++run;
            continue;
        }
        while (run >= 16) {
            put_bits(w, ach->code[0xf0], ach->length[0xf0]);
            run -= 16;
        }
        const int v = coef[i];
        magnitude = (unsigned)(v < 0 ? -v : v);
        category = 0;
        while (magnitude >> category)
            ++category;
        const unsigned symbol = ((unsigned)run << 4) | category;
        put_bits(w, ach->code[symbol], ach->length[symbol]);
        put_bits(w, (unsigned)(v < 0 ? v - 1 : v), category);
        run = 0;
    }
    if (last < 63)
        put_bits(w, ach->code[0], ach->length[0]);
}

static void put_marker_table(Writer *w, unsigned char marker, unsigned length)
{
    const unsigned char head[4] = {0xff, marker, (unsigned char)(length >> 8), (unsigned char)length};
    put_bytes(w, head, sizeof head);
}

static void put_huffman(Writer *w, unsigned char id, const unsigned char counts[16], const unsigned char *values, size_t n)
{
    put_byte(w, id);
    put_bytes(w, counts, 16);
    put_bytes(w, values, n);
}

size_t pokopia_jpeg_encode(const unsigned char *rgb, uint32_t width, uint32_t height, int quality,
                           unsigned char *out, size_t out_size)
{
    if (!rgb || !out || !width || !height || width > 65535 || height > 65535)
        return 0;
    quality = quality < 1 ? 1 : quality > 100 ? 100 : quality;
    const int factor = quality < 50 ? 5000 / quality : 200 - 2 * quality;
    unsigned char qt_luma[64], qt_chroma[64]; /* in zigzag order, as written */
    for (int i = 0; i < 64; ++i) {
        int l = (base_luma[i] * factor + 50) / 100, c = (base_chroma[i] * factor + 50) / 100;
        qt_luma[zigzag[i]] = (unsigned char)(l < 1 ? 1 : l > 255 ? 255 : l);
        qt_chroma[zigzag[i]] = (unsigned char)(c < 1 ? 1 : c > 255 ? 255 : c);
    }
    static const float aan[8] = {1.0f * 2.828427125f, 1.387039845f * 2.828427125f, 1.306562965f * 2.828427125f,
                                 1.175875602f * 2.828427125f, 1.0f * 2.828427125f, 0.785694958f * 2.828427125f,
                                 0.541196100f * 2.828427125f, 0.275899379f * 2.828427125f};
    float scale_luma[64], scale_chroma[64];
    for (int row = 0, k = 0; row < 8; ++row)
        for (int col = 0; col < 8; ++col, ++k) {
            scale_luma[k] = 1.0f / (qt_luma[zigzag[k]] * aan[row] * aan[col]);
            scale_chroma[k] = 1.0f / (qt_chroma[zigzag[k]] * aan[row] * aan[col]);
        }
    Huffman dc_luma, dc_chroma, ac_luma, ac_chroma;
    build(&dc_luma, dc_luma_counts, dc_values);
    build(&dc_chroma, dc_chroma_counts, dc_values);
    build(&ac_luma, ac_luma_counts, ac_luma_values);
    build(&ac_chroma, ac_chroma_counts, ac_chroma_values);

    Writer w = {out, out_size, 0, 0, 0, 0};
    static const unsigned char soi_app0[] = {0xff, 0xd8, 0xff, 0xe0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
    put_bytes(&w, soi_app0, sizeof soi_app0);
    put_marker_table(&w, 0xdb, 2 + 2 * 65);
    put_byte(&w, 0);
    put_bytes(&w, qt_luma, 64);
    put_byte(&w, 1);
    put_bytes(&w, qt_chroma, 64);
    const unsigned char sof[] = {0xff, 0xc0, 0, 17, 8, (unsigned char)(height >> 8), (unsigned char)height,
                                 (unsigned char)(width >> 8), (unsigned char)width, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1};
    put_bytes(&w, sof, sizeof sof);
    put_marker_table(&w, 0xc4, 2 + 4 * 17 + 12 + 12 + 162 + 162);
    put_huffman(&w, 0x00, dc_luma_counts, dc_values, 12);
    put_huffman(&w, 0x10, ac_luma_counts, ac_luma_values, 162);
    put_huffman(&w, 0x01, dc_chroma_counts, dc_values, 12);
    put_huffman(&w, 0x11, ac_chroma_counts, ac_chroma_values, 162);
    static const unsigned char sos[] = {0xff, 0xda, 0, 12, 3, 1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0};
    put_bytes(&w, sos, sizeof sos);

    int dc_y = 0, dc_cb = 0, dc_cr = 0;
    for (uint32_t my = 0; my < height && !w.overflow; my += 16) {
        for (uint32_t mx = 0; mx < width && !w.overflow; mx += 16) {
            float y_blocks[4][64], cb[64], cr[64];
            float cb_sum[64] = {0}, cr_sum[64] = {0};
            for (int py = 0; py < 16; ++py) {
                const uint32_t sy = my + (uint32_t)py < height ? my + (uint32_t)py : height - 1;
                for (int px = 0; px < 16; ++px) {
                    const uint32_t sx = mx + (uint32_t)px < width ? mx + (uint32_t)px : width - 1;
                    const unsigned char *p = rgb + ((size_t)sy * width + sx) * 3;
                    const float r = p[0], g = p[1], b = p[2];
                    y_blocks[(py >> 3) * 2 + (px >> 3)][(py & 7) * 8 + (px & 7)] =
                        0.299f * r + 0.587f * g + 0.114f * b - 128.0f;
                    const int k = (py >> 1) * 8 + (px >> 1);
                    cb_sum[k] += -0.168736f * r - 0.331264f * g + 0.5f * b;
                    cr_sum[k] += 0.5f * r - 0.418688f * g - 0.081312f * b;
                }
            }
            for (int k = 0; k < 64; ++k) {
                cb[k] = cb_sum[k] * 0.25f;
                cr[k] = cr_sum[k] * 0.25f;
            }
            for (int i = 0; i < 4; ++i)
                code_block(&w, y_blocks[i], scale_luma, &dc_y, &dc_luma, &ac_luma);
            code_block(&w, cb, scale_chroma, &dc_cb, &dc_chroma, &ac_chroma);
            code_block(&w, cr, scale_chroma, &dc_cr, &dc_chroma, &ac_chroma);
        }
    }
    put_bits(&w, 0x7f, 7); /* pad the last byte with ones */
    put_byte(&w, 0xff);
    put_byte(&w, 0xd9);
    return w.overflow ? 0 : w.used;
}
