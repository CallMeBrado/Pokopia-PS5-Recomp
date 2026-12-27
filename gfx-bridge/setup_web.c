/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "setup_web.h"
#include "nup_zstd.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define close_sock closesocket
#define make_dir(p) _mkdir(p)
#include <windows.h>
typedef HANDLE thread_t;
#define strncasecmp _strnicmp
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define close_sock close
#define make_dir(p) mkdir((p), 0777)
typedef pthread_t thread_t;
#endif

#if defined(__PROSPERO__)
int sceKernelUsleep(unsigned int microseconds);
#define nap_ms(ms) sceKernelUsleep((unsigned)(ms) * 1000u)
#elif defined(_WIN32)
#define nap_ms(ms) Sleep(ms)
#else
#define nap_ms(ms) usleep((unsigned)(ms) * 1000u)
#endif

static PokopiaSetupWebConfig config;
static PokopiaSetupWebState *state;
static sock_t listener = BAD_SOCK;
static volatile int running;
static volatile int connections; /* handled at once, each on its own thread */
enum { MAX_CONNECTIONS = 6, CHUNK = 4 << 20 };

#ifdef _WIN32
static CRITICAL_SECTION counters_lock;
#define lock() EnterCriticalSection(&counters_lock)
#define unlock() LeaveCriticalSection(&counters_lock)
#else
static pthread_mutex_t counters_lock = PTHREAD_MUTEX_INITIALIZER;
#define lock() pthread_mutex_lock(&counters_lock)
#define unlock() pthread_mutex_unlock(&counters_lock)
#endif

/* The upload the page is running (several files at once): reset when its id changes. */
static char batch_id[40];
static int active_uploads;

static void changed(void)
{
    ++state->seq;
}

static void say(const char *text)
{
    snprintf(state->message, sizeof state->message, "%s", text);
    changed();
}

/* --- the page ------------------------------------------------------------------------------------------------ */

static const char page[] =
#include "setup_page.inc"
    ;

/* --- HTTP ---------------------------------------------------------------------------------------------------- */

typedef struct {
    char method[8], path[512], query[1024], code[16];
    uint64_t length;
    bool has_length;
} Request;

static bool send_all(sock_t s, const void *data, size_t size)
{
    const char *p = data;
    while (size) {
        const int n = send(s, p, (int)(size > 65536 ? 65536 : size), 0);
        if (n <= 0)
            return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

static void reply(sock_t s, int status, const char *type, const char *body, size_t size)
{
    char head[256];
    const char *text = status == 200 ? "OK" : status == 403 ? "Forbidden" : status == 404 ? "Not Found" :
                       status == 400 ? "Bad Request" : "Server Error";
    const int n = snprintf(head, sizeof head,
                           "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n", status, text, type, size);
    send_all(s, head, (size_t)n);
    if (size)
        send_all(s, body, size);
}

static void reply_json(sock_t s, int status, const char *json)
{
    reply(s, status, "application/json", json, strlen(json));
}

/* Reads the request line and headers; leftover body bytes stay in buffer[*used...]. */
static bool read_head(sock_t s, Request *r, char *buffer, size_t room, size_t *body_at, size_t *used)
{
    size_t n = 0;
    *body_at = 0;
    while (n + 1 < room) {
        const int got = recv(s, buffer + n, (int)(room - 1 - n), 0);
        if (got <= 0)
            return false;
        n += (size_t)got;
        buffer[n] = '\0';
        char *end = strstr(buffer, "\r\n\r\n");
        if (end) {
            *body_at = (size_t)(end + 4 - buffer);
            break;
        }
    }
    if (!*body_at)
        return false;
    *used = n;
    memset(r, 0, sizeof *r);
    char target[1600] = "";
    if (sscanf(buffer, "%7s %1599s", r->method, target) != 2)
        return false;
    char *q = strchr(target, '?');
    if (q) {
        *q = '\0';
        snprintf(r->query, sizeof r->query, "%s", q + 1);
    }
    snprintf(r->path, sizeof r->path, "%s", target);
    for (char *line = strstr(buffer, "\r\n"); line && line < buffer + *body_at; line = strstr(line + 2, "\r\n")) {
        char *h = line + 2;
        if (!strncasecmp(h, "Content-Length:", 15)) {
            r->length = strtoull(h + 15, NULL, 10);
            r->has_length = true;
        } else if (!strncasecmp(h, "X-Code:", 7)) {
            const char *v = h + 7;
            while (*v == ' ')
                ++v;
            size_t k = 0;
            while (k + 1 < sizeof r->code && isdigit((unsigned char)v[k])) {
                r->code[k] = v[k];
                ++k;
            }
            r->code[k] = '\0';
        }
    }
    return true;
}

/* The value of key in the query string, URL-decoded. */
static bool query_value(const Request *r, const char *key, char *out, size_t room)
{
    const size_t klen = strlen(key);
    for (const char *p = r->query; *p;) {
        const char *amp = strchr(p, '&');
        const size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len > klen && !strncmp(p, key, klen) && p[klen] == '=') {
            size_t n = 0;
            for (size_t i = klen + 1; i < len && n + 1 < room; ++i) {
                if (p[i] == '%' && i + 2 < len && isxdigit((unsigned char)p[i + 1]) && isxdigit((unsigned char)p[i + 2])) {
                    char hex[3] = { p[i + 1], p[i + 2], 0 };
                    out[n++] = (char)strtol(hex, NULL, 16);
                    i += 2;
                } else {
                    out[n++] = p[i] == '+' ? ' ' : p[i];
                }
            }
            out[n] = '\0';
            return true;
        }
        if (!amp)
            break;
        p = amp + 1;
    }
    return false;
}

/* A safe path below the root: game files under exefs/ or romfs/, a save under G00/, S00/, B00/ or E00/; no "..",
 * no absolute or odd names. */
static bool safe_path(const char *kind, const char *path)
{
    if (!strcmp(kind, "dlc")) { /* one .nsp file name, nothing else */
        const size_t n = strlen(path);
        if (n < 5 || n > 200 || strcmp(path + n - 4, ".nsp") || path[0] == '.')
            return false;
        for (const char *p = path; *p; ++p)
            if (*p == '/' || *p == '\\' || *p == ':' || (unsigned char)*p < 32)
                return false;
        return true;
    }
    const bool game = !strcmp(kind, "game");
    if (!game && strcmp(kind, "save"))
        return false;
    if (game ? strncmp(path, "exefs/", 6) && strncmp(path, "romfs/", 6)
             : strncmp(path, "G00/", 4) && strncmp(path, "S00/", 4) && strncmp(path, "B00/", 4) &&
                   strncmp(path, "E00/", 4))
        return false;
    if (strlen(path) > 400)
        return false;
    const char *segment = path;
    for (const char *p = path;; ++p) {
        if (*p == '/' || !*p) {
            const size_t len = (size_t)(p - segment);
            if (!len || (len == 1 && segment[0] == '.') || (len == 2 && segment[0] == '.' && segment[1] == '.'))
                return false;
            if (!*p)
                break;
            segment = p + 1;
        } else if (*p == '\\' || *p == ':' || (unsigned char)*p < 32) {
            return false;
        }
    }
    return true;
}

/* 1.4.0: game files are received into <game_root>.new and swapped in when the whole upload has arrived, so files
 * left from other game files (another version) never mix in, and the old ones keep working until then. */
static void game_stage(char *out, size_t room)
{
    snprintf(out, room, "%s.new", config.game_root);
}

static void full_path(char *out, size_t room, const char *kind, const char *path)
{
    char stage[560];
    game_stage(stage, sizeof stage);
    snprintf(out, room, "%s/%s", !strcmp(kind, "game") ? stage : !strcmp(kind, "dlc") ? config.dlc_root
                                                                                    : config.save_stage, path);
}

static void make_parents(const char *file)
{
    char dir[600];
    snprintf(dir, sizeof dir, "%s", file);
    for (char *p = dir + 1; *p; ++p)
        if (*p == '/') {
            *p = '\0';
            make_dir(dir);
            *p = '/';
        }
}

#ifndef _WIN32
#include <dirent.h>
#ifndef DT_DIR
#define DT_DIR 4 /* FreeBSD's value; the PS5 SDK hides it */
#endif
/* Deletes a folder and everything in it (best effort). */
static void remove_tree(const char *path)
{
    DIR *dir = opendir(path);
    if (dir) {
        struct dirent *entry;
        char child[700];
        while ((entry = readdir(dir)) != NULL) {
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            snprintf(child, sizeof child, "%s/%s", path, entry->d_name);
            /* the entry's type, not lstat (whose struct layout the PS5 SDK gets wrong); a folder that will not go
             * as a file is emptied and removed */
            if (entry->d_type == DT_DIR || remove(child) != 0)
                remove_tree(child);
        }
        closedir(dir);
    }
    rmdir(path);
}
#else
static void remove_tree(const char *path)
{
    (void)path; /* desktop test builds leave the old folder */
}
#endif

/* The whole upload arrived: the staged files become the game files (the old ones are deleted). */
static bool swap_in_game_stage(void)
{
    char stage[560], old[560], marker[600];
    game_stage(stage, sizeof stage);
    snprintf(old, sizeof old, "%s.old", config.game_root);
    snprintf(marker, sizeof marker, "%s/.batch", stage);
    remove(marker);
    remove_tree(old);
    struct stat info;
    const bool had = stat(config.game_root, &info) == 0;
    if (had && rename(config.game_root, old) != 0)
        return false;
    if (rename(stage, config.game_root) != 0) {
        if (had)
            rename(old, config.game_root);
        return false;
    }
    snprintf(marker, sizeof marker, "%s/.complete", config.game_root);
    FILE *f = fopen(marker, "w");
    if (f)
        fclose(f);
    remove_tree(old);
    return true;
}

static uint64_t file_size(const char *path, bool *exists)
{
    struct stat info;
    *exists = stat(path, &info) == 0;
    return *exists ? (uint64_t)info.st_size : 0;
}

/* Reads and drops the body of a request answered early (up to 1 MB), so closing the connection does not reset
 * it before the browser reads the answer. */
static void drain(sock_t s, const Request *r, size_t body_at, size_t used)
{
    if (!r->has_length)
        return;
    uint64_t left = r->length > used - body_at ? r->length - (used - body_at) : 0;
    if (left > (1u << 20))
        return;
    char sink[4096];
    while (left) {
        const int got = recv(s, sink, (int)(left < sizeof sink ? left : sizeof sink), 0);
        if (got <= 0)
            break;
        left -= (uint64_t)got;
    }
}

/* A request of the page's upload batch bid: a new batch resets the counters (and, for game files, the marker that
 * says the setup folder is complete). Call with the lock held. */
static void batch_note_locked(const Request *r, const char *kind)
{
    char bid[40] = "", number[32] = "";
    if (!query_value(r, "bid", bid, sizeof bid) || !strcmp(bid, batch_id))
        return;
    snprintf(batch_id, sizeof batch_id, "%s", bid);
    state->batch_done = 0;
    state->files_done = 0;
    state->batch_size = query_value(r, "batch", number, sizeof number) ? strtoull(number, NULL, 10) : 0;
    state->files_total = query_value(r, "count", number, sizeof number) ? (unsigned)strtoul(number, NULL, 10) : 0;
    if (!strcmp(kind, "game")) {
        /* A different upload than the one staged (another dump: its file count and size differ) starts from an
         * empty stage; the same one, sent again after a cut, keeps what already arrived. */
        char stage[560], marker[600], want[64], had[64] = "";
        game_stage(stage, sizeof stage);
        snprintf(marker, sizeof marker, "%s/.batch", stage);
        snprintf(want, sizeof want, "%u %" PRIu64, state->files_total, state->batch_size);
        FILE *f = fopen(marker, "r");
        if (f) {
            if (!fgets(had, sizeof had, f))
                had[0] = '\0';
            fclose(f);
        }
        if (strcmp(had, want) != 0) {
            remove_tree(stage);
            make_dir(stage);
            f = fopen(marker, "w");
            if (f) {
                fputs(want, f);
                fclose(f);
            }
        }
    }
}

static void handle_status(sock_t s)
{
    bool exefs = false, romfs = false, ok = false;
    char why[200] = "";
    if (config.check_game)
        config.check_game(config.opaque, &exefs, &romfs, &ok, why, sizeof why);
    char escaped[400];
    size_t n = 0;
    for (const char *p = why; *p && n + 3 < sizeof escaped; ++p) {
        if (*p == '"' || *p == '\\')
            escaped[n++] = '\\';
        escaped[n++] = (unsigned char)*p < 32 ? ' ' : *p;
    }
    escaped[n] = '\0';
    char json[640];
    snprintf(json, sizeof json, "{\"exefs\":%s,\"romfs\":%s,\"ok\":%s,\"why\":\"%s\"}", exefs ? "true" : "false",
             romfs ? "true" : "false", ok ? "true" : "false", escaped);
    reply_json(s, 200, json);
}

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
static int open_out(const char *path) { return _open(path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0666); }
static bool close_out(int fd) { return _close(fd) == 0; }
static long write_some(int fd, const char *p, size_t n) { return _write(fd, p, (unsigned)(n > (1u << 30) ? (1u << 30) : n)); }
#else
#include <fcntl.h>
static int open_out(const char *path) { return open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666); }
static bool close_out(int fd) { return close(fd) == 0; }
static long write_some(int fd, const char *p, size_t n) { return (long)write(fd, p, n); }
#endif

static bool write_all(int fd, const char *p, size_t n)
{
    while (n) {
        const long wrote = write_some(fd, p, n);
        if (wrote <= 0)
            return false;
        p += wrote;
        n -= (size_t)wrote;
    }
    return true;
}

/* --- where an upload is written ------------------------------------------------------------------------------
 * The PS5 lets a game's own process write only a little over a gigabyte at full speed; after that it drops to a
 * few MB/s (12-06: 112 MB/s, then 2 MB/s from the game; 63 MB/s throughout over FTP to the same folder). So when
 * the console runs an FTP server (etaHEN and the usual homebrew ones), each upload is handed to it over the
 * console's loopback and the FTP server writes it. Without one, the file is written here. */
static unsigned short ftp_port; /* 0: no FTP server on this console */
static bool ftp_ours;           /* the setup screen started that FTP server, and stops it when it closes */

/* drakmor's ftpsrv 1.16-ng-stable (GPL-3.0; third_party/ftpsrv), sent to the ELF loader when no FTP server runs */
static const unsigned char ftpsrv_elf[] = {
#include "../third_party/ftpsrv/ftpsrv_elf.inc"
};

typedef struct {
    int fd;               /* writing here */
    sock_t ctrl, data;    /* or through the FTP server */
} Sink;

static sock_t connect_local(unsigned short port)
{
    sock_t c = socket(AF_INET, SOCK_STREAM, 0);
    if (c == BAD_SOCK)
        return BAD_SOCK;
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(port) };
    inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
#ifdef _WIN32
    const DWORD wait = 30000;
#else
    const struct timeval wait = { .tv_sec = 30 };
#endif
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&wait, sizeof wait);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, (const char *)&wait, sizeof wait);
    if (connect(c, (struct sockaddr *)&to, sizeof to)) {
        close_sock(c);
        return BAD_SOCK;
    }
    return c;
}

/* One FTP reply (the last line of a multi-line one): its code, 0 when the connection failed. */
static int ftp_reply(sock_t c, char *text, size_t room)
{
    char line[512];
    for (;;) {
        size_t n = 0;
        for (;;) {
            char ch;
            if (recv(c, &ch, 1, 0) != 1)
                return 0;
            if (ch == '\n')
                break;
            if (ch != '\r' && n + 1 < sizeof line)
                line[n++] = ch;
        }
        line[n] = '\0';
        if (n >= 4 && isdigit((unsigned char)line[0]) && isdigit((unsigned char)line[1]) &&
            isdigit((unsigned char)line[2]) && line[3] == ' ') {
            if (text)
                snprintf(text, room, "%s", line);
            return atoi(line);
        }
    }
}

static int ftp_command(sock_t c, const char *command, char *text, size_t room)
{
    char line[600];
    const int n = snprintf(line, sizeof line, "%s\r\n", command);
    if (n <= 0 || !send_all(c, line, (size_t)n))
        return 0;
    return ftp_reply(c, text, room);
}

/* Signed in to the FTP server at port, binary mode; BAD_SOCK when it does not answer that way. */
static sock_t ftp_login(unsigned short port)
{
    sock_t c = connect_local(port);
    if (c == BAD_SOCK)
        return BAD_SOCK;
    int code = ftp_reply(c, NULL, 0);
    if (code == 220) {
        code = ftp_command(c, "USER anonymous", NULL, 0);
        if (code == 331)
            code = ftp_command(c, "PASS pokopia", NULL, 0);
    }
    if ((code == 230 || code == 202) && ftp_command(c, "TYPE I", NULL, 0) == 200)
        return c;
    close_sock(c);
    return BAD_SOCK;
}

static bool sink_open(Sink *k, const char *path)
{
    *k = (Sink){ .fd = -1, .ctrl = BAD_SOCK, .data = BAD_SOCK };
    if (ftp_port) {
        k->ctrl = ftp_login(ftp_port);
        char text[512];
        unsigned h[6];
        const char *at;
        if (k->ctrl != BAD_SOCK && ftp_command(k->ctrl, "PASV", text, sizeof text) == 227 && (at = strchr(text, '(')) &&
            sscanf(at, "(%u,%u,%u,%u,%u,%u)", &h[0], &h[1], &h[2], &h[3], &h[4], &h[5]) == 6) {
            k->data = connect_local((unsigned short)(h[4] << 8 | h[5]));
            char command[620];
            snprintf(command, sizeof command, "STOR %s", path);
            if (k->data != BAD_SOCK) {
                const int code = ftp_command(k->ctrl, command, NULL, 0);
                if (code == 150 || code == 125)
                    return true;
            }
        }
        if (k->data != BAD_SOCK)
            close_sock(k->data);
        if (k->ctrl != BAD_SOCK)
            close_sock(k->ctrl);
        *k = (Sink){ .fd = -1, .ctrl = BAD_SOCK, .data = BAD_SOCK };
        /* the FTP server did not take it: write it here instead */
    }
    k->fd = open_out(path);
    return k->fd >= 0;
}

static bool sink_write(Sink *k, const char *p, size_t n)
{
    return k->fd >= 0 ? write_all(k->fd, p, n) : send_all(k->data, p, n);
}

static bool sink_close(Sink *k)
{
    if (k->fd >= 0)
        return close_out(k->fd);
    close_sock(k->data);
    const int code = ftp_reply(k->ctrl, NULL, 0); /* 226: the server wrote all of it */
    ftp_command(k->ctrl, "QUIT", NULL, 0);
    close_sock(k->ctrl);
    return code == 226 || code == 250;
}

/* Where an upload's bytes go: straight into the file, or (codec=zstd, a compressed .nup file) through the decoder. */
typedef struct {
    Sink *out;
    NupZstd *zstd;
    uint64_t written;
} UploadOut;

static bool upload_write_raw(void *opaque, const char *data, size_t size)
{
    UploadOut *u = opaque;
    u->written += size;
    return sink_write(u->out, data, size);
}

static bool upload_write(UploadOut *u, const char *data, size_t size)
{
    return u->zstd ? nup_zstd_feed(u->zstd, data, size, upload_write_raw, u) : upload_write_raw(u, data, size);
}

static void handle_upload(sock_t s, const Request *r, char *buffer, size_t body_at, size_t used)
{
    char kind[8] = "", path[480] = "", codec[8] = "", size_text[32] = "";
    if (!query_value(r, "kind", kind, sizeof kind) || !query_value(r, "path", path, sizeof path) ||
        !safe_path(kind, path) || !r->has_length) {
        drain(s, r, body_at, used);
        reply_json(s, 400, "{\"error\":\"bad path\"}");
        return;
    }
    /* codec=zstd: the body is one zstd frame that decompresses to size= bytes */
    const bool zstd = query_value(r, "codec", codec, sizeof codec) && !strcmp(codec, "zstd");
    const uint64_t expected = query_value(r, "size", size_text, sizeof size_text) ? strtoull(size_text, NULL, 10) : 0;
    char target[600], part[620];
    full_path(target, sizeof target, kind, path);
    snprintf(part, sizeof part, "%s.part", target);
    lock();
    batch_note_locked(r, kind);
    unlock();
    make_parents(target);
    /* through the FTP server, or plain open/write (stdio without its buffer wrote tiny pieces on the PS5) */
    Sink out;
    const bool opened = sink_open(&out, part);
    char *chunk = opened ? malloc(CHUNK) : NULL;
    UploadOut put = {&out, zstd && opened ? nup_zstd_open() : NULL, 0};
    if (!opened || !chunk || (zstd && !put.zstd)) {
        free(chunk);
        nup_zstd_close(put.zstd);
        if (opened)
            sink_close(&out);
        drain(s, r, body_at, used);
        reply_json(s, 500, "{\"error\":\"cannot write on the PS5\"}");
        say("Could not write a file. Is the PS5's storage full?");
        return;
    }
    lock();
    ++active_uploads;
    state->uploading = 1;
    snprintf(state->current, sizeof state->current, "%s", path);
    state->file_size = r->length;
    state->file_done = 0;
    changed();
    unlock();
    uint64_t left = r->length;
    bool ok = true;
    const size_t early = used - body_at;
    if (early) {
        const size_t take = early < left ? early : (size_t)left;
        ok = upload_write(&put, buffer + body_at, take);
        left -= take;
        lock();
        state->batch_done += take;
        unlock();
    }
    unsigned ticks = 0;
    while (ok && left) {
        /* fill the chunk before writing it: fewer, larger writes */
        size_t have = 0;
        while (have < CHUNK && left) {
            const size_t want = CHUNK - have < left ? CHUNK - have : (size_t)left;
            const int got = recv(s, chunk + have, (int)(want > (1u << 30) ? (1u << 30) : want), 0);
            if (got <= 0) {
                ok = false;
                break;
            }
            have += (size_t)got;
            left -= (uint64_t)got;
            lock();
            state->batch_done += (uint64_t)got;
            if (++ticks % 64 == 0)
                changed();
            unlock();
        }
        if (have && !upload_write(&put, chunk, have))
            ok = false;
    }
    free(chunk);
    if (zstd) {
        /* the whole frame, and exactly the size the .nup gives */
        ok = ok && nup_zstd_finished(put.zstd) && put.written == expected;
        nup_zstd_close(put.zstd);
    }
    ok = sink_close(&out) && ok;
    if (ok) {
        remove(target);
        ok = rename(part, target) == 0;
    }
    if (!ok)
        remove(part);
    lock();
    if (ok)
        ++state->files_done;
    state->uploading = --active_uploads > 0;
    changed();
    unlock();
    if (ok) {
        reply_json(s, 200, "{\"ok\":true}");
    } else {
        say("An upload stopped before the end. Send the same files again to finish.");
        reply_json(s, 500, "{\"error\":\"the upload stopped before the end\"}");
    }
}

static void handle(sock_t s)
{
    char buffer[16384];
    Request r;
    size_t body_at = 0, used = 0;
    if (!read_head(s, &r, buffer, sizeof buffer, &body_at, &used))
        return;
    if (!strcmp(r.method, "GET") && (!strcmp(r.path, "/") || !strcmp(r.path, "/index.html"))) {
        reply(s, 200, "text/html; charset=utf-8", page, sizeof page - 1);
        return;
    }
    if (strncmp(r.path, "/api/", 5)) {
        reply(s, 404, "text/plain", "not found", 9);
        return;
    }
    if (!state->connected) {
        state->connected = 1;
        say("A computer is connected.");
    }
    if (!strcmp(r.path, "/api/status")) {
        handle_status(s);
    } else if (!strcmp(r.path, "/api/have")) {
        char kind[8] = "", path[480] = "", size[32] = "";
        bool exists = false;
        uint64_t have = 0;
        if (query_value(&r, "kind", kind, sizeof kind) && query_value(&r, "path", path, sizeof path) &&
            query_value(&r, "size", size, sizeof size) && safe_path(kind, path)) {
            /* first, so a stage left by other game files is cleared before anything in it counts */
            lock();
            batch_note_locked(&r, kind);
            unlock();
            char target[600];
            full_path(target, sizeof target, kind, path);
            have = file_size(target, &exists);
        }
        const bool same = exists && have == strtoull(size, NULL, 10);
        if (same) {
            lock();
            batch_note_locked(&r, kind);
            state->batch_done += have;
            ++state->files_done;
            changed();
            unlock();
        }
        reply_json(s, 200, same ? "{\"have\":true}" : "{\"have\":false}");
    } else if (!strcmp(r.path, "/api/upload") && !strcmp(r.method, "PUT")) {
        handle_upload(s, &r, buffer, body_at, used);
    } else if (!strcmp(r.path, "/api/game/done") && !strcmp(r.method, "POST")) {
        /* every file of the upload arrived: they replace the game files the setup folder had */
        say(swap_in_game_stage() ? "The game files arrived." : "The game files arrived, but could not be put in place.");
        handle_status(s);
    } else if (!strcmp(r.path, "/api/dlc/install") && !strcmp(r.method, "POST")) {
        char message[200] = "DLC cannot be installed here.";
        const int installed = config.install_dlc ? config.install_dlc(config.opaque, message, sizeof message) : 0;
        char json[320];
        snprintf(json, sizeof json, "{\"ok\":%s,\"message\":\"%s\"}", installed > 0 ? "true" : "false", message);
        say(message);
        reply_json(s, 200, json);
    } else if (!strcmp(r.path, "/api/save/apply") && !strcmp(r.method, "POST")) {
        const char *problem = config.apply_save ? config.apply_save(config.opaque) : "Saves cannot be imported here.";
        char json[300];
        snprintf(json, sizeof json, "{\"ok\":%s,\"message\":\"%s\"}", problem ? "false" : "true",
                 problem ? problem : "Save imported. Your old save was backed up first.");
        say(problem ? problem : "Save imported. Your old save was backed up first.");
        reply_json(s, 200, json);
    } else {
        reply(s, 404, "text/plain", "not found", 9);
    }
}

/* --- the server ---------------------------------------------------------------------------------------------- */

/* The PS5's own address on the network: the source address a UDP socket toward a public address would use. */
static void own_address(char *out, size_t room, unsigned port)
{
    out[0] = '\0';
    sock_t u = socket(AF_INET, SOCK_DGRAM, 0);
    if (u == BAD_SOCK)
        return;
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(53) };
    inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
    struct sockaddr_in me;
    socklen_t len = sizeof me;
    if (!connect(u, (struct sockaddr *)&to, sizeof to) && !getsockname(u, (struct sockaddr *)&me, &len) &&
        me.sin_addr.s_addr) {
        char ip[32];
        inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
        snprintf(out, room, "http://%s:%u", ip, port);
    }
    close_sock(u);
}

#ifdef _WIN32
static DWORD WINAPI serve_one(LPVOID arg)
#else
static void *serve_one(void *arg)
#endif
{
    const sock_t s = (sock_t)(uintptr_t)arg;
    handle(s);
    close_sock(s);
    lock();
    --connections;
    unlock();
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI serve(LPVOID unused)
#else
static void *serve(void *unused)
#endif
{
    (void)unused;
    while (running) {
        struct sockaddr_in from;
        socklen_t len = sizeof from;
        sock_t s = accept(listener, (struct sockaddr *)&from, &len);
        if (s == BAD_SOCK) {
            nap_ms(50);
            continue;
        }
        /* a connection silent for 30 seconds is dropped: a browser that went away must not hold a thread forever */
#ifdef _WIN32
        const DWORD wait = 30000;
#else
        const struct timeval wait = { .tv_sec = 30 };
#endif
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&wait, sizeof wait);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&wait, sizeof wait);
        lock();
        const bool room = connections < MAX_CONNECTIONS;
        if (room)
            ++connections;
        unlock();
        bool started = false;
        if (room) {
#ifdef _WIN32
            HANDLE thread = CreateThread(NULL, 0, serve_one, (LPVOID)(uintptr_t)s, 0, NULL);
            if (thread) {
                CloseHandle(thread);
                started = true;
            }
#else
            pthread_t thread;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setstacksize(&attr, 256 * 1024);
            if (!pthread_create(&thread, &attr, serve_one, (void *)(uintptr_t)s)) {
                pthread_detach(thread);
                started = true;
            }
            pthread_attr_destroy(&attr);
#endif
            if (!started) {
                lock();
                --connections;
                unlock();
            }
        }
        if (!started) { /* too many at once: answer this one here */
            handle(s);
            close_sock(s);
        }
    }
    return 0;
}

bool pokopia_setup_web_start(const PokopiaSetupWebConfig *c, PokopiaSetupWebState *s)
{
    config = *c;
    state = s;
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    InitializeCriticalSection(&counters_lock);
#endif
    state->code[0] = '\0'; /* no code: the page is open to the home network while the setup screen is up */
    static const unsigned short ftp_ports[] = { 2121, 1337, 21 };
    ftp_port = 0;
    for (size_t i = 0; i < sizeof ftp_ports / sizeof ftp_ports[0] && !ftp_port; ++i) {
        const sock_t c = ftp_login(ftp_ports[i]);
        if (c != BAD_SOCK) {
            ftp_command(c, "QUIT", NULL, 0);
            close_sock(c);
            ftp_port = ftp_ports[i];
        }
    }
    /* none running: start the bundled one through the ELF loader (etaHEN's or elfldr, port 9021), give it 5 s */
    ftp_ours = false;
    if (!ftp_port) {
        const sock_t loader = connect_local(9021);
        if (loader != BAD_SOCK) {
            const bool sent = send_all(loader, (const char *)ftpsrv_elf, sizeof ftpsrv_elf);
            close_sock(loader);
            for (int i = 0; sent && i < 20 && !ftp_port; ++i) {
#ifdef _WIN32
                Sleep(250);
#else
                nanosleep(&(struct timespec){ .tv_nsec = 250000000 }, NULL);
#endif
                const sock_t c = ftp_login(2121);
                if (c != BAD_SOCK) {
                    ftp_command(c, "QUIT", NULL, 0);
                    close_sock(c);
                    ftp_port = 2121;
                    ftp_ours = true;
                }
            }
        }
    }
    state->ftp_port = ftp_port;
    state->ftp_started = ftp_ours;
    make_dir(config.game_root);
    make_dir(config.save_stage);
    if (config.dlc_root)
        make_dir(config.dlc_root);
    for (unsigned port = 8080; port < 8090; ++port) {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        if (listener == BAD_SOCK)
            return false;
        int one = 1;
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
        /* no SO_RCVBUF: a 4 MB receive buffer stalled every upload on the PS5 (12-06) */
        struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons((unsigned short)port) };
        if (!bind(listener, (struct sockaddr *)&at, sizeof at) && !listen(listener, 16)) {
            own_address(state->address, sizeof state->address, port);
            running = 1;
            thread_t thread;
#ifdef _WIN32
            thread = CreateThread(NULL, 0, serve, NULL, 0, NULL);
            if (!thread)
                return false;
            CloseHandle(thread);
#else
            if (pthread_create(&thread, NULL, serve, NULL))
                return false;
            pthread_detach(thread);
#endif
            changed();
            return true;
        }
        close_sock(listener);
        listener = BAD_SOCK;
    }
    return false;
}

/* "Restart game": a game cannot open itself again once closed, so a small payload (ps5/relaunch) does it. The title
 * id goes in /data/pokopia/relaunch.req, the payload to the ELF loader; it closes this game and opens it again. */
static const unsigned char relaunch_elf[] = {
#include "../ps5/relaunch/relaunch_elf.inc"
};

bool pokopia_setup_relaunch(void)
{
    char json[4096], title[16] = "";
    FILE *in = fopen("/app0/sce_sys/param.json", "rb");
    if (!in)
        return false;
    const size_t n = fread(json, 1, sizeof json - 1, in);
    fclose(in);
    json[n] = '\0';
    const char *at = strstr(json, "\"titleId\"");
    if (!at || !(at = strchr(at + 9, ':')) || !(at = strchr(at, '"')) || sscanf(at + 1, "%9[A-Z0-9]", title) != 1 ||
        strlen(title) != 9)
        return false;
    FILE *out = fopen("/data/pokopia/relaunch.req", "wb");
    if (!out)
        return false;
    const bool written = fprintf(out, "%s\n", title) > 0;
    if (fclose(out) != 0 || !written)
        return false;
    const sock_t loader = connect_local(9021);
    if (loader == BAD_SOCK) {
        remove("/data/pokopia/relaunch.req");
        return false;
    }
    const bool sent = send_all(loader, (const char *)relaunch_elf, sizeof relaunch_elf);
    close_sock(loader);
    if (!sent)
        remove("/data/pokopia/relaunch.req");
    return sent;
}

void pokopia_setup_web_stop(void)
{
    running = 0;
    if (listener != BAD_SOCK) {
        close_sock(listener);
        listener = BAD_SOCK;
    }
    if (ftp_ours) { /* leave the console as it was: stop the FTP server the setup screen started */
        const sock_t c = ftp_login(ftp_port);
        if (c != BAD_SOCK) {
            ftp_command(c, "KILL", NULL, 0);
            close_sock(c);
        }
        ftp_ours = false;
    }
}
