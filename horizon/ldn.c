/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ldn:u on the co-op module. Command table, argument offsets and the node-change
 * flags after Recompia's runtime/src/services/ldn_native.{h,cpp} and ldn_types.h
 * (GPL-3.0-or-later, https://github.com/Dittobyte/Recompia). */
#include "ldn.h"
#include "cmif.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    INVALID_COMBINATION = 0xe801,
    INVALID_OBJECT = 0xf601,
    OUT_OF_RESOURCE = 0xce01,
    LDN_INVALID_STATE = 0x40cb,         /* res(203, 32) */
    LDN_DEVICE_NOT_AVAILABLE = 0x20cb,  /* res(203, 16): CreateNetworkPrivate */
    LDN_CONNECT_NOT_FOUND = 0x82cb,     /* res(203, 65): ConnectPrivate */
    NETWORK_INFO_SIZE = 0x480,
    NODE_UPDATE_SIZE = 8,
    NODES_OFFSET = 0x50 + 0x18,         /* NetworkInfo.ldn.nodes */
    NODE_SIZE = 0x40,
    CREATE_USER = 0x44, CREATE_NETWORK_CONFIG = 0x78, CREATE_SIZE = 0x98,
    CONNECT_USER = 0x44, CONNECT_VERSION = 0x74, CONNECT_SIZE = 0x7c,
    SCAN_FILTER = 8, SCAN_SIZE = 8 + 0x60,
    NODE_CONNECT = 1, NODE_DISCONNECT = 2,
};

static void say(HznLdn *s, const char *line)
{
    if (s->config.log)
        s->config.log(s->config.opaque, line);
}

bool hzn_ldn_init(HznLdn *session, HznLdnKind kind, const HznLdnConfig *config)
{
    HznLdnShared *shared = calloc(1, sizeof *shared);
    *session = (HznLdn){ .config = *config, .shared = shared, .closed = shared == NULL };
    if (!shared)
        return false;
    *shared = (HznLdnShared){ .refs = 1, .self = { .kind = kind, .open = true } };
    return true;
}

void hzn_ldn_clone(HznLdn *session, const HznLdn *source)
{
    *session = (HznLdn){ .config = source->config, .shared = source->shared, .closed = source->shared == NULL };
    if (session->shared)
        ++session->shared->refs;
}

static void forget(HznLdnObject *o)
{
    memset(o->seen, 0, sizeof o->seen);
    memset(o->latest, 0, sizeof o->latest);
}

static void finalize_object(HznLdn *s, HznLdnObject *o)
{
    if (o->open && o->kind == HZN_LDN_SERVICE) {
        coop_node *n = s->config.node(s->config.opaque);
        if (n && coop_ldn_state(n) != COOP_LS_NONE) {
            const unsigned token = s->config.unlock(s->config.opaque);
            coop_ldn_finalize(n);
            s->config.relock(s->config.opaque, token);
        }
    }
    *o = (HznLdnObject){0};
}

void hzn_ldn_close(HznLdn *session)
{
    HznLdnShared *shared = session->shared;
    if (shared && --shared->refs == 0) {
        finalize_object(session, &shared->self);
        for (size_t i = 0; i < HZN_LDN_MAX_OBJECTS; ++i)
            finalize_object(session, &shared->objects[i]);
        free(shared);
    }
    session->shared = NULL;
    session->closed = true;
}

static HznLdnReply handled(uint32_t result)
{
    return (HznLdnReply){ .handled = true, .result = result };
}

static HznLdnReply wrote(bool success)
{
    return handled(success ? 0 : INVALID_COMBINATION);
}

static HznLdnReply boundary(uint32_t command)
{
    return (HznLdnReply){ .command = command };
}

/* The game read a NetworkInfo: nodes that joined or left since the last one it read. */
static void saw(HznLdnObject *o, const uint8_t *info)
{
    for (int i = 0; i < 8; ++i) {
        const uint8_t *node = info + NODES_OFFSET + i * NODE_SIZE;
        uint32_t ip;
        memcpy(&ip, node, sizeof ip);
        const uint32_t now = node[0xb] ? ip : 0;
        if (now == o->seen[i])
            continue;
        if (o->seen[i])
            o->latest[i] |= NODE_DISCONNECT;
        if (now)
            o->latest[i] |= NODE_CONNECT;
        o->seen[i] = now;
    }
}

/* A command that may have left the network: the node table the game saw is gone. */
static uint32_t left(HznLdnObject *o, coop_node *n, uint32_t result)
{
    const int state = coop_ldn_state(n);
    if (state != COOP_LS_AP_CREATED && state != COOP_LS_STATION_CONNECTED)
        forget(o);
    return result;
}

typedef struct {
    HznLdn *s;
    uint8_t *tls;
    size_t size;
    bool domain;
    const HznHipcRequest *request;
    const uint8_t *in; /* the command's raw arguments (after the 16-byte CMIF header) */
    size_t in_size;
} Call;

static bool reply(const Call *c, uint32_t result, const void *payload, size_t bytes)
{
    return hzn_cmif_reply_data(c->tls, c->size, c->domain, result, payload, result ? 0 : bytes);
}

static void *buffer(const Call *c, HznGuestBuffer b, size_t need, bool write)
{
    if (!b.address || b.size < need)
        return NULL;
    return c->s->config.guest(c->s->config.opaque, b.address, need, write);
}

/* IUserLocalCommunicationService. With no node (Link Play off) Initialize answers as wireless off. */
static HznLdnReply call_service(const Call *c, HznLdnObject *o, uint32_t command)
{
    HznLdn *s = c->s;
    coop_node *n = s->config.node(s->config.opaque);
    if (!n) {
        switch (command) {
        case 0: { /* GetState */
            const uint32_t state = COOP_LS_NONE;
            return wrote(reply(c, 0, &state, sizeof state));
        }
        case 100:
            return wrote(hzn_cmif_reply_copy_handle(c->tls, c->size, c->domain, 0, s->config.copy_state_event(s->config.opaque)));
        case 104: case 105: case 106: case 403:
            return wrote(reply(c, 0, NULL, 0));
        case 400: case 402:
            say(s, "ldn: Initialize while Link Play is off in Port settings: wireless off");
            return wrote(reply(c, COOP_LDN_DEVICE_DISABLED, NULL, 0));
        default:
            return wrote(reply(c, LDN_INVALID_STATE, NULL, 0));
        }
    }
    uint32_t r = 0;
    unsigned token;
    switch (command) {
    case 0: { /* GetState */
        const uint32_t state = (uint32_t)coop_ldn_state(n);
        return wrote(reply(c, 0, &state, sizeof state));
    }
    case 1: { /* GetNetworkInfo */
        uint8_t *out = buffer(c, hzn_hipc_out(c->request, 0), NETWORK_INFO_SIZE, true);
        if (!out)
            return wrote(reply(c, COOP_LDN_INVALID_ARGUMENT, NULL, 0));
        uint8_t info[NETWORK_INFO_SIZE];
        r = coop_ldn_network_info(n, info);
        if (!r) {
            memcpy(out, info, sizeof info);
            saw(o, info);
        }
        return wrote(reply(c, r, NULL, 0));
    }
    case 2: { /* GetIpv4Address */
        uint32_t address[2] = {0, 0};
        r = coop_ldn_ipv4(n, &address[0], &address[1]);
        return wrote(reply(c, r, address, sizeof address));
    }
    case 3: { /* GetDisconnectReason */
        const uint32_t reason = (uint16_t)coop_ldn_disconnect_reason(n);
        return wrote(reply(c, 0, &reason, sizeof reason));
    }
    case 4: { /* GetSecurityParameter */
        uint8_t parameter[0x20] = {0};
        r = coop_ldn_security_parameter(n, parameter);
        return wrote(reply(c, r, parameter, sizeof parameter));
    }
    case 5: { /* GetNetworkConfig */
        uint8_t config[0x20] = {0};
        r = coop_ldn_network_config(n, config);
        return wrote(reply(c, r, config, sizeof config));
    }
    case 100: /* AttachStateChangeEvent */
        return wrote(hzn_cmif_reply_copy_handle(c->tls, c->size, c->domain, 0, s->config.copy_state_event(s->config.opaque)));
    case 101: { /* GetNetworkInfoLatestUpdate */
        uint8_t *out = buffer(c, hzn_hipc_out(c->request, 0), NETWORK_INFO_SIZE, true);
        uint8_t *updates = buffer(c, hzn_hipc_out(c->request, 1), 8 * NODE_UPDATE_SIZE, true);
        if (!out || !updates)
            return wrote(reply(c, COOP_LDN_INVALID_ARGUMENT, NULL, 0));
        uint8_t info[NETWORK_INFO_SIZE];
        r = coop_ldn_network_info(n, info);
        if (!r) {
            memcpy(out, info, sizeof info);
            saw(o, info);
            memset(updates, 0, 8 * NODE_UPDATE_SIZE);
            for (int i = 0; i < 8; ++i)
                updates[i * NODE_UPDATE_SIZE] = o->latest[i];
            memset(o->latest, 0, sizeof o->latest);
        }
        return wrote(reply(c, r, NULL, 0));
    }
    case 102: case 103: { /* Scan, ScanPrivate: s16 channel, ScanFilter at 8; NetworkInfo[] out */
        if (c->in_size < SCAN_SIZE)
            return handled(INVALID_COMBINATION);
        const HznGuestBuffer b = hzn_hipc_out(c->request, 0);
        int cap = (int)(b.size / NETWORK_INFO_SIZE);
        if (cap > 64)
            cap = 64;
        uint8_t *out = cap > 0 ? buffer(c, b, (size_t)cap * NETWORK_INFO_SIZE, true) : NULL;
        int16_t channel;
        memcpy(&channel, c->in, sizeof channel);
        uint8_t filter[0x60];
        memcpy(filter, c->in + SCAN_FILTER, sizeof filter);
        static uint8_t found[64 * NETWORK_INFO_SIZE]; /* scans are serialized by the game's ldn thread */
        int count = 0;
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_scan(n, found, &count, out ? cap : 0, filter, channel);
        s->config.relock(s->config.opaque, token);
        if (!r && out && count > 0)
            memcpy(out, found, (size_t)count * NETWORK_INFO_SIZE);
        const uint32_t total = r ? 0 : (uint32_t)(uint16_t)count;
        return wrote(reply(c, r, &total, sizeof total));
    }
    case 104: case 105: case 106: case 403: /* SetWirelessControllerRestriction, SetWirelessAudioPolicy, SetProtocol, SetOperationMode */
        return wrote(reply(c, 0, NULL, 0));
    case 200:
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_open_ap(n);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, r, NULL, 0));
    case 201:
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_close_ap(n);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, left(o, n, r), NULL, 0));
    case 202: { /* CreateNetwork: SecurityConfig, UserConfig at 0x44, NetworkConfig at 0x78 */
        if (c->in_size < CREATE_SIZE)
            return handled(INVALID_COMBINATION);
        uint8_t args[CREATE_SIZE];
        memcpy(args, c->in, sizeof args);
        forget(o);
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_create_network(n, args + CREATE_NETWORK_CONFIG, args, args + CREATE_USER);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, r, NULL, 0));
    }
    case 203:
        say(s, "ldn: CreateNetworkPrivate has no co-op counterpart: DeviceNotAvailable");
        return wrote(reply(c, LDN_DEVICE_NOT_AVAILABLE, NULL, 0));
    case 204:
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_destroy_network(n);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, left(o, n, r), NULL, 0));
    case 205: { /* Reject: u32 address */
        if (c->in_size < 4)
            return handled(INVALID_COMBINATION);
        uint32_t ip;
        memcpy(&ip, c->in, sizeof ip);
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_reject(n, ip);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, r, NULL, 0));
    }
    case 206: { /* SetAdvertiseData */
        const HznGuestBuffer b = hzn_hipc_in(c->request, 0);
        if (b.size > 384)
            return wrote(reply(c, COOP_LDN_INVALID_ARGUMENT, NULL, 0));
        uint8_t data[384];
        const uint8_t *in = b.size ? buffer(c, b, (size_t)b.size, false) : NULL;
        if (b.size && !in)
            return wrote(reply(c, COOP_LDN_INVALID_ARGUMENT, NULL, 0));
        if (b.size)
            memcpy(data, in, (size_t)b.size);
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_set_advertise(n, data, b.size);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, r, NULL, 0));
    }
    case 207: /* SetStationAcceptPolicy: u8 */
        if (c->in_size < 1)
            return handled(INVALID_COMBINATION);
        return wrote(reply(c, coop_ldn_set_accept_policy(n, c->in[0]), NULL, 0));
    case 208: case 209: { /* AddAcceptFilterEntry, ClearAcceptFilter: accepted in access point states, ignored */
        const int state = coop_ldn_state(n);
        return wrote(reply(c, state == COOP_LS_AP || state == COOP_LS_AP_CREATED ? 0 : LDN_INVALID_STATE, NULL, 0));
    }
    case 300:
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_open_station(n);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, r, NULL, 0));
    case 301:
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_close_station(n);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, left(o, n, r), NULL, 0));
    case 302: { /* Connect: NetworkInfo in, SecurityConfig, UserConfig at 0x44, version and option at 0x74 */
        if (c->in_size < CONNECT_SIZE)
            return handled(INVALID_COMBINATION);
        const uint8_t *in = buffer(c, hzn_hipc_in(c->request, 0), NETWORK_INFO_SIZE, false);
        if (!in)
            return wrote(reply(c, COOP_LDN_INVALID_ARGUMENT, NULL, 0));
        uint8_t info[NETWORK_INFO_SIZE], args[CONNECT_SIZE];
        memcpy(info, in, sizeof info);
        memcpy(args, c->in, sizeof args);
        int32_t version, option;
        memcpy(&version, args + CONNECT_VERSION, sizeof version);
        memcpy(&option, args + CONNECT_VERSION + 4, sizeof option);
        forget(o);
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_connect(n, info, args, args + CONNECT_USER, version, option);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, r, NULL, 0));
    }
    case 303:
        say(s, "ldn: ConnectPrivate has no co-op counterpart: ConnectNotFound");
        return wrote(reply(c, LDN_CONNECT_NOT_FOUND, NULL, 0));
    case 304:
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_disconnect(n);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, left(o, n, r), NULL, 0));
    case 400: case 402: /* Initialize, InitializeWithVersion */
        token = s->config.unlock(s->config.opaque);
        r = coop_ldn_initialize(n);
        s->config.relock(s->config.opaque, token);
        return wrote(reply(c, r, NULL, 0));
    case 401: /* Finalize */
        if (coop_ldn_state(n) == COOP_LS_NONE)
            return wrote(reply(c, LDN_INVALID_STATE, NULL, 0));
        token = s->config.unlock(s->config.opaque);
        coop_ldn_finalize(n);
        s->config.relock(s->config.opaque, token);
        forget(o);
        return wrote(reply(c, 0, NULL, 0));
    default:
        return boundary(command);
    }
}

/* A new object for the creator: a domain object id, or a session of its own. */
static HznLdnReply hand_out(const Call *c, HznLdnKind kind)
{
    HznLdn *s = c->s;
    if (c->domain) {
        for (uint32_t i = 1; i < HZN_LDN_MAX_OBJECTS; ++i) { /* 0 is the root */
            if (s->shared->objects[i].open)
                continue;
            s->shared->objects[i] = (HznLdnObject){ .kind = kind, .open = true };
            const uint32_t id = i + 1;
            return wrote(hzn_cmif_reply(c->tls, c->size, true, 0, &id));
        }
        return wrote(hzn_cmif_reply(c->tls, c->size, true, OUT_OF_RESOURCE, NULL));
    }
    const uint32_t handle = s->config.open_object(s->config.opaque, kind);
    return wrote(hzn_cmif_reply_move_handle(c->tls, c->size, false, handle ? 0 : OUT_OF_RESOURCE, handle));
}

static HznLdnReply call_object(const Call *c, HznLdnObject *o, uint32_t command)
{
    switch (o->kind) {
    case HZN_LDN_CREATOR:
        if (command == 0) /* CreateUserLocalCommunicationService */
            return hand_out(c, HZN_LDN_SERVICE);
        if (command == 1) /* CreateClientProcessMonitor */
            return hand_out(c, HZN_LDN_MONITOR);
        return boundary(command);
    case HZN_LDN_MONITOR:
        if (command == 0) /* RegisterClient */
            return wrote(reply(c, 0, NULL, 0));
        return boundary(command);
    case HZN_LDN_SERVICE:
        return call_service(c, o, command);
    }
    return boundary(command);
}

static HznLdnReply control(HznLdn *s, uint8_t *tls, size_t size, const HznHipcRequest *request)
{
    if (request->raw_size < 16 || hzn_cmif_read32(request->raw) != HZN_SFCI)
        return handled(INVALID_COMBINATION);
    const uint32_t command = hzn_cmif_read32(request->raw + 8);
    switch (command) {
    case 0: { /* ConvertCurrentObjectToDomain: the session's object becomes the root */
        if (!s->shared->domain) {
            s->shared->domain = true;
            s->shared->objects[0] = s->shared->self;
            s->shared->self = (HznLdnObject){0};
        }
        const uint32_t root = 1;
        return wrote(hzn_cmif_reply(tls, size, false, 0, &root));
    }
    case 2: case 4: { /* CloneCurrentObject(Ex): another session to the same object or domain (the SDK clones before use) */
        if (request->raw_size < (command == 4 ? 20u : 16u))
            return handled(INVALID_COMBINATION);
        const uint32_t handle = s->config.clone_session(s->config.opaque, s);
        return wrote(hzn_cmif_reply_move_handle(tls, size, false, handle ? 0 : OUT_OF_RESOURCE, handle));
    }
    case 3: { /* QueryPointerBufferSize */
        const uint32_t capacity = 0x8000;
        return wrote(hzn_cmif_reply(tls, size, false, 0, &capacity));
    }
    default:
        return boundary(command);
    }
}

HznLdnReply hzn_ldn_send_sync(HznLdn *s, uint8_t *tls, size_t size)
{
    if (s->closed || !s->shared)
        return handled(INVALID_OBJECT);
    if (!tls || size < 8)
        return handled(INVALID_COMBINATION);
    const uint32_t type = hzn_cmif_read32(tls);
    if ((type == 2 || type == 15) && !hzn_cmif_read32(tls + 4)) {
        memset(tls, 0, 8);
        hzn_ldn_close(s);
        return handled(0);
    }
    HznHipcRequest request;
    if (!hzn_hipc_parse(tls, size, &request))
        return handled(INVALID_COMBINATION);
    if (request.type == 5 || request.type == 7)
        return control(s, tls, size, &request);
    if (request.type != 4 && request.type != 6)
        return boundary(UINT32_MAX);
    if (request.raw_size < 16)
        return handled(INVALID_COMBINATION);

    Call c = { .s = s, .tls = tls, .size = size, .domain = s->shared->domain, .request = &request };
    const uint8_t *cmif = request.raw;
    size_t bytes = request.raw_size;
    HznLdnObject *o = &s->shared->self;
    if (s->shared->domain) {
        const uint32_t header = hzn_cmif_read32(cmif), id = hzn_cmif_read32(cmif + 4);
        HznLdnObject *target = id >= 1 && id <= HZN_LDN_MAX_OBJECTS && s->shared->objects[id - 1].open ? &s->shared->objects[id - 1] : NULL;
        if ((header & 0xff) == 2) { /* close the object */
            if (target)
                finalize_object(s, target);
            return wrote(hzn_cmif_reply(tls, size, true, target ? 0 : INVALID_OBJECT, NULL));
        }
        bytes = header >> 16;
        if ((header & 0xff) != 1 || bytes < 16 || bytes > request.raw_size - 16)
            return handled(INVALID_COMBINATION);
        if (!target)
            return wrote(hzn_cmif_reply(tls, size, true, INVALID_OBJECT, NULL));
        o = target;
        cmif += 16;
    }
    if (hzn_cmif_read32(cmif) != HZN_SFCI)
        return handled(INVALID_COMBINATION);
    const uint32_t command = hzn_cmif_read32(cmif + 8);
    c.in = cmif + 16;
    c.in_size = bytes - 16;
    const HznLdnReply r = call_object(&c, o, command);
    if (r.handled && !r.result && o->kind == HZN_LDN_SERVICE) {
        /* Each command once, and every failure (the result in the reply). Scans and state reads repeat. */
        static uint8_t logged[512];
        const uint32_t result = hzn_cmif_read32(tls + (c.domain ? 32 : 16) + 8);
        if (result || (command < sizeof logged && !logged[command])) {
            if (command < sizeof logged)
                logged[command] = 1;
            char line[96];
            snprintf(line, sizeof line, "ldn: command %u result=%#x", (unsigned)command, (unsigned)result);
            say(s, line);
        }
    }
    return r;
}
