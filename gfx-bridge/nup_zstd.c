/* SPDX-License-Identifier: GPL-3.0-or-later */
/* .nup zstd frames for the setup screen (nup_zstd.h). The decoder is compiled into this one translation unit with every
 * zstd symbol internal (static), as upstream's runtime/src/loader/zbic.cpp does, so no other zstd can clash with it. */
#include "nup_zstd.h"

#include <stdlib.h>

#define ZSTDLIB_VISIBLE static
#define ZSTDLIB_HIDDEN static
#define ZSTDERRORLIB_VISIBLE static
#define ZSTDERRORLIB_HIDDEN static
#undef ZSTD_MULTITHREAD
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#include "../upstream/switch2-recomp-0.2.0/runtime/third_party/zstd_zbic/zstddeclib.c"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

enum { NUP_ZSTD_OUT = 4 << 20 }; /* large writes: the setup screen writes through the console's FTP server */

struct NupZstd {
    ZSTD_DCtx *dctx;
    char *out;
    size_t hint; /* 0 once a frame has ended */
};

NupZstd *nup_zstd_open(void)
{
    NupZstd *z = calloc(1, sizeof *z);
    if (!z)
        return NULL;
    z->dctx = ZSTD_createDCtx();
    z->out = malloc(NUP_ZSTD_OUT);
    z->hint = 1;
    if (!z->dctx || !z->out) {
        nup_zstd_close(z);
        return NULL;
    }
    ZSTD_DCtx_setParameter(z->dctx, ZSTD_d_windowLogMax, 31); /* whatever window the packer chose */
    return z;
}

bool nup_zstd_feed(NupZstd *z, const void *data, size_t size, NupZstdWrite write, void *opaque)
{
    ZSTD_inBuffer in = {data, size, 0};
    while (in.pos < in.size || z->hint) {
        ZSTD_outBuffer out = {z->out, NUP_ZSTD_OUT, 0};
        const size_t r = ZSTD_decompressStream(z->dctx, &out, &in);
        if (ZSTD_isError(r))
            return false;
        z->hint = r;
        if (out.pos && !write(opaque, z->out, out.pos))
            return false;
        if (in.pos == in.size && out.pos < out.size)
            break; /* everything given has been decoded; wait for more input */
    }
    return true;
}

bool nup_zstd_finished(const NupZstd *z)
{
    return z && z->hint == 0;
}

void nup_zstd_close(NupZstd *z)
{
    if (!z)
        return;
    ZSTD_freeDCtx(z->dctx);
    free(z->out);
    free(z);
}
