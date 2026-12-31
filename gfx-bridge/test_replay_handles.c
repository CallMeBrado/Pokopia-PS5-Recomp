/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Command list handles: the range starts over at its end and skips handles a cached list still has. */
#define NVN_REPLAY_HANDLE_END (UINT64_C(0x7f10000000) + 8 * 16)
#include "nvn_replay.c"

#undef NDEBUG
#include <assert.h>

int main(void)
{
    NvnReplay replay = { .next_handle = NVN_REPLAY_HANDLE_BASE };
    for (uint64_t i = 0; i < 16; ++i) {
        assert(!issued_handle(&replay, NVN_REPLAY_HANDLE_BASE + i * 8));
        assert(take_handle(&replay) == NVN_REPLAY_HANDLE_BASE + i * 8);
        assert(issued_handle(&replay, NVN_REPLAY_HANDLE_BASE + i * 8));
    }
    /* lists 0, 1 and 5 are still cached when the range starts over */
    RecordedList five = { .handle = NVN_REPLAY_HANDLE_BASE + 40 };
    RecordedList one = { .handle = NVN_REPLAY_HANDLE_BASE + 8, .next = &five };
    RecordedList zero = { .handle = NVN_REPLAY_HANDLE_BASE, .next = &one };
    replay.lists = &zero;
    const uint64_t expected[] = {2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 2, 3};
    for (size_t i = 0; i < sizeof expected / sizeof expected[0]; ++i)
        assert(take_handle(&replay) == NVN_REPLAY_HANDLE_BASE + expected[i] * 8);
    assert(replay.handles_wrapped);
    assert(issued_handle(&replay, NVN_REPLAY_HANDLE_BASE + 15 * 8)); /* from the round before */
    assert(!issued_handle(&replay, NVN_REPLAY_HANDLE_END) && !issued_handle(&replay, NVN_REPLAY_HANDLE_BASE + 4) &&
           !issued_handle(&replay, NVN_REPLAY_HANDLE_BASE - 8) && !issued_handle(&replay, 0));
    puts("PASS command list handles");
    return 0;
}
