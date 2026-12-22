/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.1, issue #17: where the port keeps its data (saves, settings, mods, logs). The code names it /data/pokopia
 * everywhere; with "Data folder: Game's folder" (Port settings > System) those files are in /app0/pokopia-data, the
 * title's own folder, so everything is on the drive the game is on. The file calls are redirected at link time
 * (--wrap, ps5/build/winbuild.py and link-title.sh). */
#ifndef POKOPIA_DATA_ROOT_H
#define POKOPIA_DATA_ROOT_H

#include <stdbool.h>
#include <stdio.h>

#ifdef __PROSPERO__
/* Not redirected by the linker: wrapped, these two come out as exports, which the title format has none of. Files that
 * use them include this header after the system's. */
struct stat;
int pokopia_data_access(const char *path, int mode);
int pokopia_data_lstat(const char *path, struct stat *out);
#define access(path, mode) pokopia_data_access(path, mode)
#define lstat(path, out) pokopia_data_lstat(path, out)
#endif

/* First thing in main, before any file of ours is opened: finishes a switch asked for in the menu and picks the folder. */
void pokopia_data_root_init(void);
/* One line for the log on what init did. */
void pokopia_data_root_log(FILE *log);
/* What a finished or failed switch has to say to the player; NULL when nothing. */
const char *pokopia_data_root_notice(void);
bool pokopia_data_in_title(void);
/* Asks for the other folder at the next start. False with the reason when the title's folder can't be written. */
bool pokopia_data_switch(char *why, size_t room);

#endif
