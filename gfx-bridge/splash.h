/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The launch splash (gfx-bridge/splash.c). */
#ifndef POKOPIA_SPLASH_H
#define POKOPIA_SPLASH_H

#include "live_present.h"

#include <stdbool.h>
#include <stdio.h>

/* Shows the built-in launch picture, scaled to the display; true when it was presented. Its panel stays open: present
 * it again with pokopia_live_present_splash_show, and close it with pokopia_live_present_splash_close. */
bool pokopia_splash_show(PokopiaLivePresent *live, FILE *log);

#endif
