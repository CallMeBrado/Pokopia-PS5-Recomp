/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_BOOT_H
#define POKOPIA_BOOT_H

#include <nxrecomp/ctx.h>
#include <stdbool.h>
#include <stdio.h>
#include "../ps5/game-api/pokopia_game_api.h"

/* Process metadata from the game's NPDM, provided by the game module. */
#define POKOPIA_MAIN_PRIORITY (pokopia_game->main_priority)
#define POKOPIA_MAIN_CORE (pokopia_game->main_core)
#define POKOPIA_MAIN_STACK_SIZE (pokopia_game->main_stack_size)
#define POKOPIA_CORE_MASK (pokopia_game->core_mask)
#define POKOPIA_PRIORITY_MASK (pokopia_game->priority_mask)
#define POKOPIA_SYSTEM_RESOURCE_SIZE (pokopia_game->system_resource_size)

#define POKOPIA_BOOT_HEAP_BASE UINT64_C(0x7800000000)
#define POKOPIA_BOOT_STACK_REGION UINT64_C(0x7c00000000)
#define POKOPIA_BOOT_STACK_REGION_SIZE UINT64_C(0x100000000)
#define POKOPIA_BOOT_STACK_BASE UINT64_C(0x7c00010000)
#define POKOPIA_BOOT_STACK_SIZE POKOPIA_MAIN_STACK_SIZE
#define POKOPIA_BOOT_TLS_BASE UINT64_C(0x7e00000000)
#define POKOPIA_BOOT_TLS_SIZE 0x4000u
#define POKOPIA_BOOT_TCB_BASE (POKOPIA_BOOT_TLS_BASE + POKOPIA_BOOT_TLS_SIZE)
#define POKOPIA_BOOT_THREAD_HANDLE 0x10000u
#define POKOPIA_BOOT_WORKER_HANDLE 0x20000u
#define POKOPIA_BOOT_WORKER_STACK UINT64_C(0x7e00010000)
#define POKOPIA_BOOT_WORKER_TLS UINT64_C(0x7e00020000)
#define POKOPIA_BOOT_WORKER_TLS_STRIDE 0x10000u

bool pokopia_boot_init(FILE *log, uint64_t mapped_bytes);
bool pokopia_boot_check_heap(FILE *log);
uint64_t pokopia_boot_heap_size(void);
#ifdef POKOPIA_GFX
enum { POKOPIA_RENDER_NATIVE_WIDTH = 1920, POKOPIA_RENDER_NATIVE_HEIGHT = 1080 };
bool pokopia_boot_render_override(uint32_t *width, uint32_t *height);
#endif
#ifdef POKOPIA_SPARSE_HEAP
void pokopia_boot_report_heap(FILE *log, const char *phase);
#endif
bool pokopia_boot_release_heap(FILE *log);
bool pokopia_boot_svc(Ctx *cpu, uint32_t number, FILE *log);
bool pokopia_boot_sample_clocks(uint64_t *tick_ns, int64_t *utc_ns);
uint64_t pokopia_boot_monotonic_ns(void);
typedef void (*PokopiaBootEntry)(Ctx *);
PokopiaBootEntry pokopia_boot_lookup(uint64_t address);
bool pokopia_boot_dispatch(Ctx *cpu, uint64_t address);
uint64_t pokopia_boot_import(uint32_t id, const char **name);

#endif
