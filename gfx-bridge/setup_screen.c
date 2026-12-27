/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "setup_screen.h"

#include "dlc.h"
#include "live_present.h"
#include "osk.h"
#include "port_settings.h"
#include "setup_web.h"
#include "vk_adapter.h"
#include "../horizon/account_identity.h"
#include "../horizon/hid.h"
#include "../horizon/save_backup.h"
#include "../horizon/save_profile.h"
#include "../horizon/save_store.h"
#include "../ps5/game-api/pokopia_game_api.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Only the store title has the first-launch setup screen; a full title never calls pokopia_setup_run. */
#ifdef POKOPIA_GAME_MODULE

#ifndef POKOPIA_PORT_VERSION
#define POKOPIA_PORT_VERSION "dev"
#endif

#define SAVE_ROOT pokopia_save_root() /* 1.3.5: the PS5 profile's save */
#define SAVE_STAGE "/data/pokopia/save-import"
#define SAVE_BACKUPS "/data/pokopia/save-backups"

int sceKernelUsleep(unsigned int microseconds);

static FILE *setup_log;

static void note(const char *line)
{
    if (setup_log) {
        fprintf(setup_log, "Setup: %s\n", line);
        fflush(setup_log);
    }
}

/* --- the game files, checked on the screen's thread and read by the web page's ------------------------------ */

static struct {
    volatile bool exefs, romfs, ok;
    char why[200];
    volatile unsigned generation;
} files;

static void check_files(void)
{
    bool exefs = false, romfs = false;
    char why[200];
    const bool ok = pokopia_game_dump_check(&exefs, &romfs, why, sizeof why);
    files.exefs = exefs;
    files.romfs = romfs;
    files.ok = ok;
    snprintf(files.why, sizeof files.why, "%s", ok ? "" : why);
    ++files.generation;
}

static void web_check(void *opaque, bool *exefs, bool *romfs, bool *ok, char *why, unsigned why_size)
{
    (void)opaque;
    *exefs = files.exefs;
    *romfs = files.romfs;
    *ok = files.ok;
    snprintf(why, why_size, "%s", files.why);
}

/* --- save import: the staged G00 / S00 / B00 replace the save, which is backed up first ---------------------- */

static bool is_dir(const char *path)
{
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

static bool copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in)
        return false;
    FILE *out = fopen(to, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    static char buffer[1 << 16];
    bool ok = true;
    size_t n;
    while (ok && (n = fread(buffer, 1, sizeof buffer, in)) > 0)
        ok = fwrite(buffer, 1, n, out) == n;
    ok = !ferror(in) && ok;
    fclose(in);
    return fclose(out) == 0 && ok;
}

/* Copies the tree at from into to (made), files 0666 and folders 0777 so FTP apps can reach them too. */
static bool copy_tree(const char *from, const char *to, int depth)
{
    if (depth > 8)
        return false;
    mkdir(to, 0777);
    chmod(to, 0777);
    DIR *dir = opendir(from);
    if (!dir)
        return false;
    bool ok = true;
    struct dirent *entry;
    while (ok && (entry = readdir(dir))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        char a[600], b[600];
        snprintf(a, sizeof a, "%s/%s", from, entry->d_name);
        snprintf(b, sizeof b, "%s/%s", to, entry->d_name);
        if (is_dir(a)) {
            ok = copy_tree(a, b, depth + 1);
        } else {
            ok = copy_file(a, b);
            chmod(b, 0666);
        }
    }
    closedir(dir);
    return ok;
}

static void remove_tree(const char *path, int depth)
{
    if (depth > 8)
        return;
    DIR *dir = opendir(path);
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            char child[600];
            snprintf(child, sizeof child, "%s/%s", path, entry->d_name);
            if (is_dir(child))
                remove_tree(child, depth + 1);
            else
                remove(child);
        }
        closedir(dir);
    }
    rmdir(path);
}

static const char *web_apply_save(void *opaque)
{
    (void)opaque;
    static const char *const parts[] = { "G00", "S00", "B00", "E00" }; /* E00 since game 3.0.0 */
    char staged[600];
    snprintf(staged, sizeof staged, SAVE_STAGE "/G00/CMNDAT.BIN");
    struct stat info;
    if (stat(staged, &info))
        return "That save has no G00/CMNDAT.BIN. Choose the folder that holds G00, S00 and B00.";
    if (hzn_save_ensure_account(SAVE_ROOT, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1))
        return "The PS5's save folder could not be prepared.";
    char account[HZN_SAVE_PATH_MAX];
    if (hzn_save_open_account(SAVE_ROOT, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1, account))
        return "The PS5's save folder could not be opened.";
    /* back up the current save */
    char backup[300];
    snprintf(backup, sizeof backup, SAVE_BACKUPS "/%" PRId64, (int64_t)time(NULL));
    mkdir(SAVE_BACKUPS, 0777);
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
        char from[600], to[600];
        snprintf(from, sizeof from, "%s/%s", account, parts[i]);
        snprintf(to, sizeof to, "%s/%s", backup, parts[i]);
        if (is_dir(from)) {
            mkdir(backup, 0777);
            if (!copy_tree(from, to, 0))
                return "The current save could not be backed up, so nothing was changed.";
        }
    }
    /* put the new one in place, as one commit: nothing of the old save is left in it */
    if (hzn_save_replace(SAVE_ROOT, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1, SAVE_STAGE))
        return "The save could not be copied in, so nothing was changed.";
    hzn_save_import_cancel(SAVE_ROOT); /* the player chose this one over an emulator's */
    remove_tree(SAVE_STAGE, 0);
    mkdir(SAVE_STAGE, 0777);
    note("save imported (old save backed up)");
    return NULL;
}

static int web_install_dlc(void *opaque, char *message, unsigned room)
{
    (void)opaque;
    const int installed = pokopia_dlc_import(message, room);
    note(message);
    return installed;
}

/* --- 1.5.3: a save from an emulator on this PS5 (horizon/save_backup.c) ---------------------------------------- */

static struct {
    HznFoundSave save;
    bool found, taken; /* taken: copied, and put in place when the game starts */
    char line[240];
    const char *button;
} emulator;

static void emulator_line(const char *why)
{
    char when[32];
    hzn_save_import_when(&emulator.save, when, sizeof when);
    emulator.button = "Copy it over";
    if (why) {
        snprintf(emulator.line, sizeof emulator.line, "%s", why);
        emulator.button = "";
    } else if (emulator.taken) {
        snprintf(emulator.line, sizeof emulator.line, "Your save from %s (%s) is used when the game starts.",
                 emulator.save.from, when);
        emulator.button = "Don't use it";
    } else {
        snprintf(emulator.line, sizeof emulator.line, "Found your Pokopia save from %s, played %s.", emulator.save.from,
                 when);
    }
}

static void emulator_look(void)
{
    HznFoundSave found[HZN_IMPORTS_LISTED];
    hzn_save_import_cancel(SAVE_ROOT); /* left from a setup that was not finished */
    emulator.taken = false;
    emulator.found = hzn_save_import_list(found) > 0;
    emulator.line[0] = '\0';
    emulator.button = "";
    if (!emulator.found)
        return;
    emulator.save = found[0]; /* the last played; Port settings > Game > Emulator save has the others */
    emulator_line(NULL);
    note(emulator.line);
}

static void emulator_press(void)
{
    char why[200];
    if (emulator.taken) {
        hzn_save_import_cancel(SAVE_ROOT);
        emulator.taken = false;
        emulator_line(NULL);
    } else {
        emulator.taken = hzn_save_import_request(SAVE_ROOT, &emulator.save, why, sizeof why);
        emulator_line(emulator.taken ? NULL : why);
    }
    note(emulator.line);
}

/* --- the screen ---------------------------------------------------------------------------------------------- */

bool pokopia_setup_run(FILE *log)
{
    setup_log = log;
    note("the game files are not ready: showing the setup screen");
    static PokopiaVkAdapter adapter;
    static PokopiaLivePresent live;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkExtent2D extent;
    if (!pokopia_vk_open(&adapter, log) || !pokopia_vk_output(&adapter, &extent) ||
        pokopia_vk_command_buffer_open(&adapter, &command) != VK_SUCCESS ||
        pokopia_live_present_init(&live, adapter.physical, &adapter.present, command, NULL) != VK_SUCCESS) {
        note("could not open the display");
        return false;
    }
    uint8_t *pixels = NULL;
    bool bgra = false;
    if (pokopia_live_present_menu_pixels(&live, extent.width, extent.height, &pixels, &bgra) != VK_SUCCESS) {
        note("could not make the screen's panel");
        return false;
    }

    static PokopiaSetupWebState web;
    const PokopiaSetupWebConfig config = { .game_root = POKOPIA_SETUP_GAME_ROOT, .save_stage = SAVE_STAGE,
                                           .dlc_root = POKOPIA_DLC_DROP, .check_game = web_check,
                                           .apply_save = web_apply_save, .install_dlc = web_install_dlc };
    mkdir("/data/pokopia", 0777);
    check_files();
    emulator_look();
    if (pokopia_setup_web_start(&config, &web)) {
        char line[160];
        snprintf(line, sizeof line, "web page at %s; uploads written %s", web.address[0] ? web.address : "(no network)",
                 !web.ftp_port      ? "by the game (no FTP server, no ELF loader)"
                 : web.ftp_started ? "through the bundled FTP server (started for setup)"
                                   : "through the console's FTP server");
        note(line);
    } else {
        note("the web page could not start");
    }

    PokopiaSettings settings;
    pokopia_settings_load(&settings, "/data/pokopia/port-settings.ini");
    const int pad = hzn_hid_ps4_open();
    uint64_t previous = ~UINT64_C(0); /* buttons held at start do not count */
    unsigned drawn_web = ~0u, drawn_files = ~0u, ticks = 0;
    bool was_uploading = false, starting = false;
    /* the speed: bytes received over each second, smoothed */
    double speed = 0.0;
    uint64_t speed_bytes = 0;
    struct timespec speed_at, last_draw = {0}, last_shown = {0};
    clock_gettime(CLOCK_MONOTONIC, &speed_at);
    for (;;) {
        /* the files: again every few seconds, and as soon as an upload ends */
        const bool uploading = web.uploading;
        if ((was_uploading && !uploading) || (++ticks % 60 == 0 && !uploading))
            check_files();
        was_uploading = uploading;

        HznHidPad state;
        uint64_t pressed = 0;
        if (pad >= 0 && hzn_hid_ps4_read(pad, &state)) {
            pressed = state.buttons & ~previous;
            previous = state.buttons;
        }
        if (files.ok && (pressed & 3)) /* Circle or Cross */
            starting = true;
        bool emulator_changed = false;
        if ((pressed & POKOPIA_OSK_X) && emulator.found && !starting) { /* Triangle */
            emulator_press();
            emulator_changed = true;
        }

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        const double elapsed = (double)(now.tv_sec - speed_at.tv_sec) + (double)(now.tv_nsec - speed_at.tv_nsec) / 1e9;
        if (elapsed >= 1.0) {
            const uint64_t done = web.batch_done;
            if (done >= speed_bytes && (uploading || done > speed_bytes)) {
                const double sample = (double)(done - speed_bytes) / elapsed;
                if (sample < 5e8) /* a skipped file jumps the count: not a speed */
                    speed = speed > 0.0 ? speed * 0.7 + sample * 0.3 : sample;
            } else if (!uploading) {
                speed = 0.0;
            }
            speed_bytes = done;
            speed_at = now;
            ++drawn_web; /* redraw with the new speed */
        }
        /* Repaint at most twice a second (a 4K repaint in software takes CPU the uploads need), at once for a
         * button or a file check; send the display a frame only after a repaint, else one a second. */
        const double since_draw = (double)(now.tv_sec - last_draw.tv_sec) + (double)(now.tv_nsec - last_draw.tv_nsec) / 1e9;
        const double since_shown = (double)(now.tv_sec - last_shown.tv_sec) + (double)(now.tv_nsec - last_shown.tv_nsec) / 1e9;
        const bool urgent = files.generation != drawn_files || starting || emulator_changed;
        bool repainted = false;
        if ((web.seq != drawn_web && since_draw >= 0.5) || urgent) {
            repainted = true;
            last_draw = now;
            drawn_web = web.seq;
            drawn_files = files.generation;
            const PokopiaSetupView view = {
                .version = POKOPIA_PORT_VERSION, .exefs = files.exefs, .romfs = files.romfs, .ok = files.ok,
                .why = files.why, .address = web.address, .code = web.code, .connected = web.connected,
                .uploading = web.uploading, .current = web.current, .file_done = web.file_done,
                .file_size = web.file_size, .batch_done = web.batch_done, .batch_size = web.batch_size,
                .files_done = web.files_done, .files_total = web.files_total, .speed = speed, .message = web.message,
                .confirm_cross = settings.confirm == POKOPIA_CONFIRM_CROSS, .starting = starting,
                .save_offer = emulator.line, .save_button = emulator.button,
            };
            pokopia_setup_draw(&view, pixels, extent.width, extent.height, bgra);
            pokopia_live_present_menu_flush(&live);
        }
        if (repainted || since_shown >= 1.0) {
            last_shown = now;
            const VkResult shown = pokopia_live_present_show_menu(&live, UINT64_C(1000000000));
#if defined(__PROSPERO__)
            static bool dismissed; /* the PS5's launch screen (sce_sys/pic0.dds) goes once this screen is up */
            if (!dismissed && (shown == VK_SUCCESS || shown == VK_SUBOPTIMAL_KHR)) {
                extern int sceSystemServiceHideSplashScreen(void);
                sceSystemServiceHideSplashScreen();
                dismissed = true;
            }
#endif
            if (shown != VK_SUCCESS && shown != VK_SUBOPTIMAL_KHR && shown != VK_NOT_READY) {
                char line[80];
                snprintf(line, sizeof line, "the display stopped (%d)", (int)shown);
                note(line);
                break;
            }
        }
        if (starting)
            break;
        sceKernelUsleep(50000);
    }

    pokopia_setup_web_stop(); /* also stops the FTP server the screen started */
    /* "Restart game": a fresh start of the title, which then finds the files. "Restarting..." is on screen; the
     * payload closes this game within a few seconds. If it cannot be sent, or nothing happens, start here. */
    if (starting && pokopia_setup_relaunch()) {
        note("restarting the game (payload sent to the ELF loader)");
        for (int i = 0; i < 150; ++i) {
            pokopia_live_present_show_menu(&live, UINT64_C(1000000000));
            sceKernelUsleep(100000);
        }
        note("the game was not restarted: starting it here");
    }
    if (pad >= 0)
        hzn_hid_ps4_close(pad);
    /* the game opens its own device: close everything this screen made */
    pokopia_live_present_close(&live);
    pokopia_vk_command_buffer_close(&adapter, command);
    pokopia_vk_close(&adapter);
    note(starting ? "starting the game" : "leaving the setup screen");
    return starting;
}

#endif /* POKOPIA_GAME_MODULE */
