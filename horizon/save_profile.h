/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_HORIZON_SAVE_PROFILE_H
#define POKOPIA_HORIZON_SAVE_PROFILE_H

/* 1.3.5: one save per PS5 profile. The game always plays as the one offline Switch user (account_identity.h), so
 * the profile picks the save root instead: /data/pokopia/save-r40/profiles/<PS5 user id>, holding account/ as the
 * single save-r40 root did before. A save left in the old place (save-r40/account: older versions, or copied there
 * by hand) moves to the first profile without a save that starts the game. */
#define POKOPIA_SAVE_TOP "/data/pokopia/save-r40"

/* The save root of the profile that started the game (worked out once); the old shared root if the console
 * reports no user. */
const char *pokopia_save_root(void);
/* One line on what pokopia_save_root found, for the log. */
const char *pokopia_save_profile_note(void);

#endif
