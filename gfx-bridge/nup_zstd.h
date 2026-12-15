/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.4.0: zstd-compressed files of a .nup (codec 1, one frame each), decompressed by the setup screen while they arrive.
 * The decoder is the pinned upstream's zstd 1.5.7 single-file decompressor (third_party/zstd_zbic, BSD-3-Clause). */
#ifndef POKOPIA_NUP_ZSTD_H
#define POKOPIA_NUP_ZSTD_H

#include <stdbool.h>
#include <stddef.h>

typedef struct NupZstd NupZstd;
typedef bool (*NupZstdWrite)(void *opaque, const char *data, size_t size);

NupZstd *nup_zstd_open(void);
/* Decompresses the next compressed bytes; every piece of output goes to write. False on bad data or a failed write. */
bool nup_zstd_feed(NupZstd *z, const void *data, size_t size, NupZstdWrite write, void *opaque);
/* The frame ended exactly (no partial frame left). */
bool nup_zstd_finished(const NupZstd *z);
void nup_zstd_close(NupZstd *z);

#endif
