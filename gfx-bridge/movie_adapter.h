/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The game's videos (issue #14). The movie library in the game's files (subsdk0) runs as it is; the video-decoder
 * calls it makes into the SDK are served here with libvpx, on a thread of our own. */
#ifndef POKOPIA_MOVIE_ADAPTER_H
#define POKOPIA_MOVIE_ADAPTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    uint64_t sdk_base;
    FILE *log;
    /* Host view of guest memory, or NULL when the range is not all there. */
    void *(*guest)(uint64_t address, size_t size, bool write);
    /* Run a guest function on the calling guest thread (its context is `thread`); returns x0. */
    uint64_t (*call)(void *thread, uint64_t address, const uint64_t *args, size_t count);
    /* Host-owned events the guest can wait for, by key. */
    uint32_t (*event_handle)(uint64_t key);
    void (*event_set)(uint64_t key, bool signaled);
} MovieAdapterConfig;

bool movie_adapter_init(const MovieAdapterConfig *config);

/* Serves the call at pc and returns true, or returns false for calls that are not the video decoder's. Enter it
 * without the loader's locks. */
bool movie_adapter_dispatch(void *thread, uint64_t pc, uint64_t x[32]);

/* Lock-free prefilter for every guest indirect call: false means dispatch would return false. */
static inline bool movie_adapter_may_own(uint64_t sdk_base, uint64_t pc)
{
    const uint64_t offset = pc - sdk_base; /* everything outside the SDK wraps or is far above */
    return offset >= 0x2da000 && offset <= 0x575fb0 &&
           (offset < 0x2e0300 || offset == 0x3f85a0 || (offset >= 0x553120 && offset <= 0x553280) ||
            offset == 0x575fb0);
}

#endif
