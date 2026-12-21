/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: HTTPS through the PS5's own HTTP library (libSceHttp2, with libSceSsl and the console's certificates), for
 * Modtopia mods' network requests (mods.c) and the mod hub (mods_hub.c). Blocking; call it off the game's threads. */
#include "https.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __PROSPERO__
int sceNetInit(void);
int sceNetPoolCreate(const char *name, int size, int flags);
int sceSslInit(size_t pool_size);
int sceHttp2Init(int net_pool, int ssl_context, size_t pool_size, int max_requests);
int sceHttp2CreateTemplate(int context, const char *user_agent, int http_version, int auto_proxy);
int sceHttp2DeleteTemplate(int template_id);
int sceHttp2CreateRequestWithURL(int template_id, const char *method, const char *url, uint64_t content_length);
int sceHttp2DeleteRequest(int request);
int sceHttp2AddRequestHeader(int id, const char *name, const char *value, uint32_t mode);
int sceHttp2SetAutoRedirect(int id, int enable);
int sceHttp2SetConnectTimeOut(int id, uint32_t usec);
int sceHttp2SetSendTimeOut(int id, uint32_t usec);
int sceHttp2SetRecvTimeOut(int id, uint32_t usec);
int sceHttp2SendRequest(int request, const void *post_data, size_t size);
int sceHttp2GetStatusCode(int request, int *status);
int sceHttp2ReadData(int request, void *data, size_t size);
int sceHttpInit(int net_pool, int ssl_context, size_t pool_size);
int sceHttpCreateTemplate(int context, const char *user_agent, int http_version, int auto_proxy);
int sceHttpCreateConnectionWithURL(int template_id, const char *url, int keep_alive);
int sceHttpDeleteConnection(int connection);
int sceHttpCreateRequestWithURL(int connection, int method, const char *url, uint64_t content_length);
int sceHttpDeleteRequest(int request);
int sceHttpAddRequestHeader(int id, const char *name, const char *value, uint32_t mode);
int sceHttpSetAutoRedirect(int id, int enable);
int sceHttpSetConnectTimeOut(int id, uint32_t usec);
int sceHttpSetSendTimeOut(int id, uint32_t usec);
int sceHttpSetRecvTimeOut(int id, uint32_t usec);
int sceHttpSendRequest(int request, const void *post_data, size_t size);
int sceHttpGetStatusCode(int request, int *status);
int sceHttpReadData(int request, void *data, size_t size);
void pokopia_mods_trace(const char *format, ...);

static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;
static bool tried;
static int api;              /* 1: libSceHttp, 2: libSceHttp2, 0: none */
static int template_id = -1;
static char init_error[96];

static void init(void)
{
    sceNetInit(); /* already done by the system for an app: its answer does not matter */
    const int pool = sceNetPoolCreate("pokopia-https", 128 * 1024, 0);
    const int ssl = sceSslInit(256 * 1024);
    if (pool < 0 || ssl < 0) {
        snprintf(init_error, sizeof init_error, "network library (%#x, %#x)", pool, ssl);
        return;
    }
    /* libSceHttp first (the PS4-era API), then libSceHttp2 */
    int context = sceHttpInit(pool, ssl, 256 * 1024);
    if (context >= 0) {
        template_id = sceHttpCreateTemplate(context, "Pokopia-PS5", 2 /* HTTP/1.1 */, 0);
        if (template_id >= 0) {
            api = 1;
            return;
        }
    }
    const int first = context >= 0 ? template_id : context;
    context = sceHttp2Init(pool, ssl, 256 * 1024, 8);
    if (context >= 0) {
        template_id = sceHttp2CreateTemplate(context, "Pokopia-PS5", 1, 0);
        if (template_id >= 0) {
            api = 2;
            return;
        }
    }
    snprintf(init_error, sizeof init_error, "HTTP library (%#x, %#x)", first, context >= 0 ? template_id : context);
}

int pokopia_https(const char *method, const char *url, const char *content_type, const void *body, size_t body_size,
                  bool follow_redirects, size_t limit, char **out, size_t *out_size, char *error, size_t error_room)
{
    *out = NULL;
    *out_size = 0;
    pthread_mutex_lock(&init_lock);
    if (!tried) {
        tried = true;
        init();
        pokopia_mods_trace("https: %s", api == 1 ? "libSceHttp" : api == 2 ? "libSceHttp2" : init_error);
    }
    pthread_mutex_unlock(&init_lock);
    if (!api) {
        snprintf(error, error_room, "%s", init_error);
        return 0;
    }
    const size_t content = body ? body_size : 0;
    int connection = -1, request;
    if (api == 1) {
        connection = sceHttpCreateConnectionWithURL(template_id, url, 1);
        if (connection < 0) {
            snprintf(error, error_room, "connection (%#x)", connection);
            return 0;
        }
        request = sceHttpCreateRequestWithURL(connection, !strcmp(method, "POST") ? 1 : 0, url, content);
    } else {
        request = sceHttp2CreateRequestWithURL(template_id, method, url, content);
    }
    if (request < 0) {
        snprintf(error, error_room, "request (%#x)", request);
        if (connection >= 0)
            sceHttpDeleteConnection(connection);
        return 0;
    }
#define CALL(f, ...) (api == 1 ? sceHttp##f(__VA_ARGS__) : sceHttp2##f(__VA_ARGS__))
    CALL(SetAutoRedirect, request, follow_redirects ? 1 : 0);
    CALL(SetConnectTimeOut, request, 15 * 1000000u);
    CALL(SetSendTimeOut, request, 30 * 1000000u);
    CALL(SetRecvTimeOut, request, 30 * 1000000u);
    if (content_type)
        CALL(AddRequestHeader, request, "Content-Type", content_type, 0);
    int status = 0;
    int r = CALL(SendRequest, request, body, content);
    if (r < 0) {
        snprintf(error, error_room, "send (%#x)", r);
    } else if ((r = CALL(GetStatusCode, request, &status)) < 0) {
        snprintf(error, error_room, "status (%#x)", r);
        status = 0;
    } else {
        size_t size = 0, room = 64 * 1024;
        char *data = malloc(room + 1);
        while (data) {
            if (size == room) {
                if (room >= limit) {
                    snprintf(error, error_room, "the answer is larger than %zu bytes", limit);
                    free(data);
                    data = NULL;
                    status = 0;
                    break;
                }
                room = room * 2 > limit ? limit : room * 2;
                char *bigger = realloc(data, room + 1);
                if (!bigger) {
                    free(data);
                    data = NULL;
                    break;
                }
                data = bigger;
            }
            const int got = CALL(ReadData, request, data + size, room - size);
            if (got < 0) {
                snprintf(error, error_room, "read (%#x)", got);
                free(data);
                data = NULL;
                status = 0;
                break;
            }
            if (!got)
                break;
            size += (size_t)got;
        }
        if (data) {
            data[size] = 0;
            *out = data;
            *out_size = size;
        }
    }
    CALL(DeleteRequest, request);
#undef CALL
    if (connection >= 0)
        sceHttpDeleteConnection(connection);
    return status;
}
#else
int pokopia_https(const char *method, const char *url, const char *content_type, const void *body, size_t body_size,
                  bool follow_redirects, size_t limit, char **out, size_t *out_size, char *error, size_t error_room)
{
    (void)method, (void)url, (void)content_type, (void)body, (void)body_size, (void)follow_redirects, (void)limit;
    *out = NULL;
    *out_size = 0;
    snprintf(error, error_room, "no network here");
    return 0;
}
#endif
