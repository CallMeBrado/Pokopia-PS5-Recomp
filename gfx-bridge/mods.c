/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: the Modtopia host (mods.h). The MIT core in third_party/modtopia finds, unpacks and checks the mods, keeps their
 * settings and runs their hooks and events; this file is what it asks of the game (modtopia/docs/HOST.md: the MtBackend):
 * guest memory and registers, calls into the game, the controller, notices and the log. */
#include "mods.h"

#include "telemetry.h" /* pokopia_notice_text */

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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

static int be_notify(void *user, const char *mod_id, const char *text, double seconds)
{
    (void)user;
    (void)seconds; /* the notice band shows for its own 8 s */
    (void)mod_id;
    snprintf(pokopia_notice_text, sizeof pokopia_notice_text, "%s", text);
    __atomic_add_fetch(&pokopia_notice_seq, 1, __ATOMIC_RELEASE);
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
        .pad_read = be_pad_read,
        .pad_hold = be_pad_hold,
        .pad_block = be_pad_block,
    };
    /* the mappings: mods find game functions by name, and the core reads the area and Link Play state from them */
    const MtOptions options = {.mods_dir = POKOPIA_MODS_DIR, .config_dir = MODS_CONFIG, .mappings_dir = MODS_MAPPINGS};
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
    if (pokopia_mods_active)
        mt_loader_frame(loader);
}

unsigned pokopia_mods_running(void) { return running_count; }
#else
/* Desktop builds: no mods. */
volatile bool pokopia_mods_active;
void pokopia_mods_start(const char *game_version, const char *build_id) { (void)game_version; (void)build_id; }
int pokopia_mods_hook(Ctx *context, uint64_t address) { (void)context; (void)address; return 0; }
int pokopia_mods_point(uint64_t address) { (void)address; return 0; }
void pokopia_mods_note_thread(Ctx *context) { (void)context; }
void pokopia_mods_frame(void) {}
void pokopia_mods_pad(HznHidPad *pad) { (void)pad; }
unsigned pokopia_mods_running(void) { return 0; }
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
