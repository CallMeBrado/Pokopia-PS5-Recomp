/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bsd_ssl.h"
#include "cmif.h"
#include "coop.h"

#include <stdlib.h>
#include <string.h>

enum {
    OUT_OF_RESOURCE = 0xce01,
    INVALID_COMBINATION = 0xe801,
    INVALID_OBJECT = 0xf601,
    SESSION_CLOSED = 0xf601,
    DOMAIN_ROOT = 1,
    BSD_START_MONITORING = 1,
    BSD_CONFIGURE_CLIENT = 36,
    SSL_SET_INTERFACE_VERSION = 5,
};

struct HznBsdSslService {
    size_t refs;
    HznBsdSslKind kind;
    uint64_t monitor_pid;
    uint32_t bsd_configuration[4];
    uint32_t ssl_interface_version;
};

struct HznBsdSslDomain {
    size_t refs;
    bool root_open;
};

bool hzn_bsd_ssl_init(HznBsdSsl *session, HznBsdSslKind kind, const HznBsdSslConfig *config)
{
    HznBsdSslService *service = calloc(1, sizeof *service);
    if (!service)
        return false;
    *service = (HznBsdSslService){ .refs = 1, .kind = kind };
    *session = (HznBsdSsl){ .config = *config, .service = service };
    return true;
}

void hzn_bsd_ssl_clone(HznBsdSsl *session, const HznBsdSsl *source)
{
    *session = *source;
    ++session->service->refs;
    if (session->domain)
        ++session->domain->refs;
}

void hzn_bsd_ssl_close(HznBsdSsl *session)
{
    if (session->domain && --session->domain->refs == 0)
        free(session->domain);
    if (session->service && --session->service->refs == 0)
        free(session->service);
    *session = (HznBsdSsl){0};
}

static HznBsdSslReply handled(uint32_t result)
{
    return (HznBsdSslReply){ .handled = true, .result = result };
}

static HznBsdSslReply wrote(bool success)
{
    return handled(success ? 0 : INVALID_COMBINATION);
}

static HznBsdSslReply boundary(uint32_t command)
{
    return (HznBsdSslReply){ .command = command };
}

static HznBsdSslReply control(HznBsdSsl *session, uint8_t *tls, size_t size, const HznCmifRequest *request)
{
    if (request->raw_size < 16 || hzn_cmif_read32(request->raw) != HZN_SFCI || request->has_pid ||
        request->has_copy_handle || request->has_buffer_descriptors)
        return handled(INVALID_COMBINATION);
    const uint32_t command = hzn_cmif_read32(request->raw + 8);
    switch (command) {
    case 0: {
        if (size < HZN_CMIF_SESSION_REPLY_BYTES + sizeof(uint32_t))
            return handled(INVALID_COMBINATION);
        if (!session->domain) {
            session->domain = calloc(1, sizeof *session->domain);
            if (!session->domain)
                return wrote(hzn_cmif_reply(tls, size, false, OUT_OF_RESOURCE, NULL));
            *session->domain = (HznBsdSslDomain){ .refs = 1, .root_open = true };
        }
        const uint32_t root = DOMAIN_ROOT;
        return wrote(hzn_cmif_reply(tls, size, false, 0, &root));
    }
    case 2:
    case 4: {
        if (request->raw_size < (command == 4 ? 20u : 16u) || size < HZN_CMIF_SESSION_REPLY_BYTES + 8)
            return handled(INVALID_COMBINATION);
        if (!session->config.clone_session)
            return boundary(command);
        const uint32_t child = session->config.clone_session(session->config.opaque, session);
        return wrote(hzn_cmif_reply_move_handle(tls, size, false, child ? 0 : OUT_OF_RESOURCE, child));
    }
    case 3: {
        const uint32_t capacity = 0x8000;
        return wrote(hzn_cmif_reply(tls, size, false, 0, &capacity));
    }
    default:
        return boundary(command);
    }
}

static HznBsdSslReply call_bsd(HznBsdSsl *session, uint8_t *tls, size_t size, uint32_t command,
                               const uint8_t *input, size_t bytes, bool domain, bool has_pid)
{
    if (command == BSD_CONFIGURE_CLIENT) {
        if (!domain || !has_pid || bytes != sizeof session->service->bsd_configuration)
            return handled(INVALID_COMBINATION);
        uint32_t configuration[4];
        memcpy(configuration, input, sizeof configuration);
        /* This guest network profile has no optional BSD capabilities. */
        const uint32_t capabilities = 0;
        const bool success = hzn_cmif_reply_data(tls, size, true, 0, &capabilities, sizeof capabilities);
        if (success)
            memcpy(session->service->bsd_configuration, configuration, sizeof configuration);
        return wrote(success);
    }
    if (command == BSD_START_MONITORING) {
        if (domain || !has_pid || bytes < sizeof(uint64_t) || !session->config.guest_pid)
            return handled(INVALID_COMBINATION);
        const uint64_t pid = hzn_cmif_read64(input);
        if (pid && pid != session->config.guest_pid)
            return handled(INVALID_COMBINATION);
        const bool success = hzn_cmif_reply(tls, size, false, 0, NULL);
        if (success)
            session->service->monitor_pid = session->config.guest_pid;
        return wrote(success);
    }
    return boundary(command);
}

/* --- Link Play: the game's sockets on the co-op module (after Recompia's runtime/src/services/network_bsd.cpp,
 * GPL-3.0-or-later). Datagram sockets made while the game's Link Play is up are the module's descriptors (0x100..);
 * every other call answers -1 with ENETDOWN, as the offline port always did. Results are (i32 ret, u32 errno[, u32]),
 * errno in Linux numbers; the module answers FreeBSD ones, translated here. */
enum {
    LINUX_EBADF = 9, LINUX_EAGAIN = 11, LINUX_EDESTADDRREQ = 89, LINUX_EMSGSIZE = 90, LINUX_ENOPROTOOPT = 92,
    LINUX_EADDRINUSE = 98, LINUX_EADDRNOTAVAIL = 99, LINUX_ENETDOWN = 100, LINUX_ENETUNREACH = 101,
    LINUX_O_NONBLOCK = 0x800, BSD_O_NONBLOCK = 4, F_GETFL_ = 3, F_SETFL_ = 4, SOCKADDR_BYTES = 16,
};

static uint32_t linux_errno(int64_t e)
{
    switch (e) {
    case COOP_EAGAIN: return LINUX_EAGAIN;
    case 39: return LINUX_EDESTADDRREQ;
    case COOP_EMSGSIZE: return LINUX_EMSGSIZE;
    case COOP_ENOPROTOOPT: return LINUX_ENOPROTOOPT;
    case COOP_EADDRINUSE: return LINUX_EADDRINUSE;
    case COOP_EADDRNOTAVAIL: return LINUX_EADDRNOTAVAIL;
    case COOP_ENETDOWN: return LINUX_ENETDOWN;
    case COOP_ENETUNREACH: return LINUX_ENETUNREACH;
    default: return (uint32_t)e; /* EBADF, EACCES, EINVAL, EMFILE: the same numbers */
    }
}

typedef struct {
    HznBsdSsl *session;
    uint8_t *tls;
    size_t size;
    bool domain;
    const HznHipcRequest *request;
    const uint8_t *in;
    size_t in_size;
    coop_node *node;
} SocketCall;

static int32_t arg32(const SocketCall *c, size_t offset)
{
    int32_t v = 0;
    if (offset + 4 <= c->in_size)
        memcpy(&v, c->in + offset, sizeof v);
    return v;
}

static HznBsdSslReply socket_reply(const SocketCall *c, int64_t r, bool extra, uint32_t extra_value)
{
    const uint32_t words[3] = { r >= 0 ? (uint32_t)r : UINT32_MAX, r >= 0 ? 0 : linux_errno(-r), r >= 0 ? extra_value : 0 };
    return wrote(hzn_cmif_reply_data(c->tls, c->size, c->domain, 0, words, extra ? 12 : 8));
}

static void *socket_buffer(const SocketCall *c, HznGuestBuffer b, bool write)
{
    if (!b.address || !b.size || !c->session->config.guest)
        return NULL;
    return c->session->config.guest(c->session->config.opaque, b.address, (size_t)b.size, write);
}

/* The module's descriptor, or -EBADF / -ENETDOWN for anything else. */
static int64_t virtual_fd(const SocketCall *c, int fd)
{
    if (!c->node)
        return -COOP_ENETDOWN;
    return fd >= COOP_FD_BASE && coop_vnet_is(c->node, fd) ? fd : -COOP_EBADF;
}

static unsigned socket_unlock(const SocketCall *c)
{
    return c->session->config.unlock ? c->session->config.unlock(c->session->config.opaque) : 0;
}

static void socket_relock(const SocketCall *c, unsigned token)
{
    if (c->session->config.relock)
        c->session->config.relock(c->session->config.opaque, token);
}

static int64_t socket_send(const SocketCall *c, int fd, int flags, unsigned to_index, bool has_to)
{
    const int64_t v = virtual_fd(c, fd);
    if (v < 0)
        return v;
    const HznGuestBuffer data = hzn_hipc_in(c->request, 0);
    const void *bytes = data.size ? socket_buffer(c, data, false) : NULL;
    if (data.size && !bytes)
        return -COOP_EINVAL;
    uint8_t sa[SOCKADDR_BYTES] = {0};
    uint32_t salen = 0;
    if (has_to) {
        const HznGuestBuffer to = hzn_hipc_in(c->request, to_index);
        const void *p = socket_buffer(c, to, false);
        salen = p ? (uint32_t)(to.size < sizeof sa ? to.size : sizeof sa) : 0;
        if (p)
            memcpy(sa, p, salen);
    }
    return coop_vnet_sendto(c->node, fd, bytes, data.size, flags, salen ? sa : NULL, salen);
}

/* Receive into output buffer 0; the sender's address into output buffer 1 when from is set. */
static HznBsdSslReply socket_receive(const SocketCall *c, int fd, int flags, bool from)
{
    int64_t r = virtual_fd(c, fd);
    uint32_t written = 0;
    if (r >= 0) {
        const HznGuestBuffer data = hzn_hipc_out(c->request, 0);
        void *bytes = data.size ? socket_buffer(c, data, true) : NULL;
        uint8_t sa[SOCKADDR_BYTES] = {0};
        uint32_t salen = sizeof sa;
        const unsigned token = socket_unlock(c);
        r = coop_vnet_recvfrom(c->node, fd, bytes, bytes ? data.size : 0, flags, sa, &salen);
        socket_relock(c, token);
        if (from && r >= 0) {
            const HznGuestBuffer to = hzn_hipc_out(c->request, 1);
            void *p = socket_buffer(c, to, true);
            written = p ? (uint32_t)(salen < to.size ? salen : to.size) : 0;
            if (p)
                memcpy(p, sa, written);
        }
    }
    return socket_reply(c, r, from, written);
}

static HznBsdSslReply call_socket(SocketCall *c, uint32_t command)
{
    const int fd = arg32(c, 0);
    int64_t r;
    switch (command) {
    case 2: case 3: { /* Socket, SocketExempt */
        const int family = arg32(c, 0), type = arg32(c, 4), proto = arg32(c, 8);
        if (c->node && family == 2 && (type & 0xffff) == 2 && coop_ldn_state(c->node) != COOP_LS_NONE)
            return socket_reply(c, coop_vnet_socket(c->node, family, type, proto), false, 0);
        return socket_reply(c, -COOP_ENETDOWN, false, 0);
    }
    case 5: { /* Select: nfds, timeval at 8, null-timeout flag at 0x18; the three fd_sets in and out */
        const int nfds = arg32(c, 0);
        int64_t sec = 0, usec = 0;
        if (c->in_size >= 0x19) {
            memcpy(&sec, c->in + 8, sizeof sec);
            memcpy(&usec, c->in + 0x10, sizeof usec);
        }
        const bool forever = c->in_size >= 0x19 && c->in[0x18];
        uint64_t sets[3][16];
        bool have[3] = {false, false, false}, any = false, all_virtual = c->node != NULL;
        memset(sets, 0, sizeof sets);
        for (unsigned k = 0; k < 3; ++k) {
            const HznGuestBuffer b = hzn_hipc_in(c->request, k);
            const void *p = socket_buffer(c, b, false);
            if (!p)
                continue;
            have[k] = true;
            memcpy(sets[k], p, b.size < sizeof sets[k] ? (size_t)b.size : sizeof sets[k]);
            for (int f = 0; f < nfds && f < 1024; ++f)
                if (sets[k][f >> 6] >> (f & 63) & 1) {
                    any = true;
                    if (virtual_fd(c, f) < 0)
                        all_virtual = false;
                }
        }
        if (!any || !all_virtual)
            return socket_reply(c, -COOP_ENETDOWN, false, 0);
        int64_t ms = forever ? -1 : sec * 1000 + usec / 1000;
        if (ms > 0x7fffffff)
            ms = 0x7fffffff;
        const unsigned token = socket_unlock(c);
        r = coop_vnet_select(c->node, nfds, have[0] ? sets[0] : NULL, have[1] ? sets[1] : NULL, have[2] ? sets[2] : NULL, (int)ms);
        socket_relock(c, token);
        if (r >= 0)
            for (unsigned k = 0; k < 3; ++k) {
                const HznGuestBuffer b = hzn_hipc_out(c->request, k);
                void *p = have[k] ? socket_buffer(c, b, true) : NULL;
                if (p)
                    memcpy(p, sets[k], b.size < sizeof sets[k] ? (size_t)b.size : sizeof sets[k]);
            }
        return socket_reply(c, r, false, 0);
    }
    case 6: { /* Poll: u32 nfds, s32 timeout; pollfd[] in buffer 0, out buffer 0 */
        const uint32_t nfds = (uint32_t)arg32(c, 0);
        const int timeout = arg32(c, 4);
        coop_pollfd fds[64];
        const HznGuestBuffer in = hzn_hipc_in(c->request, 0);
        const void *p = nfds && nfds <= 64 && in.size >= nfds * sizeof(coop_pollfd) ? socket_buffer(c, in, false) : NULL;
        bool any = false, all_virtual = p != NULL && c->node != NULL;
        if (p) {
            memcpy(fds, p, nfds * sizeof(coop_pollfd));
            for (uint32_t i = 0; i < nfds; ++i)
                if (fds[i].fd >= 0) {
                    any = true;
                    if (virtual_fd(c, fds[i].fd) < 0)
                        all_virtual = false;
                }
        }
        if (!any || !all_virtual)
            return socket_reply(c, -COOP_ENETDOWN, false, 0);
        const unsigned token = socket_unlock(c);
        r = coop_vnet_poll(c->node, fds, nfds, timeout);
        socket_relock(c, token);
        if (r >= 0) {
            const HznGuestBuffer out = hzn_hipc_out(c->request, 0);
            void *q = out.size >= nfds * sizeof(coop_pollfd) ? socket_buffer(c, out, true) : NULL;
            if (q)
                memcpy(q, fds, nfds * sizeof(coop_pollfd));
        }
        return socket_reply(c, r, false, 0);
    }
    case 8: /* Recv */
        return socket_receive(c, fd, arg32(c, 4), false);
    case 9: /* RecvFrom */
        return socket_receive(c, fd, arg32(c, 4), true);
    case 25: /* Read */
        return socket_receive(c, fd, 0, false);
    case 10: /* Send */
        return socket_reply(c, socket_send(c, fd, arg32(c, 4), 0, false), false, 0);
    case 11: /* SendTo */
        return socket_reply(c, socket_send(c, fd, arg32(c, 4), 1, true), false, 0);
    case 24: /* Write */
        return socket_reply(c, socket_send(c, fd, 0, 0, false), false, 0);
    case 13: { /* Bind */
        r = virtual_fd(c, fd);
        if (r >= 0) {
            const HznGuestBuffer b = hzn_hipc_in(c->request, 0);
            const void *p = socket_buffer(c, b, false);
            uint8_t sa[SOCKADDR_BYTES] = {0};
            const uint32_t len = p ? (uint32_t)(b.size < sizeof sa ? b.size : sizeof sa) : 0;
            if (p)
                memcpy(sa, p, len);
            r = coop_vnet_bind(c->node, fd, sa, len);
        }
        return socket_reply(c, r, false, 0);
    }
    case 14: case 22: /* Connect, Shutdown: the module has no connected sockets */
        r = virtual_fd(c, fd);
        return socket_reply(c, r >= 0 ? -COOP_ENETDOWN : r, false, 0);
    case 15: /* GetPeerName */
        r = virtual_fd(c, fd);
        return socket_reply(c, r >= 0 ? -COOP_ENETDOWN : r, true, 0);
    case 16: { /* GetSockName */
        r = virtual_fd(c, fd);
        uint32_t written = 0;
        if (r >= 0) {
            uint8_t sa[SOCKADDR_BYTES] = {0};
            uint32_t len = sizeof sa;
            r = coop_vnet_getsockname(c->node, fd, sa, &len);
            const HznGuestBuffer out = hzn_hipc_out(c->request, 0);
            void *p = r >= 0 ? socket_buffer(c, out, true) : NULL;
            written = p ? (uint32_t)(len < out.size ? len : out.size) : 0;
            if (p)
                memcpy(p, sa, written);
        }
        return socket_reply(c, r, true, written);
    }
    case 17: { /* GetSockOpt: level, option; the value in output buffer 0 */
        r = virtual_fd(c, fd);
        uint32_t written = 0;
        if (r >= 0) {
            uint8_t value[256] = {0};
            const HznGuestBuffer out = hzn_hipc_out(c->request, 0);
            uint32_t len = (uint32_t)(out.size < sizeof value ? out.size : sizeof value);
            r = coop_vnet_getsockopt(c->node, fd, arg32(c, 4), arg32(c, 8), len ? value : NULL, &len);
            void *p = r >= 0 ? socket_buffer(c, out, true) : NULL;
            written = p ? (uint32_t)(len < out.size ? len : out.size) : 0;
            if (p)
                memcpy(p, value, written);
        }
        return socket_reply(c, r, true, written);
    }
    case 20: { /* Fcntl: O_NONBLOCK in Linux's or the module's number */
        r = virtual_fd(c, fd);
        if (r >= 0) {
            const int cmd = arg32(c, 4);
            int value = arg32(c, 8);
            if (cmd == F_SETFL_ && (value & LINUX_O_NONBLOCK))
                value |= BSD_O_NONBLOCK;
            r = coop_vnet_fcntl(c->node, fd, cmd, value);
            if (cmd == F_GETFL_ && r >= 0 && (r & BSD_O_NONBLOCK))
                r |= LINUX_O_NONBLOCK;
        }
        return socket_reply(c, r, false, 0);
    }
    case 21: { /* SetSockOpt: level, option; the value in input buffer 0 */
        r = virtual_fd(c, fd);
        if (r >= 0) {
            const HznGuestBuffer in = hzn_hipc_in(c->request, 0);
            const void *p = in.size ? socket_buffer(c, in, false) : NULL;
            uint8_t value[256] = {0};
            const uint32_t len = p ? (uint32_t)(in.size < sizeof value ? in.size : sizeof value) : 0;
            if (p)
                memcpy(value, p, len);
            r = coop_vnet_setsockopt(c->node, fd, arg32(c, 4), arg32(c, 8), len ? value : NULL, len);
        }
        return socket_reply(c, r, false, 0);
    }
    case 26: /* Close */
        r = virtual_fd(c, fd);
        return socket_reply(c, r >= 0 ? coop_vnet_close(c->node, fd) : r, false, 0);
    default:
        return boundary(command);
    }
}

static bool is_socket_command(uint32_t command)
{
    switch (command) {
    case 2: case 3: case 5: case 6: case 8: case 9: case 10: case 11: case 13: case 14: case 15: case 16: case 17:
    case 20: case 21: case 22: case 24: case 25: case 26:
        return true;
    default:
        return false;
    }
}

/* A bsd request that carries buffers, or any socket command: the general parser and the Link Play sockets. */
static HznBsdSslReply send_socket(HznBsdSsl *session, uint8_t *tls, size_t size, bool *mine)
{
    *mine = false;
    HznHipcRequest request;
    if (!hzn_hipc_parse(tls, size, &request) || (request.type != 4 && request.type != 6) || request.raw_size < 16)
        return handled(INVALID_COMBINATION);
    const bool domain = session->domain != NULL;
    const uint8_t *cmif = request.raw;
    size_t bytes = request.raw_size;
    if (domain) {
        const uint32_t header = hzn_cmif_read32(cmif);
        if ((header & 0xff) != 1)
            return handled(INVALID_COMBINATION);
        bytes = header >> 16;
        if (bytes < 16 || bytes > request.raw_size - 16 || !session->domain->root_open ||
            hzn_cmif_read32(cmif + 4) != DOMAIN_ROOT)
            return handled(INVALID_COMBINATION);
        cmif += 16;
    }
    if (hzn_cmif_read32(cmif) != HZN_SFCI)
        return handled(INVALID_COMBINATION);
    const uint32_t command = hzn_cmif_read32(cmif + 8);
    if (!is_socket_command(command))
        return boundary(command);
    *mine = true;
    SocketCall c = { .session = session, .tls = tls, .size = size, .domain = domain, .request = &request,
                     .in = cmif + 16, .in_size = bytes - 16,
                     .node = session->config.linkplay ? session->config.linkplay(session->config.opaque) : NULL };
    return call_socket(&c, command);
}

HznBsdSslReply hzn_bsd_ssl_send_sync(HznBsdSsl *session, uint8_t *tls, size_t size)
{
    if (!session->service || session->closed)
        return handled(SESSION_CLOSED);
    if (!tls || size < 8)
        return handled(INVALID_COMBINATION);
    const uint32_t type = hzn_cmif_read32(tls);
    if ((type == 2 || type == 15) && !hzn_cmif_read32(tls + 4)) {
        memset(tls, 0, 8);
        session->closed = true;
        return handled(0);
    }

    if (session->service->kind == HZN_NET_BOOT_BSD) {
        /* Socket calls (Link Play) carry buffers the plain parser refuses; everything else goes on as before. */
        const uint32_t h0 = hzn_cmif_read32(tls);
        const uint32_t message = h0 & 0xffff;
        if ((message == 4 || message == 6) && (((h0 >> 16) & 0xfff) || ((hzn_cmif_read32(tls + 4) >> 10) & 15))) {
            bool mine;
            const HznBsdSslReply r = send_socket(session, tls, size, &mine);
            if (mine || !r.handled)
                return r;
        } else if (message == 4 || message == 6) {
            bool mine;
            const HznBsdSslReply r = send_socket(session, tls, size, &mine);
            if (mine)
                return r;
        }
    }

    HznCmifRequest request;
    if (!hzn_cmif_parse(tls, size, &request))
        return handled(INVALID_COMBINATION);
    if (request.type == 5 || request.type == 7)
        return control(session, tls, size, &request);
    if (request.type != 4 && request.type != 6)
        return boundary(UINT32_MAX);
    if (request.has_copy_handle || request.has_buffer_descriptors || request.raw_size < 16)
        return handled(INVALID_COMBINATION);

    const bool domain = session->domain != NULL;
    const uint8_t *cmif = request.raw;
    size_t bytes = request.raw_size;
    if (domain) {
        const uint32_t header = hzn_cmif_read32(cmif);
        const bool root = session->domain->root_open && hzn_cmif_read32(cmif + 4) == DOMAIN_ROOT;
        if (header == 2) {
            if (request.has_pid)
                return handled(INVALID_COMBINATION);
            const bool success = hzn_cmif_reply(tls, size, true, root ? 0 : INVALID_OBJECT, NULL);
            if (success && root)
                session->domain->root_open = false;
            return wrote(success);
        }
        bytes = header >> 16;
        if ((header & 0xffff) != 1 || bytes < 16 || bytes > request.raw_size - 16)
            return handled(INVALID_COMBINATION);
        if (!root)
            return wrote(hzn_cmif_reply(tls, size, true, INVALID_OBJECT, NULL));
        cmif += 16;
    }
    if (hzn_cmif_read32(cmif) != HZN_SFCI)
        return handled(INVALID_COMBINATION);
    const uint32_t command = hzn_cmif_read32(cmif + 8);
    if (session->service->kind == HZN_NET_BOOT_BSD)
        return call_bsd(session, tls, size, command, cmif + 16, bytes - 16, domain, request.has_pid);
    if (command != SSL_SET_INTERFACE_VERSION)
        return boundary(command);
    if (!domain || request.has_pid || bytes != 20)
        return handled(INVALID_COMBINATION);
    const uint32_t version = hzn_cmif_read32(cmif + 16);
    const bool success = hzn_cmif_reply(tls, size, true, 0, NULL);
    if (success)
        session->service->ssl_interface_version = version;
    return wrote(success);
}
