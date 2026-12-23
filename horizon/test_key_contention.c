/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Threads fight over one guest mutex and pass a baton through a guest condition variable, with the guest SDK's own
 * lock and unlock steps.
 * clang -O2 -Ihorizon horizon/test_key_contention.c horizon/key_sync.c -o test_contention && ./test_contention
 * (add -pthread off Windows; also with -fsanitize=thread there) */
#include "key_sync.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HANDLE Thread;
#else
#include <pthread.h>
typedef pthread_t Thread;
#endif

enum { THREADS = 6, ROUNDS = 20000 };
static HznKeySync *sync_;
static uint32_t words[2]; /* mutex, key */
static uint64_t counter;
static unsigned turn;

static uint32_t *word(void *opaque, uint64_t address)
{
    (void)opaque;
    return address == 0x1000 ? &words[0] : address == 0x1004 ? &words[1] : NULL;
}
static uint64_t thread_id(void *opaque, uint32_t handle)
{
    (void)opaque;
    return handle & 0xffff;
}

static void svc(uint32_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint32_t self)
{
    uint64_t x[32] = {a, b, c, d};
    assert(hzn_key_sync_svc(sync_, number, x, self & 0xffff, 44));
    assert(!x[0]);
}

static void enter(uint32_t self)
{
    for (;;) {
        uint32_t value = 0;
        if (__atomic_compare_exchange_n(&words[0], &value, self, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return;
        if ((value & ~HZN_KEY_SYNC_WAIT_MASK) == self)
            return; /* handed over */
        if (!(value & HZN_KEY_SYNC_WAIT_MASK) &&
            !__atomic_compare_exchange_n(&words[0], &value, value | HZN_KEY_SYNC_WAIT_MASK, false, __ATOMIC_ACQUIRE,
                                         __ATOMIC_RELAXED))
            continue;
        svc(0x1a, value & ~HZN_KEY_SYNC_WAIT_MASK, 0x1000, self, 0, self);
        if ((__atomic_load_n(&words[0], __ATOMIC_ACQUIRE) & ~HZN_KEY_SYNC_WAIT_MASK) == self)
            return;
    }
}

static void leave(uint32_t self)
{
    uint32_t value = self;
    if (!__atomic_compare_exchange_n(&words[0], &value, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        assert(value == (self | HZN_KEY_SYNC_WAIT_MASK));
        svc(0x1b, 0x1000, 0, 0, 0, self);
    }
}

static void fight(unsigned me)
{
    const uint32_t self = 0x20001 + me;
    for (unsigned i = 0; i < ROUNDS; ++i) {
        enter(self);
        ++counter;
        leave(self);
    }
}

static void baton(unsigned me)
{
    const uint32_t self = 0x20001 + me;
    for (unsigned i = 0; i < ROUNDS / 20; ++i) {
        enter(self);
        while (turn % THREADS != me)
            svc(0x1c, 0x1000, 0x1004, self, UINT64_MAX, self);
        ++turn;
        svc(0x1d, 0x1004, UINT64_MAX, 0, 0, self);
        leave(self);
    }
}

static void (*part)(unsigned me);
#ifdef _WIN32
static DWORD WINAPI run(void *me)
{
    part((unsigned)(uintptr_t)me);
    return 0;
}
#else
static void *run(void *me)
{
    part((unsigned)(uintptr_t)me);
    return NULL;
}
#endif

static void run_threads(void (*work)(unsigned me))
{
    Thread threads[THREADS];
    part = work;
    for (uintptr_t i = 0; i < THREADS; ++i) {
#ifdef _WIN32
        threads[i] = CreateThread(NULL, 0, run, (void *)i, 0, NULL);
        assert(threads[i]);
#else
        assert(!pthread_create(&threads[i], NULL, run, (void *)i));
#endif
    }
    for (unsigned i = 0; i < THREADS; ++i) {
#ifdef _WIN32
        assert(WaitForSingleObject(threads[i], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(threads[i]);
#else
        assert(!pthread_join(threads[i], NULL));
#endif
    }
}

int main(void)
{
    const HznKeySyncConfig config = {.word = word, .thread_id = thread_id};
    sync_ = hzn_key_sync_create(&config);
    assert(sync_);
    run_threads(fight);
    run_threads(baton);
    assert(counter == (uint64_t)THREADS * ROUNDS && turn == THREADS * (ROUNDS / 20) && !words[0]);
    hzn_key_sync_destroy(sync_);
    puts("PASS mutex contention and condition variable baton");
    return 0;
}
