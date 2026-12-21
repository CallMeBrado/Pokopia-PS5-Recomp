/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_GFX_BRIDGE_ROMFS_H
#define POKOPIA_GFX_BRIDGE_ROMFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    const char *path;
    uint64_t file_offset;
    size_t bytes;
} HznRomfsPayload;

uint64_t hzn_romfs_size(void);
bool hzn_romfs_verify(const char *root);
bool hzn_romfs_verify_logged(const char *root, FILE *log);
bool hzn_romfs_read(const char *root, uint64_t offset, void *destination, size_t bytes);

/* On success, describe the first loose-file span copied by the read, if any.
 * Header, metadata and padding do not produce a payload record. */
bool hzn_romfs_read_payload(const char *root, uint64_t offset, void *destination, size_t bytes,
                            HznRomfsPayload *first);

/* 1.5.0: Modtopia data mods. The game's RomFS folder in use (set by hzn_fsp_init). */
extern const char *hzn_romfs_root;
/* Lays files of the roots (index 0 first) over the game's RomFS: returns how many game files are served from them
 * (0: none, -1: out of memory). Once, before the game reads its RomFS. */
int hzn_romfs_overlay(const char *const *roots, size_t root_count, FILE *log);
/* A game file by its RomFS path, for patches: its size (-1: none) and n bytes of it from offset (how many, -1: error). */
int64_t hzn_romfs_file_size(const char *path);
int64_t hzn_romfs_file_read(const char *path, uint64_t offset, void *buffer, uint64_t n);

#endif
