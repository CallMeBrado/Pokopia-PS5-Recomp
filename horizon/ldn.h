/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ldn:u, the game's Link Play ("Local connection"): IUserServiceCreator and its
 * IUserLocalCommunicationService objects, each command one call into the co-op
 * module (third_party/pokopia-coop, after Recompia's ldn_native.cpp). With Link
 * Play off in Port settings the service answers as a Switch with wireless off. */
#ifndef POKOPIA_HORIZON_LDN_H
#define POKOPIA_HORIZON_LDN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coop.h"

typedef enum { HZN_LDN_CREATOR, HZN_LDN_SERVICE, HZN_LDN_MONITOR } HznLdnKind;

typedef struct {
    void *opaque;
    /* The co-op node, made on first use; NULL while Link Play is off. */
    coop_node *(*node)(void *opaque);
    /* A new session for an object the creator hands out (no domain): its handle, 0 when the table is full. */
    uint32_t (*open_object)(void *opaque, HznLdnKind kind);
    /* A readable handle to the state-change event (the module signals it). */
    uint32_t (*copy_state_event)(void *opaque);
    /* A host pointer to size bytes of guest memory, or NULL. */
    void *(*guest)(void *opaque, uint64_t address, size_t size, bool write);
    /* Around module calls that may wait on the network: every loader lock is released, then taken back. */
    unsigned (*unlock)(void *opaque);
    void (*relock)(void *opaque, unsigned token);
    void (*log)(void *opaque, const char *line);
} HznLdnConfig;

enum { HZN_LDN_MAX_OBJECTS = 16 };
typedef struct {
    HznLdnKind kind;
    bool open;
    uint32_t seen[8];  /* node addresses of the NetworkInfo the game last read (0: empty slot) */
    uint8_t latest[8]; /* NodeLatestUpdate flags since the last GetNetworkInfoLatestUpdate */
} HznLdnObject;

typedef struct {
    HznLdnConfig config;
    bool closed, domain;
    HznLdnObject self;                             /* the session's own object (no domain) */
    HznLdnObject objects[HZN_LDN_MAX_OBJECTS];     /* domain object id i + 1 */
} HznLdn;

typedef struct {
    bool handled;
    uint32_t result, command;
} HznLdnReply;

void hzn_ldn_init(HznLdn *session, HznLdnKind kind, const HznLdnConfig *config);
HznLdnReply hzn_ldn_send_sync(HznLdn *session, uint8_t *tls, size_t size);
/* The session closed: open service objects leave the network and finalize. */
void hzn_ldn_close(HznLdn *session);

#endif
