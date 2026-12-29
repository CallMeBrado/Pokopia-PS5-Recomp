/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The table of the game's own functions behind call_indirect. PC test (Linux):
 *     cc -std=gnu11 -O2 boot/test_direct_calls.c -lpthread -o /tmp/test_direct_calls && /tmp/test_direct_calls */
#include "direct_calls.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

#define BASE UINT64_C(0x7100000000)
#define END (BASE + UINT64_C(0x2900000))
#define CODE UINT64_C(0x9000000000)
#define SDK UINT64_C(0x7500000000)

static DirectCalls calls;

static uint64_t next(uint64_t *seed)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 7;
    return *seed ^= *seed << 17;
}

/* A made-up game: every fourth byte of main could start a function, and its code sits at a place only it has. */
static uintptr_t code_of(uint64_t address)
{
    return (uintptr_t)(CODE + (END - address) * 5);
}

static void *hammer(void *arg)
{
    uint64_t seed = (uint64_t)(uintptr_t)arg, found = 0;
    const time_t end = time(NULL) + 2;
    while (time(NULL) < end)
        for (int i = 0; i < 100000; ++i) {
            const uint64_t address = BASE + (next(&seed) % 60000) * 16;
            const uintptr_t code = direct_calls_find(&calls, address);
            assert(!code || code == code_of(address));
            if (code)
                ++found;
            else
                direct_calls_add(&calls, address, code_of(address));
        }
    return (void *)(uintptr_t)found;
}

int main(void)
{
    uint64_t seed = 88172645463325252u;
    /* before it is set up: nothing, whatever is asked, and nothing kept */
    const uint64_t odd[] = {0, 1, 4, 0x20000, BASE, BASE + 4, BASE + 0x20000, END, SDK, SDK + 0x575c80, UINT64_C(0x7f00000000), UINT64_MAX};
    for (size_t i = 0; i < sizeof odd / sizeof odd[0]; ++i)
        assert(!direct_calls_find(&calls, odd[i]));
    direct_calls_add(&calls, BASE + 64, code_of(BASE + 64));
    assert(!direct_calls_find(&calls, BASE + 64));

    const uintptr_t anchor = code_of(BASE + 0x1400000); /* others lie on both sides of it */
    direct_calls_init(&calls, BASE, END, anchor);
    for (size_t i = 0; i < sizeof odd / sizeof odd[0]; ++i)
        assert(!direct_calls_find(&calls, odd[i]));
    for (uint64_t offset = 0; offset < END - BASE; offset += 4)
        assert(!direct_calls_find(&calls, BASE + offset));

    /* every address finds its own code after it is added, and never another's */
    unsigned kept = 0;
    for (int i = 0; i < 2000000; ++i) {
        const uint64_t address = BASE + next(&seed) % ((END - BASE) / 4) * 4;
        direct_calls_add(&calls, address, code_of(address));
        assert(direct_calls_find(&calls, address) == code_of(address));
        const uint64_t other = BASE + next(&seed) % (END - BASE);
        const uintptr_t code = direct_calls_find(&calls, other);
        assert(!code || code == code_of(other));
        kept += code != 0;
        assert(!direct_calls_find(&calls, address + (UINT64_C(1) << 32)) && !direct_calls_find(&calls, address - BASE));
    }
    assert(kept);

    /* the anchor itself, main's first and last places */
    const uint64_t edges[] = {BASE, BASE + 0x1400000, END - 4};
    for (int i = 0; i < 3; ++i) {
        direct_calls_add(&calls, edges[i], code_of(edges[i]));
        assert(direct_calls_find(&calls, edges[i]) == code_of(edges[i]));
    }

    /* left out: other modules, no code, code out of reach */
    direct_calls_add(&calls, SDK + 0x151f5c, CODE);
    direct_calls_add(&calls, END, CODE);
    assert(!direct_calls_find(&calls, SDK + 0x151f5c) && !direct_calls_find(&calls, END));
    direct_calls_add(&calls, BASE + 4, anchor + INT32_MAX);
    const uintptr_t refused[] = {0, anchor + (UINT64_C(1) << 31), anchor - (UINT64_C(1) << 31) - 1000, anchor + (UINT64_C(1) << 32)};
    for (int i = 0; i < 4; ++i) {
        direct_calls_add(&calls, BASE + 4, refused[i]);
        assert(direct_calls_find(&calls, BASE + 4) == anchor + INT32_MAX);
    }
    direct_calls_add(&calls, BASE + 4, anchor - (UINT64_C(1) << 31));
    assert(direct_calls_find(&calls, BASE + 4) == anchor - (UINT64_C(1) << 31));

    /* 8 threads that read and fill the same slots */
    pthread_t thread[8];
    uint64_t found = 0;
    for (int i = 0; i < 8; ++i)
        assert(!pthread_create(&thread[i], NULL, hammer, (void *)(uintptr_t)(i * 7919 + 1)));
    for (int i = 0; i < 8; ++i) {
        void *n;
        pthread_join(thread[i], &n);
        found += (uint64_t)(uintptr_t)n;
    }
    assert(found);
    printf("direct calls: ok (%llu found by 8 threads)\n", (unsigned long long)found);
    return 0;
}
