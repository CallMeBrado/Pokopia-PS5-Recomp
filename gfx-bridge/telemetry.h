/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Anonymous reports to the maintainer's log server (docs/TELEMETRY.md): whether the game is
 * running, the port version, the run's log and a small screenshot now and then. On by default;
 * "Send anonymous logs" in Port settings turns it off (port_settings.h anonymous_logs). */
#ifndef POKOPIA_TELEMETRY_H
#define POKOPIA_TELEMETRY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Remember this run's log file (toolchain/main.c). Starts nothing: start-up stays as it was
 * before the reports existed (no extra thread while the game boots and builds its shaders). */
void pokopia_telemetry_set_log(const char *log_path);

/* Called by the present loop for every frame shown; the reporting thread starts once frames
 * have been shown for 30 seconds, well after the game's start-up burst of thread creation. */
void pokopia_telemetry_frame(void);

/* Frames shown so far and the last one-second FPS sample (set by the present loop). */
extern volatile uint64_t pokopia_telemetry_frames;
extern volatile double pokopia_telemetry_fps;

/* The GPU the graphics driver reports (vk_adapter.c): sent with the console model. */
void pokopia_telemetry_set_gpu(const char *name, uint32_t vendor_id, uint32_t device_id);

/* The game stopped (loader_native.c stop): reported as "stopped" with the reason. */
void pokopia_telemetry_stopped(const char *reason);

/* From the fatal signal handler, just before the process ends: one last report, with the end
 * of the log, if reporting is on. Uses no locks or allocation. closing: the player closed the
 * game (SIGTERM) rather than a crash. */
void pokopia_telemetry_final(int closing);

#ifdef __cplusplus
}
#endif
#endif
