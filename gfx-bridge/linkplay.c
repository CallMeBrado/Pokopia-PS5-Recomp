/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Link Play's co-op node. Configuration after Recompia's runtime/src/services/ldn_native.cpp native_node()
 * (GPL-3.0-or-later): mode auto, internet play through a relay with no room code, so the room is listed
 * there and Visit a Friend lists the relay's rooms. */
#include "linkplay.h"
#include "mods.h"
#include "../third_party/pokopia-coop/coop_int.h"

#include "port_settings.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* Recompia's public relay (launcher/src/linkplay-model.js PUBLIC_RELAY). The module takes an IPv4 address. */
#define LINKPLAY_RELAY "204.216.111.91:47610"
#define LINKPLAY_UID_FILE "/data/pokopia/linkplay-uid.txt"

static PokopiaLinkPlayHooks hooks;
static pthread_mutex_t node_mutex = PTHREAD_MUTEX_INITIALIZER;
static coop_node *_Atomic node;

void pokopia_linkplay_init(const PokopiaLinkPlayHooks *h)
{
    hooks = *h;
}

static void say(const char *line)
{
    if (hooks.log)
        hooks.log(line);
}

static void hook_log(void *user, const char *line)
{
    (void)user;
    char buffer[320];
    snprintf(buffer, sizeof buffer, "coop: %s", line);
    say(buffer);
}

static void hook_state(void *user, int state)
{
    (void)user;
    (void)state;
    if (hooks.state_changed)
        hooks.state_changed();
}

/* The room list shows a room only to players whose game (the first 16 hex digits of main's build ID) and gameplay
 * mods are the same: 2.0.1 and 3.0.0 don't mix. */
static const char *hook_build(void *user)
{
    (void)user;
    return hooks.build ? hooks.build() : NULL;
}

static uint64_t hook_mods(void *user, char *what, size_t n)
{
    (void)user;
    if (n)
        what[0] = '\0';
    /* as Recompia's coop_hook_mods: each running gameplay mod's "id@version", in order; 0 without any */
    uint64_t fingerprint = 0;
    size_t used = 0;
    const char *mod;
    for (unsigned i = 0; (mod = pokopia_mods_gameplay(i)) != NULL; ++i) {
        fingerprint = coop_mods_add(fingerprint, mod);
        if (used < n) {
            const int wrote = snprintf(what + used, n - used, "%s%s", i ? ", " : "", mod);
            used += wrote > 0 ? (size_t)wrote : 0;
        }
    }
    return fingerprint;
}

static int hex_ok(const char *s)
{
    if (strlen(s) != 32 || !strcmp(s, "00000000000000000000000000000000"))
        return 0;
    for (const char *p = s; *p; ++p)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')))
            return 0;
    return 1;
}

/* This console's Link Play player ID (nn::account::Uid, 32 hex digits), made once from the system's random source.
 * Every PS5 shares the port's fixed account, so this keeps two consoles apart in a room. */
static void load_uid(char out[33])
{
    FILE *f = fopen(LINKPLAY_UID_FILE, "r");
    if (f) {
        char line[64] = "";
        if (fgets(line, sizeof line, f))
            line[strcspn(line, " \r\n")] = '\0';
        fclose(f);
        if (hex_ok(line)) {
            memcpy(out, line, 33);
            return;
        }
    }
    unsigned char bytes[16] = {0};
    const int fd = open("/dev/urandom", O_RDONLY);
    const ssize_t got = fd >= 0 ? read(fd, bytes, sizeof bytes) : -1;
    if (fd >= 0)
        close(fd);
    if (got != (ssize_t)sizeof bytes) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t x = (uint64_t)now.tv_nsec * 0x9e3779b97f4a7c15ull ^ (uint64_t)time(NULL) ^ (uintptr_t)&got;
        for (size_t i = 0; i < sizeof bytes; ++i) {
            x ^= x << 13, x ^= x >> 7, x ^= x << 17;
            bytes[i] ^= (unsigned char)x;
        }
    }
    bytes[0] |= 1; /* never all zero */
    for (size_t i = 0; i < sizeof bytes; ++i)
        snprintf(out + 2 * i, 3, "%02x", bytes[i]);
    mkdir("/data/pokopia", 0777);
    f = fopen(LINKPLAY_UID_FILE, "w");
    if (f) {
        fprintf(f, "%s\n", out);
        fclose(f);
    }
}

coop_node *pokopia_linkplay_current(void)
{
    return node;
}

coop_node *pokopia_linkplay_node(void)
{
    coop_node *n = node;
    if (n)
        return pokopia_settings.link_play ? n : NULL;
    if (!pokopia_settings.link_play)
        return NULL;
    pthread_mutex_lock(&node_mutex);
    n = node;
    if (!n) {
        char uid[33];
        load_uid(uid);
        coop_cfg c;
        char err[256] = "";
        const int r = coop_cfg_parse_ex(&c, "auto", uid, "1", "", LINKPLAY_RELAY, err, sizeof err);
        if (r <= 0) {
            char line[320];
            snprintf(line, sizeof line, "linkplay: bad configuration (%s): Link Play off", err);
            say(line);
        } else {
            c.discovery = 0;        /* no DNS-SD on the PS5: rooms come from the relay's list */
            c.x_lan_sweep_off = 1;
            c.hooks.user = NULL;
            c.hooks.log = hook_log;
            c.hooks.sleep_ns = NULL; /* ldn and socket calls run with the loader's locks released */
            c.hooks.on_state = hook_state;
            c.hooks.build = hook_build;
            c.hooks.mods = hook_mods;
            n = coop_create(&c);
            char line[200];
            snprintf(line, sizeof line, "linkplay: %s (relay " LINKPLAY_RELAY ", room list %s)",
                     n ? "node ready" : "the co-op module did not start: Link Play off", c.x_list ? "on" : "off");
            say(line);
            if (n) { /* sockets must not block: a blocking read held the co-op lock until the relay hung up (12-06) */
                const csock probe = cplat_udp_open(0, 0, NULL);
                if (probe != CSOCK_BAD) {
                    uint8_t byte;
                    uint32_t ip;
                    uint16_t port;
                    const struct timeval wait = { .tv_sec = 1 }; /* if it does block, give up after a second */
                    setsockopt(probe, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
                    const int64_t start = cplat_now_ms();
                    const int64_t got = cplat_recvfrom(probe, &byte, 1, &ip, &port);
                    const int64_t took = cplat_now_ms() - start;
                    /* and a plain read, without the per-call flag: does the socket flag (SO_NBIO / FIONBIO) hold? */
                    const int64_t plain_start = cplat_now_ms();
                    (void)recv(probe, &byte, 1, 0);
                    const int64_t plain = cplat_now_ms() - plain_start;
                    cplat_close(probe);
                    snprintf(line, sizeof line,
                             "linkplay: socket reads %s (an empty read returned %lld after %lld ms; without the "
                             "per-call flag %lld ms)",
                             got == -1 && took < 100 ? "do not wait" : "WAIT", (long long)got, (long long)took,
                             (long long)plain);
                    say(line);
                }
            }
            node = n;
        }
    }
    pthread_mutex_unlock(&node_mutex);
    return n;
}
