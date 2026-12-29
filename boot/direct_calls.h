/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The game's virtual calls, without the runtime's checks. The recompiled game reaches every virtual function through
 * call_indirect, by its address in the game: 200,000 to 500,000 times a frame, most of them on one thread that the whole
 * frame waits for. The checks there look for calls into the graphics API and the video decoder, which are the SDK's or the
 * runtime's own and never functions of the game's main module. So those go in a table once they are known, and later calls
 * go straight to them.
 *
 * One word a slot, so threads read and fill the table without a lock: the function's offset in main above the distance of
 * its code from a function named at the start. */
#ifndef POKOPIA_DIRECT_CALLS_H
#define POKOPIA_DIRECT_CALLS_H

#include <stdatomic.h>
#include <stdint.h>

enum { DIRECT_CALL_SLOTS = 1 << 15 };

typedef struct {
    uint64_t base, size; /* main's code in the game's addresses */
    uintptr_t anchor;    /* the code of one of its functions */
    _Alignas(64) _Atomic(uint64_t) slot[DIRECT_CALL_SLOTS];
} DirectCalls;

static inline unsigned direct_calls_slot(uint64_t offset)
{
    return (unsigned)((offset >> 2) ^ (offset >> 15)) & (DIRECT_CALL_SLOTS - 1);
}

/* Before the game runs. Until then nothing is found: no address less a base of 0 fits the upper half of a slot. */
static inline void direct_calls_init(DirectCalls *calls, uint64_t base, uint64_t end, uintptr_t anchor)
{
    /* An empty slot reads as offset 0. That belongs to slot 0, so that one starts with an offset it never holds. */
    atomic_store_explicit(&calls->slot[0], UINT64_C(4) << 32, memory_order_relaxed);
    calls->base = base;
    calls->size = end - base <= UINT32_MAX ? end - base : 0;
    calls->anchor = anchor;
}

/* The code of main's function at this address, or 0 when it is not in the table. */
static inline uintptr_t direct_calls_find(const DirectCalls *calls, uint64_t address)
{
    const uint64_t offset = address - calls->base;
    const uint64_t word = atomic_load_explicit(&calls->slot[direct_calls_slot(offset)], memory_order_relaxed);
    return word >> 32 == offset ? calls->anchor + (uintptr_t)(intptr_t)(int32_t)(uint32_t)word : 0;
}

/* Notes a function once the runtime has found it. Addresses outside main stay out. */
static inline void direct_calls_add(DirectCalls *calls, uint64_t address, uintptr_t code)
{
    const uint64_t offset = address - calls->base;
    const intptr_t distance = (intptr_t)(code - calls->anchor);
    if (!code || offset >= calls->size || distance != (int32_t)distance)
        return;
    atomic_store_explicit(&calls->slot[direct_calls_slot(offset)], offset << 32 | (uint32_t)distance, memory_order_relaxed);
}

#endif
