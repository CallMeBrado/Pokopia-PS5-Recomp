/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: the Modtopia host (mods.h). The MIT core in third_party/modtopia finds, unpacks and checks the mods, keeps their
 * settings and runs their hooks and events; this file is what it asks of the game (modtopia/docs/HOST.md: the MtBackend):
 * guest memory and registers, calls into the game, the controller, notices and the log. */
#include "mods.h"

#include "https.h"
#include "mods_draw.h"
#include "romfs.h"
#include "setup_web.h" /* pokopia_setup_relaunch */
#include "telemetry.h" /* pokopia_notice_text */
#ifdef __PROSPERO__
#include "save_profile.h" /* pokopia_save_root */
#endif

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <pthread.h>

#ifdef __PROSPERO__
#include <nxrecomp/ctx.h>

#include "modtopia/modtopia_host.h"
#ifdef POKOPIA_GAME_MODULE
#include "../ps5/game-api/pokopia_game_api.h"
#endif

#define MODS_LOG "/data/pokopia/mods-log.txt"
#define MODS_CONFIG "/data/pokopia/mods-config"
#define MODS_MAPPINGS "/app0/modtopia" /* 3.0.0.toml, shipped with the title (third_party/modtopia/mappings) */
#define GUEST_LIMIT (UINT64_C(1) << 39)

volatile bool pokopia_mods_active;
static MtLoader *loader;
static FILE *mods_log;
static unsigned running_count;
static bool data_mods; /* game files come from mods */
static unsigned char *start_on; /* each mod's switch at this start (the Mods page: "on next start") */
static unsigned char *allowed;  /* each mod whose new code the player allowed in this run */
static bool code_allowed;       /* the player allowed new code in this run: it runs after a restart */

/* The stops game 3.0.0's main is built with (ps5/build/mod-sites.py): address, what it serves (observe 1 < take over 2 <
 * replace 3) and whether it is the mods' alone. Every mapped function has one, so the game reaches them all the time: the
 * runtime asks pokopia_mods_point first, three bit lookups (stop, the mods' alone, a running mod's), and the port's own
 * hook checks are skipped at the mods' stops. */
static const struct {
    uint64_t address;
    int serves, own;
} built_points[] = {
#include "mod_hooks300.inc"
};
enum { POINT_COUNT = sizeof built_points / sizeof built_points[0] };
static uint64_t point_low, point_high;
static uint8_t *stop_bits, *own_bits, *active_bits; /* a bit an instruction from point_low */

static bool bit_at(const uint8_t *bits, uint64_t address)
{
    const uint64_t i = (address - point_low) >> 2;
    return bits[i >> 3] >> (i & 7) & 1;
}

static void set_bit(uint8_t *bits, uint64_t address)
{
    const uint64_t i = (address - point_low) >> 2;
    bits[i >> 3] |= (uint8_t)(1u << (i & 7));
}

static void index_points(void)
{
    if (stop_bits || !POINT_COUNT)
        return;
    point_low = built_points[0].address;
    point_high = built_points[POINT_COUNT - 1].address;
    const size_t bytes = (size_t)((point_high - point_low) >> 2) / 8 + 1;
    uint8_t *stops = calloc(bytes, 1), *own = calloc(bytes, 1), *active = calloc(bytes, 1);
    if (!stops || !own || !active) {
        free(stops);
        free(own);
        free(active);
        return;
    }
    for (size_t i = 0; i < POINT_COUNT; ++i) {
        set_bit(stops, built_points[i].address);
        if (built_points[i].own)
            set_bit(own, built_points[i].address);
    }
    own_bits = own;
    active_bits = active;
    __atomic_store_n(&stop_bits, stops, __ATOMIC_RELEASE);
}

int pokopia_mods_point(uint64_t address)
{
    const uint8_t *stops = __atomic_load_n(&stop_bits, __ATOMIC_ACQUIRE);
    if (!stops || address < point_low || address > point_high || !bit_at(stops, address))
        return 0;
    return bit_at(own_bits, address) ? POKOPIA_MODS_POINT_OWN : POKOPIA_MODS_POINT_SHARED;
}

/* A stop: the registers as the game has them, and where. */
typedef struct {
    Ctx *context;
    uint64_t pc;
} Stop;

static _Thread_local Ctx *thread_context; /* the game thread in the runtime now (pokopia_mods_note_thread) */
static _Thread_local uint64_t skip_site;   /* call_original: this stop once */

void pokopia_mods_trace(const char *format, ...);
static void log_line(const char *format, ...)
{
    if (!mods_log)
        return;
    va_list args;
    va_start(args, format);
    vfprintf(mods_log, format, args);
    va_end(args);
    fputc('\n', mods_log);
    fflush(mods_log);
}

/* For mod_elf.c: a step of loading a library, to the mods log. */
void pokopia_mods_trace(const char *format, ...)
{
    if (!mods_log)
        return;
    va_list args;
    va_start(args, format);
    vfprintf(mods_log, format, args);
    va_end(args);
    fputc('\n', mods_log);
    fflush(mods_log);
}

/* --- the backend --------------------------------------------------------------------------------------------------- */

static void be_log(void *user, int level, const char *line)
{
    (void)user;
    static const char *const levels[] = {"debug", "info", "warn", "error"};
    log_line("%s %s", levels[level >= 0 && level < 4 ? level : 1], line);
}

static bool guest_range(uint64_t address, size_t n)
{
    return address >= 0x10000 && n <= GUEST_LIMIT && address <= GUEST_LIMIT - n;
}

static int be_mem_read(void *user, uint64_t address, void *out, size_t n)
{
    (void)user;
    if (!guest_range(address, n))
        return MT_ERR_FAULT;
    memcpy(out, (const void *)(uintptr_t)address, n);
    return MT_OK;
}

static int be_mem_write(void *user, uint64_t address, const void *in, size_t n)
{
    (void)user;
    if (!guest_range(address, n))
        return MT_ERR_FAULT;
    memcpy((void *)(uintptr_t)address, in, n);
    return MT_OK;
}

static uint64_t be_module_base(void *user, const char *module)
{
    (void)user;
#ifdef POKOPIA_GAME_MODULE
    if (pokopia_game)
        for (size_t i = 0; i < pokopia_game->module_count; ++i)
            if (!strcmp(pokopia_game->modules[i].name, module))
                return pokopia_game->modules[i].base;
#endif
    return !strcmp(module, "main") ? UINT64_C(0x7100000000) : 0;
}

static int be_reg_get(void *user, void *host_ctx, int reg, uint64_t *out)
{
    (void)user;
    const Stop *stop = host_ctx;
    if (!stop)
        return MT_ERR_STATE;
    Ctx *c = stop->context;
    if (reg >= 0 && reg <= 31)
        *out = c->x[reg];
    else if (reg == MT_REG_PC)
        *out = stop->pc;
    else if (reg == MT_REG_NZCV)
        *out = get_nzcv(c);
    else if (reg == MT_REG_FPCR)
        *out = c->fpcr;
    else if (reg == MT_REG_FPSR)
        *out = c->fpsr;
    else
        return MT_ERR_UNKNOWN;
    return MT_OK;
}

static int be_reg_set(void *user, void *host_ctx, int reg, uint64_t value)
{
    (void)user;
    const Stop *stop = host_ctx;
    if (!stop)
        return MT_ERR_STATE;
    Ctx *c = stop->context;
    if (reg >= 0 && reg <= 31)
        c->x[reg] = value;
    else if (reg == MT_REG_NZCV)
        set_nzcv(c, (int)(value >> 28) & 15);
    else if (reg == MT_REG_FPCR)
        c->fpcr = value;
    else if (reg == MT_REG_FPSR)
        c->fpsr = value;
    else
        return MT_ERR_UNKNOWN;
    return MT_OK;
}

static int be_vreg_get(void *user, void *host_ctx, int vreg, void *out16)
{
    (void)user;
    const Stop *stop = host_ctx;
    if (!stop || vreg < 0 || vreg > 31)
        return MT_ERR_UNKNOWN;
    memcpy(out16, &stop->context->v[vreg], 16);
    return MT_OK;
}

static int be_vreg_set(void *user, void *host_ctx, int vreg, const void *in16)
{
    (void)user;
    const Stop *stop = host_ctx;
    if (!stop || vreg < 0 || vreg > 31)
        return MT_ERR_UNKNOWN;
    memcpy(&stop->context->v[vreg], in16, 16);
    return MT_OK;
}

/* A game function on this thread: x0..x7 and v0..v7 in and out, on the thread's own register file (the runtime knows a
 * guest thread by it), which is put back as it was afterwards. */
static int be_call_guest(void *user, void *host_ctx, uint64_t address, MtCall *regs)
{
    (void)user;
    const Stop *stop = host_ctx;
    Ctx *c = stop ? stop->context : thread_context;
    if (!c)
        return MT_ERR_STATE;
    Ctx *saved = malloc(sizeof *saved); /* a whole register file: off the host stack, which lifted code also uses */
    if (!saved)
        return MT_ERR;
    memcpy(saved, c, sizeof *saved);
    for (int i = 0; i < 8; ++i) {
        c->x[i] = regs->x[i];
        memcpy(&c->v[i], regs->v[i], 16);
    }
    call_indirect(c, address);
    for (int i = 0; i < 8; ++i) {
        regs->x[i] = c->x[i];
        memcpy(regs->v[i], &c->v[i], 16);
    }
    memcpy(c, saved, sizeof *saved);
    free(saved);
    return MT_OK;
}

static int be_call_original(void *user, void *host_ctx, uint64_t site)
{
    (void)user;
    const Stop *stop = host_ctx;
    if (!stop)
        return MT_ERR_STATE;
    skip_site = site;
    call_indirect(stop->context, site);
    skip_site = 0;
    return MT_OK;
}

static int built_serves(uint64_t address)
{
    size_t lo = 0, hi = sizeof built_points / sizeof built_points[0];
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (built_points[mid].address < address)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < sizeof built_points / sizeof built_points[0] && built_points[lo].address == address
               ? built_points[lo].serves
               : 0;
}

static int be_hook_built_in(void *user, uint64_t address, int kind)
{
    (void)user;
    return built_serves(address) >= kind;
}

/* The player's save folder (the PS5 profile's: horizon/save_profile.c); mods only copy from it */
static const char *be_save_dir(void *user)
{
    (void)user;
    return pokopia_save_root();
}

static int be_notify(void *user, const char *mod_id, const char *text, double seconds)
{
    (void)user;
    (void)seconds; /* the notice band shows for its own 8 s */
    (void)mod_id;
    snprintf(pokopia_notice_text, sizeof pokopia_notice_text, "%s", text);
    __atomic_add_fetch(&pokopia_notice_seq, 1, __ATOMIC_RELEASE);
    return MT_OK;
}

/* --- the network (API 0.4): one request on a thread of its own, through the PS5's HTTP library (https.c). The core
 * has checked the host against the mod's own list; no redirects, cookies or sign-in. --- */
typedef struct {
    char method[8];
    char *url, *body;
    size_t size;
    void (*done)(void *token, int status, const char *body, size_t n);
    void *token;
} NetJob;

static void *net_thread(void *arg)
{
    NetJob *job = arg;
    char *answer = NULL, error[160] = "";
    size_t n = 0;
    const int status = pokopia_https(job->method, job->url, job->body ? "application/json" : NULL, job->body, job->size,
                                     false, 8u << 20, &answer, &n, error, sizeof error);
    if (!status)
        log_line("network: %s %s: no answer (%s)", job->method, job->url, error);
    job->done(job->token, status, answer ? answer : "", answer ? n : 0);
    free(answer);
    free(job->url);
    free(job->body);
    free(job);
    return NULL;
}

static int be_net_request(void *user, const char *method, const char *url, const char *body, size_t n,
                          void (*done)(void *token, int status, const char *body, size_t n), void *token)
{
    (void)user;
    NetJob *job = calloc(1, sizeof *job);
    if (!job)
        return MT_ERR;
    snprintf(job->method, sizeof job->method, "%s", method);
    job->url = strdup(url);
    if (body && n) {
        job->body = malloc(n);
        if (job->body)
            memcpy(job->body, body, n);
        job->size = n;
    }
    job->done = done;
    job->token = token;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    const int r = job->url && (!body || !n || job->body) ? pthread_create(&thread, &attr, net_thread, job) : -1;
    pthread_attr_destroy(&attr);
    if (r) {
        free(job->url);
        free(job->body);
        free(job);
        return MT_ERR;
    }
    return MT_OK;
}

/* --- questions to the player (API 0.11): yes / no in the save prompt's dialog (loader_native.c takes it when the
 * player is free), a line of text on the on-screen keyboard (on a thread of its own). One open at a time. --- */
static pthread_mutex_t question_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool pending, open;
    char title[64], message[208];
    void (*done)(void *token, int ok, const char *text);
    void *token;
    bool quit; /* the game's own "quit?" (request_quit), not a mod's */
} question;
static volatile bool quit_requested;

bool pokopia_mods_question_take(char *title, size_t title_room, char *message, size_t message_room)
{
    pthread_mutex_lock(&question_lock);
    const bool take = question.pending && !question.open;
    if (take) {
        question.open = true;
        snprintf(title, title_room, "%s", question.title);
        snprintf(message, message_room, "%s", question.message);
    }
    pthread_mutex_unlock(&question_lock);
    return take;
}

void pokopia_mods_question_answer(int yes)
{
    pthread_mutex_lock(&question_lock);
    void (*done)(void *, int, const char *) = question.done;
    void *token = question.token;
    const bool quit = question.quit;
    question.pending = question.open = false;
    pthread_mutex_unlock(&question_lock);
    if (quit) {
        if (yes)
            quit_requested = true;
    } else if (done) {
        done(token, yes ? 1 : 0, "");
    }
}

bool pokopia_mods_quit_requested(void) { return quit_requested; }

typedef struct {
    char title[96], initial[256];
    int max;
    void (*done)(void *token, int ok, const char *text);
    void *token;
} TextJob;

static void *text_thread(void *arg)
{
    TextJob *job = arg;
    char text[256] = "";
    const bool ok = pokopia_mods_keyboard(job->title, job->initial, (unsigned)job->max, text, sizeof text);
    pthread_mutex_lock(&question_lock);
    question.pending = question.open = false;
    pthread_mutex_unlock(&question_lock);
    job->done(job->token, ok ? 1 : 0, ok ? text : "");
    free(job);
    return NULL;
}

static int be_ask(void *user, const char *mod_id, int kind, const char *title, const char *initial, int max_bytes,
                  void (*done)(void *token, int ok, const char *text), void *token)
{
    (void)user;
    pthread_mutex_lock(&question_lock);
    const bool busy = question.pending;
    if (!busy)
        question.pending = true;
    pthread_mutex_unlock(&question_lock);
    if (busy)
        return MT_ERR_STATE;
    if (kind == MT_ASK_CONFIRM) {
        pthread_mutex_lock(&question_lock);
        snprintf(question.title, sizeof question.title, "%s", mod_id);
        snprintf(question.message, sizeof question.message, "%s", title ? title : "");
        question.done = done;
        question.token = token;
        question.quit = false;
        pthread_mutex_unlock(&question_lock);
        return MT_OK;
    }
    TextJob *job = calloc(1, sizeof *job);
    if (!job) {
        pokopia_mods_question_answer(0);
        return MT_ERR;
    }
    snprintf(job->title, sizeof job->title, "%s", title ? title : mod_id);
    snprintf(job->initial, sizeof job->initial, "%s", initial ? initial : "");
    job->max = max_bytes > 0 && max_bytes < 255 ? max_bytes : 255;
    job->done = done;
    job->token = token;
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    const int r = pthread_create(&thread, &attr, text_thread, job);
    pthread_attr_destroy(&attr);
    if (r) {
        free(job);
        pthread_mutex_lock(&question_lock);
        question.pending = false;
        pthread_mutex_unlock(&question_lock);
        return MT_ERR;
    }
    return MT_OK;
}

/* A mod asks for the game to end: with the question first (ask) or at once. The present loop ends it. */
static int be_request_quit(void *user, const char *mod_id, int ask)
{
    (void)user;
    if (!ask) {
        log_line("%s asked to quit the game", mod_id);
        quit_requested = true;
        return MT_OK;
    }
    pthread_mutex_lock(&question_lock);
    const bool busy = question.pending;
    if (!busy) {
        question.pending = true;
        snprintf(question.title, sizeof question.title, "Quit Pokopia?");
        snprintf(question.message, sizeof question.message,
                 "%s would like to close the game. Unsaved progress is lost.", mod_id);
        question.done = NULL;
        question.quit = true;
    }
    pthread_mutex_unlock(&question_lock);
    return busy ? MT_ERR_STATE : MT_OK;
}

/* --- game memory for mods (API 0.9): bump-allocated from a region at 0x7f00000000, which the game never uses (its
 * modules are at 0x71.., heap 0x78.., stacks 0x7c.., TLS 0x7e..); mapped on first use, never given back. --- */
#define GUEST_ALLOC_BASE UINT64_C(0x7f00000000)
#define GUEST_ALLOC_SIZE (64u << 20)
static pthread_mutex_t alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t alloc_next;

static uint64_t be_guest_alloc(void *user, size_t n)
{
    (void)user;
    uint64_t address = 0;
    pthread_mutex_lock(&alloc_lock);
    if (!alloc_next) {
        void *want = (void *)(uintptr_t)GUEST_ALLOC_BASE;
        void *got = mmap(want, GUEST_ALLOC_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | 0x1000 /* MAP_ANON */, -1, 0);
        if (got == want)
            alloc_next = GUEST_ALLOC_BASE;
        else {
            if (got != MAP_FAILED)
                munmap(got, GUEST_ALLOC_SIZE);
            alloc_next = UINT64_MAX; /* none */
            log_line("game memory for mods: cannot map it at %#" PRIx64, GUEST_ALLOC_BASE);
        }
    }
    n = (n + 15) & ~(size_t)15;
    if (alloc_next != UINT64_MAX && alloc_next + n <= GUEST_ALLOC_BASE + GUEST_ALLOC_SIZE) {
        address = alloc_next;
        alloc_next += n;
    }
    pthread_mutex_unlock(&alloc_lock);
    return address;
}

/* --- screenshots (API 0.2): the next presented picture as a PNG, through the present thread's frame copy (the
 * reports' thumbnails, game_capture.h: raw mode), written on a thread of its own --- */
#include "game_capture.h"
extern int compress2(unsigned char *dest, unsigned long *dest_len, const unsigned char *source, unsigned long source_len,
                     int level);
static pthread_mutex_t shot_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t crc_table[256];
static uint32_t png_crc(uint32_t crc, const unsigned char *p, size_t n)
{
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    for (size_t i = 0; i < n; ++i)
        crc = crc_table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return crc;
}
static void png_chunk(FILE *f, const char *type, const unsigned char *data, uint32_t n)
{
    const unsigned char len[4] = {n >> 24, n >> 16 & 0xff, n >> 8 & 0xff, n & 0xff};
    fwrite(len, 1, 4, f);
    fwrite(type, 1, 4, f);
    if (n)
        fwrite(data, 1, n, f);
    uint32_t crc = png_crc(0xffffffffu, (const unsigned char *)type, 4);
    crc = png_crc(crc, data, n) ^ 0xffffffffu;
    const unsigned char c[4] = {crc >> 24, crc >> 16 & 0xff, crc >> 8 & 0xff, crc & 0xff};
    fwrite(c, 1, 4, f);
}

static void *shot_thread(void *arg)
{
    char *path = arg;
    pthread_mutex_lock(&shot_lock);
    PokopiaThumbnail *thumb = &pokopia_thumbnail;
    __atomic_store_n(&thumb->ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&thumb->want_raw, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&thumb->requested, 1, __ATOMIC_RELEASE);
    struct timespec wait = {0, 5000000};
    for (int i = 0; i < 2000 && !__atomic_load_n(&thumb->ready, __ATOMIC_ACQUIRE); ++i)
        nanosleep(&wait, NULL);
    __atomic_store_n(&thumb->requested, 0, __ATOMIC_RELEASE);
    bool ok = __atomic_load_n(&thumb->ready, __ATOMIC_ACQUIRE) && thumb->raw && thumb->raw_w && thumb->raw_h;
    if (ok) {
        const uint32_t w = thumb->raw_w, h = thumb->raw_h;
        const size_t row = (size_t)w * 3 + 1, raw_size = row * h;
        unsigned char *rows = malloc(raw_size);
        unsigned long packed_size = (unsigned long)(raw_size + raw_size / 1000 + 64);
        unsigned char *packed = malloc(packed_size);
        ok = rows && packed;
        for (uint32_t y = 0; ok && y < h; ++y) {
            unsigned char *out = rows + y * row;
            const unsigned char *in = thumb->raw + (size_t)y * w * 4;
            out[0] = 0; /* no filter */
            for (uint32_t x = 0; x < w; ++x) {
                out[1 + x * 3] = in[x * 4 + (thumb->raw_bgra ? 2 : 0)];
                out[2 + x * 3] = in[x * 4 + 1];
                out[3 + x * 3] = in[x * 4 + (thumb->raw_bgra ? 0 : 2)];
            }
        }
        ok = ok && compress2(packed, &packed_size, rows, (unsigned long)raw_size, 1) == 0;
        FILE *f = ok ? fopen(path, "wb") : NULL;
        if (f) {
            static const unsigned char signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
            fwrite(signature, 1, 8, f);
            const unsigned char ihdr[13] = {w >> 24, w >> 16 & 0xff, w >> 8 & 0xff, w & 0xff,
                                            h >> 24, h >> 16 & 0xff, h >> 8 & 0xff, h & 0xff, 8, 2, 0, 0, 0};
            png_chunk(f, "IHDR", ihdr, 13);
            png_chunk(f, "IDAT", packed, (uint32_t)packed_size);
            png_chunk(f, "IEND", NULL, 0);
            ok = fclose(f) == 0;
        } else {
            ok = false;
        }
        free(rows);
        free(packed);
    }
    __atomic_store_n(&thumb->want_raw, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&shot_lock);
    log_line("screenshot %s: %s", path, ok ? "saved" : "failed");
    free(path);
    return NULL;
}

static int be_screenshot(void *user, const char *path)
{
    (void)user;
    char *copy = strdup(path);
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    const int r = copy ? pthread_create(&thread, &attr, shot_thread, copy) : -1;
    pthread_attr_destroy(&attr);
    if (r) {
        free(copy);
        return MT_ERR;
    }
    return MT_OK;
}

/* The game's own files (data mods' check, patches): by RomFS path */
static int be_game_has_file(void *user, const char *path)
{
    (void)user;
    return hzn_romfs_file_size(path) >= 0;
}
static int64_t be_game_file_size(void *user, const char *path)
{
    (void)user;
    return hzn_romfs_file_size(path);
}
static int64_t be_game_read(void *user, const char *path, uint64_t offset, void *buffer, uint64_t n)
{
    (void)user;
    return hzn_romfs_file_read(path, offset, buffer, n);
}

/* The game's 2D shown or hidden (API 0.3): the core passes 0 while any mod hides it */
volatile bool pokopia_mods_ui_hidden;
static int be_ui_visible(void *user, int visible)
{
    (void)user;
    pokopia_mods_ui_hidden = !visible;
    return MT_OK;
}

/* Sound (API 0.5): mods_audio.c mixes the voices into the game's output */
int pokopia_mods_audio_write(int voice, const int16_t *stereo, int frames);
int pokopia_mods_audio_queued(int voice);
void pokopia_mods_audio_clear(int voice);
static int be_audio_write(void *user, int voice, const int16_t *stereo, int frames)
{
    (void)user;
    return pokopia_mods_audio_write(voice, stereo, frames);
}
static int be_audio_queued(void *user, int voice)
{
    (void)user;
    return pokopia_mods_audio_queued(voice);
}
static int be_audio_clear(void *user, int voice)
{
    (void)user;
    pokopia_mods_audio_clear(voice);
    return MT_OK;
}

/* The selected local title and account (API 0.12): the game's title id and the account the port gives the game. */
static int be_save_identity(void *user, MtSaveIdentity *out)
{
    (void)user;
    out->title_id = UINT64_C(0x0400a3a01ee4c000);
    const uint64_t words[2] = {UINT64_C(0x0000000000000001), UINT64_C(0x6e78727475736572)}; /* account_identity.h */
    memcpy(out->account_id, words, sizeof words);
    return MT_OK;
}

/* What mods draw over the picture and their colour filter (mods_draw.c; live_present.c blends them in) */
static int be_draw_line(void *user, float x0, float y0, float x1, float y1, float width, uint32_t rgba)
{
    (void)user;
    return pokopia_mods_draw_line(x0, y0, x1, y1, width, rgba) ? MT_ERR : MT_OK;
}
static int be_draw_rect(void *user, float x, float y, float w, float h, uint32_t rgba)
{
    (void)user;
    return pokopia_mods_draw_rect(x, y, w, h, rgba) ? MT_ERR : MT_OK;
}
static int be_draw_text(void *user, float x, float y, float size, uint32_t rgba, const char *text)
{
    (void)user;
    return pokopia_mods_draw_text(x, y, size, rgba, text) ? MT_ERR : MT_OK;
}
static int be_color_matrix(void *user, const float *m12)
{
    (void)user;
    pokopia_mods_set_color_matrix(m12);
    return MT_OK;
}

/* The controller: what the player pressed (before the mods), and what the mods hide from the game or add to it. */
static HznHidPad real_pad;
static MtPad block_mask, hold_add;
static volatile bool pad_changed_by_mods;

static int be_pad_read(void *user, int player, MtPad *out)
{
    (void)user;
    memset(out, 0, sizeof *out);
    if (player != 0)
        return MT_OK;
    out->buttons = (uint32_t)real_pad.buttons;
    out->lx = (int16_t)real_pad.lx;
    out->ly = (int16_t)real_pad.ly;
    out->rx = (int16_t)real_pad.rx;
    out->ry = (int16_t)real_pad.ry;
    return MT_OK;
}

static int be_pad_hold(void *user, int player, const MtPad *add)
{
    (void)user;
    if (player == 0) {
        hold_add = add ? *add : (MtPad){0};
        pad_changed_by_mods = true;
    }
    return MT_OK;
}

static int be_pad_block(void *user, int player, const MtPad *mask)
{
    (void)user;
    if (player == 0) {
        block_mask = mask ? *mask : (MtPad){0};
        pad_changed_by_mods = true;
    }
    return MT_OK;
}

static int32_t clamp_axis(int32_t value) { return value > 32767 ? 32767 : value < -32767 ? -32767 : value; }

void pokopia_mods_pad(HznHidPad *pad)
{
    if (!pokopia_mods_active)
        return;
    real_pad = *pad;
    if (!pad_changed_by_mods)
        return;
    const MtPad block = block_mask, add = hold_add;
    pad->buttons &= ~(uint64_t)block.buttons;
    if (block.lx || block.ly)
        pad->lx = pad->ly = 0;
    if (block.rx || block.ry)
        pad->rx = pad->ry = 0;
    pad->buttons |= add.buttons;
    pad->lx = clamp_axis(pad->lx + add.lx);
    pad->ly = clamp_axis(pad->ly + add.ly);
    pad->rx = clamp_axis(pad->rx + add.rx);
    pad->ry = clamp_axis(pad->ry + add.ry);
}

/* --- the game's side ----------------------------------------------------------------------------------------------- */

/* --- code the player has not allowed yet: held this run, and asked about once the game shows (Yes allows it and
 * restarts, No switches those mods off; the Mods page can switch them on again, which asks again) --- */
static bool held_new_code(const MtModInfo *m)
{
    return m && (m->flags & MT_MOD_NEW_CODE) && (m->flags & MT_MOD_HELD) && m->enabled;
}

static void new_code_answer(void *token, int ok, const char *text)
{
    (void)token, (void)text;
    for (int i = 0; i < mt_loader_count(loader); ++i) {
        const MtModInfo *m = mt_loader_info(loader, i);
        if (!held_new_code(m))
            continue;
        if (ok)
            mt_loader_trust_mod(loader, m->id);
        else
            mt_loader_set_enabled(loader, m->id, 0);
    }
    log_line("New mod code %s", ok ? "allowed: restarting" : "not allowed: those mods are switched off");
    if (ok) {
        code_allowed = true;
        if (!pokopia_mods_relaunch()) {
            snprintf(pokopia_notice_text, sizeof pokopia_notice_text, "Close Pokopia and start it again to run the mods.");
            __atomic_add_fetch(&pokopia_notice_seq, 1, __ATOMIC_RELEASE);
        }
    }
}

static void ask_new_code(void)
{
    char names[120] = "";
    int held = 0;
    for (int i = 0; i < mt_loader_count(loader); ++i) {
        const MtModInfo *m = mt_loader_info(loader, i);
        if (!held_new_code(m))
            continue;
        const size_t at = strlen(names);
        if (held < 3)
            snprintf(names + at, sizeof names - at, "%s%s", held ? ", " : "", m->name);
        ++held;
    }
    if (!held)
        return;
    if (held > 3) {
        const size_t at = strlen(names);
        snprintf(names + at, sizeof names - at, " and %d more", held - 3);
    }
    log_line("New mod code, not allowed yet: %s", names);
    pthread_mutex_lock(&question_lock);
    if (!question.pending) {
        question.pending = true;
        snprintf(question.title, sizeof question.title, "Allow mod code?");
        snprintf(question.message, sizeof question.message,
                 "%s run%s code inside the game. Only allow mods you trust. Yes allows %s and restarts the game; No "
                 "switches %s off.",
                 names, held == 1 ? "s" : "", held == 1 ? "it" : "them", held == 1 ? "it" : "them");
        question.done = new_code_answer;
        question.token = NULL;
        question.quit = false;
    }
    pthread_mutex_unlock(&question_lock);
}

bool pokopia_mods_relaunch(void)
{
    return pokopia_setup_relaunch();
}

/* --- the Mods page --- */
unsigned pokopia_mods_list_count(void)
{
    return loader ? (unsigned)mt_loader_count(loader) : 0;
}

static bool on_now(const MtModInfo *m)
{
    return m->started || (m->state == MT_STATE_OK && m->load_index >= 0);
}

bool pokopia_mods_list_row(unsigned i, PokopiaModRow *row)
{
    const MtModInfo *m = loader ? mt_loader_info(loader, (int)i) : NULL;
    if (!m)
        return false;
    memset(row, 0, sizeof *row);
    snprintf(row->name, sizeof row->name, "%s", m->name && *m->name ? m->name : m->id);
    snprintf(row->version, sizeof row->version, "%s", m->version ? m->version : "");
    row->on = m->enabled != 0;
    row->new_code = held_new_code(m) && !(allowed && allowed[i]);
    const bool was_on = start_on ? start_on[i] != 0 : row->on;
    const char *status;
    if (row->new_code)
        status = "Needs your OK";
    else if (allowed && allowed[i] && row->on)
        status = "On next start";
    else if (row->on != was_on)
        status = row->on ? "On next start" : "Off next start";
    else if (m->state == MT_STATE_ERROR)
        status = "Error";
    else if (on_now(m))
        status = "On";
    else if (!row->on)
        status = "Off";
    else
        status = "Not loaded";
    snprintf(row->status, sizeof row->status, "%s", status);
    snprintf(row->detail, sizeof row->detail, "%s%s%s", m->description ? m->description : "",
             m->message && *m->message ? "  " : "", m->message ? m->message : "");
    const int n = mt_setting_count(loader, (int)i);
    for (int k = 0; k < n; ++k) {
        const MtSettingInfo *info = mt_setting_info(loader, (int)i, k);
        if (info && !info->hidden && info->type != MT_SET_KEY)
            ++row->settings;
    }
    return true;
}

bool pokopia_mods_list_switch(unsigned i, char *message, size_t room)
{
    const MtModInfo *m = loader ? mt_loader_info(loader, (int)i) : NULL;
    if (!m)
        return false;
    const int on = !m->enabled;
    const char *name = m->name && *m->name ? m->name : m->id;
    const int r = mt_loader_set_enabled(loader, m->id, on);
    if (r == MT_ERR_STATE) {
        const int other = mt_loader_blocker(loader, m->id);
        const MtModInfo *b = other >= 0 ? mt_loader_info(loader, other) : NULL;
        snprintf(message, room, "%s can't run with %s. Switch %s off first.", name, b ? b->name : "another mod",
                 b ? b->name : "it");
        return false;
    }
    if (r != MT_OK) {
        snprintf(message, room, "The mods list could not be saved.");
        return false;
    }
    log_line("Mods page: %s switched %s", m->id, on ? "on" : "off");
    snprintf(message, room, "%s is %s from the next start.", name, on ? "on" : "off");
    return true;
}

bool pokopia_mods_list_allow(unsigned i)
{
    const MtModInfo *m = loader ? mt_loader_info(loader, (int)i) : NULL;
    if (!m || mt_loader_trust_mod(loader, m->id) != MT_OK)
        return false;
    mt_loader_set_enabled(loader, m->id, 1);
    code_allowed = true;
    if (allowed)
        allowed[i] = 1;
    log_line("Mods page: %s's code allowed", m->id);
    return true;
}

bool pokopia_mods_restart_pending(void)
{
    if (code_allowed)
        return true;
    for (unsigned i = 0; i < pokopia_mods_list_count(); ++i) {
        const MtModInfo *m = mt_loader_info(loader, (int)i);
        if (m && start_on && (m->enabled != 0) != (start_on[i] != 0))
            return true;
    }
    return false;
}

/* the i-th setting a menu shows (hidden ones left out): the loader's index, -1 when none */
static int shown_setting(unsigned mod, unsigned i)
{
    const int n = loader ? mt_setting_count(loader, (int)mod) : 0;
    for (int k = 0; k < n; ++k) {
        const MtSettingInfo *info = mt_setting_info(loader, (int)mod, k);
        if (info && !info->hidden && info->type != MT_SET_KEY && i-- == 0) /* keys: a keyboard's, not a controller's */
            return k;
    }
    return -1;
}

bool pokopia_mods_setting_row(unsigned mod, unsigned i, char *label, size_t label_room, char *value, size_t value_room,
                              int *kind, bool *restart)
{
    const int k = shown_setting(mod, i);
    const MtSettingInfo *info = k >= 0 ? mt_setting_info(loader, (int)mod, k) : NULL;
    if (!info)
        return false;
    snprintf(label, label_room, "%s", info->label && *info->label ? info->label : info->key);
    value[0] = '\0';
    if (info->type != MT_SET_ACTION)
        mt_setting_get_text(loader, (int)mod, k, value, value_room);
    else
        snprintf(value, value_room, "Press");
    *kind = info->type;
    *restart = info->restart != 0;
    return true;
}

const char *pokopia_mods_setting_description(unsigned mod, unsigned i)
{
    const int k = shown_setting(mod, i);
    const MtSettingInfo *info = k >= 0 ? mt_setting_info(loader, (int)mod, k) : NULL;
    return info && info->description ? info->description : "";
}

/* Changes reach a running mod on the game's thread (its on_config_changed runs there): queued for its next frame. */
typedef struct {
    int mod, setting;
    bool text;
    double number;
    char value[256];
} SettingChange;
static pthread_mutex_t change_lock = PTHREAD_MUTEX_INITIALIZER;
static SettingChange changes[16];
static unsigned change_count;

static void apply_change(const SettingChange *c)
{
    if (c->text)
        mt_setting_set_text(loader, c->mod, c->setting, c->value);
    else
        mt_setting_set_number(loader, c->mod, c->setting, c->number);
}

static void queue_change(const SettingChange *c)
{
    if (!pokopia_mods_active) { /* no mod code runs: nothing to tell */
        apply_change(c);
        return;
    }
    pthread_mutex_lock(&change_lock);
    if (change_count < sizeof changes / sizeof changes[0])
        changes[change_count++] = *c;
    pthread_mutex_unlock(&change_lock);
}

static void apply_changes(void)
{
    if (!__atomic_load_n(&change_count, __ATOMIC_ACQUIRE))
        return;
    SettingChange taken[16];
    pthread_mutex_lock(&change_lock);
    const unsigned n = change_count;
    memcpy(taken, changes, n * sizeof *taken);
    change_count = 0;
    pthread_mutex_unlock(&change_lock);
    for (unsigned i = 0; i < n; ++i)
        apply_change(&taken[i]);
}

typedef struct {
    int mod, setting;
    char title[96], initial[256];
} SettingText;

static void *setting_text_thread(void *arg)
{
    SettingText *job = arg;
    char text[256] = "";
    if (pokopia_mods_keyboard(job->title, job->initial, 255, text, sizeof text)) {
        SettingChange c = {.mod = job->mod, .setting = job->setting, .text = true};
        snprintf(c.value, sizeof c.value, "%s", text);
        queue_change(&c);
    }
    free(job);
    return NULL;
}

void pokopia_mods_setting_change(unsigned mod, unsigned i, int step)
{
    const int k = shown_setting(mod, i);
    const MtSettingInfo *info = k >= 0 ? mt_setting_info(loader, (int)mod, k) : NULL;
    if (!info)
        return;
    SettingChange c = {.mod = (int)mod, .setting = k};
    const double now = mt_setting_get_number(loader, (int)mod, k);
    switch (info->type) {
    case MT_SET_BOOL:
        c.number = now ? 0 : 1;
        break;
    case MT_SET_NUMBER: {
        const double unit = info->step > 0 ? info->step : 1;
        c.number = now + (step < 0 ? -unit : unit);
        if (step == 0 && c.number > info->max) /* A cycles round */
            c.number = info->min;
        break;
    }
    case MT_SET_CHOICE:
        if (info->nchoices <= 0)
            return;
        c.number = (double)(((int)now + (step < 0 ? info->nchoices - 1 : 1)) % info->nchoices);
        break;
    case MT_SET_ACTION:
        if (step != 0)
            return;
        c.number = 1;
        break;
    case MT_SET_TEXT: {
        if (step != 0)
            return;
        SettingText *job = calloc(1, sizeof *job);
        if (!job)
            return;
        job->mod = (int)mod;
        job->setting = k;
        snprintf(job->title, sizeof job->title, "%s", info->label && *info->label ? info->label : info->key);
        mt_setting_get_text(loader, (int)mod, k, job->initial, sizeof job->initial);
        pthread_t thread;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 256 * 1024);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&thread, &attr, setting_text_thread, job))
            free(job);
        pthread_attr_destroy(&attr);
        return;
    }
    default: /* keys: a keyboard's, not the controller's */
        return;
    }
    queue_change(&c);
}

void pokopia_mods_start(const char *game_version, const char *build_id)
{
    mkdir(POKOPIA_MODS_DIR, 0777);
    mods_log = fopen(MODS_LOG, "w");
    index_points();
    if (!game_version || strcmp(game_version, "3.0.0")) {
        log_line("Mods run with game 3.0.0 only; this is %s", game_version ? game_version : "unknown");
        return;
    }
    static MtBackend be;
    be = (MtBackend){
        .size = sizeof be,
        .host_name = "Pokopia PS5 " POKOPIA_PORT_VERSION,
        .game_version = "3.0.0",
        .game_build_id = build_id,
        .platform = "linux-x64", /* the PS5 runs mods' linux-x64 libraries (mod_elf.c) */
        .log = be_log,
        .mem_read = be_mem_read,
        .mem_write = be_mem_write,
        .module_base = be_module_base,
        .reg_get = be_reg_get,
        .reg_set = be_reg_set,
        .vreg_get = be_vreg_get,
        .vreg_set = be_vreg_set,
        .call_guest = be_call_guest,
        .call_original = be_call_original,
        .hook_built_in = be_hook_built_in,
        .notify = be_notify,
        .save_dir = be_save_dir,
        .draw_line = be_draw_line,
        .draw_rect = be_draw_rect,
        .draw_text = be_draw_text,
        .color_matrix = be_color_matrix,
        .net_request = be_net_request,
        .ask = be_ask,
        .request_quit = be_request_quit,
        .guest_alloc = be_guest_alloc,
        .save_identity = be_save_identity,
        .audio_write = be_audio_write,
        .audio_queued = be_audio_queued,
        .audio_clear = be_audio_clear,
        .ui_visible = be_ui_visible,
        .screenshot = be_screenshot,
        .game_has_file = be_game_has_file,
        .game_file_size = be_game_file_size,
        .game_read = be_game_read,
        .pad_read = be_pad_read,
        .pad_hold = be_pad_hold,
        .pad_block = be_pad_block,
    };
    /* the mappings: mods find game functions by name, and the core reads the area and Link Play state from them */
    /* allowed_code_only: a mod's code runs only once the player has allowed it (asked below, or on the Mods page) */
    const MtOptions options = {.mods_dir = POKOPIA_MODS_DIR, .config_dir = MODS_CONFIG, .mappings_dir = MODS_MAPPINGS,
                               .allowed_code_only = 1};
    loader = mt_loader_new(&options, &be);
    if (!loader) {
        log_line("The mod loader could not start");
        return;
    }
    {
        /* what is there, for the log */
        DIR *dir = opendir(POKOPIA_MODS_DIR);
        struct dirent *e;
        while (dir && (e = readdir(dir))) {
            if (e->d_name[0] == '.')
                continue;
            char path[300];
            snprintf(path, sizeof path, POKOPIA_MODS_DIR "/%s", e->d_name);
            struct stat st;
            const int r = stat(path, &st);
            log_line("Found %s (%lld bytes%s%s)", e->d_name, r ? -1LL : (long long)st.st_size, r ? ", " : "",
                     r ? strerror(errno) : "");
        }
        if (dir)
            closedir(dir);
    }
    mt_loader_scan(loader);
    if (!mt_loader_count(loader)) {
        log_line("No mods in " POKOPIA_MODS_DIR);
        return;
    }
    log_line("Scanned: %d mod%s; starting", mt_loader_count(loader), mt_loader_count(loader) == 1 ? "" : "s");
    mt_loader_start(loader);
    log_line("Started");
    /* data mods and patches: the patched files' folders join the list, then the list is laid over the RomFS */
    const int patched = hzn_romfs_root ? mt_loader_apply_patches(loader) : 0;
    if (patched > 0)
        log_line("Patched %d game file%s", patched, patched == 1 ? "" : "s");
    mt_loader_check_data(loader);
    const int roots = mt_loader_overlay_count(loader);
    if (roots > 0) {
        const char *list[64];
        int n = 0;
        for (int i = 0; i < roots && n < 64; ++i)
            if (mt_loader_overlay_root(loader, i))
                list[n++] = mt_loader_overlay_root(loader, i);
        const int laid = hzn_romfs_overlay(list, (size_t)n, mods_log);
        log_line("Game files from mods: %d (from %d folder%s)", laid, n, n == 1 ? "" : "s");
        if (laid > 0)
            data_mods = true;
    }
    for (int i = 0; i < mt_loader_count(loader); ++i) {
        const MtModInfo *m = mt_loader_info(loader, i);
        if (!m)
            continue;
        if (m->started || (m->state == MT_STATE_OK && m->load_index >= 0))
            ++running_count;
        log_line("Mod %s %s: %s%s%s", m->id, m->version,
                 m->started ? "running" : m->state == MT_STATE_OK ? "loaded" : m->state == MT_STATE_OFF ? "off" : "broken",
                 m->message && *m->message ? ": " : "", m->message ? m->message : "");
    }
    /* the stops a running mod has a handler at */
    if (active_bits)
        for (int i = 0; i < mt_loader_point_count(loader); ++i) {
            uint64_t address;
            int kind;
            const char *mod_id, *name;
            if (mt_loader_point(loader, i, &address, &kind, &mod_id, &name) == MT_OK && address >= point_low &&
                address <= point_high)
                set_bit(active_bits, address);
        }
    pokopia_mods_active = running_count > 0;
    if (data_mods && !running_count)
        running_count = 1; /* a data mod counts as running in the menu */
    const int count = mt_loader_count(loader);
    start_on = calloc((size_t)count + 1, 1);
    allowed = calloc((size_t)count + 1, 1);
    for (int i = 0; start_on && i < count; ++i) {
        const MtModInfo *m = mt_loader_info(loader, i);
        start_on[i] = m && m->enabled;
    }
    ask_new_code();
}

int pokopia_mods_hook(Ctx *context, uint64_t address)
{
    if (!pokopia_mods_active)
        return 0;
    if (skip_site == address) { /* call_original runs the game's own function this once */
        skip_site = 0;
        return 0;
    }
    if (!active_bits || address < point_low || address > point_high || !bit_at(active_bits, address))
        return 0;
    Stop stop = {context, address};
    return mt_hook_dispatch(loader, address, &stop) == MT_HANDLED;
}

void pokopia_mods_note_thread(Ctx *context)
{
    if (pokopia_mods_active)
        thread_context = context;
}

void pokopia_mods_frame(void)
{
    if (pokopia_mods_active) {
        apply_changes();
        mt_loader_frame(loader);
    }
}

unsigned pokopia_mods_running(void) { return running_count; }
#else
/* Desktop builds: no mods. */
volatile bool pokopia_mods_active;
volatile bool pokopia_mods_ui_hidden;
void pokopia_mods_start(const char *game_version, const char *build_id) { (void)game_version; (void)build_id; }
int pokopia_mods_hook(Ctx *context, uint64_t address) { (void)context; (void)address; return 0; }
int pokopia_mods_point(uint64_t address) { (void)address; return 0; }
void pokopia_mods_note_thread(Ctx *context) { (void)context; }
void pokopia_mods_frame(void) {}
void pokopia_mods_pad(HznHidPad *pad) { (void)pad; }
unsigned pokopia_mods_running(void) { return 0; }
unsigned pokopia_mods_list_count(void) { return 0; }
bool pokopia_mods_list_row(unsigned i, PokopiaModRow *row) { (void)i, (void)row; return false; }
bool pokopia_mods_list_switch(unsigned i, char *message, size_t room) { (void)i, (void)message, (void)room; return false; }
bool pokopia_mods_list_allow(unsigned i) { (void)i; return false; }
bool pokopia_mods_restart_pending(void) { return false; }
bool pokopia_mods_setting_row(unsigned mod, unsigned i, char *label, size_t label_room, char *value, size_t value_room,
                              int *kind, bool *restart)
{
    (void)mod, (void)i, (void)label, (void)label_room, (void)value, (void)value_room, (void)kind, (void)restart;
    return false;
}
void pokopia_mods_setting_change(unsigned mod, unsigned i, int step) { (void)mod, (void)i, (void)step; }
const char *pokopia_mods_setting_description(unsigned mod, unsigned i) { (void)mod, (void)i; return ""; }
bool pokopia_mods_relaunch(void) { return false; }
bool pokopia_mods_question_take(char *title, size_t title_room, char *message, size_t message_room)
{
    (void)title, (void)title_room, (void)message, (void)message_room;
    return false;
}
void pokopia_mods_question_answer(int yes) { (void)yes; }
bool pokopia_mods_quit_requested(void) { return false; }
#endif

/* --- importing ----------------------------------------------------------------------------------------------------- */

static bool has_suffix(const char *name, const char *suffix)
{
    const size_t n = strlen(name), s = strlen(suffix);
    if (n < s)
        return false;
    for (size_t i = 0; i < s; ++i)
        if ((name[n - s + i] | 0x20) != (suffix[i] | 0x20))
            return false;
    return true;
}

unsigned pokopia_mods_installed(void)
{
    DIR *dir = opendir(POKOPIA_MODS_DIR);
    if (!dir)
        return 0;
    unsigned count = 0;
    struct dirent *e;
    while ((e = readdir(dir)))
        if (has_suffix(e->d_name, ".pkmod"))
            ++count;
    closedir(dir);
    return count;
}

/* A .pkmod is a zip: its central directory must name mod.toml and, for code, bin/linux-x64/mod.so. Reads the end of the
 * file only. Returns NULL when it is usable, else why not. */
static const char *check_package(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return "cannot be read";
    static uint8_t tail[65536 + 22];
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    const long take = size < (long)sizeof tail ? size : (long)sizeof tail;
    fseek(f, size - take, SEEK_SET);
    const size_t got = fread(tail, 1, (size_t)take, f);
    if (got != (size_t)take) {
        fclose(f);
        return "cannot be read";
    }
    long end = -1;
    for (long i = take - 22; i >= 0; --i)
        if (tail[i] == 'P' && tail[i + 1] == 'K' && tail[i + 2] == 5 && tail[i + 3] == 6) {
            end = i;
            break;
        }
    if (end < 0) {
        fclose(f);
        return "is not a .pkmod (zip) file";
    }
    const uint32_t dir_size = tail[end + 12] | tail[end + 13] << 8 | tail[end + 14] << 16 | (uint32_t)tail[end + 15] << 24;
    const uint32_t dir_at = tail[end + 16] | tail[end + 17] << 8 | tail[end + 18] << 16 | (uint32_t)tail[end + 19] << 24;
    uint8_t *names = dir_size && dir_size < (1u << 22) ? malloc(dir_size) : NULL;
    if (!names || fseek(f, (long)dir_at, SEEK_SET) || fread(names, 1, dir_size, f) != dir_size) {
        free(names);
        fclose(f);
        return "is damaged";
    }
    fclose(f);
    bool manifest = false, linux_code = false, any_code = false;
    for (uint32_t at = 0; at + 46 <= dir_size;) {
        if (names[at] != 'P' || names[at + 1] != 'K' || names[at + 2] != 1 || names[at + 3] != 2)
            break;
        const unsigned n = names[at + 28] | names[at + 29] << 8;
        const unsigned extra = names[at + 30] | names[at + 31] << 8, comment = names[at + 32] | names[at + 33] << 8;
        if (at + 46 + n > dir_size)
            break;
        const char *name = (const char *)names + at + 46;
        if (n == 8 && !memcmp(name, "mod.toml", 8))
            manifest = true;
        if (n > 4 && !memcmp(name, "bin/", 4))
            any_code = true;
        if (n == 20 && !memcmp(name, "bin/linux-x64/mod.so", 20))
            linux_code = true;
        at += 46 + n + extra + comment;
    }
    free(names);
    if (!manifest)
        return "has no mod.toml";
    if (any_code && !linux_code)
        return "has no linux-x64 library, which the PS5 runs";
    return NULL;
}

static bool copy_file(const char *from, const char *to)
{
    char temp[300];
    snprintf(temp, sizeof temp, "%s.tmp", to);
    FILE *in = fopen(from, "rb");
    if (!in)
        return false;
    FILE *out = fopen(temp, "wb");
    bool ok = out != NULL;
    static char buffer[1 << 16];
    size_t n;
    while (ok && (n = fread(buffer, 1, sizeof buffer, in)) > 0)
        ok = fwrite(buffer, 1, n, out) == n;
    ok = ok && !ferror(in);
    fclose(in);
    if (out && fclose(out))
        ok = false;
    if (ok)
        ok = rename(temp, to) == 0;
    if (!ok)
        remove(temp);
    return ok;
}

int pokopia_mods_import(char *message, size_t room)
{
    mkdir(POKOPIA_MODS_DIR, 0777);
    static const char *const folders[] = {"", "Pokopia/", "pokopia/", "Pokopia/mods/", "pokopia/mods/", "mods/"};
    int imported = 0, found = 0;
    char names[160] = "", problem[200] = "";
    for (int usb = 0; usb < 8; ++usb)
        for (size_t f = 0; f < sizeof folders / sizeof folders[0]; ++f) {
            char folder[64];
            snprintf(folder, sizeof folder, "/mnt/usb%d/%s", usb, folders[f]);
            DIR *dir = opendir(folder);
            if (!dir)
                continue;
            struct dirent *e;
            while ((e = readdir(dir))) {
                if (!has_suffix(e->d_name, ".pkmod"))
                    continue;
                ++found;
                char from[320], to[320];
                snprintf(from, sizeof from, "%s%s", folder, e->d_name);
                snprintf(to, sizeof to, POKOPIA_MODS_DIR "/%s", e->d_name);
                const char *why = check_package(from);
                if (why) {
                    snprintf(problem, sizeof problem, "%s %s.", e->d_name, why);
                    continue;
                }
                if (!copy_file(from, to)) {
                    snprintf(problem, sizeof problem, "%s could not be copied to the PS5.", e->d_name);
                    continue;
                }
                ++imported;
                const size_t used = strlen(names);
                snprintf(names + used, sizeof names - used, "%s%s", used ? ", " : "", e->d_name);
            }
            closedir(dir);
        }
    if (!found) {
        snprintf(message, room,
                 "No mods found. Put .pkmod files on a USB drive (at the top, or in a folder named Pokopia), plug it "
                 "into the PS5 and choose Import mods again. Or copy them by FTP to " POKOPIA_MODS_DIR
                 ". Mods need game version 3.0.0.");
        return 0;
    }
    if (!imported) {
        snprintf(message, room, "%s", problem);
        return -1;
    }
    snprintf(message, room, "Imported %s. Mods start the next time you launch Pokopia.%s%s", names,
             problem[0] ? " " : "", problem);
    return imported;
}
