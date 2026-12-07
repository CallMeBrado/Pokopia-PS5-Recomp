/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The setup screen's web page: on a PC on the same network the player opens http://<PS5>:<port>, types the
 * uploads the game files (a .nup, or the exefs and romfs folders of the 2.0.1 dump), the DLC .nsp or a save (the
 * folder holding G00, S00 and B00). There is no code: the page is open to the home network only while the setup
 * screen is up. One client at a time. Files land as <name>.part and are renamed when complete, so a cut upload never
 * looks finished; a file already there with the same size is skipped, so an upload can be resumed. */
#ifndef POKOPIA_SETUP_WEB_H
#define POKOPIA_SETUP_WEB_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const char *game_root;  /* exefs/ and romfs/ go below this (made when missing) */
    const char *save_stage; /* an uploaded save goes here (G00/, S00/, B00/) until it is applied */
    const char *dlc_root;   /* uploaded DLC .nsp files land here */
    /* Called on the server's thread: install the uploaded DLC; returns the add-ons installed, message for the page. */
    int (*install_dlc)(void *opaque, char *message, unsigned room);
    /* Called on the server's thread: what the page shows about the game files ("" when they are fine). */
    void (*check_game)(void *opaque, bool *exefs, bool *romfs, bool *ok, char *why, unsigned why_size);
    /* Called on the server's thread: install the staged save (back up the current one first); 0 or a message. */
    const char *(*apply_save)(void *opaque);
    void *opaque;
} PokopiaSetupWebConfig;

/* What the setup screen draws, written by the server's thread. */
typedef struct {
    char address[64]; /* http://192.168.1.50:8080, or "" when the network is down */
    char code[8];
    volatile int connected;  /* a browser signed in with the code */
    volatile int uploading;
    char current[160];       /* the file being received */
    volatile uint64_t file_done, file_size;
    volatile uint64_t batch_done, batch_size; /* this upload as the page announced it */
    volatile unsigned files_done, files_total;
    char message[200];       /* the last thing worth telling the player */
    unsigned ftp_port;       /* the console's FTP server the uploads are written through (0: written directly) */
    bool ftp_started;        /* that FTP server is the bundled one, started for the setup screen */
    volatile unsigned seq;   /* changes whenever something above does */
} PokopiaSetupWebState;

bool pokopia_setup_web_start(const PokopiaSetupWebConfig *config, PokopiaSetupWebState *state);
void pokopia_setup_web_stop(void);
/* Has the ELF loader close this game and open it again (ps5/relaunch); false when it cannot be asked. */
bool pokopia_setup_relaunch(void);

#endif
