/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Standalone test of the interval between block and finish.
 * clang -O2 -pthread horizon/test_key_handoff.c -o test_handoff && ./test_handoff
 */
#include "key_sync.c"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

int main(void)
{
    HznKeySync sync = {0};
    Shard shard = {0};
    assert(lock_init(&shard.lock));
    uint32_t word = 10 | HZN_KEY_SYNC_WAIT_MASK;
    KeyWait waiter = {.thread_id = 2, .owner_id = 1, .tag = 11, .mutex_address = 0x100, .mutex = &word};
    Wakes wakes = {0};
    enqueue(&sync, &shard, &waiter, WAIT_MUTEX, &wakes);

    /* Model the interleaving deterministically. The clock expires, then
     * the previous owner hands off before the waiting thread can withdraw. */
    uint32_t result = block(&sync, &waiter, 0);
    assert(result == TIMED_OUT);
    release_mutex(&shard, &word, waiter.mutex_address, 1, &wakes);
    assert(!shard.head && word == waiter.tag && wait_state(&waiter) == WAIT_DONE);
    assert(finish(&sync, &waiter, result, NULL, &shard, NULL) == 0);

    /* When withdrawal wins, no later unlock may assign the timed-out waiter. */
    word = 10 | HZN_KEY_SYNC_WAIT_MASK;
    enqueue(&sync, &shard, &waiter, WAIT_MUTEX, &wakes);
    result = block(&sync, &waiter, 0);
    assert(finish(&sync, &waiter, result, NULL, &shard, NULL) == TIMED_OUT);
    assert(!shard.head && wait_state(&waiter) == WAIT_NONE);
    release_mutex(&shard, &word, waiter.mutex_address, 1, &wakes);
    assert(!word);

    complete(&waiter, INVALID_STATE, &wakes);
    assert(finish(&sync, &waiter, TERMINATION_REQUESTED, NULL, NULL, NULL) == INVALID_STATE);
#ifndef _WIN32
    pthread_mutex_destroy(&shard.lock);
#endif
    puts("PASS concurrent handoff, timeout withdrawal and completed error");
    return 0;
}
