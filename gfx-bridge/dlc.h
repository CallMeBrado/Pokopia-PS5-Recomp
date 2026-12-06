/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Add-on content (DLC) from the player's own decrypted .nsp. Port settings > DLC imports every .nsp in
 * /data/pokopia/dlc/: each add-on's RomFS goes to /data/pokopia/aoc/<ID>.romfs, which the game then sees
 * (aoc:u lists it at the next start) and reads (fsp-srv OpenDataStorageByDataId). The checks follow
 * Recompia's launcher/src-tauri/src/nsp.rs (GPL-3.0-or-later): a decrypted data NCA of this game whose
 * first section is a RomFS under an IVFC tree. */
#ifndef POKOPIA_DLC_H
#define POKOPIA_DLC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define POKOPIA_DLC_DROP "/data/pokopia/dlc"
#define POKOPIA_DLC_STORE "/data/pokopia/aoc"
/* The game's add-on ids: its program id + 0x1000 + index (index 1: Bubbly Basin). */
#define POKOPIA_AOC_BASE_ID UINT64_C(0x0400A3A01EE4D000)

enum { POKOPIA_DLC_MAX = 16 };

typedef struct {
    uint64_t id;
    uint64_t size;
} PokopiaDlc;

/* The installed add-ons (read at start; Port settings asks again after an import). */
unsigned pokopia_dlc_scan(void);
unsigned pokopia_dlc_count(void);
const PokopiaDlc *pokopia_dlc_at(unsigned i);
const PokopiaDlc *pokopia_dlc_find(uint64_t id);
/* Bytes of an installed add-on's RomFS. */
bool pokopia_dlc_read(uint64_t id, uint64_t offset, void *out, size_t size);

/* Imports every .nsp in the drop folder. Returns the add-ons installed (0 when none); message tells the player
 * what happened in one or two short sentences. */
int pokopia_dlc_import(char *message, size_t room);

/* The same check and copy for one .nsp (the PC test runs this): add-ons installed, or -1 with message. */
int pokopia_dlc_import_file(const char *nsp_path, const char *store, char *message, size_t room);

#endif
