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

/* Remember this run's log file (toolchain/main.c), and start the reporting thread: PORT_REPORT_AT_BOOT in telemetry.c. */
void pokopia_telemetry_set_log(const char *log_path);

/* Called by the present loop for every frame shown. Starts the reporting thread after 30 seconds of frames if it is
 * not running yet. */
void pokopia_telemetry_frame(void);

/* Diagnostics (telemetry_diagnostics.h). None of these do any I/O or wait. */
void port_report_consent(int enabled);        /* "Send anonymous logs" as it is now */
void port_report_present(unsigned target);    /* a game frame was shown; the frame rate expected of it, 0 not to judge it */
void port_report_missing(const char *hash, unsigned stage); /* a shader the shader pack does not have */

/* Frames shown so far and the last one-second FPS sample (set by the present loop). */
extern volatile uint64_t pokopia_telemetry_frames;
extern volatile double pokopia_telemetry_fps;
extern volatile double pokopia_telemetry_fg_fps;

/* The GPU the graphics driver reports (vk_adapter.c): sent with the console model. */
void pokopia_telemetry_set_gpu(const char *name, uint32_t vendor_id, uint32_t device_id);

/* The newest notice from the server (ASCII); pokopia_notice_seq changes when a new one should show. */
extern char pokopia_notice_text[128];
extern volatile unsigned pokopia_notice_seq;

/* Port settings > Updates: the newest release on GitHub (asked of the reports' server with only the
 * project and version, while "Send anonymous logs" is on). State: checking, up to date, update
 * available, could not check, or off (reports are off, so nothing is asked); the text is valid once
 * the state is current or available. pokopia_update_seq changes whenever the state does. */
enum { POKOPIA_UPDATE_CHECKING, POKOPIA_UPDATE_CURRENT, POKOPIA_UPDATE_AVAILABLE, POKOPIA_UPDATE_FAILED,
       POKOPIA_UPDATE_OFF };
extern char pokopia_update_latest[24];
extern char pokopia_update_notes[2600];
extern volatile unsigned pokopia_update_state;
extern volatile unsigned pokopia_update_seq;
extern const char pokopia_port_version[];

/* Save requests (docs/TELEMETRY.md "Save requests"): the maintainer can ask one player, from the dashboard, for a
 * copy of their save to reproduce a bug where they are. When the server's answer carries one this player was not
 * asked about yet, pokopia_save_request is set to its id, pokopia_save_message to the text to show, and
 * pokopia_save_request_seq changes; the present loop then asks the player (loader_native.c) and passes the answer
 * to pokopia_save_request_answer. Only on yes are the game's save files sent (not the PS5 profile name). */
extern volatile long pokopia_save_request;
extern char pokopia_save_message[208];
extern volatile unsigned pokopia_save_request_seq;
void pokopia_save_request_answer(long request, int yes);

/* The game stopped (loader_native.c stop): reported as "stopped" with the reason. */
void pokopia_telemetry_stopped(const char *reason);

/* From the fatal signal handler, just before the process ends: one last report, with the end
 * of the log, if reporting is on. Uses no locks or allocation. closing: the player closed the
 * game (SIGTERM) rather than a crash. */
void pokopia_telemetry_final(int closing, int signal_number);

#ifdef __cplusplus
}
#endif
#endif
