/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The first-launch setup screen: shown when the game files are missing or wrong, before the game starts. It
 * draws on its own Vulkan device (closed again before the game opens its own), says what is missing, and runs
 * the setup web page (gfx-bridge/setup_web.c) so the player can send the exefs and romfs folders, or a save,
 * from a computer. Returns when the files check out and the player presses Start (true), or false when the
 * screen could not be shown (the caller then waits as before). */
#ifndef POKOPIA_SETUP_SCREEN_H
#define POKOPIA_SETUP_SCREEN_H

#include <stdbool.h>
#include <stdio.h>

bool pokopia_setup_run(FILE *log);

#endif
