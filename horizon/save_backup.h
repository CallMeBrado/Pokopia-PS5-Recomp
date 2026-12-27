/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_HORIZON_SAVE_BACKUP_H
#define POKOPIA_HORIZON_SAVE_BACKUP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* 1.5.1, issue #19: copies of the save the player can go back to, in <save root>/backups/<date>_<time> (UTC), each
 * holding G00, S00, ... as the save does. One is made when the game starts and, while it is saving, every half hour;
 * the three newest are kept and the newest of each of four days before. A save the game could not read is not copied. */
enum { HZN_BACKUP_NAME = 24, HZN_BACKUPS_LISTED = 16 };

/* Does a restore asked for in the last run, then starts the first backup. Before the game's first save access. */
void hzn_save_backup_start(const char *root, uint64_t uid_hi, uint64_t uid_lo, FILE *log);
/* After each commit: starts a backup when one is due. */
void hzn_save_backup_commit(void);
/* The backups, newest first; returns how many. */
unsigned hzn_save_backup_list(char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME]);
/* "Dec 22, 21:05", in the console's time zone. */
void hzn_save_backup_label(const char *name, char *out, size_t room);
/* Has the next start put this backup in place of the save (which is backed up first). */
bool hzn_save_backup_request(const char *name);
/* True once when the save was found damaged at the start. */
bool hzn_save_backup_damaged(void);
/* False when the player's file in a folder like G00 is cut short or fails its checksum. */
bool hzn_save_folder_whole(const char *account);

/* 1.5.3: a Pokopia save from a Switch 2 emulator on this PS5 (Mariachii, ProsperoEden). It is found by the game's own
 * files (G00/CMNDAT.BIN) in the emulator's save folders, copied to <save root>/import, and put in place of the save by
 * the next hzn_save_backup_start, as a restore is: the save replaced stays as a backup. The emulator's files are only
 * read. */
enum { HZN_IMPORTS_LISTED = 8 };
typedef struct {
    char folder[512];  /* holds G00, S00, ... */
    char from[40];     /* "Mariachii", "Mariachii profile 2", "ProsperoEden" */
    time_t played;     /* when the game last saved */
    unsigned version;  /* the game's own number in the save: 381 is 2.0.1, 600 is 3.0.0 */
} HznFoundSave;
/* The saves found, the last played first; looked up again after a few seconds. */
unsigned hzn_save_import_list(HznFoundSave found[HZN_IMPORTS_LISTED]);
/* "Dec 26, 21:05", in the console's time zone. */
void hzn_save_import_when(const HznFoundSave *save, char *out, size_t room);
/* The running game ("3.0.0"), so that a save from a newer one is refused. Before hzn_save_backup_start. */
void hzn_save_import_game(const char *game_version);
/* Copies it to root/import for the next start. False with the reason when it can't be used. */
bool hzn_save_import_request(const char *root, const HznFoundSave *save, char *why, size_t room);
void hzn_save_import_cancel(const char *root);
/* What the last start did with a requested save, once: a line for the player. */
bool hzn_save_import_result(char *out, size_t room);
/* At the first start without a save, when there is one to copy: true once, with it. */
bool hzn_save_import_offer(HznFoundSave *save);
/* The player said no: hzn_save_import_offer doesn't ask again. */
void hzn_save_import_decline(void);

#endif
