/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: sound from Modtopia mods (API 0.5): PCM16 stereo at 48 kHz per voice, kept in a ring each and added to the
 * game's own output block by block (horizon/ps4-pcm-native.cpp, the main port), clamped. */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { VOICES = 8, RING_FRAMES = 48000 }; /* MT_AUDIO_VOICES; a second each */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int16_t *rings[VOICES];
static uint32_t heads[VOICES], counts[VOICES]; /* next frame to play, frames queued */
static volatile bool any;

int pokopia_mods_audio_write(int voice, const int16_t *stereo, int frames)
{
    if (voice < 0 || voice >= VOICES || frames <= 0)
        return 0;
    pthread_mutex_lock(&lock);
    if (!rings[voice])
        rings[voice] = calloc(RING_FRAMES, 2 * sizeof(int16_t));
    int taken = 0;
    if (rings[voice]) {
        const uint32_t room = RING_FRAMES - counts[voice];
        taken = (uint32_t)frames < room ? frames : (int)room;
        for (int i = 0; i < taken; ++i) {
            const uint32_t at = (heads[voice] + counts[voice] + (uint32_t)i) % RING_FRAMES;
            rings[voice][at * 2] = stereo[i * 2];
            rings[voice][at * 2 + 1] = stereo[i * 2 + 1];
        }
        counts[voice] += (uint32_t)taken;
        any = true;
    }
    pthread_mutex_unlock(&lock);
    return taken;
}

int pokopia_mods_audio_queued(int voice)
{
    if (voice < 0 || voice >= VOICES)
        return 0;
    pthread_mutex_lock(&lock);
    const int n = (int)counts[voice];
    pthread_mutex_unlock(&lock);
    return n;
}

void pokopia_mods_audio_clear(int voice)
{
    if (voice < 0 || voice >= VOICES)
        return;
    pthread_mutex_lock(&lock);
    counts[voice] = 0;
    pthread_mutex_unlock(&lock);
}

/* The audio thread: adds what the voices have for these frames to out (stereo), in place. */
void pokopia_mods_audio_mix(int16_t *out, uint32_t frames)
{
    if (!any)
        return;
    pthread_mutex_lock(&lock);
    bool left = false;
    for (int v = 0; v < VOICES; ++v) {
        if (!counts[v])
            continue;
        const uint32_t n = counts[v] < frames ? counts[v] : frames;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t at = (heads[v] + i) % RING_FRAMES;
            for (int c = 0; c < 2; ++c) {
                const int32_t s = out[i * 2 + c] + rings[v][at * 2 + c];
                out[i * 2 + c] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
        }
        heads[v] = (heads[v] + n) % RING_FRAMES;
        counts[v] -= n;
        left |= counts[v] != 0;
    }
    any = left;
    pthread_mutex_unlock(&lock);
}
