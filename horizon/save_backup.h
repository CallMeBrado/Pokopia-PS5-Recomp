/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_HORIZON_SAVE_BACKUP_H
#define POKOPIA_HORIZON_SAVE_BACKUP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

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

#endif
