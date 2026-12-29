/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Anonymous reports to the maintainer's log server; what is sent and why: docs/TELEMETRY.md.
 *
 * Every minute, while "Send anonymous logs" is on: a random install ID (made on this console,
 * tied to nothing else), a random ID for this run, the port version, whether the game is loading
 * or being played (with the FPS and render size), and the lines added to this run's log since
 * the last report. While playing, a small screenshot (at most 480 x 360) every few minutes,
 * taken silently from a frame already on its way to the screen (game_capture.h). Nothing about
 * the console, its account or its network is read or sent; the server keeps no IP addresses.
 *
 * Plain HTTP: the title cannot link the PS5's TLS library. The server name is resolved with a
 * small DNS query of our own (the title's libc has no resolver). For testing, the file
 * /data/pokopia/telemetry-server.txt can name another server as host[:port]. */
#include "telemetry.h"
#include "jpeg_encode.h"

#include "game_capture.h"
#include "port_settings.h"
#include "../horizon/save_profile.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef POKOPIA_PORT_VERSION
#define POKOPIA_PORT_VERSION "dev"
#endif

#ifndef GAME_DATA_DIR
#define GAME_DATA_DIR "/data/pokopia"
#define GAME_REPORT_PROJECT "pokopia-ps5"
#endif
#define PROJECT GAME_REPORT_PROJECT

/* 1: the reporting thread starts before the game loads, so start-up problems are reported as they happen. 0: once
 * frames have been shown for 30 seconds, for a game whose start-up must not see another thread. A crash before that
 * is still saved, and sent at the next start. */
#ifndef PORT_REPORT_AT_BOOT
#define PORT_REPORT_AT_BOOT 0
#endif

static atomic_bool opt_in, opted_out;
static atomic_bool gpu_known;

/* 1.2.6: what the console is, for the dashboard (nothing that identifies one console): the system
 * software version, the SoC's part number (a PS5 Pro has another chip) and the GPU's name. */
#if defined(__PROSPERO__)
struct telemetry_sw_version { size_t size; char text[0x1c]; uint32_t version; };
extern int32_t sceKernelGetSystemSwVersion(struct telemetry_sw_version *version);
extern int sysctlbyname(const char *, void *, size_t *, const void *, size_t);
#endif
static char gpu_name[64];
static uint32_t gpu_vendor, gpu_device; /* kept for logs; the driver answers 0 for the device */
static char firmware[32], hardware[128];

void pokopia_telemetry_set_gpu(const char *name, uint32_t vendor_id, uint32_t device_id)
{
    snprintf(gpu_name, sizeof gpu_name, "%s", name ? name : "");
    gpu_vendor = vendor_id;
    gpu_device = device_id;
    atomic_store(&gpu_known, true);
}

/* Called once on the reporting thread. Keeps only printable ASCII. */
static void describe_console(void)
{
    char soc[64] = "?";
#if defined(__PROSPERO__)
    struct telemetry_sw_version sw = { .size = sizeof sw };
    if (sceKernelGetSystemSwVersion(&sw) == 0) {
        sw.text[sizeof sw.text - 1] = '\0';
        snprintf(firmware, sizeof firmware, "%s", sw.text);
        if (!firmware[0] && sw.version)
            snprintf(firmware, sizeof firmware, "%x.%02x", sw.version >> 24, (sw.version >> 16) & 0xff);
    }
    /* hw.model is the AMD part number of the SoC ("100-000000575" on a PS5, 2026-12-04); a PS5 Pro has
     * another chip. sceKernelGetCpuFrequency answers 0 and the driver's device ID is 0, and
     * sceKernelIsKratos / IsNeoMode / HasNeoMode end the process (tried 2026-12-04): not used. */
    size_t size = sizeof soc - 1;
    if (sysctlbyname("hw.model", soc, &size, NULL, 0) == 0) {
        soc[size < sizeof soc ? size : sizeof soc - 1] = '\0';
        for (size_t end = strlen(soc); end && soc[end - 1] == ' '; --end)
            soc[end - 1] = '\0';
    } else {
        snprintf(soc, sizeof soc, "?");
    }
#endif
    const int gpu_ready = atomic_load(&gpu_known);
    snprintf(hardware, sizeof hardware, "soc %s, gpu %s", soc, gpu_ready && gpu_name[0] ? gpu_name : "?");
    for (char *p = firmware; *p; ++p)
        if (*p < 0x20 || *p > 0x7e || *p == '"' || *p == '\\')
            *p = '?';
    for (char *p = hardware; *p; ++p)
        if (*p < 0x20 || *p > 0x7e || *p == '"' || *p == '\\')
            *p = '?';
}
#define DEFAULT_HOST "logs.callmebrado.xyz"
#define DEFAULT_PORT 80
#define SETTINGS_FILE GAME_DATA_DIR "/port-settings.ini"
#define SERVER_FILE GAME_DATA_DIR "/telemetry-server.txt"
#define INSTALL_FILE GAME_DATA_DIR "/install-id.txt"

enum {
    BEAT_SECONDS = 60,
    SHOT_FIRST_SECONDS = PORT_REPORT_AT_BOOT ? 90 : 60, /* after the first frame, or the thread's own start */
    SHOT_EVERY_SECONDS = 300,
    LOG_CHUNK = 96 * 1024,     /* log bytes per report: over a minute of a busy game's log */
    LOG_SESSION_CAP = 4 << 20, /* log bytes per run */
    FINAL_TAIL = 64 * 1024,
};

volatile uint64_t pokopia_telemetry_frames;
volatile double pokopia_telemetry_fps;
volatile double pokopia_telemetry_fg_fps; /* 1.3.4: frames shown with frame generation, 0 while it is off */

static char log_path[256];
static char host[128] = DEFAULT_HOST;
static unsigned short port = DEFAULT_PORT;
static char install_id[33], session_id[33];
static volatile uint32_t server_ip;       /* network order; 0 = not resolved */
static _Atomic int reporting;            /* the last settings read said on */
static volatile off_t log_sent;           /* log bytes reported so far */
static _Atomic(const char *) stop_reason;
/* How often to report and to send a screenshot (0: never); the server's answers set them. */
static volatile unsigned report_every = BEAT_SECONDS, shot_every = SHOT_EVERY_SECONDS;
static void note_live(const char *answer);
static time_t started;

/* The PS5's own sleep: the title's libc sleep() ended the process on the console. */
int sceKernelUsleep(unsigned int microseconds);
static void wait_ms(unsigned ms)
{
    sceKernelUsleep(ms * 1000u);
}

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* --- small helpers ------------------------------------------------------------------------ */

static void random_hex(char out[33])
{
    unsigned char bytes[16] = {0};
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t got = fd >= 0 ? read(fd, bytes, sizeof bytes) : -1;
    if (fd >= 0)
        close(fd);
    if (got != (ssize_t)sizeof bytes) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t x = (uint64_t)now.tv_nsec * 0x9e3779b97f4a7c15ull ^ (uint64_t)time(NULL) ^ (uintptr_t)&got;
        for (size_t i = 0; i < sizeof bytes; ++i) {
            x ^= x << 13, x ^= x >> 7, x ^= x << 17;
            bytes[i] ^= (unsigned char)x;
        }
    }
    for (size_t i = 0; i < sizeof bytes; ++i)
        snprintf(out + i * 2, 3, "%02x", bytes[i]);
}

static void load_install_id(void)
{
    FILE *file = fopen(INSTALL_FILE, "r");
    if (file) {
        char line[64] = "";
        const bool ok = fgets(line, sizeof line, file) && strspn(line, "0123456789abcdef") == 32;
        fclose(file);
        if (ok) {
            memcpy(install_id, line, 32);
            install_id[32] = '\0';
            return;
        }
    }
    random_hex(install_id);
    mkdir(GAME_DATA_DIR, 0777);
    file = fopen(INSTALL_FILE, "w");
    if (file) {
        fprintf(file, "%s\n", install_id);
        fclose(file);
    }
}

static void load_server(void)
{
    FILE *file = fopen(SERVER_FILE, "r");
    if (!file)
        return;
    char line[160] = "";
    if (fgets(line, sizeof line, file)) {
        line[strcspn(line, " \r\n")] = '\0';
        char *colon = strchr(line, ':');
        unsigned value = 0;
        if (colon) {
            *colon = '\0';
            value = (unsigned)strtoul(colon + 1, NULL, 10);
        }
        if (line[0] && strlen(line) < sizeof host) {
            snprintf(host, sizeof host, "%s", line);
            if (value && value < 65536)
                port = (unsigned short)value;
        }
    }
    fclose(file);
}

static bool reporting_enabled(void)
{
    PokopiaSettings settings;
    pokopia_settings_load(&settings, SETTINGS_FILE); /* the file is the truth: the menu saves it */
    return settings.anonymous_logs;
}

/* --- DNS: one A query over UDP ------------------------------------------------------------ */

static size_t skip_name(const unsigned char *p, size_t at, size_t size)
{
    while (at < size) {
        const unsigned len = p[at];
        if (len == 0)
            return at + 1;
        if ((len & 0xc0) == 0xc0)
            return at + 2;
        at += 1 + len;
    }
    return size + 1;
}

static uint32_t dns_query(uint32_t resolver, const char *name)
{
    unsigned char packet[512];
    size_t n = 0;
    const uint16_t id = (uint16_t)(time(NULL) ^ (uintptr_t)packet);
    const unsigned char header[12] = { (unsigned char)(id >> 8), (unsigned char)id, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0 };
    memcpy(packet, header, sizeof header);
    n = sizeof header;
    for (const char *label = name; *label;) {
        const size_t len = strcspn(label, ".");
        if (!len || len > 63 || n + len + 6 > sizeof packet)
            return 0;
        packet[n++] = (unsigned char)len;
        memcpy(packet + n, label, len);
        n += len;
        label += len + (label[len] == '.');
    }
    const unsigned char tail[5] = {0, 0, 1, 0, 1}; /* end of name, type A, class IN */
    memcpy(packet + n, tail, sizeof tail);
    n += sizeof tail;

    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = resolver };
    uint32_t answer = 0;
    if (sendto(fd, packet, n, 0, (struct sockaddr *)&to, sizeof to) == (ssize_t)n) {
        struct pollfd wait = { .fd = fd, .events = POLLIN };
        if (poll(&wait, 1, 3000) == 1) {
            unsigned char reply[512];
            const ssize_t got = recv(fd, reply, sizeof reply, 0);
            if (got >= 12 && reply[0] == packet[0] && reply[1] == packet[1] && (reply[3] & 0x0f) == 0) {
                const size_t size = (size_t)got;
                const unsigned answers = (unsigned)reply[6] << 8 | reply[7];
                size_t at = skip_name(reply, 12, size) + 4;
                for (unsigned i = 0; i < answers && at + 10 <= size && !answer; ++i) {
                    at = skip_name(reply, at, size);
                    if (at + 10 > size)
                        break;
                    const unsigned type = (unsigned)reply[at] << 8 | reply[at + 1];
                    const unsigned length = (unsigned)reply[at + 8] << 8 | reply[at + 9];
                    at += 10;
                    if (type == 1 && length == 4 && at + 4 <= size)
                        memcpy(&answer, reply + at, 4);
                    at += length;
                }
            }
        }
    }
    close(fd);
    return answer;
}

static bool resolve(void)
{
    struct in_addr direct;
    if (inet_pton(AF_INET, host, &direct) == 1) {
        server_ip = direct.s_addr;
        return true;
    }
    static const char *const resolvers[] = {"1.1.1.1", "8.8.8.8", "9.9.9.9"};
    for (size_t i = 0; i < sizeof resolvers / sizeof resolvers[0]; ++i) {
        struct in_addr resolver;
        if (inet_pton(AF_INET, resolvers[i], &resolver) != 1)
            continue;
        const uint32_t ip = dns_query(resolver.s_addr, host);
        if (ip) {
            server_ip = ip;
            return true;
        }
    }
    return false;
}

/* --- HTTP --------------------------------------------------------------------------------- */

static bool send_all(int fd, const void *data, size_t size, int timeout_ms)
{
    const char *p = data;
    while (size) {
        struct pollfd wait = { .fd = fd, .events = POLLOUT };
        if (poll(&wait, 1, timeout_ms) != 1)
            return false;
        const ssize_t sent = send(fd, p, size, 0);
        if (sent <= 0) {
            if (sent < 0 && (errno == EAGAIN || errno == EINTR))
                continue;
            return false;
        }
        p += sent;
        size -= (size_t)sent;
    }
    return true;
}

/* POST and check for a 2xx answer; the start of the answer (headers and body) goes to `answer`
 * when given. No allocation: safe enough for the final report. */
static bool http_post(const char *target, const char *type, const void *body, size_t size, int timeout_ms,
                      char *answer, size_t answer_size)
{
    if (!atomic_load(&opt_in) || !atomic_load(&reporting) || atomic_load(&opted_out))
        return false;
    const uint32_t ip = server_ip;
    if (!ip)
        return false;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = ip };
    bool ok = connect(fd, (struct sockaddr *)&to, sizeof to) == 0;
    if (!ok && errno == EINPROGRESS) {
        struct pollfd wait = { .fd = fd, .events = POLLOUT };
        int error = 0;
        socklen_t length = sizeof error;
        ok = poll(&wait, 1, timeout_ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && !error;
    }
    char head[512];
    const int head_size = snprintf(head, sizeof head,
                                   "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: " PROJECT "/%s\r\n"
                                   "Content-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                                   target, host, POKOPIA_PORT_VERSION, type, size);
    ok = ok && head_size > 0 && (size_t)head_size < sizeof head && send_all(fd, head, (size_t)head_size, timeout_ms) &&
         send_all(fd, body, size, timeout_ms);
    if (ok) {
        char small[32];
        char *reply = answer && answer_size > 16 ? answer : small;
        const size_t room = reply == small ? sizeof small : answer_size;
        size_t got = 0;
        while (got < room - 1) {
            struct pollfd wait = { .fd = fd, .events = POLLIN };
            if (poll(&wait, 1, timeout_ms) != 1)
                break;
            const ssize_t n = recv(fd, reply + got, room - 1 - got, 0);
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        reply[got] = '\0';
        ok = got >= 12 && !strncmp(reply, "HTTP/1.", 7) && reply[9] == '2';
    }
    close(fd);
    return ok;
}

/* --- reports ------------------------------------------------------------------------------ */

/* JSON string body for raw bytes; bytes above 0x7f as \u00XX so the text is always valid. */
static size_t json_escape(char *out, size_t room, const unsigned char *in, size_t size)
{
    static const char hex[] = "0123456789abcdef";
    size_t n = 0;
    for (size_t i = 0; i < size && n + 7 < room; ++i) {
        const unsigned char c = in[i];
        if (c == '"' || c == '\\') {
            out[n++] = '\\';
            out[n++] = (char)c;
        } else if (c == '\n') {
            out[n++] = '\\';
            out[n++] = 'n';
        } else if (c < 0x20 || c > 0x7e) {
            memcpy(out + n, "\\u00", 4);
            out[n + 4] = hex[c >> 4];
            out[n + 5] = hex[c & 15];
            n += 6;
        } else {
            out[n++] = (char)c;
        }
    }
    return n;
}

#include "telemetry_diagnostics.inc"

static void describe(char *state, size_t state_size, char *detail, size_t detail_size)
{
    const uint64_t frames = pokopia_telemetry_frames;
    snprintf(state, state_size, "%s", stop_reason ? "stopped" : frames ? "in game" : "loading");
    if (stop_reason)
        snprintf(detail, detail_size, "%.120s", stop_reason);
    else if (frames && pokopia_telemetry_fg_fps > 0)
        snprintf(detail, detail_size, "%.0f fps, FG %.0f, %up", pokopia_telemetry_fps, pokopia_telemetry_fg_fps,
                 pokopia_render_height_running);
    else if (frames)
        snprintf(detail, detail_size, "%.0f fps, %up", pokopia_telemetry_fps, pokopia_render_height_running);
    else
        detail[0] = '\0';
}

/* {"project":..,"log":"<escaped>"}; returns the length. */
static size_t build_report(char *out, size_t room, const char *state, const char *detail,
                           const unsigned char *log, size_t log_size)
{
    const char *fields = "";
    char snapshot[1792];
    bool terminal = !strcmp(state, "closed") || !strcmp(state, "crashed");
    title_fields(snapshot, sizeof snapshot, terminal ? NULL : &diag);
    fields = snapshot;
    char escaped_detail[300];
    const size_t d = json_escape(escaped_detail, sizeof escaped_detail - 1, (const unsigned char *)detail, strlen(detail));
    escaped_detail[d] = '\0';
    int n = snprintf(out, room,
                     "{\"project\":\"" PROJECT "\",\"install\":\"%s\",\"session\":\"%s\",\"version\":\"%s\","
                     "\"platform\":\"PS5\",\"firmware\":\"%s\",\"hardware\":\"%s\","
                     "\"state\":\"%s\",\"detail\":\"%s\",\"uptime\":%ld%s,\"log\":\"",
                     install_id, session_id, POKOPIA_PORT_VERSION, firmware, hardware, state, escaped_detail,
                     (long)(time(NULL) - started), fields);
    if (n < 0 || (size_t)n >= room)
        return 0;
    size_t size = (size_t)n + json_escape(out + n, room - (size_t)n - 3, log, log_size);
    memcpy(out + size, "\"}", 2);
    return size + 2;
}

static bool report_failed; /* the last report did not arrive */

static void report(void)
{
    static unsigned char log[LOG_CHUNK];
    static char json[LOG_CHUNK * 6 + 4096];
    off_t through;
    size_t routine;
    const size_t log_size = recent_excerpt(log, sizeof log, &through, &routine);
    char state[32], detail[160];
    describe(state, sizeof state, detail, sizeof detail);
    const size_t size = build_report(json, sizeof json, state, detail, log, log_size);
    char answer[1024];
    report_failed = !size || !http_post("/api/v1/ingest", "application/json", json, size, 8000, answer, sizeof answer);
    if (!report_failed) {
        log_sent = through;
        routine_bytes += routine;
        diag.alerts[0] = 0;
        diag.alert_size = diag.suppressed = 0;
        diag.dirty = false;
        const char *interval = strstr(answer, "\"interval\":");
        const char *shots = strstr(answer, "\"shot_interval\":");
        if (interval) {
            const long value = strtol(interval + 11, NULL, 10);
            if (value >= 5 && value <= 900)
                report_every = (unsigned)value;
        }
        if (shots) {
            const long value = strtol(shots + 16, NULL, 10);
            if (value == 0 || (value >= 15 && value <= 3600))
                shot_every = (unsigned)value;
        }
        note_live(answer);
    } else {
        server_ip = 0; /* resolve again next time */
    }
}

/* Live view (docs/TELEMETRY.md): only while the maintainer is watching this run on the dashboard, the
 * server's answers carry "live":N, and for 20 s after each such answer the game sends a small frame
 * every N seconds and its status every few seconds. Between reports a tiny poll every 5 s asks. */
enum { LIVE_HOLD_SECONDS = 20, POLL_SECONDS = 5, LIVE_REPORT_SECONDS = 3, LIVE_W = POKOPIA_THUMB_MAX_W, LIVE_H = POKOPIA_THUMB_MAX_H };
static volatile unsigned live_every, live_fps, live_h;
static volatile time_t live_until;

/* A notice in the server's answer ("notice":"text","notice_id":N): shown once per run of the game for
 * each id (pokopia_notice_text, read by the present loop). Text is kept to printable ASCII. */
char pokopia_notice_text[128];
volatile unsigned pokopia_notice_seq;

static void note_notice(const char *answer)
{
    static long shown[8];
    static unsigned shown_count;
    const char *id_at = strstr(answer, "\"notice_id\":");
    const char *text_at = strstr(answer, "\"notice\":");
    if (!id_at || !text_at)
        return;
    const char *start = text_at + 9; /* past "notice": */
    while (*start == ' ')
        ++start;
    if (*start != '"')
        return;
    ++start; /* the text itself */
    const long id = strtol(id_at + 12, NULL, 10);
    if (id <= 0)
        return;
    for (unsigned i = 0; i < shown_count && i < 8; ++i)
        if (shown[i] == id)
            return;
    char text[sizeof pokopia_notice_text];
    size_t n = 0;
    for (const char *p = start; *p && *p != '"' && n + 1 < sizeof text; ++p) {
        if (*p == '\\' && p[1]) {
            ++p;
            if (*p == 'u') { /* a JSON unicode escape: not drawable here */
                p += (p[1] && p[2] && p[3] && p[4]) ? 4 : 0;
                text[n++] = '?';
                continue;
            }
        }
        text[n++] = (*p >= 32 && *p < 127) ? *p : '?';
    }
    text[n] = '\0';
    if (!n)
        return;
    shown[shown_count++ % 8] = id;
    memcpy(pokopia_notice_text, text, n + 1);
    __atomic_add_fetch(&pokopia_notice_seq, 1, __ATOMIC_RELEASE);
}

static void note_save_request(const char *answer);

static void note_live(const char *answer)
{
    note_notice(answer);
    note_save_request(answer);
    const char *live = strstr(answer, "\"live\":");
    const long value = live ? strtol(live + 7, NULL, 10) : 0;
    if (value >= 1 && value <= 10) {
        live_every = (unsigned)value;
        live_until = time(NULL) + LIVE_HOLD_SECONDS;
        const char *fps = strstr(answer, "\"live_fps\":"), *height = strstr(answer, "\"live_h\":");
        const long f = fps ? strtol(fps + 11, NULL, 10) : 0, h = height ? strtol(height + 9, NULL, 10) : 0;
        live_fps = f >= 1 ? (unsigned)(f < 5 ? f : 5) : 0; /* at most 5 a second (docs/TELEMETRY.md) */
        live_h = h >= 135 && h <= 720 ? (unsigned)h : 0;
    }
}

/* --- updates: the newest release and its notes, for Port settings > Updates ----------------------------
 * Asked of the same server (which reads GitHub's releases; the game cannot do TLS). Only the project and
 * this port's version are sent, no IDs, and only while "Send anonymous logs" is on (nothing is sent while
 * it is off, docs/TELEMETRY.md). */
char pokopia_update_latest[24];
char pokopia_update_notes[2600];
volatile unsigned pokopia_update_state;
volatile unsigned pokopia_update_seq;
const char pokopia_port_version[] = POKOPIA_PORT_VERSION;

/* Copies the JSON string after "key": into out (escapes undone, other text as '?'); false if missing. */
static bool json_string(const char *json, const char *key, char *out, size_t room)
{
    char pattern[32];
    snprintf(pattern, sizeof pattern, "\"%s\":", key);
    const char *p = strstr(json, pattern);
    if (!p)
        return false;
    p += strlen(pattern);
    while (*p == ' ')
        ++p;
    if (*p++ != '"')
        return false;
    size_t n = 0;
    for (; *p && *p != '"' && n + 1 < room; ++p) {
        char ch = *p;
        if (ch == '\\' && p[1]) {
            ch = *++p;
            if (ch == 'n')
                ch = '\n';
            else if (ch == 't')
                ch = ' ';
            else if (ch == 'u') {
                p += (p[1] && p[2] && p[3] && p[4]) ? 4 : 0;
                ch = '?';
            }
        }
        out[n++] = (ch == '\n' || (ch >= 32 && ch < 127)) ? ch : '?';
    }
    out[n] = '\0';
    return true;
}

/* True when the server answered (up to date or not). */
static bool check_update(void)
{
    static char answer[6144];
    char body[128], latest[sizeof pokopia_update_latest];
    const int n = snprintf(body, sizeof body, "{\"project\":\"" PROJECT "\",\"version\":\"%s\"}", POKOPIA_PORT_VERSION);
    if (n <= 0 || (size_t)n >= sizeof body ||
        !http_post("/api/v1/release", "application/json", body, (size_t)n, 6000, answer, sizeof answer) ||
        !json_string(answer, "latest", latest, sizeof latest) || !latest[0]) {
        const unsigned was = __atomic_load_n(&pokopia_update_state, __ATOMIC_ACQUIRE);
        if (was != POKOPIA_UPDATE_CURRENT && was != POKOPIA_UPDATE_AVAILABLE && was != POKOPIA_UPDATE_FAILED) {
            __atomic_store_n(&pokopia_update_state, POKOPIA_UPDATE_FAILED, __ATOMIC_RELEASE);
            __atomic_add_fetch(&pokopia_update_seq, 1, __ATOMIC_RELEASE);
        }
        return false;
    }
    const char *flag = strstr(answer, "\"update\":");
    const unsigned state = flag && strtol(flag + 9, NULL, 10) == 1 ? POKOPIA_UPDATE_AVAILABLE : POKOPIA_UPDATE_CURRENT;
    const unsigned old = __atomic_load_n(&pokopia_update_state, __ATOMIC_ACQUIRE);
    if ((old == POKOPIA_UPDATE_CURRENT || old == POKOPIA_UPDATE_AVAILABLE) && !strcmp(latest, pokopia_update_latest))
        return true; /* nothing new: leave the text the menu may be drawing alone */
    __atomic_store_n(&pokopia_update_state, POKOPIA_UPDATE_CHECKING, __ATOMIC_RELEASE);
    snprintf(pokopia_update_latest, sizeof pokopia_update_latest, "%s", latest);
    if (!json_string(answer, "notes", pokopia_update_notes, sizeof pokopia_update_notes))
        pokopia_update_notes[0] = '\0';
    __atomic_store_n(&pokopia_update_state, state, __ATOMIC_RELEASE);
    __atomic_add_fetch(&pokopia_update_seq, 1, __ATOMIC_RELEASE);
    return true;
}

static void poll_live(void)
{
    char body[160], answer[1024];
    const int n = snprintf(body, sizeof body, "{\"project\":\"" PROJECT "\",\"install\":\"%s\",\"session\":\"%s\"}",
                           install_id, session_id);
    if (n > 0 && (size_t)n < sizeof body &&
        http_post("/api/v1/poll", "application/json", body, (size_t)n, 4000, answer, sizeof answer))
        note_live(answer);
}

/* Takes the next game frame as a thumbnail (the present thread fills it without stalling the game). */
static bool take_thumbnail_as(bool raw)
{
    PokopiaThumbnail *thumb = &pokopia_thumbnail;
    __atomic_store_n(&thumb->ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&thumb->want_raw, raw ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&thumb->requested, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 2000 && !__atomic_load_n(&thumb->ready, __ATOMIC_ACQUIRE); ++i)
        wait_ms(5);
    __atomic_store_n(&thumb->requested, 0, __ATOMIC_RELEASE);
    return __atomic_load_n(&thumb->ready, __ATOMIC_ACQUIRE) != 0;
}

static bool take_thumbnail(void)
{
    return take_thumbnail_as(false);
}

#if defined(__PROSPERO__)
extern int compress2(unsigned char *dest, unsigned long *dest_len, const unsigned char *source, unsigned long source_len,
                     int level);
#endif

/* Live view frame: the copied frame shrunk here (not on the present thread) to at most live_h lines
 * (720 by default), each pixel the average of four samples, then a JPEG. */
static void send_live_frame(void)
{
    PokopiaThumbnail *thumb = &pokopia_thumbnail;
    const bool ok = take_thumbnail_as(true);
    __atomic_store_n(&thumb->want_raw, 0, __ATOMIC_RELEASE);
    if (!ok || !thumb->raw || !thumb->raw_w || !thumb->raw_h)
        return;
    enum { MAX_W = 1280, MAX_H = 720 };
    static unsigned char rgb[MAX_W * MAX_H * 3];
    static unsigned char jpeg[MAX_W * MAX_H * 3 / 2];
    const uint32_t source_w = thumb->raw_w, source_h = thumb->raw_h;
    uint32_t height = live_h ? live_h : MAX_H;
    if (height > source_h)
        height = source_h;
    uint32_t width = (uint32_t)((uint64_t)height * source_w / source_h) & ~1u;
    if (width > MAX_W) {
        width = MAX_W;
        height = (uint32_t)((uint64_t)width * source_h / source_w);
    }
    if (!width || !height || height > MAX_H)
        return;
    const unsigned char *frame = thumb->raw;
    const size_t red = thumb->raw_bgra ? 2 : 0, blue = thumb->raw_bgra ? 0 : 2;
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t y0 = (uint32_t)(((uint64_t)y * 4 + 1) * source_h / (height * 4));
        const uint32_t y1 = (uint32_t)(((uint64_t)y * 4 + 3) * source_h / (height * 4));
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t x0 = (uint32_t)(((uint64_t)x * 4 + 1) * source_w / (width * 4));
            const uint32_t x1 = (uint32_t)(((uint64_t)x * 4 + 3) * source_w / (width * 4));
            const unsigned char *a = frame + ((size_t)y0 * source_w + x0) * 4, *b = frame + ((size_t)y0 * source_w + x1) * 4;
            const unsigned char *c = frame + ((size_t)y1 * source_w + x0) * 4, *d = frame + ((size_t)y1 * source_w + x1) * 4;
            unsigned char *out = rgb + ((size_t)y * width + x) * 3;
            out[0] = (unsigned char)((a[red] + b[red] + c[red] + d[red] + 2) / 4);
            out[1] = (unsigned char)((a[1] + b[1] + c[1] + d[1] + 2) / 4);
            out[2] = (unsigned char)((a[blue] + b[blue] + c[blue] + d[blue] + 2) / 4);
        }
    }
    __atomic_store_n(&thumb->ready, 0, __ATOMIC_RELEASE);
    const size_t size = pokopia_jpeg_encode(rgb, width, height, 55, jpeg, sizeof jpeg);
    if (!size)
        return;
    char target[256];
    snprintf(target, sizeof target,
             "/api/v1/live?project=" PROJECT "&install=%s&session=%s&width=%u&height=%u&format=jpeg", install_id,
             session_id, width, height);
    char answer[512];
    if (http_post(target, "image/jpeg", jpeg, size, 3000, answer, sizeof answer))
        note_live(answer);
}

static void send_screenshot(void)
{
    PokopiaThumbnail *thumb = &pokopia_thumbnail;
    if (!take_thumbnail())
        return;
    char target[256];
    snprintf(target, sizeof target,
             "/api/v1/screenshot?project=" PROJECT "&install=%s&session=%s&width=%u&height=%u&format=rgb24", install_id,
             session_id, thumb->width, thumb->height);
    http_post(target, "application/octet-stream", thumb->rgb, (size_t)thumb->width * thumb->height * 3, 15000, NULL, 0);
    __atomic_store_n(&thumb->ready, 0, __ATOMIC_RELEASE);
}

/* --- save requests (docs/TELEMETRY.md "Save requests") -----------------------------------------------------
 * The maintainer asks one install for its save on the dashboard; the server's answers then carry "save_request":N
 * and "save_message". The player is asked once per request (the answer is kept in SAVE_REQUEST_FILE, so a later
 * run neither asks again nor, after a no, sends anything). On yes, this thread sends <save root>/account as a tar,
 * zlib-compressed, in parts of at most SAVE_PART bytes; a run that could not finish sends it again next time. */
#define SAVE_REQUEST_FILE GAME_DATA_DIR "/save-request.txt"
enum { SAVE_PART = 1000 * 1000, SAVE_MAX = 48 << 20 };
volatile long pokopia_save_request;
char pokopia_save_message[208];
volatile unsigned pokopia_save_request_seq;
static volatile long save_pending_yes, save_pending_no; /* answered this run, not yet done on the server */
static long save_file_id;                               /* the request SAVE_REQUEST_FILE answers */
static char save_file_answer[8];                        /* "yes", "no" or "sent" */
static volatile int save_file_loaded;

static void show_notice(const char *text)
{
    snprintf(pokopia_notice_text, sizeof pokopia_notice_text, "%s", text);
    __atomic_add_fetch(&pokopia_notice_seq, 1, __ATOMIC_RELEASE);
}

static void save_file_load(void)
{
    if (save_file_loaded)
        return;
    save_file_loaded = 1;
    FILE *file = fopen(SAVE_REQUEST_FILE, "r");
    if (!file)
        return;
    char answer[8] = "";
    long id = 0;
    if (fscanf(file, "%ld %7s", &id, answer) == 2 && id > 0) {
        save_file_id = id;
        snprintf(save_file_answer, sizeof save_file_answer, "%s", answer);
    }
    fclose(file);
}

static void save_file_write(long id, const char *answer)
{
    save_file_id = id;
    snprintf(save_file_answer, sizeof save_file_answer, "%s", answer);
    FILE *file = fopen(SAVE_REQUEST_FILE, "w");
    if (file) {
        fprintf(file, "%ld %s\n", id, answer);
        fclose(file);
    }
}

static void note_save_request(const char *answer)
{
    const char *at = strstr(answer, "\"save_request\":");
    const long id = at ? strtol(at + 15, NULL, 10) : 0;
    if (id <= 0)
        return;
    save_file_load();
    if (id == save_file_id) { /* answered already: send what is still owed, never ask again */
        if (!strcmp(save_file_answer, "yes"))
            save_pending_yes = id;
        else if (!strcmp(save_file_answer, "no"))
            save_pending_no = id;
        return;
    }
    if (id == pokopia_save_request)
        return; /* being asked now */
    char message[sizeof pokopia_save_message];
    if (!json_string(answer, "save_message", message, sizeof message) || !message[0])
        snprintf(message, sizeof message, "The developer would like a copy of your save to fix a bug.");
    for (char *p = message; *p; ++p)
        if (*p == '\n')
            *p = ' ';
    memcpy(pokopia_save_message, message, sizeof message);
    __atomic_store_n(&pokopia_save_request, id, __ATOMIC_RELEASE);
    __atomic_add_fetch(&pokopia_save_request_seq, 1, __ATOMIC_RELEASE);
}

void pokopia_save_request_answer(long request, int yes)
{
    if (request <= 0)
        return;
    save_file_load();
    save_file_write(request, yes ? "yes" : "no");
    if (yes) {
        save_pending_yes = request;
        show_notice("Thank you! Sending your save...");
    } else {
        save_pending_no = request;
    }
}

/* The save as a tar (account/... entries), files read whole. */
typedef struct {
    unsigned char *data;
    size_t size, room;
    unsigned files;
    bool failed;
} SaveTar;

static void tar_put(SaveTar *t, const void *data, size_t size)
{
    if (t->failed)
        return;
    if (t->size + size > t->room) {
        size_t room = t->room ? t->room : (1u << 20);
        while (room < t->size + size)
            room *= 2;
        unsigned char *grown = room <= SAVE_MAX ? realloc(t->data, room) : NULL;
        if (!grown) {
            t->failed = true;
            return;
        }
        t->data = grown;
        t->room = room;
    }
    memcpy(t->data + t->size, data, size);
    t->size += size;
}

static void tar_header(SaveTar *t, const char *name, size_t size, bool directory)
{
    unsigned char h[512] = {0};
    if (strlen(name) >= 100) {
        t->failed = true;
        return;
    }
    memcpy(h, name, strlen(name));
    snprintf((char *)h + 100, 8, "%07o", directory ? 0755 : 0644);
    snprintf((char *)h + 108, 8, "%07o", 0);
    snprintf((char *)h + 116, 8, "%07o", 0);
    snprintf((char *)h + 124, 12, "%011lo", (unsigned long)size);
    snprintf((char *)h + 136, 12, "%011lo", (unsigned long)time(NULL));
    memset(h + 148, ' ', 8);
    h[156] = directory ? '5' : '0';
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    unsigned sum = 0;
    for (int i = 0; i < 512; ++i)
        sum += h[i];
    snprintf((char *)h + 148, 8, "%06o", sum);
    h[155] = ' ';
    tar_put(t, h, sizeof h);
}

static void tar_folder(SaveTar *t, const char *path, const char *name, int depth)
{
    DIR *dir = depth < 6 ? opendir(path) : NULL;
    if (!dir)
        return;
    tar_header(t, name, 0, true);
    struct dirent *entry;
    while (!t->failed && (entry = readdir(dir))) {
        if (entry->d_name[0] == '.')
            continue;
        char child[512], child_name[256];
        snprintf(child, sizeof child, "%s/%s", path, entry->d_name);
        snprintf(child_name, sizeof child_name, "%s/%s", name, entry->d_name);
        struct stat st;
        if (stat(child, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            tar_folder(t, child, child_name, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode) || st.st_size < 0 || (size_t)st.st_size > SAVE_MAX)
            continue;
        const int fd = open(child, O_RDONLY);
        if (fd < 0)
            continue;
        const size_t size = (size_t)st.st_size;
        tar_header(t, child_name, size, false);
        size_t done = 0;
        if (!t->failed && t->size + size + 512 <= SAVE_MAX) {
            while (done < size) {
                unsigned char block[65536];
                const ssize_t got = pread(fd, block, size - done < sizeof block ? size - done : sizeof block, (off_t)done);
                if (got <= 0)
                    break;
                tar_put(t, block, (size_t)got);
                done += (size_t)got;
            }
        }
        close(fd);
        if (done != size) {
            t->failed = true;
            break;
        }
        static const unsigned char zeros[512];
        tar_put(t, zeros, (512 - size % 512) % 512);
        ++t->files;
    }
    closedir(dir);
}

/* True once the server has the whole save (or no longer wants it). */
static bool send_save(long request)
{
#if defined(__PROSPERO__)
    char account[256];
    snprintf(account, sizeof account, "%s/account", pokopia_save_root());
    SaveTar t = {0};
    tar_folder(&t, account, "account", 0);
    static const unsigned char end[1024];
    tar_put(&t, end, sizeof end);
    if (t.failed || !t.files) {
        free(t.data);
        return false;
    }
    unsigned long packed_size = t.size + t.size / 100 + 1024;
    unsigned char *packed = malloc(packed_size);
    const bool compressed = packed && compress2(packed, &packed_size, t.data, t.size, 6) == 0;
    free(t.data);
    if (!compressed) {
        free(packed);
        return false;
    }
    const unsigned parts = (unsigned)((packed_size + SAVE_PART - 1) / SAVE_PART);
    bool ok = parts > 0;
    for (unsigned part = 0; ok && part < parts; ++part) {
        char target[256], answer[256] = "";
        snprintf(target, sizeof target, "/api/v1/save?project=" PROJECT "&install=%s&session=%s&request=%ld&part=%u&parts=%u",
                 install_id, session_id, request, part, parts);
        const size_t offset = (size_t)part * SAVE_PART;
        const size_t size = packed_size - offset < SAVE_PART ? packed_size - offset : SAVE_PART;
        ok = http_post(target, "application/octet-stream", packed + offset, size, 20000, answer, sizeof answer);
        if (!ok && strstr(answer, " 404 ")) { /* the request was withdrawn */
            free(packed);
            return true;
        }
    }
    free(packed);
    return ok;
#else
    (void)request;
    return true;
#endif
}

static void save_requests_step(void)
{
    const long no = save_pending_no;
    if (no) {
        char body[200];
        const int n = snprintf(body, sizeof body,
                               "{\"project\":\"" PROJECT "\",\"install\":\"%s\",\"request\":%ld,\"answer\":\"no\"}",
                               install_id, no);
        if (n > 0 && (size_t)n < sizeof body &&
            http_post("/api/v1/save-answer", "application/json", body, (size_t)n, 6000, NULL, 0))
            __atomic_compare_exchange_n(&save_pending_no, &(long){no}, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    const long yes = save_pending_yes;
    if (yes) {
        static long tried_id;
        static unsigned tries;
        if (tried_id != yes) {
            tried_id = yes;
            tries = 0;
        }
        if (tries >= 3)
            return; /* again on the next run */
        ++tries;
        if (send_save(yes)) {
            save_file_write(yes, "sent");
            __atomic_compare_exchange_n(&save_pending_yes, &(long){yes}, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            show_notice("Your save was sent. Thank you for helping!");
        } else if (tries >= 3) {
            show_notice("Could not send your save. It will try again next time you play.");
        }
    }
}

#define PENDING_REPORT GAME_DATA_DIR "/crash-report.pending"
enum { FINAL_CAPACITY = FINAL_TAIL * 6 + 4096 };

/* A failed upload keeps one bounded report for the next opted-in start.
 * Never replay a different installation's report or a non-crash payload. */
static void retry_crash_report(void)
{
    int fd = open(PENDING_REPORT, O_RDONLY);
    if (fd < 0) return;
    static char saved[FINAL_CAPACITY + 1];
    off_t length = lseek(fd, 0, SEEK_END);
    bool valid = length > 0 && length <= FINAL_CAPACITY && pread(fd, saved, (size_t)length, 0) == length;
    close(fd);
    char prefix[160];
    int n = snprintf(prefix, sizeof prefix, "{\"project\":\"" PROJECT "\",\"install\":\"%s\",\"session\":\"", install_id);
    if (valid) {
        saved[length] = 0;
        valid = n > 0 && n < (int)sizeof prefix && length > n && !memcmp(saved, prefix, (size_t)n) &&
                strstr(saved, "\"state\":\"crashed\"") && saved[length-1] == '}' && strlen(saved) == (size_t)length;
    }
    if (!valid || http_post("/api/v1/ingest", "application/json", saved, (size_t)length, 3000, NULL, 0))
        unlink(PENDING_REPORT);
}

static void queue_crash_report(const char *body, size_t size)
{
    if (!atomic_load(&opt_in)) return;
    int fd = open(PENDING_REPORT, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    size_t done = 0;
    while (done < size) {
        ssize_t n = write(fd, body + done, size - done);
        if (n <= 0) break;
        done += (size_t)n;
    }
    if (done == size) fsync(fd);
    close(fd);
    if (done != size) unlink(PENDING_REPORT);
}

static void *telemetry_main(void *unused)
{
    describe_console();
    (void)unused;
    bool sent_gpu = false, replay_checked = false;
    time_t next_read = 0;
    uint64_t last_observed = 0;
    load_server();
    time_t last_resolve = 0, first_frame = 0, last_shot = 0, last_report = 0, last_poll = 0, next_update = 0;
    uint64_t last_live_ms = 0;
    for (;;) {
        const time_t now = time(NULL);
        const uint64_t ms = now_ms();
        if (now >= next_read || atomic_load(&opted_out)) {
            bool allowed = reporting_enabled() && atomic_load(&opt_in);
            bool reset = atomic_exchange(&opted_out, false);
            if (reset || reporting != allowed) {
                clear_diagnostics();
                if (!allowed) {
                    unlink(PENDING_REPORT);
                    live_until = 0;
                }
                last_report = 0;
            }
            reporting = allowed;
            next_read = now + 1;
        }
        if (reporting && (ms - last_observed >= 500 || (stop_reason && !stop_sent))) {
            observe_diagnostics(ms);
            last_observed = ms;
        }
        if (!sent_gpu && atomic_load(&gpu_known)) {
            describe_console();
            sent_gpu = true;
        }
        /* A new problem is reported at once, but a server that does not answer is not asked again and again. */
        const bool urgent = diag.dirty && ms - last_priority >= (report_failed || !server_ip ? 30000u : 2000u);
        const bool live = live_until > now && !stop_reason;
        const unsigned every = live && report_every > LIVE_REPORT_SECONDS ? LIVE_REPORT_SECONDS : report_every;
        if (urgent || !last_report || now - last_report >= (time_t)every) {
            last_report = now;
            if (reporting) {
                last_priority = ms;
                if (!server_ip && now - last_resolve >= 10) {
                    last_resolve = now;
                    resolve();
                }
                if (server_ip) {
                    report();
                    if (!replay_checked) {
                        retry_crash_report();
                        replay_checked = true;
                    }
                }
            }
        }
        if (!reporting) {
            /* reports are off: so is the update check (and it runs as soon as they are back on) */
            if (__atomic_exchange_n(&pokopia_update_state, POKOPIA_UPDATE_OFF, __ATOMIC_ACQ_REL) != POKOPIA_UPDATE_OFF)
                __atomic_add_fetch(&pokopia_update_seq, 1, __ATOMIC_RELEASE);
            next_update = 0;
        } else if (now >= next_update) {
            /* the update check: every 30 minutes, or 2 minutes after it could not reach the server */
            if (!server_ip && now - last_resolve >= 60) {
                last_resolve = now;
                resolve();
            }
            next_update = now + (server_ip && check_update() ? 1800 : 120);
        }
        if (reporting && server_ip && !stop_reason && (save_pending_yes || save_pending_no))
            save_requests_step();
        if (pokopia_telemetry_frames && !first_frame)
            first_frame = now;
        if (reporting && server_ip && shot_every && first_frame && !stop_reason &&
            (last_shot ? now - last_shot >= (time_t)shot_every : now - first_frame >= SHOT_FIRST_SECONDS)) {
            last_shot = now;
            send_screenshot();
        }
        if (reporting && server_ip && !live && now - last_poll >= POLL_SECONDS && now - last_report >= POLL_SECONDS) {
            last_poll = now;
            poll_live();
        }
        if (live && reporting && server_ip && first_frame) {
            const uint64_t period = live_fps ? 1000u / live_fps : 1000u * live_every;
            const uint64_t t = now_ms();
            if (t - last_live_ms >= period) {
                last_live_ms = t;
                send_live_frame();
            }
        }
        wait_ms(live ? 10 : 500);
    }
    return NULL;
}

void pokopia_telemetry_set_log(const char *path)
{
    snprintf(log_path, sizeof log_path, "%s", path ? path : "");
    started = time(NULL);
    /* No DNS or HTTP here: this is the thread that starts the game. */
    reporting = reporting_enabled();
    atomic_store(&opt_in, reporting != 0);
    if (!reporting) {
        unlink(PENDING_REPORT);
        atomic_store(&opted_out, true);
    }
    random_hex(session_id);
    load_install_id();
#if PORT_REPORT_AT_BOOT
    atomic_store(&ready_to_report, true);
    pthread_t thread;
    if (pthread_create(&thread, NULL, telemetry_main, NULL) == 0)
        pthread_detach(thread);
    else
        atomic_store(&ready_to_report, false);
#endif
}

enum { START_AFTER_FRAMES_SECONDS = 30 };

void pokopia_telemetry_frame(void)
{
    static time_t first_frame;
    static int thread_started;
    ++pokopia_telemetry_frames;
    if (atomic_load(&ready_to_report))
        return;
    if (thread_started)
        return;
    const time_t now = time(NULL);
    if (!first_frame)
        first_frame = now;
    if (now - first_frame < START_AFTER_FRAMES_SECONDS)
        return;
    thread_started = 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, telemetry_main, NULL) == 0)
        pthread_detach(thread);
}

void pokopia_telemetry_stopped(const char *reason)
{
    stop_reason = reason ? reason : "stopped";
}

void pokopia_telemetry_final(int closing, int signal_number)
{
    static unsigned char tail[FINAL_TAIL];
    static char json[FINAL_CAPACITY];
    if (!reporting || !atomic_load(&opt_in) || atomic_load(&opted_out) || !install_id[0] || !session_id[0])
        return;
    /* A fatal signal can interrupt the uploader itself. Use separate fixed
     * buffers and always take the actual end, irrespective of the routine cap. */
    size_t n = 0;
    const int fd = open(log_path, O_RDONLY);
    if (fd >= 0) {
        off_t end = lseek(fd, 0, SEEK_END);
        off_t start = (off_t)atomic_load(&allowed_from);
        if (closing && log_sent > start) start = log_sent;
        if (end - start > FINAL_TAIL) start = end - FINAL_TAIL;
        if (end > start) {
            ssize_t got = pread(fd, tail, (size_t)(end-start), start);
            if (got > 0) n = clean_lines(tail, (size_t)got, partial_line(fd, start));
        }
        close(fd);
    }
    char detail[96] = "";
    if (!closing) snprintf(detail, sizeof detail, "Fatal signal %d", signal_number);
    size_t length = build_report(json, sizeof json, closing ? "closed" : "crashed", detail, tail, n);
    if (!length) return;
    if (!closing)
        queue_crash_report(json, length);
    if (server_ip) {
        bool delivered = http_post("/api/v1/ingest", "application/json", json, length, 1500, NULL, 0);
        if (!closing && delivered)
            unlink(PENDING_REPORT);
    }
}
