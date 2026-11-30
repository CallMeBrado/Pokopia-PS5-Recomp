/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Game-module side of the runtime/game interface (pokopia_game_api.h).
 *
 * This file is ours; it holds no game data itself. It is compiled together with the
 * tables the builder generates from the player's dump and becomes part of the game
 * module, never of a published runtime build. The include paths below are the
 * generators' output locations.
 */
#include "pokopia_game_api.h"

#include "../../cpu-probe/generated/lift-7700000000/funcs.h"
#include "../../gfx-bridge/sdk-graphics.inc"
#include "../../loader-probe/generated/process.inc"

#ifndef POKOPIA_GAME_VERSION
#define POKOPIA_GAME_VERSION "2.0.1 (655360)"
#endif

extern "C" {
extern const NxModule nxmod_main, nxmod_sdk, nxmod_subsdk0;
extern const uint32_t nxmod_main_abi, nxmod_sdk_abi, nxmod_subsdk0_abi;
extern const PokopiaGameExports pokopia_game_exports;
}

static const PokopiaGameModule game_modules[] = {
#include "../../loader-probe/generated/layout.inc"
};

static const PokopiaGameRtldFunction game_rtld_functions[] = {
#include "../../loader-probe/generated/rtld_functions.inc"
};

typedef PokopiaGameRomfsFile RomfsExtent;
#include "../../gfx-bridge/generated/romfs-layout.inc"

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

extern "C" __attribute__((visibility("default"))) const PokopiaGameExports pokopia_game_exports = {
    .api_version = POKOPIA_GAME_API_VERSION,
    .size = sizeof(PokopiaGameExports),
    .game_version = POKOPIA_GAME_VERSION,

    .module_main = &nxmod_main,
    .module_sdk = &nxmod_sdk,
    .module_subsdk0 = &nxmod_subsdk0,
    .abi_main = &nxmod_main_abi,
    .abi_sdk = &nxmod_sdk_abi,
    .abi_subsdk0 = &nxmod_subsdk0_abi,

    .modules = game_modules,
    .module_count = COUNT(game_modules),

    .rtld_entry = f_7700000000,
    .rtld_functions = game_rtld_functions,
    .rtld_function_count = COUNT(game_rtld_functions),

    .sdk_start =
#include "../../loader-probe/generated/sdk_start.inc"
    ,
    .nv_initialize = POKOPIA_NV_INITIALIZE,
    .nv_initialize_default = POKOPIA_NV_INITIALIZE_DEFAULT,
    .nv_initialize_devtools = POKOPIA_NV_INITIALIZE_DEVTOOLS,
    .thread_create = POKOPIA_THREAD_CREATE,
    .thread_destroy = POKOPIA_THREAD_DESTROY,
    .gs_flag = POKOPIA_GS_FLAG,
    .nv_driver_slot = POKOPIA_NV_DRIVER_SLOT,

    .main_priority = POKOPIA_MAIN_PRIORITY,
    .main_core = POKOPIA_MAIN_CORE,
    .main_stack_size = POKOPIA_MAIN_STACK_SIZE,
    .core_mask = POKOPIA_CORE_MASK,
    .priority_mask = POKOPIA_PRIORITY_MASK,
    .system_resource_size = POKOPIA_SYSTEM_RESOURCE_SIZE,

    .romfs_table_start = romfs_table_start,
    .romfs_header = romfs_header,
    .romfs_header_size = sizeof romfs_header,
    .romfs_tables = romfs_tables,
    .romfs_tables_size = sizeof romfs_tables,
    .romfs_files = romfs_files,
    .romfs_file_count = ROMFS_FILE_COUNT,
};

#ifndef POKOPIA_GAME_MODULE
/* Static build: the eboot links the game in, so the runtime reads it directly. */
extern "C" const PokopiaGameExports *pokopia_game = &pokopia_game_exports;
#endif
