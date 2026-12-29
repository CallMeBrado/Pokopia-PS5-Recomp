/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic frame counters, cache keys and log messages. No game or network. */
#include <assert.h>
#include <limits.h>
#include "telemetry_diagnostics.h"

static void steady_rates(void)
{
    const unsigned targets[] = {30, 60, 120};
    for (unsigned i = 0; i < sizeof targets / sizeof *targets; ++i) {
        Diagnostics d = {0};
        const unsigned hz = targets[i];
        /* Cross the counter wrap as well as sampling twice in each window. */
        unsigned frames = UINT_MAX - 7;
        diag_tick(&d, 0, frames, hz, "");
        for (unsigned j = 1; j <= 20; ++j) {
            frames += hz / 2;
            diag_tick(&d, j * 500, frames, hz, "");
        }
        assert(d.fps10 == 10 * hz);
        assert(!d.slow && !d.low && !d.stalls && !d.alert_size);
    }
}

static void slow_and_recovery(void)
{
    Diagnostics d = {0};
    diag_tick(&d, 0, 0, 60, "1-1");
    /* 45 of 60 is exactly 75% and breaks the run of slow samples. */
    for (unsigned t = 1; t <= 4; ++t)
        diag_tick(&d, t * 1000, 44 * t, 60, "1-1");
    assert(!d.slow && !d.low && d.low_windows == 4);
    diag_tick(&d, 5000, 221, 60, "1-1");
    assert(!d.low_windows);
    for (unsigned t = 6; t <= 9; ++t)
        diag_tick(&d, t * 1000, 221 + 40 * (t - 5), 60, "1-1");
    assert(!d.slow && !d.low);
    d.dirty = false;
    diag_tick(&d, 10000, 421, 60, "1-1");
    assert(d.dirty && d.slow && d.low == 1);
    assert(strstr(d.alerts, "1-1 | Sustained low FPS") && strstr(d.last_issue, "40.0 of 60"));
    size_t once = d.alert_size;
    diag_tick(&d, 11000, 461, 60, "1-1");
    diag_tick(&d, 12000, 521, 60, "1-1");
    assert(d.slow && d.low == 1 && d.alert_size == once);
    diag_tick(&d, 13000, 561, 60, "1-1");
    diag_tick(&d, 14000, 621, 60, "1-1");
    assert(d.slow);
    diag_tick(&d, 15000, 681, 60, "1-1");
    assert(!d.slow && d.low == 1 && strstr(d.alerts, "FPS recovered"));
    for (unsigned t = 16; t <= 20; ++t)
        diag_tick(&d, t * 1000, 681 + 40 * (t - 15), 60, "1-1");
    assert(d.slow && d.low == 2);
}

static void monitoring_boundaries(void)
{
    Diagnostics d = {0};
    for (unsigned t = 0; t < 20; ++t)
        diag_tick(&d, t * 1000, 0, 0, "");
    assert(!d.alert_size && !d.low && !d.stalls);
    diag_tick(&d, 20000, 0, 60, "");
    for (unsigned t = 21; t <= 24; ++t)
        diag_tick(&d, t * 1000, (t - 20) * 20, 60, "");
    assert(d.low_windows == 4);
    diag_tick(&d, 25000, 100, 30, "");
    assert(!d.low && !d.low_windows && !d.fps10);
    diag_tick(&d, 26000, 110, 30, "");
    diag_tick(&d, 29000, 120, 30, ""); /* Overlong sample. */
    assert(!d.low_windows);
    diag_tick(&d, 59000, 120, 30, ""); /* Worker or console suspended. */
    assert(!d.stalled && !d.stalls && !d.alert_size && !d.stalled_seconds);
    diag_tick(&d, 60000, 130, 30, "");
    diag_tick(&d, 61000, 140, 30, "1-2");
    assert(!d.low_windows && !d.slow && !d.stalls);
    assert(!strcmp(d.stage, "1-2") && strstr(d.alerts, "Stage changed"));
    diag_tick(&d, 62000, 150, 30, "1-2");
    diag_tick(&d, 63000, 150, 0, "1-2");
    assert(!d.low_windows && !d.stalled && !d.low);
}

static void stall_and_recovery(void)
{
    Diagnostics d = {0};
    diag_tick(&d, 0, 0, 60, "1-1");
    diag_tick(&d, 1000, 60, 60, "1-1");
    for (unsigned t = 2; t <= 10; ++t)
        diag_tick(&d, t * 1000, 60, 60, "1-1");
    assert(!d.stalled && !d.stalls && !d.slow && !d.low);
    diag_tick(&d, 11000, 60, 60, "1-1");
    assert(d.stalled && d.stalls == 1 && d.stalled_seconds == 10);
    assert(strstr(d.last_issue, "Possible freeze") && !d.low);
    size_t once = d.alert_size;
    diag_tick(&d, 12000, 60, 60, "1-1");
    assert(d.alert_size == once && d.stalls == 1);
    diag_tick(&d, 12250, 61, 60, "1-1");
    assert(!d.stalled && !d.stalled_seconds && strstr(d.alerts, "Frames resumed"));
    assert(d.stalls == 1 && !d.low);
}

static void progress_between_windows(void)
{
    Diagnostics d = {0};
    diag_tick(&d, 0, 0, 60, "1-1");
    diag_tick(&d, 200, 12, 60, "1-1");
    for (unsigned ms = 400; ms <= 10000; ms += 200)
        diag_tick(&d, ms, 12, 60, "1-1");
    assert(d.last_progress == 200 && d.stalled_seconds == 9 && !d.stalled);
    diag_tick(&d, 11000, 12, 60, "1-1");
    assert(d.stalled && d.stalls == 1);
    diag_tick(&d, 11200, 12, 0, "");
    assert(!d.stalled && d.stalls == 1 && !d.stalled_seconds);
}

static void shader_deduplication(void)
{
    DiagSignals s = {0};
    Diagnostics d = {0};
    assert(!diag_record_missing(&s, NULL));
    assert(!diag_record_missing(&s, "abcd"));
    assert(!diag_record_missing(&s, "fffffffffffffffff"));
    assert(!diag_record_missing(&s, "0000000000000000"));
    assert(!diag_record_missing(&s, "123456789abcdefg"));
    assert(diag_record_missing(&s, "ABCDEF00000000FF"));
    assert(!diag_record_missing(&s, "abcdef00000000ff"));
    /* A second key in the same bucket must not replace the first. */
    assert(diag_record_missing(&s, "aa000000000000ff"));
    assert(atomic_load(&s.shader_count) == 2);
    diag_shader_alerts(&d, &s);
    assert(d.missed == 2 && d.dirty && strstr(d.alerts, "abcdef00000000ff"));
    size_t once = d.alert_size;
    diag_shader_alerts(&d, &s);
    assert(d.missed == 2 && d.alert_size == once);
    for (unsigned k = 1; k <= 9; ++k) {
        char hash[17];
        snprintf(hash, sizeof hash, "%016x", k);
        assert(diag_record_missing(&s, hash));
    }
    diag_shader_alerts(&d, &s);
    assert(d.missed == 11 && strstr(d.alerts, "3 more missing shaders"));
    assert(!diag_record_missing(&s, "aa000000000000ff"));
}

static void scan(Diagnostics *d, const char *s)
{
    diag_scan(d, (const unsigned char *)s, strlen(s));
}

static void classifier(void)
{
    Diagnostics d = {0};
    scan(&d, "Graphics skipped unsupported_shaders=0 failed=0 error=0\nSynchronization timeout\n");
    assert(!d.errors && !d.warnings && !d.dirty);
    scan(&d, "Graphics skipped bind=0(total 12) record=0(total 0) run=0(total 0) unsupported_shaders=0 "
             "note[64]:[timestamp written immediately: recording it failed without a memory request]\n");
    assert(!d.errors && !d.warnings && !d.dirty);
    /* What every normal run writes: a skip at start-up, and answers for files that are not there. */
    scan(&d, "Graphics skipped bind=0(total 0) record=1(total 1) run=2(total 2) clear=6(total 6) unsupported_shaders=1 lists=7\n"
             "fsp: s command 7 failed result=0x202\nfsp: r command 51 failed result=0x7d402\n");
    assert(!d.errors && !d.warnings && !d.dirty);
    /* Scenery left out is one event for as long as it lasts, and another when it starts again. */
    Diagnostics skipped = {0};
    for (int i = 0; i < 3; ++i)
        scan(&skipped, "Graphics skipped bind=0(total 0) record=61(total 80176) run=30(total 45) note[1]:[x clear=900]\n");
    assert(skipped.warnings == 1 && !skipped.errors && strstr(skipped.last_issue, "record=61"));
    scan(&skipped, "Graphics skipped bind=0(total 0) record=29(total 80205) run=0(total 45)\n");
    scan(&skipped, "Graphics skipped bind=99(total 99) record=0(total 80205) run=0(total 45)\n");
    assert(skipped.warnings == 2 && strstr(skipped.last_issue, "bind=99"));
    scan(&d, "  War");
    assert(!d.warnings);
    scan(&d, "NiNg: example\r\nSTOP unsupported service\nLive PS4 VideoOut present failed (-1)\n");
    assert(d.errors == 2 && d.warnings == 1 && strstr(d.alerts, "WarNiNg: example"));
    scan(&d, "[warn] again\n[ERROR] engine\nFatal signal=7\n");
    assert(d.errors == 4 && d.warnings == 2 && strstr(d.last_issue, "Fatal signal"));
    size_t once = d.alert_size;
    scan(&d, "Fatal signal=7\n");
    assert(d.errors == 5 && d.alert_size == once);
}

static void sensitive_lines(void)
{
    Diagnostics d = {0};
    scan(&d, "Error: Software keyboard: typed\nWARN https://invalid.example/test\n"
             "Error: install-id unavailable\nError: Authorization: refused\nWarning: user name=example\n"
             "ERROR token=example\nWARN pass");
    scan(&d, "word=example\n");
    assert(!d.errors && !d.warnings && !d.alert_size);
    scan(&d, "Error: AUTHORIZATION: example\nWarning: Password=example\n");
    scan(&d, "WARN Bearer test\nERROR Cookie: example\n");
    static const unsigned char malformed[] = "ERROR: truncated\0token=example\n";
    diag_scan(&d, malformed, sizeof malformed - 1);
    assert(!d.errors && !d.warnings && !d.alert_size);
    /* A sensitive marker may fall beyond the line buffer. */
    char long_line[sizeof d.partial + 16];
    memset(long_line, 'x', sizeof long_line);
    scan(&d, "ERROR: ");
    diag_scan(&d, (const unsigned char *)long_line, sizeof long_line);
    scan(&d, " token=example\n");
    assert(!d.errors && !d.warnings && !d.alert_size);
    scan(&d, "WARNING: next line\n");
    assert(d.warnings == 1 && strstr(d.alerts, "next line"));
}

int main(void)
{
    steady_rates();
    slow_and_recovery();
    monitoring_boundaries();
    stall_and_recovery();
    progress_between_windows();
    shader_deduplication();
    classifier();
    sensitive_lines();
    return 0;
}
