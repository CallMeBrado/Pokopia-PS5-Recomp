/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The interface between the Pokopia runtime and the game module.
 *
 * The runtime (eboot.bin) holds no game code or game-derived data. Everything that
 * comes from the player's dump lives in the game module: the recompiled main, sdk and
 * subsdk0 modules, the recompiled rtld, and the tables generated from the dump
 * (module layout, rtld entry points, SDK addresses, process metadata, RomFS index).
 *
 * The game module exports one object, `pokopia_game_exports`, a PokopiaGameExports.
 * The runtime reads every game-derived value through `pokopia_game`, which points at it:
 *   - static build (the eboot links the game in, as before): set at compile time;
 *   - module build: set by pokopia_game_load() from /app0/game/... (game_loader.c).
 *
 * The game module imports exactly the functions listed in POKOPIA_GAME_IMPORTS from
 * the runtime, resolved by name when it is loaded.
 *
 * Raise POKOPIA_GAME_API_VERSION whenever this struct, the import list or the meaning
 * of a field changes: a game module built for another version is refused, and the
 * player rebuilds it with the matching builder.
 */
#ifndef POKOPIA_GAME_API_H
#define POKOPIA_GAME_API_H

#include <nxrecomp/ctx.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define POKOPIA_GAME_API_VERSION 1u
#define POKOPIA_GAME_EXPORTS_SYMBOL "pokopia_game_exports"

/* What the game module imports from the runtime (name, then nothing else: the
 * loader binds each to the runtime's own function of that name). */
#define POKOPIA_GAME_IMPORTS(X) \
    X(guest_svc) X(guest_mrs) X(guest_trap) X(call_indirect) X(host_import) \
    X(nx_catch_call) X(nx_hook_entry) X(nx_site_inline) X(nx_site_midhook) X(stx_diag) \
    X(pokopia_frame_limit_bits) X(memcpy) X(memset) X(__cxa_guard_acquire) X(__cxa_guard_release) \
    X(strcmp) X(inflate_fast) /* native inflate (ps5/build/native-inflate.h): zlib from the RADV archive */

typedef struct {
    uint64_t start, end;
    uint32_t state, permission;
} PokopiaGameSegment;

/* One guest module image (modules/<name>.bin) and where it is mapped. */
typedef struct {
    const char *name;
    uint64_t base;
    size_t image_size, memory_size;
    PokopiaGameSegment segments[3];
} PokopiaGameModule;

/* A recompiled rtld entry point. */
typedef struct {
    uint64_t address;
    void (*function)(Ctx *);
} PokopiaGameRtldFunction;

/* A loose RomFS file: where it sits in the virtual RomFS image, and its path. */
typedef struct {
    uint64_t offset, bytes;
    const char *path;
} PokopiaGameRomfsFile;

typedef struct {
    uint32_t api_version;
    uint32_t size; /* sizeof(PokopiaGameExports) the module was built with */
    const char *game_version; /* e.g. "2.0.1 (655360)" */

    /* Recompiled guest modules (nxrecomp descriptors and their ABI tags). */
    const NxModule *module_main, *module_sdk, *module_subsdk0;
    const uint32_t *abi_main, *abi_sdk, *abi_subsdk0;

    /* Guest module layout (loader-probe/generated/layout.inc). */
    const PokopiaGameModule *modules;
    size_t module_count;

    /* Recompiled rtld (cpu-probe/generated/rtld_*.c, rtld_functions.inc). */
    void (*rtld_entry)(Ctx *);
    const PokopiaGameRtldFunction *rtld_functions;
    size_t rtld_function_count;

    /* SDK addresses (sdk_start.inc, gfx-bridge/sdk-graphics.inc). */
    uint64_t sdk_start;
    uint64_t nv_initialize, nv_initialize_default, nv_initialize_devtools;
    uint64_t thread_create, thread_destroy, gs_flag, nv_driver_slot;

    /* Process metadata from the NPDM (loader-probe/generated/process.inc). */
    uint32_t main_priority, main_core;
    uint64_t main_stack_size, core_mask, priority_mask, system_resource_size;

    /* RomFS index (gfx-bridge/generated/romfs-layout.inc); file contents stay on disk. */
    uint64_t romfs_table_start;
    const uint8_t *romfs_header;
    size_t romfs_header_size;
    const uint8_t *romfs_tables;
    size_t romfs_tables_size;
    const PokopiaGameRomfsFile *romfs_files;
    size_t romfs_file_count;
} PokopiaGameExports;

/* The game currently in use. Never NULL once the runtime's main() has started the
 * boot (static build: always; module build: after a successful pokopia_game_load). */
extern const PokopiaGameExports *pokopia_game;

/* Folder with the game package's modules/, shaders/ and optional romfs/ (runtime side). */
extern const char *pokopia_game_dir;

/* The port's own files in a store title (pokopia-game.elf, shaders/). Not in a full title: the runtime then
 * falls back to the game folder's shaders/. */
#define POKOPIA_PORT_DIR "/app0/port"

#ifdef POKOPIA_GAME_MODULE
/* Where the store's folder setup puts game packages: one folder per package,
 * each with pokopia-game.elf, modules/, shaders/ and optionally romfs/. */
#define POKOPIA_GAME_PACKAGE_ROOT "/app0/game"
#define POKOPIA_GAME_MODULE_FILE "pokopia-game.elf"
#define POKOPIA_GAME_MODULE_FILE_300 "pokopia-game-300.elf" /* the shipped module for game 3.0.0 */
#include <stdbool.h>
#include <stdio.h>
/* Pick the newest package in POKOPIA_GAME_PACKAGE_ROOT that loads and matches this
 * runtime, load it and set pokopia_game and pokopia_game_dir. On failure, logs the
 * reason, shows it as a system notification and returns false. */
bool pokopia_game_boot(FILE *log);
/* The first-launch setup screen (gfx-bridge/setup_screen.c) stores the dump here; the game looks here first. */
#define POKOPIA_SETUP_GAME_ROOT "/data/pokopia/game"
/* Port settings > Game files leaves this; the next start opens the setup screen even with the game files in place. */
#define POKOPIA_SETUP_REQUEST "/data/pokopia/setup.req"
/* Written when an upload of the game files finishes and removed when one starts: the setup folder is used only
 * with it, so a cut upload never hides the files in /app0/game. */
#define POKOPIA_SETUP_GAME_COMPLETE POKOPIA_SETUP_GAME_ROOT "/.complete"
/* The setup screen's check: exefs and romfs found (in either place), and ok when the exefs is the 2.0.1 build;
 * why says what is wrong (empty when ok). */
bool pokopia_game_dump_check(bool *exefs, bool *romfs, char *why, size_t why_size);
/* Load a game module ELF (ET_DYN) into direct memory, bind its imports to the
 * runtime, run its initializers and set pokopia_game. On failure returns false and
 * writes a one-line reason to `error`. */
#include <stdbool.h>
bool pokopia_game_load(const char *path, char *error, size_t error_size);

/* The game module that ships with the store release (no PC builder needed). It runs
 * on the player's own dump files, put in POKOPIA_GAME_PACKAGE_ROOT by RecompStore's
 * "Your game files" slots or by FTP: exefs/ (the update's plain NSOs) and romfs/. */
/* Set by pokopia_game_boot when the shipped module is used: the folders holding the
 * player's exefs (module images come from its NSOs, not modules/<name>.bin) and romfs.
 * NULL with a builder-made package. */
extern const char *pokopia_game_exefs_dir;
extern const char *pokopia_game_romfs_dir;
/* Module `name`'s memory image (as loader-probe/prepare.py makes modules/<name>.bin)
 * from <pokopia_game_exefs_dir>/<name>: checks the file is the exact build the
 * module was made from, decompresses its segments into `image` (image_size bytes,
 * zero-filled between segments). false, with the reason in `log`, otherwise. */
bool pokopia_nso_image(const char *name, void *image, size_t image_size, FILE *log);
#endif

#ifdef __cplusplus
}
#endif

#endif
