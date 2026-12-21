/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ps4-pcm-native.h"

#include <orbis/AudioOut.h>
#include <orbis/UserService.h>

#include <cstdio>
#include <cstring>

namespace ps4_pcm_native {

/* Controller speaker: sounds the game routes to the DualSense (the "calling for attention" alert) come from
 * pokopia_padspk_pull, filled on the sound engine's render thread. The port opens the first time there is
 * something to play and then plays every block (silence between sounds) so the speaker stays in step. */
extern "C" int pokopia_padspk_pull(int16_t *out, uint32_t frames);
extern "C" void pokopia_mods_audio_mix(int16_t *out, uint32_t frames); /* 1.5.0: mods' sound (gfx-bridge/mods_audio.c) */

static int32_t pad_port;
static int32_t main_port;
static int16_t pad_block[BlockFrames];

static void pad_log(const char *what, int32_t user, int32_t result) {
    if (FILE *log = std::fopen("/data/pokopia/padspk-log.txt", "a")) {
        std::fprintf(log, "%s user=%#x result=%#x\n", what, static_cast<unsigned>(user), static_cast<unsigned>(result));
        std::fclose(log);
    }
}

static void pad_open() {
    static int tries;
    if (pad_port > 0 || tries >= 3) {
        return;
    }
    ++tries;
    int32_t user = -1;
    int32_t found = sceUserServiceGetForegroundUser(&user);
    if (found < 0 || user < 0) {
        found = sceUserServiceGetInitialUser(&user);
    }
    const int32_t port = sceAudioOutOpen(user, ORBIS_AUDIO_OUT_PORT_TYPE_PADSPK, 0, BlockFrames, SampleRate,
        ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_MONO);
    pad_log("open PADSPK", user, port);
    if (port > 0) {
        pad_port = port;
    }
}

int32_t Open() {
    const int32_t user = sceUserServiceInitialize(nullptr);
    if (user < 0 && static_cast<uint32_t>(user) != ORBIS_USER_SERVICE_ERROR_ALREADY_INITIALIZED) {
        return user;
    }
    const int32_t init = sceAudioOutInit();
    if (init < 0 && static_cast<uint32_t>(init) != ORBIS_AUDIO_OUT_ERROR_ALREADY_INIT) {
        return init;
    }
    const int32_t port = sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0,
        BlockFrames, SampleRate, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (port > 0) {
        main_port = port;
    }
    return port == 0 ? static_cast<int32_t>(ORBIS_AUDIO_OUT_ERROR_INVALID_PORT) : port;
}

int32_t Submit(int32_t port, const int16_t *samples) {
    if (port == main_port) {
        const int active = pokopia_padspk_pull(pad_block, BlockFrames);
        if (active && pad_port <= 0) {
            pad_open();
        }
        if (pad_port > 0) {
            const int32_t result = sceAudioOutOutput(pad_port, pad_block);
            static int logged;
            if (result < 0 && logged++ < 5) {
                pad_log("output PADSPK", 0, result);
            }
        }
    }
    if (port == main_port && samples) { /* 1.5.0: mods' sound added to the game's (nothing to do while there is none) */
        static int16_t mixed[BlockFrames * 2];
        std::memcpy(mixed, samples, sizeof mixed);
        pokopia_mods_audio_mix(mixed, BlockFrames);
        return sceAudioOutOutput(port, mixed);
    }
    return sceAudioOutOutput(port, samples);
}

/* This is the completion barrier used in OpenOrbis's audio-wav sample. */
int32_t Wait(int32_t port) { return sceAudioOutOutput(port, nullptr); }

int32_t Close(int32_t port) {
    if (port == main_port && pad_port > 0) {
        sceAudioOutClose(pad_port);
        pad_port = 0;
    }
    return sceAudioOutClose(port);
}

}  // namespace ps4_pcm_native
