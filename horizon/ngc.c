/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ngc.h"
#include "cmif.h"

#include <stdlib.h>
#include <string.h>

enum { INVALID_COMBINATION = 0xe801, INVALID_OBJECT = 0xf601, OUT_OF_RESOURCE = 0xce01, DOMAIN_ROOT = 1 };

bool hzn_ngc_init(HznNgc *session, HznNgcKind kind, const HznNgcConfig *config)
{
    HznNgcShared *shared = calloc(1, sizeof *shared);
    *session = (HznNgc){ .config = *config, .kind = kind, .shared = shared, .closed = shared == NULL };
    if (shared)
        shared->refs = 1;
    return shared != NULL;
}

void hzn_ngc_clone(HznNgc *session, const HznNgc *source)
{
    *session = *source;
    if (session->shared)
        ++session->shared->refs;
}

void hzn_ngc_close(HznNgc *session)
{
    if (session->shared && --session->shared->refs == 0)
        free(session->shared);
    session->shared = NULL;
    session->closed = true;
}

static HznNgcReply handled(uint32_t result)
{
    return (HznNgcReply){ .handled = true, .result = result };
}

static HznNgcReply wrote(bool ok)
{
    return handled(ok ? 0 : INVALID_COMBINATION);
}

static HznNgcReply boundary(uint32_t command)
{
    return (HznNgcReply){ .command = command };
}

/* Input buffer 0 to output buffer 0, as much as fits (the "filtered" text). */
static void echo(HznNgc *s, const HznHipcRequest *r)
{
    const HznGuestBuffer in = hzn_hipc_in(r, 0), out = hzn_hipc_out(r, 0);
    const size_t n = (size_t)(in.size < out.size ? in.size : out.size);
    if (!n || !s->config.guest)
        return;
    const void *src = s->config.guest(s->config.opaque, in.address, n, false);
    void *dst = s->config.guest(s->config.opaque, out.address, n, true);
    if (src && dst)
        memmove(dst, src, n);
}

/* nn::settings::Language order (Switchbrew): the LanguageCode of each, NUL padded to 8 bytes. */
static const char languages[][8] = { "ja",      "en-US", "fr",      "de",      "it",    "es",
                                     "zh-CN",   "ko",    "nl",      "pt",      "ru",    "zh-TW",
                                     "en-GB",   "fr-CA", "es-419",  "zh-Hans", "zh-Hant", "pt-BR" };
enum { LANGUAGES = sizeof languages / sizeof languages[0], LANGUAGES_V1 = 15, LANGUAGE_OUT_OF_RANGE = (625 << 9) | 105 };

/* GetAvailableLanguageCodes(2): as many codes as the output buffer holds, at most max; the count is the reply. */
static HznNgcReply language_codes(HznNgc *s, const HznHipcRequest *r, uint8_t *tls, size_t size, bool domain,
                                  uint32_t max)
{
    const HznGuestBuffer out = hzn_hipc_out(r, 0);
    uint32_t n = (uint32_t)(out.size / 8);
    if (n > max)
        n = max;
    uint8_t *dst = n && s->config.guest ? s->config.guest(s->config.opaque, out.address, (size_t)n * 8, true) : NULL;
    if (!dst)
        n = 0;
    for (uint32_t i = 0; i < n; ++i)
        memcpy(dst + i * 8, languages[i], 8);
    const int32_t count = (int32_t)n;
    return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &count, sizeof count));
}

static HznNgcReply settings(HznNgc *s, const HznHipcRequest *r, const uint8_t *cmif, uint8_t *tls, size_t size,
                            bool domain, uint32_t command)
{
    int32_t value = 0;
    switch (command) {
    case 0: /* GetLanguageCode */
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, languages[1], 8));
    case 1: /* GetAvailableLanguageCodes */
        return language_codes(s, r, tls, size, domain, LANGUAGES_V1);
    case 2: { /* MakeLanguageCode */
        const uint32_t language = hzn_cmif_read32(cmif + 16);
        if (language >= LANGUAGES)
            return wrote(hzn_cmif_reply_data(tls, size, domain, LANGUAGE_OUT_OF_RANGE, NULL, 0));
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, languages[language], 8));
    }
    case 3: /* GetAvailableLanguageCodeCount */
        value = LANGUAGES_V1;
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &value, sizeof value));
    case 4: /* GetRegionCode: Usa */
        value = 1;
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &value, sizeof value));
    case 5: /* GetAvailableLanguageCodes2 */
        return language_codes(s, r, tls, size, domain, LANGUAGES);
    case 6: /* GetAvailableLanguageCodeCount2 */
        value = LANGUAGES;
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &value, sizeof value));
    case 8: { /* GetQuestFlag: not a kiosk unit */
        const uint8_t flag = 0;
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &flag, sizeof flag));
    }
    case 11: { /* GetDeviceNickName: "Pokopia PS5", NUL padded */
        const HznGuestBuffer out = hzn_hipc_out(r, 0);
        const size_t n = out.size < 0x80 ? (size_t)out.size : 0x80;
        uint8_t *dst = n && s->config.guest ? s->config.guest(s->config.opaque, out.address, n, true) : NULL;
        if (dst) {
            static const char name[] = "Pokopia PS5";
            memset(dst, 0, n);
            memcpy(dst, name, n > sizeof name ? sizeof name : n - 1);
        }
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, NULL, 0));
    }
    default:
        return boundary(command);
    }
}

HznNgcReply hzn_ngc_send_sync(HznNgc *s, uint8_t *tls, size_t size)
{
    if (s->closed || !s->shared)
        return handled(INVALID_OBJECT);
    if (!tls || size < 8)
        return handled(INVALID_COMBINATION);
    const uint32_t type = hzn_cmif_read32(tls);
    if ((type == 2 || type == 15) && !hzn_cmif_read32(tls + 4)) {
        memset(tls, 0, 8);
        hzn_ngc_close(s);
        return handled(0);
    }
    HznHipcRequest r;
    if (!hzn_hipc_parse(tls, size, &r) || r.raw_size < 16)
        return handled(INVALID_COMBINATION);
    if (r.type == 5 || r.type == 7) {
        if (hzn_cmif_read32(r.raw) != HZN_SFCI)
            return handled(INVALID_COMBINATION);
        const uint32_t command = hzn_cmif_read32(r.raw + 8);
        if (command == 0) {
            s->shared->domain = true;
            const uint32_t root = DOMAIN_ROOT;
            return wrote(hzn_cmif_reply(tls, size, false, 0, &root));
        }
        if (command == 2 || command == 4) {
            const uint32_t handle = s->config.clone_session ? s->config.clone_session(s->config.opaque, s) : 0;
            return wrote(hzn_cmif_reply_move_handle(tls, size, false, handle ? 0 : OUT_OF_RESOURCE, handle));
        }
        if (command == 3) {
            const uint32_t capacity = 0x8000;
            return wrote(hzn_cmif_reply(tls, size, false, 0, &capacity));
        }
        return boundary(command);
    }
    if (r.type != 4 && r.type != 6)
        return boundary(UINT32_MAX);
    const bool domain = s->shared->domain;
    const uint8_t *cmif = r.raw;
    if (domain) {
        const uint32_t header = hzn_cmif_read32(cmif), id = hzn_cmif_read32(cmif + 4);
        if ((header & 0xff) == 2)
            return wrote(hzn_cmif_reply(tls, size, true, id == DOMAIN_ROOT ? 0 : INVALID_OBJECT, NULL));
        if ((header & 0xff) != 1 || (header >> 16) < 16 || (header >> 16) > r.raw_size - 16)
            return handled(INVALID_COMBINATION);
        if (id != DOMAIN_ROOT)
            return wrote(hzn_cmif_reply(tls, size, true, INVALID_OBJECT, NULL));
        cmif += 16;
    }
    if (hzn_cmif_read32(cmif) != HZN_SFCI)
        return handled(INVALID_COMBINATION);
    const uint32_t command = hzn_cmif_read32(cmif + 8);
    uint32_t value = 0;
    if (s->kind == HZN_SET)
        return settings(s, &r, cmif, tls, size, domain, command);
    if (s->kind == HZN_NGCT) {
        if (command == 0) /* Match: nothing matched */
            return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &value, sizeof value));
        if (command == 1) { /* Filter: the text as sent */
            echo(s, &r);
            return wrote(hzn_cmif_reply_data(tls, size, domain, 0, NULL, 0));
        }
        return boundary(command);
    }
    switch (command) {
    case 0: /* GetContentVersion */
        value = 1;
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &value, sizeof value));
    case 1: /* Check: no check matched */
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &value, sizeof value));
    case 2: /* Mask: the text as sent, no word masked */
        echo(s, &r);
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, &value, sizeof value));
    case 3: /* Reload */
        return wrote(hzn_cmif_reply_data(tls, size, domain, 0, NULL, 0));
    default:
        return boundary(command);
    }
}
