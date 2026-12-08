/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ngc:u and ngct:u, the text filters (Link Play asks them when it hosts), with no word list: nothing matches and
 * text comes back as it was sent, as Recompia answers them (runtime/src/services/network_dns.cpp).
 * Also set (nn::settings::ISettingsServer), which the game opens right after them: the language codes, region and
 * the like, as Recompia answers them (runtime/src/services/settings.cpp). Small read-only services, one session code.
 * 1.3.6: also caps:su, the album's screenshot service ("Save to Console Album" in the game's photo album): each save
 * succeeds, the picture is written as a JPEG to /data/pokopia/screenshots and exported to the PS5's Media Gallery;
 * and caps:u, which the game asks first (room in the album). */
#ifndef POKOPIA_HORIZON_NGC_H
#define POKOPIA_HORIZON_NGC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { HZN_NGC, HZN_NGCT, HZN_SET, HZN_CAPS, HZN_CAPS_ALBUM } HznNgcKind;
typedef struct HznNgc HznNgc;

typedef struct {
    void *opaque;
    uint32_t (*clone_session)(void *opaque, const HznNgc *source);
    void *(*guest)(void *opaque, uint64_t address, size_t size, bool write);
} HznNgcConfig;

typedef struct {
    size_t refs;
    bool domain;
} HznNgcShared;

struct HznNgc {
    HznNgcConfig config;
    HznNgcKind kind;
    HznNgcShared *shared;
    bool closed;
};

typedef struct {
    bool handled;
    uint32_t result, command;
} HznNgcReply;

bool hzn_ngc_init(HznNgc *session, HznNgcKind kind, const HznNgcConfig *config);
void hzn_ngc_clone(HznNgc *session, const HznNgc *source);
void hzn_ngc_close(HznNgc *session);
HznNgcReply hzn_ngc_send_sync(HznNgc *session, uint8_t *tls, size_t size);

#endif
