/* SPDX-License-Identifier: GPL-3.0-or-later
 * Part of telemetry.c. The reporting thread polls the log file and owns the report buffers. Render calls only publish
 * atomic data. */
#include "telemetry_diagnostics.h"

#ifndef PORT_TEST_STAGE
__attribute__((weak)) void game_hook_stage(char *dest, size_t size)
{
    if (size)
        dest[0] = 0;
}
#endif

static DiagSignals signals;
static Diagnostics diag;
static atomic_bool ready_to_report;
static atomic_uint_fast64_t allowed_from;
static off_t scanned;
static size_t routine_bytes;
static bool stop_sent;
static uint64_t last_priority;
static unsigned char scan_buffer[32 * 1024];

void port_report_consent(int enabled)
{
    if (!enabled) {
        atomic_store(&opt_in, false);
        atomic_store(&opted_out, true);
    } else if (!atomic_load(&opt_in)) {
        atomic_store(&opted_out, true); /* Don't backfill the disabled period. */
        atomic_store(&opt_in, true);
    }
}

void port_report_present(unsigned target)
{
    atomic_store_explicit(&signals.target, target, memory_order_relaxed);
    atomic_fetch_add_explicit(&signals.frames, 1, memory_order_release);
}

void port_report_missing(const char *hash, unsigned stage)
{
    if (stage < 6 && atomic_load(&opt_in))
        diag_record_missing(&signals, hash);
}

static bool partial_line(int fd, off_t offset)
{
    unsigned char prior = 0;
    return offset > 0 && (pread(fd, &prior, 1, offset - 1) != 1 || prior != '\n');
}

static void clear_diagnostics(void)
{
    int fd = open(log_path, O_RDONLY);
    off_t end = fd >= 0 ? lseek(fd, 0, SEEK_END) : -1;
    bool partial = partial_line(fd, end);
    if (fd >= 0) close(fd);
    if (end < 0) end = 0;
    log_sent = scanned = end;
    atomic_store(&allowed_from, (uint64_t)end);
    memset(&diag, 0, sizeof diag);
    diag.dropping = partial;
    for (unsigned i = 0; i < DIAG_SHADER_SLOTS; ++i)
        atomic_store(&signals.shaders[i], 0);
    atomic_store(&signals.shader_count, 0);
}

/* Remove complete sensitive lines from each bounded excerpt. If the read
 * starts mid-line, discard through its first newline before inspecting it. */
static size_t clean_lines(unsigned char *bytes, size_t len, bool partial)
{
    size_t dst = 0;
    for (size_t at = 0; at < len;) {
        unsigned char *line = bytes + at;
        unsigned char *nl = memchr(line, '\n', len - at);
        if (!nl)
            break;
        size_t n = (size_t)(nl - line);
        *nl = 0;
        if (!partial && !memchr(line, 0, n) && !diag_private_line((const char *)line)) {
            memmove(bytes + dst, line, n);
            dst += n;
            bytes[dst++] = '\n';
        }
        partial = false;
        at += n + 1;
    }
    return dst;
}

static void observe_diagnostics(uint64_t ms)
{
    char stage[64];
    game_hook_stage(stage, sizeof stage);
    unsigned frames = atomic_load_explicit(&signals.frames, memory_order_acquire);
    unsigned goal = stop_reason ? 0 : atomic_load(&signals.target);
    diag_tick(&diag, ms, frames, goal, stage);
    diag_shader_alerts(&diag, &signals);
    int fd = open(log_path, O_RDONLY);
    if (fd >= 0) {
        off_t end = lseek(fd, 0, SEEK_END);
        /* Bound a startup burst or a long pause without blocking rendering. */
        if (end > scanned + 512 * 1024) {
            scanned = end - 512 * 1024;
            diag.partial_size = 0;
            diag.dropping = true;
        }
        while (scanned < end) {
            size_t n = (size_t)(end - scanned);
            if (n > sizeof scan_buffer) n = sizeof scan_buffer;
            ssize_t got = pread(fd, scan_buffer, n, scanned);
            if (got <= 0) break;
            diag_scan(&diag, scan_buffer, (size_t)got);
            scanned += got;
        }
        close(fd);
    }
    if (stop_reason && !stop_sent) {
        diag_alert(&diag, stop_reason, true);
        stop_sent = true;
    }
}

/* The summary is sent whatever the log cap.
 * Both strings are sanitized again for JSON. No heap use on a fatal signal. */
static void title_fields(char *out, size_t room, const Diagnostics *d)
{
    char stage[64], name[400], issue[800];
    if (d) {
        memcpy(stage, d->stage, sizeof stage);
    } else {
        game_hook_stage(stage, sizeof stage);
    }
    name[json_escape(name, sizeof name, (unsigned char *)stage, strlen(stage))] = 0;
    if (!d) {
        snprintf(out, room, ",\"diag\":{\"stage\":\"%s\"}", name);
        return;
    }
    issue[json_escape(issue, sizeof issue, (const unsigned char *)d->last_issue, strlen(d->last_issue))] = 0;
    snprintf(out, room, ",\"diag\":{\"stage\":\"%s\",\"fps\":%u.%u,\"target\":%u,"
             "\"missing_shaders\":%u,\"low_fps\":%u,\"stalls\":%u,\"warnings\":%u,\"errors\":%u,"
             "\"stalled\":%s,\"slow\":%s,\"stalled_seconds\":%u,\"last_issue\":\"%s\"}",
             name, d->fps10/10, d->fps10%10, d->target, d->missed, d->low, d->stalls,
             d->warnings, d->errors, d->stalled ? "true" : "false", d->slow ? "true" : "false",
             d->stalled ? d->stalled_seconds : 0, issue);
}

/* Priority messages go first, then the newest complete lines. Never send
 * the same startup backlog for minutes while the failure is at the end. */
static size_t recent_excerpt(unsigned char *log, size_t size, off_t *end, size_t *regular)
{
    size_t n = diag.alert_size;
    memcpy(log, diag.alerts, n);
    if (diag.suppressed)
        n += (size_t)snprintf((char *)log + n, size - n, "[Alert] %u additional events\n", diag.suppressed);
    *regular = 0;
    *end = log_sent;
    if (routine_bytes >= LOG_SESSION_CAP && !diag.dirty)
        return n;
    int fd = open(log_path, O_RDONLY);
    if (fd < 0) return n;
    off_t last = lseek(fd, 0, SEEK_END);
    size_t budget = size - n;
    /* Reserve space for incident lines and the crash tail on long runs. */
    if (routine_bytes >= LOG_SESSION_CAP) {
        if (stop_reason) budget = size - n;
        else budget = 0;
    } else if (!stop_reason && budget > LOG_SESSION_CAP - routine_bytes) {
        budget = LOG_SESSION_CAP - routine_bytes;
    }
    off_t from = *end;
    /* The first report of a long log also has its beginning: version, settings, start-up. */
    if (!from && !stop_reason && last > (off_t)budget && budget > 3 * 1024) {
        ssize_t got = pread(fd, log + n, budget / 3, 0);
        size_t length = got > 0 ? (size_t)got : 0;
        while (length && log[n + length - 1] != '\n') --length;
        const size_t head = clean_lines(log + n, length, false);
        n += head;
        n += (size_t)snprintf((char *)log + n, size - n, "[...]\n");
        *regular = head;
        budget -= budget / 3 + 8;
    }
    if (last - from > (off_t)budget)
        from = last - (off_t)budget;
    if (last > from) {
        bool partial = partial_line(fd, from);
        ssize_t got = pread(fd, log + n, (size_t)(last - from), from);
        if (got > 0) {
            size_t length = (size_t)got;
            while (length && log[n + length - 1] != '\n') --length;
            *end = from + length;
            const size_t kept = clean_lines(log + n, length, partial);
            *regular += kept;
            n += kept;
        }
    }
    close(fd);
    return n;
}
