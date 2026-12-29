/* SPDX-License-Identifier: GPL-3.0-or-later
 * Per-run diagnostics, the same in every port. Only the reporting thread owns Diagnostics. The renderer publishes
 * completed frames and shader cache misses without doing any I/O. The limits were checked against real player logs:
 * a flag should mean trouble, not an ordinary run. */
#ifndef PORT_DIAGNOSTICS_H
#define PORT_DIAGNOSTICS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Where the player is, such as "World 1-1", for the dashboard. A port can define it; without it there is no stage. Called on the reporting thread and from the fatal signal handler: no locks or allocation, and never
 * anything the player typed. */
void game_hook_stage(char *dest, size_t size);

enum { DIAG_STALL_MS = 10000, DIAG_SLOW_WINDOWS = 5, DIAG_ALERT_BYTES = 8192, DIAG_SHADER_SLOTS = 4096,
       DIAG_LOW_PERCENT = 75, DIAG_SKIPPED = 30 /* draws or passes left out in one window of the log */ };

typedef struct {
    atomic_uint frames, target;
    /* One slot per distinct missing shader, first six hashes of a burst go in the log. */
    _Atomic uint64_t shaders[DIAG_SHADER_SLOTS];
    atomic_uint shader_count;
} DiagSignals;

typedef struct {
    unsigned errors, warnings, missed, low, stalls, target, frames, low_windows, recovered, fps10;
    unsigned stalled_seconds, suppressed, last_seen_frames;
    bool slow, stalled, skipping, initialized, dropping, sample_pending;
    uint64_t sample_ms, last_tick, last_progress;
    char stage[64], last_issue[129], partial[768], alerts[DIAG_ALERT_BYTES];
    size_t partial_size, alert_size;
    bool dirty;
    uint64_t seen[DIAG_SHADER_SLOTS/64];
} Diagnostics;

static bool diag_record_missing(DiagSignals *s, const char *hash)
{
    if (!hash || strlen(hash) != 16)
        return false;
    uint64_t value = 0;
    for (int i = 0; i < 16; ++i) {
        char c = hash[i];
        if (c >= 'A' && c <= 'F')
            c += 'a' - 'A';
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f'))
            return false;
        value = value * 16 + (c <= '9' ? c - '0' : c - 'a' + 10);
    }
    if (!value)
        return false;
    for (unsigned n = 0; n < DIAG_SHADER_SLOTS; ++n) {
        unsigned i = (unsigned)(value + n) % DIAG_SHADER_SLOTS;
        uint64_t old = 0;
        if (atomic_compare_exchange_strong(&s->shaders[i], &old, value)) {
            atomic_fetch_add(&s->shader_count, 1);
            return true;
        }
        if (old == value)
            break;
    }
    return false;
}

static void diag_alert(Diagnostics *d, const char *message, bool problem)
{
    char text[129];
    size_t n = 0;
    for (; message[n] && n < sizeof text - 1; ++n) {
        unsigned char c = (unsigned char)message[n];
        text[n] = c < ' ' || c > '~' || c == '"' || c == '\\' ? ' ' : (char)c;
    }
    text[n] = 0;
    d->dirty = true;
    if (problem)
        memcpy(d->last_issue, text, n + 1);
    size_t available = sizeof d->alerts - d->alert_size;
    int count = snprintf(d->alerts + d->alert_size, available, "[Alert] %s%s%s\n",
                         d->stage, d->stage[0] ? " | " : "", text);
    if (count > 0 && (size_t)count < available)
        d->alert_size += (size_t)count;
    else {
        d->alerts[d->alert_size] = 0;
        ++d->suppressed;
    }
}

static bool diag_private_line(const char *line)
{
    char text[2048];
    size_t i = 0;
    unsigned dots = 0;
    for (; line[i]; ++i) {
        if (i >= sizeof text - 1) return true;
        char c = line[i];
        if (c == '.' && i && line[i-1] >= '0' && line[i-1] <= '9') {
            if (++dots >= 3 && line[i+1] >= '0' && line[i+1] <= '9') return true;
        } else if (c < '0' || c > '9') dots = 0;
        text[i] = c >= 'A' && c <= 'Z' ? c + ('a'-'A') : c;
    }
    text[i] = 0;
    return strstr(text, "software keyboard:") || strstr(text, "://") || strstr(text, "install-id") ||
           strstr(text, "authorization:") || strstr(text, "user name=") || strstr(text, "token=") ||
           strstr(text, "password=") || strstr(text, "bearer ") || strstr(text, "cookie:");
}

/* Match actual warning and error messages, not regular counters such as
 * failed=0, error=0, unsupported_shaders=0, or a synchronization timeout. */
static void diag_classify(Diagnostics *d, const char *line)
{
    if (!*line || diag_private_line(line))
        return;
    char lower[768];
    size_t i = 0;
    for (; line[i] && i < sizeof lower - 1; ++i)
        lower[i] = line[i] >= 'A' && line[i] <= 'Z' ? line[i] + ('a'-'A') : line[i];
    lower[i] = 0;
    const char *s = lower;
    while (*s == ' ' || *s == '\t') ++s;
    /* The game asked for a file or save that is not there. It gets that answer and carries on. */
    if (!strncmp(s, "fsp: ", 5) && strstr(s, " failed result="))
        return;
    /* Written every few seconds. A skip or two at start-up is normal, and the word "failed" in a note describes an
     * automatic fallback. Count each time a large number of draws starts to be left out, not every line. */
    if (!strncmp(s, "graphics skipped ", 17)) {
        const char *note = strstr(s, " note[");
        static const char *const counters[] = {" bind=", " record=", " run=", " clear=", " copy="};
        const char *worst = NULL;
        unsigned long most = DIAG_SKIPPED - 1;
        for (size_t k = 0; k < sizeof counters / sizeof counters[0]; ++k) {
            const char *field = strstr(s, counters[k]);
            if (!field || (note && field >= note)) continue;
            const unsigned long n = strtoul(field + strlen(counters[k]), NULL, 10);
            if (n > most) { most = n; worst = counters[k]; }
        }
        if (worst && !d->skipping) {
            char text[96];
            snprintf(text, sizeof text, "Graphics skipped:%s%lu", worst, most);
            ++d->warnings;
            diag_alert(d, text, true);
        }
        d->skipping = worst != NULL;
        return;
    }
    bool error = !strncmp(s, "stop ", 5) || !strncmp(s, "fail ", 5) ||
                 !strncmp(s, "fatal ", 6) || !strncmp(s, "error:", 6) ||
                 !strncmp(s, "error ", 6) || strstr(s, "[error]") || strstr(s, " error:") ||
                 strstr(s, " failed ") || strstr(s, " failed:") || strstr(s, " failed(") ||
                 strstr(s, "could not ") || strstr(s, "out of memory") ||
                 strstr(s, "unimplemented service") || strstr(s, "assertion failed") ||
                 strstr(s, "nvn boundary") || (i >= 7 && !strcmp(lower+i-7, " failed"));
    bool warning = !strncmp(s, "warn ", 5) || !strncmp(s, "warn:", 5) ||
                   !strncmp(s, "warning", 7) || strstr(s, "[warn]") ||
                   strstr(s, "[warning]") || strstr(s, " warning:") || strstr(s, " warn:");
    if (!error && !warning)
        return;
    if (error) ++d->errors;
    else ++d->warnings;
    char note[129];
    snprintf(note, sizeof note, "%s %.118s", error ? "Error" : "Warning", line);
    if (strcmp(note, d->last_issue))
        diag_alert(d, note, true);
}

static void diag_scan(Diagnostics *d, const unsigned char *data, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        if (data[i] == '\n') {
            d->partial[d->partial_size] = 0;
            if (!d->dropping)
                diag_classify(d, d->partial);
            d->partial_size = 0;
            d->dropping = false;
        } else if (!d->dropping && data[i] != '\r') {
            if (!data[i] || d->partial_size == sizeof d->partial - 1)
                d->dropping = true;
            else
                d->partial[d->partial_size++] = (char)data[i];
        }
    }
}

static void diag_shader_alerts(Diagnostics *d, DiagSignals *s)
{
    if (d->missed >= atomic_load(&s->shader_count))
        return;
    unsigned burst = 0;
    for (unsigned i = 0; i < DIAG_SHADER_SLOTS; ++i) {
        uint64_t mask = UINT64_C(1) << (i % 64);
        if (d->seen[i/64] & mask)
            continue;
        uint64_t shader = atomic_load(&s->shaders[i]);
        if (!shader)
            continue;
        d->seen[i/64] |= mask;
        ++d->missed;
        if (burst++ < 6) {
            char message[64];
            snprintf(message, sizeof message, "Missing shader %016llx", (unsigned long long)shader);
            diag_alert(d, message, true);
        }
    }
    if (burst > 6) {
        char message[64];
        snprintf(message, sizeof message, "%u more missing shaders", burst - 6);
        diag_alert(d, message, true);
    }
}

static void diag_tick(Diagnostics *d, uint64_t ms, unsigned frames, unsigned target, const char *stage)
{
    bool changed = strcmp(d->stage, stage) != 0;
    if (changed) {
        snprintf(d->stage, sizeof d->stage, "%s", stage);
        diag_alert(d, "Stage changed", false);
    }
    /* Don't count a suspended console or a blocked HTTP request as a frozen game. */
    bool gap = d->initialized && ms - d->last_tick > 3500;
    d->last_tick = ms;
    bool reset = !d->initialized || !target || changed || target != d->target || gap;
    bool advanced = frames != d->last_seen_frames;
    d->last_seen_frames = frames;
    if (d->stalled && (advanced || !target || changed)) {
        diag_alert(d, advanced ? "Frames resumed" : "Stall monitoring suspended", false);
        d->stalled = false;
    }
    if (reset || advanced)
        d->last_progress = ms;
    d->stalled_seconds = (unsigned)((ms - d->last_progress) / 1000u);
    if (reset) {
        d->initialized = true;
        d->low_windows = d->recovered = d->fps10 = 0;
        d->frames = frames;
        d->sample_ms = ms;
        d->target = target;
        d->sample_pending = target != 0;
        if (d->slow) d->dirty = true;
        d->slow = false;
        return;
    }
    uint64_t span = ms - d->sample_ms;
    if (span < 1000)
        return;
    d->fps10 = (unsigned)(((uint64_t)(frames-d->frames)*10000 + span/2) / span);
    d->frames = frames;
    d->sample_ms = ms;
    if (ms - d->last_progress >= DIAG_STALL_MS) {
        if (!d->stalled) {
            ++d->stalls;
            d->stalled = true;
            d->slow = false;
            diag_alert(d, "Possible freeze: no completed frames for 10 seconds", true);
        }
        return;
    }
    if (!d->fps10 || span > 2200) {
        d->low_windows = d->recovered = 0;
        return;
    }
    if (d->sample_pending) {
        d->sample_pending = false;
        if (d->stage[0]) d->dirty = true;
    }
    if (d->fps10 * 10 < DIAG_LOW_PERCENT * target) {
        d->recovered = 0;
        if (++d->low_windows >= DIAG_SLOW_WINDOWS && !d->slow) {
            char text[96];
            snprintf(text, sizeof text, "Sustained low FPS: %u.%u of %u", d->fps10/10, d->fps10%10, target);
            ++d->low;
            d->slow = true;
            diag_alert(d, text, true);
        }
    } else {
        d->low_windows = 0;
        if (d->slow && ++d->recovered >= 2) {
            d->slow = false;
            diag_alert(d, "FPS recovered", false);
        }
    }
}
#endif
