/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "key_sync.h"

#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#endif

enum {
    TERMINATION_REQUESTED = 0x7601,
    INVALID_ADDRESS = 0xcc01,
    INVALID_CURRENT_MEMORY = 0xd401,
    INVALID_HANDLE = 0xe401,
    TIMED_OUT = 0xea01,
    INVALID_ENUM = 0xf001,
    INVALID_STATE = 0xfa01,
};

enum {
    WAIT_IF_LESS = 0, DECREMENT_AND_WAIT_IF_LESS = 1, WAIT_IF_EQUAL = 2, WAIT_IF_EQUAL_64 = 3,
    SIGNAL = 0, SIGNAL_AND_INCREMENT = 1, SIGNAL_AND_MODIFY_BY_WAITERS = 2,
};

/* 12-07: the queues used to share one lock, taken by every guest mutex, condition variable and address wait in
 * the game (~10k hand-offs a second in a busy scene, between up to a dozen threads). They are now split into
 * shards by address, each with its own lock, and a waiter sleeps on its own thread's event rather than on a
 * condition variable tied to a lock, so it can move between shards and wakes without taking any shard lock.
 *
 * Lock order: a key shard, then a mutex shard, then (never together with those) an address shard; a thread event
 * lock may be taken under any shard lock, and no shard lock is taken under it. */
enum { SHARD_BITS = 6, SHARDS = 1 << SHARD_BITS };

/* Where a wait is. Changed only under the lock of the shard it leaves or joins (TRANSIT: by a key signal, between
 * its key shard and its mutex shard; DONE: final, after which the signaller no longer touches the wait). */
enum { WAIT_NONE, WAIT_KEY, WAIT_MUTEX, WAIT_ADDRESS, WAIT_TRANSIT, WAIT_DONE };

#ifdef _WIN32
typedef SRWLOCK Lock;
#else
typedef pthread_mutex_t Lock;
#endif

/* One per guest thread that ever waits; never freed, so a late wake after the wait ended is harmless. */
typedef struct Event {
#ifdef _WIN32
    SRWLOCK lock;
    CONDITION_VARIABLE cond;
#else
    pthread_mutex_t lock;
    pthread_cond_t cond;
#endif
} Event;

typedef struct KeyWait {
    struct KeyWait *next;
    uint32_t *mutex;
    uint64_t mutex_address, wait_address, thread_id, owner_id;
    uint32_t tag, result;
    int32_t priority;
    uint32_t state; /* WAIT_*, atomic */
    uint64_t completed_ns; /* R71: when complete() ran, for wake latency */
    Event *event;
} KeyWait;

typedef struct {
    Lock lock;
    KeyWait *head;
} Shard;

struct HznKeySync {
    HznKeySyncConfig config;
    bool closing; /* atomic */
    Shard keys[SHARDS], mutexes[SHARDS], addresses[SHARDS];
};

/* Events to wake once the shard locks are released, so a woken thread doesn't run straight into a held lock. */
typedef struct {
    Event *events[16];
    unsigned count;
} Wakes;

/* R71: wake latency (complete() to the waiter running again) and how many
 * times blocked threads woke without being the one completed:
 * [0 wakes, 1 latency sum ns, 2 max ns, 3 wakes > 1 ms, 4 spurious wakeups, 5 completions]. */
uint64_t hzn_wake_stats[6];

static void stat_add(uint64_t *counter, uint64_t value)
{
    __atomic_fetch_add(counter, value, __ATOMIC_RELAXED);
}

#if defined(__PROSPERO__)
/* clock_gettime costs ~0.9 us on the PS5 (rdtsc ~11 ns): time-stamp counter ticks, calibrated once. */
static double tsc_ns_per_tick;
static pthread_once_t tsc_once = PTHREAD_ONCE_INIT;
static void tsc_calibrate(void)
{
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    const uint64_t t0 = __builtin_ia32_rdtsc();
    do
        clock_gettime(CLOCK_MONOTONIC, &b);
    while ((b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec) < 2000000);
    const uint64_t t1 = __builtin_ia32_rdtsc();
    const double ns = (double)((b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec));
    tsc_ns_per_tick = ns / (double)(t1 - t0);
}
#endif

static uint64_t wake_clock_ns(void)
{
#ifdef _WIN32
    return 0;
#elif defined(__PROSPERO__)
    pthread_once(&tsc_once, tsc_calibrate);
    return (uint64_t)((double)__builtin_ia32_rdtsc() * tsc_ns_per_tick);
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
#endif
}

static bool lock_init(Lock *lock)
{
#ifdef _WIN32
    InitializeSRWLock(lock);
    return true;
#else
    return pthread_mutex_init(lock, NULL) == 0;
#endif
}

static void lock(Lock *lock)
{
#ifdef _WIN32
    AcquireSRWLockExclusive(lock);
#else
    pthread_mutex_lock(lock);
#endif
}

static void unlock(Lock *lock)
{
#ifdef _WIN32
    ReleaseSRWLockExclusive(lock);
#else
    pthread_mutex_unlock(lock);
#endif
}

static void yield_thread(void)
{
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

/* The calling thread's event, made on its first wait. NULL if that failed: the wait then polls. */
static Event *thread_event(void)
{
    static _Thread_local Event *event;
    static _Thread_local bool failed;
    if (event || failed)
        return event;
    Event *made = calloc(1, sizeof *made);
    if (!made) {
        failed = true;
        return NULL;
    }
#ifdef _WIN32
    InitializeSRWLock(&made->lock);
    InitializeConditionVariable(&made->cond);
#else
    if (pthread_mutex_init(&made->lock, NULL)) {
        free(made);
        failed = true;
        return NULL;
    }
    if (pthread_cond_init(&made->cond, NULL)) {
        pthread_mutex_destroy(&made->lock);
        free(made);
        failed = true;
        return NULL;
    }
#endif
    event = made;
    return event;
}

/* The waiter checks its state under the event lock, so taking it here cannot miss a waiter about to sleep. */
static void wake_event(Event *event)
{
    if (!event)
        return;
#ifdef _WIN32
    AcquireSRWLockExclusive(&event->lock);
    WakeConditionVariable(&event->cond);
    ReleaseSRWLockExclusive(&event->lock);
#else
    pthread_mutex_lock(&event->lock);
    pthread_cond_signal(&event->cond);
    pthread_mutex_unlock(&event->lock);
#endif
}

static void wakes_flush(Wakes *wakes)
{
    for (unsigned i = 0; i < wakes->count; ++i)
        wake_event(wakes->events[i]);
    wakes->count = 0;
}

static void wakes_add(Wakes *wakes, Event *event)
{
    if (!event)
        return;
    if (wakes->count == sizeof wakes->events / sizeof wakes->events[0])
        wakes_flush(wakes); /* rare: many waiters at once; wakes them under the lock */
    wakes->events[wakes->count++] = event;
}

static unsigned shard_index(uint64_t address)
{
    return (unsigned)(((address >> 2) * UINT64_C(0x9e3779b97f4a7c15)) >> (64 - SHARD_BITS));
}

static Shard *key_shard(HznKeySync *sync, uint64_t address)
{
    return &sync->keys[shard_index(address)];
}

static Shard *mutex_shard(HznKeySync *sync, uint64_t address)
{
    return &sync->mutexes[shard_index(address)];
}

static Shard *address_shard(HznKeySync *sync, uint64_t address)
{
    return &sync->addresses[shard_index(address)];
}

static bool is_closing(HznKeySync *sync)
{
    return __atomic_load_n(&sync->closing, __ATOMIC_SEQ_CST);
}

static uint32_t wait_state(const KeyWait *wait)
{
    return __atomic_load_n(&wait->state, __ATOMIC_ACQUIRE);
}

static void set_state(KeyWait *wait, uint32_t state)
{
    __atomic_store_n(&wait->state, state, __ATOMIC_RELEASE);
}

HznKeySync *hzn_key_sync_create(const HznKeySyncConfig *config)
{
    if (!config || !config->word || !config->thread_id)
        return NULL;
    HznKeySync *sync = calloc(1, sizeof *sync);
    if (!sync)
        return NULL;
    sync->config = *config;
    for (unsigned i = 0; i < SHARDS; ++i) {
        if (!lock_init(&sync->keys[i].lock) || !lock_init(&sync->mutexes[i].lock) ||
            !lock_init(&sync->addresses[i].lock)) {
            free(sync); /* a failed pthread_mutex_init leaves nothing to destroy worth tracking at start-up */
            return NULL;
        }
    }
    return sync;
}

void hzn_key_sync_cancel_all(HznKeySync *sync)
{
    if (!sync)
        return;
    /* Set first: a wait queued after a shard is swept below sees it and wakes itself (see enqueue). */
    __atomic_store_n(&sync->closing, true, __ATOMIC_SEQ_CST);
    Shard *const groups[] = {sync->keys, sync->mutexes, sync->addresses};
    for (size_t g = 0; g < sizeof groups / sizeof groups[0]; ++g) {
        for (unsigned i = 0; i < SHARDS; ++i) {
            Shard *shard = &groups[g][i];
            lock(&shard->lock);
            for (KeyWait *wait = shard->head; wait; wait = wait->next)
                wake_event(wait->event);
            unlock(&shard->lock);
        }
    }
}

void hzn_key_sync_destroy(HznKeySync *sync)
{
    if (!sync)
        return;
#ifndef _WIN32
    for (unsigned i = 0; i < SHARDS; ++i) {
        pthread_mutex_destroy(&sync->keys[i].lock);
        pthread_mutex_destroy(&sync->mutexes[i].lock);
        pthread_mutex_destroy(&sync->addresses[i].lock);
    }
#endif
    free(sync);
}

/* Guest fast paths access these words with atomics outside the host lock. */
static uint32_t load_word(const uint32_t *word)
{
    return __atomic_load_n(word, __ATOMIC_SEQ_CST);
}

static void store_word(uint32_t *word, uint32_t value)
{
    __atomic_store_n(word, value, __ATOMIC_SEQ_CST);
}

static bool compare_word(uint32_t *word, uint32_t expected, uint32_t value)
{
    return __atomic_compare_exchange_n(word, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

static uint32_t *resolve_word(HznKeySync *sync, uint64_t address)
{
    uint32_t *word = sync->config.word(sync->config.opaque, address);
    return (uintptr_t)word % sizeof(uint32_t) == 0 ? word : NULL;
}

static uint64_t thread_id(HznKeySync *sync, uint32_t handle)
{
    /* The kernel resolves real handles here, without pseudo-handles. */
    if (!handle || handle >= UINT32_C(0x40000000))
        return 0;
    return sync->config.thread_id(sync->config.opaque, handle);
}

/* Under the shard's lock. */
static void enqueue(HznKeySync *sync, Shard *shard, KeyWait *wait, uint32_t state, Wakes *wakes)
{
    KeyWait **queue = &shard->head;
    while (*queue)
        queue = &(*queue)->next;
    wait->next = NULL;
    *queue = wait;
    set_state(wait, state);
    if (is_closing(sync))
        wakes_add(wakes, wait->event); /* queued after cancel_all swept this shard */
}

static KeyWait *detach(KeyWait **link)
{
    KeyWait *wait = *link;
    *link = wait->next;
    wait->next = NULL;
    return wait;
}

static void remove_wait(Shard *shard, KeyWait *wait)
{
    for (KeyWait **queue = &shard->head; *queue; queue = &(*queue)->next) {
        if (*queue == wait) {
            detach(queue);
            return;
        }
    }
}

static bool matches(const KeyWait *wait, uint64_t address, uint64_t owner)
{
    return owner ? wait->owner_id == owner && wait->mutex_address == address
                 : wait->wait_address == address;
}

static KeyWait **best_wait(Shard *shard, uint64_t address, uint64_t owner)
{
    KeyWait **best = NULL;
    for (KeyWait **queue = &shard->head; *queue; queue = &(*queue)->next) {
        if (matches(*queue, address, owner) && (!best || (*queue)->priority < (*best)->priority))
            best = queue;
    }
    return best;
}

/* The wait must already be off every queue. After the state is DONE its owner may return at once, so nothing
 * here touches the wait afterwards. */
static void complete(KeyWait *wait, uint32_t result, Wakes *wakes)
{
    Event *const event = wait->event;
    wait->result = result;
    wait->completed_ns = wake_clock_ns();
    set_state(wait, WAIT_DONE);
    stat_add(&hzn_wake_stats[5], 1);
    wakes_add(wakes, event);
}

/* Under the mutex's shard lock. */
static void release_mutex(Shard *shard, uint32_t *mutex, uint64_t address, uint64_t owner, Wakes *wakes)
{
    KeyWait **best = best_wait(shard, address, owner);
    if (!best) {
        store_word(mutex, 0);
        return;
    }

    KeyWait *next = detach(best);
    uint32_t tag = next->tag;
    /* The remaining waiters now wait for the new owner of the mutex. */
    for (KeyWait *wait = shard->head; wait; wait = wait->next) {
        if (matches(wait, address, owner)) {
            wait->owner_id = next->thread_id;
            tag |= HZN_KEY_SYNC_WAIT_MASK;
        }
    }
    store_word(mutex, tag);
    complete(next, 0, wakes);
}

/* Sleep, holding no shard lock, until the wait is done, the backend closes or the time runs out. Returns the
 * wait's result if done, otherwise why it stopped (the wait may still be queued: see withdraw). */
static uint32_t block(HznKeySync *sync, KeyWait *wait, int64_t ns)
{
    uint32_t result = TIMED_OUT;
    Event *const event = wait->event;
#ifdef _WIN32
    const uint64_t duration_ms = ns > 0 ? (uint64_t)ns / 1000000 + (ns % 1000000 != 0) : 0;
    const uint64_t start_ms = GetTickCount64();
    if (event)
        AcquireSRWLockExclusive(&event->lock);
    while (wait_state(wait) != WAIT_DONE && !is_closing(sync)) {
        DWORD timeout = INFINITE;
        if (ns >= 0) {
            const uint64_t elapsed = GetTickCount64() - start_ms;
            if (elapsed >= duration_ms)
                break;
            const uint64_t remaining = duration_ms - elapsed;
            timeout = remaining < INFINITE ? (DWORD)remaining : INFINITE - 1;
        }
        if (!event) {
            Sleep(timeout < 1 ? timeout : 1);
            continue;
        }
        if (!SleepConditionVariableSRW(&event->cond, &event->lock, timeout, 0)) {
            if (GetLastError() != ERROR_TIMEOUT) {
                result = INVALID_STATE;
                break;
            }
        } else if (wait_state(wait) != WAIT_DONE) {
            stat_add(&hzn_wake_stats[4], 1);
        }
    }
    if (event)
        ReleaseSRWLockExclusive(&event->lock);
#else
    struct timespec deadline;
    if (ns > 0) {
        if (clock_gettime(CLOCK_REALTIME, &deadline))
            return INVALID_STATE;
        deadline.tv_sec += ns / 1000000000;
        deadline.tv_nsec += ns % 1000000000;
        if (deadline.tv_nsec >= 1000000000) {
            ++deadline.tv_sec;
            deadline.tv_nsec -= 1000000000;
        }
    }
    if (event) {
        pthread_mutex_lock(&event->lock);
        while (wait_state(wait) != WAIT_DONE && !is_closing(sync) && ns != 0) {
            const int error = ns < 0 ? pthread_cond_wait(&event->cond, &event->lock)
                                     : pthread_cond_timedwait(&event->cond, &event->lock, &deadline);
            if (error) {
                if (error != ETIMEDOUT)
                    result = INVALID_STATE;
                break;
            }
            if (wait_state(wait) != WAIT_DONE)
                stat_add(&hzn_wake_stats[4], 1);
        }
        pthread_mutex_unlock(&event->lock);
    } else {
        while (wait_state(wait) != WAIT_DONE && !is_closing(sync) && ns != 0) {
            if (ns > 0) {
                struct timespec now;
                clock_gettime(CLOCK_REALTIME, &now);
                if (now.tv_sec > deadline.tv_sec || (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))
                    break;
            }
            yield_thread();
        }
    }
#endif
    if (wait_state(wait) == WAIT_DONE) {
        if (wait->completed_ns) {
            const uint64_t latency = wake_clock_ns() - wait->completed_ns;
            stat_add(&hzn_wake_stats[0], 1);
            stat_add(&hzn_wake_stats[1], latency);
            uint64_t peak = __atomic_load_n(&hzn_wake_stats[2], __ATOMIC_RELAXED);
            while (latency > peak && !__atomic_compare_exchange_n(&hzn_wake_stats[2], &peak, latency, true,
                                                                   __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
            if (latency > 1000000)
                stat_add(&hzn_wake_stats[3], 1);
        }
        return wait->result;
    }
    return is_closing(sync) ? TERMINATION_REQUESTED : result;
}

/* After block() returned without the wait done: take it off whichever queue holds it. Returns true if it was
 * completed meanwhile (then its result stands). A wait in transit is being moved by a key signal; wait it out. */
static bool withdraw(HznKeySync *sync, KeyWait *wait, Shard *keys, Shard *mutexes, Shard *addresses)
{
    for (;;) {
        if (keys)
            lock(&keys->lock);
        if (mutexes)
            lock(&mutexes->lock);
        if (addresses)
            lock(&addresses->lock);
        const uint32_t state = wait_state(wait);
        if (state == WAIT_KEY && keys)
            remove_wait(keys, wait);
        else if (state == WAIT_MUTEX && mutexes)
            remove_wait(mutexes, wait);
        else if (state == WAIT_ADDRESS && addresses)
            remove_wait(addresses, wait);
        if (state != WAIT_DONE && state != WAIT_TRANSIT)
            set_state(wait, WAIT_NONE);
        if (addresses)
            unlock(&addresses->lock);
        if (mutexes)
            unlock(&mutexes->lock);
        if (keys)
            unlock(&keys->lock);
        if (state == WAIT_DONE)
            return true;
        if (state != WAIT_TRANSIT)
            return false;
        yield_thread();
    }
}

static uint32_t finish(HznKeySync *sync, KeyWait *wait, uint32_t result, Shard *keys, Shard *mutexes,
                       Shard *addresses)
{
    /* A signal may complete between block's last state check and this call. A completed mutex hand-over already
     * made this thread the owner: reporting a timeout then would have the SDK lock the mutex a second time. */
    if (wait_state(wait) == WAIT_DONE || withdraw(sync, wait, keys, mutexes, addresses))
        return wait->result;
    return result;
}

static uint32_t arbitrate_lock(HznKeySync *sync, KeyWait *wait, uint32_t owner)
{
    Shard *const shard = mutex_shard(sync, wait->mutex_address);
    Wakes wakes = {0};
    lock(&shard->lock);
    if (load_word(wait->mutex) != (owner | HZN_KEY_SYNC_WAIT_MASK)) {
        unlock(&shard->lock);
        return 0; /* The owner released it before entry. The SDK retries. */
    }
    wait->owner_id = thread_id(sync, owner);
    if (!wait->owner_id) {
        unlock(&shard->lock);
        return INVALID_HANDLE;
    }
    enqueue(sync, shard, wait, WAIT_MUTEX, &wakes);
    unlock(&shard->lock);
    wakes_flush(&wakes);
    return finish(sync, wait, block(sync, wait, -1), NULL, shard, NULL);
}

/* R71: how condition-variable (0x1c) and address (0x34) waits end, per kind:
 * [kind][0 signaled, 1 timed out, 2 infinite waits, 3 sum of finite timeouts ns,
 * 4 finite waits]. Best effort without a lock. */
uint64_t hzn_wait_stats[2][5];
/* R71: timed condvar waits by thread and timeout: {thread, timeout ns, waits, timeouts}. */
uint64_t hzn_timed_waits[24][4];
static void count_wait(unsigned kind, int64_t ns, uint32_t result, uint64_t thread)
{
    if (kind == 0 && ns > 0) {
        for (size_t i = 0; i < sizeof hzn_timed_waits / sizeof hzn_timed_waits[0]; ++i) {
            uint64_t *slot = hzn_timed_waits[i];
            if (!slot[2] || (slot[0] == thread && slot[1] / 1000000 == (uint64_t)ns / 1000000)) {
                slot[0] = thread;
                slot[1] = (uint64_t)ns;
                stat_add(&slot[2], 1);
                stat_add(&slot[3], result == TIMED_OUT);
                break;
            }
        }
    }
    uint64_t *stats = hzn_wait_stats[kind];
    if (ns < 0)
        stat_add(&stats[2], 1);
    else if (ns > 0) {
        stat_add(&stats[4], 1);
        stat_add(&stats[3], (uint64_t)ns);
    }
    stat_add(&stats[result == TIMED_OUT ? 1 : 0], 1);
}

static uint32_t wait_key(HznKeySync *sync, KeyWait *wait, uint32_t *key, int64_t ns)
{
    Shard *const keys = key_shard(sync, wait->wait_address);
    Shard *const mutexes = mutex_shard(sync, wait->mutex_address);
    Wakes wakes = {0};
    lock(&keys->lock);
    lock(&mutexes->lock);
    if (ns != 0)
        enqueue(sync, keys, wait, WAIT_KEY, &wakes);

    /* The SDK reads this flag without entering the kernel. It must be visible
     * before another thread can take the released mutex and signal the key. */
    store_word(key, 1);
    release_mutex(mutexes, wait->mutex, wait->mutex_address, wait->thread_id, &wakes);
    unlock(&mutexes->lock);
    unlock(&keys->lock);
    wakes_flush(&wakes);
    if (ns == 0)
        return TIMED_OUT;

    /* A signaled waiter can time out while waiting to regain the mutex.
     * The SDK relocks it after timeout; Signal clears the key's hint. */
    const uint32_t result = finish(sync, wait, block(sync, wait, ns), keys, mutexes, NULL);
    count_wait(0, ns, result, wait->thread_id);
    return result;
}

/* Under the mutex's shard lock; the wait is in transit (on no queue). */
static void reacquire_mutex(HznKeySync *sync, Shard *shard, KeyWait *wait, Wakes *wakes)
{
    for (;;) {
        const uint32_t owner = load_word(wait->mutex);
        if (!owner) {
            if (!compare_word(wait->mutex, 0, wait->tag))
                continue;
            complete(wait, 0, wakes);
            return;
        }

        /* Set the wait mask atomically so the guest's fast unlock cannot
         * clear a mutex while this waiter is being registered. */
        if (!(owner & HZN_KEY_SYNC_WAIT_MASK) &&
            !compare_word(wait->mutex, owner, owner | HZN_KEY_SYNC_WAIT_MASK))
            continue;
        wait->owner_id = thread_id(sync, owner & ~HZN_KEY_SYNC_WAIT_MASK);
        if (wait->owner_id)
            enqueue(sync, shard, wait, WAIT_MUTEX, wakes);
        else
            complete(wait, INVALID_STATE, wakes);
        return;
    }
}

static void signal_key(HznKeySync *sync, uint32_t *key, uint64_t address, int32_t count)
{
    /* Take the signalled waiters off the key, then (key lock released, for the lock order) move each to its
     * mutex, in priority order. */
    Shard *const keys = key_shard(sync, address);
    KeyWait *moving = NULL, **tail = &moving;
    lock(&keys->lock);
    while (count != 0) {
        KeyWait **best = best_wait(keys, address, 0);
        if (!best)
            break;
        KeyWait *wait = detach(best);
        set_state(wait, WAIT_TRANSIT);
        *tail = wait;
        tail = &wait->next;
        if (count > 0)
            --count;
    }
    if (!best_wait(keys, address, 0))
        store_word(key, 0);
    unlock(&keys->lock);

    Wakes wakes = {0};
    while (moving) {
        KeyWait *wait = moving;
        moving = wait->next; /* read first: once done, the wait may be gone */
        wait->next = NULL;
        Shard *const mutexes = mutex_shard(sync, wait->mutex_address);
        lock(&mutexes->lock);
        reacquire_mutex(sync, mutexes, wait, &wakes);
        unlock(&mutexes->lock);
        wakes_flush(&wakes);
    }
}

static uint32_t wait_for_address(HznKeySync *sync, uint32_t *word, KeyWait *wait,
                                 uint32_t type, uint64_t value, int64_t ns)
{
    Shard *const shard = address_shard(sync, wait->wait_address);
    Wakes wakes = {0};
    lock(&shard->lock);
    if (type == WAIT_IF_EQUAL_64) {
        if (__atomic_load_n((const uint64_t *)word, __ATOMIC_SEQ_CST) != value) {
            unlock(&shard->lock);
            return INVALID_STATE;
        }
    } else if (type == WAIT_IF_EQUAL) {
        if (load_word(word) != (uint32_t)value) {
            unlock(&shard->lock);
            return INVALID_STATE;
        }
    } else {
        uint32_t current = load_word(word);
        for (;;) {
            if ((int32_t)current >= (int32_t)value) {
                unlock(&shard->lock);
                return INVALID_STATE;
            }
            /* WaitIfLessThan reads the word. The decrementing variant changes
             * it in the same atomic operation as the successful comparison. */
            if (type == WAIT_IF_LESS || compare_word(word, current, current - 1))
                break;
            current = load_word(word);
        }
    }
    if (ns == 0) {
        unlock(&shard->lock);
        return TIMED_OUT;
    }

    enqueue(sync, shard, wait, WAIT_ADDRESS, &wakes);
    unlock(&shard->lock);
    wakes_flush(&wakes);
    const uint32_t result = finish(sync, wait, block(sync, wait, ns), NULL, NULL, shard);
    count_wait(1, ns, result, 0);
    return result;
}

static uint32_t signal_to_address(HznKeySync *sync, uint32_t *word, uint64_t address,
                                  uint32_t type, uint32_t value, int32_t count)
{
    Shard *const shard = address_shard(sync, address);
    Wakes wakes = {0};
    uint32_t result = 0;
    lock(&shard->lock);
    if (type != SIGNAL) {
        uint32_t next_value = value + 1;
        if (type == SIGNAL_AND_MODIFY_BY_WAITERS) {
            size_t waiting = 0;
            for (KeyWait *wait = shard->head; wait; wait = wait->next)
                if (wait->wait_address == address)
                    ++waiting;
            /* Horizon 15 and later subtract one when the signal empties the queue. */
            if (waiting)
                next_value = count <= 0 || waiting <= (uint32_t)count ? value - 1 : value;
        }
        if (next_value == value ? load_word(word) != value : !compare_word(word, value, next_value))
            result = INVALID_STATE;
    }

    while (!result) {
        KeyWait **best = best_wait(shard, address, 0);
        if (!best)
            break;
        complete(detach(best), 0, &wakes);
        if (count > 0 && --count == 0)
            break;
    }
    unlock(&shard->lock);
    wakes_flush(&wakes);
    return result;
}

static uint32_t address_svc(HznKeySync *sync, uint32_t number, const uint64_t x[32],
                            uint64_t current_thread_id, int32_t current_priority)
{
    const uint64_t address = x[0];
    const uint32_t type = (uint32_t)x[1];
    const bool signal = number == 0x35;
    const bool wide = !signal && type == WAIT_IF_EQUAL_64;
    if (address % (wide ? sizeof(uint64_t) : sizeof(uint32_t)))
        return INVALID_ADDRESS;
    if (type > (signal ? SIGNAL_AND_MODIFY_BY_WAITERS : WAIT_IF_EQUAL_64))
        return INVALID_ENUM;
    uint32_t *word = NULL;
    if (!signal || type != SIGNAL) {
        word = resolve_word(sync, address);
        if (!word)
            return INVALID_CURRENT_MEMORY;
        if (wide && ((uintptr_t)word % sizeof(uint64_t) ||
                     (uintptr_t)resolve_word(sync, address + sizeof(uint32_t)) !=
                         (uintptr_t)word + sizeof(uint32_t)))
            return INVALID_CURRENT_MEMORY;
    }

    if (is_closing(sync))
        return TERMINATION_REQUESTED;
    if (signal)
        return signal_to_address(sync, word, address, type, (uint32_t)x[2], (int32_t)x[3]);
    if (!current_thread_id)
        return INVALID_HANDLE;
    KeyWait wait = {.wait_address = address, .priority = current_priority, .event = thread_event()};
    return wait_for_address(sync, word, &wait, type, x[2], (int64_t)x[3]);
}

bool hzn_key_sync_svc(HznKeySync *sync, uint32_t number, uint64_t x[32],
                     uint64_t current_thread_id, int32_t current_priority)
{
    if (!sync)
        return false;
    if (number == 0x34 || number == 0x35) {
        x[0] = address_svc(sync, number, x, current_thread_id, current_priority);
        return true;
    }
    if (number < 0x1a || number > 0x1d)
        return false;

    const uint64_t mutex_address = number == 0x1a ? x[1] : x[0];
    const uint64_t key_address = (number == 0x1c ? x[1] : x[0]) & ~UINT64_C(3);
    uint32_t result = 0;
    uint32_t *mutex = NULL, *key = NULL;
    if (number != 0x1d) {
        if (mutex_address % sizeof(uint32_t))
            result = INVALID_ADDRESS;
        else if (!(mutex = resolve_word(sync, mutex_address)))
            result = INVALID_CURRENT_MEMORY;
    }
    if (!result && (number == 0x1c || number == 0x1d)) {
        if (!(key = resolve_word(sync, key_address)) || key == mutex)
            result = INVALID_CURRENT_MEMORY;
    }
    if (result) {
        x[0] = result;
        return true;
    }

    KeyWait wait = {
        .mutex = mutex, .mutex_address = mutex_address, .wait_address = key_address,
        .thread_id = current_thread_id, .tag = (uint32_t)x[2], .priority = current_priority,
    };
    if (is_closing(sync)) {
        result = TERMINATION_REQUESTED;
    } else if (!current_thread_id && number != 0x1d) {
        result = INVALID_HANDLE;
    } else {
        switch (number) {
        case 0x1a:
            wait.event = thread_event();
            result = arbitrate_lock(sync, &wait, (uint32_t)x[0]);
            break;
        case 0x1b: {
            Shard *const shard = mutex_shard(sync, mutex_address);
            Wakes wakes = {0};
            lock(&shard->lock);
            release_mutex(shard, mutex, mutex_address, current_thread_id, &wakes);
            unlock(&shard->lock);
            wakes_flush(&wakes);
            break;
        }
        case 0x1c:
            wait.event = thread_event();
            result = wait_key(sync, &wait, key, (int64_t)x[3]);
            break;
        case 0x1d:
            /* Horizon uses a nonpositive count to signal all waiters. */
            signal_key(sync, key, key_address, (int32_t)x[1] <= 0 ? -1 : (int32_t)x[1]);
            break;
        }
    }
    x[0] = result;
    return true;
}
