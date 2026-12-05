/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_HORIZON_BSD_SSL_H
#define POKOPIA_HORIZON_BSD_SSL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { HZN_NET_BOOT_BSD, HZN_NET_BOOT_SSL } HznBsdSslKind;
typedef struct HznBsdSsl HznBsdSsl;
typedef struct HznBsdSslService HznBsdSslService;
typedef struct HznBsdSslDomain HznBsdSslDomain;

typedef struct coop_node coop_node;
typedef struct {
    void *opaque;
    uint64_t guest_pid;
    uint32_t (*clone_session)(void *, const HznBsdSsl *);
    /* Link Play: the game's UDP sockets on the co-op module's virtual network (third_party/pokopia-coop). linkplay
     * returns the node when one was made (it never makes one); NULL: every socket call answers "network down". */
    coop_node *(*linkplay)(void *opaque);
    void *(*guest)(void *opaque, uint64_t address, size_t size, bool write);
    unsigned (*unlock)(void *opaque); /* around calls that may wait: every loader lock released, then taken back */
    void (*relock)(void *opaque, unsigned token);
} HznBsdSslConfig;

struct HznBsdSsl {
    HznBsdSslConfig config;
    HznBsdSslService *service;
    HznBsdSslDomain *domain;
    bool closed;
};

typedef struct {
    bool handled;
    uint32_t result, command;
} HznBsdSslReply;

bool hzn_bsd_ssl_init(HznBsdSsl *session, HznBsdSslKind kind, const HznBsdSslConfig *config);
/* The loader serializes session operations and owns every moved handle. */
void hzn_bsd_ssl_clone(HznBsdSsl *session, const HznBsdSsl *source);
void hzn_bsd_ssl_close(HznBsdSsl *session);
HznBsdSslReply hzn_bsd_ssl_send_sync(HznBsdSsl *session, uint8_t *tls, size_t size);

#endif
