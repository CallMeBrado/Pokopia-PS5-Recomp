/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cmif.h"

#include <string.h>

uint32_t hzn_cmif_read32(const uint8_t *p)
{
    uint32_t result;
    memcpy(&result, p, sizeof result);
    return result;
}

uint64_t hzn_cmif_read64(const uint8_t *p)
{
    uint64_t result;
    memcpy(&result, p, sizeof result);
    return result;
}

typedef enum { NO_OUTPUT, NORMAL_OUTPUT, NONSECURE_OUTPUT, AUTO_OUTPUT, INPUT_OUTPUT, POINTER_OUTPUT } OutputMode;

static bool parse_request(const uint8_t *tls, size_t size, HznCmifRequest *request,
                          OutputMode output_mode, HznGuestBuffer *second_pointer)
{
    if (size < 8)
        return false;
    uint32_t h0 = hzn_cmif_read32(tls);
    uint32_t h1 = hzn_cmif_read32(tls + 4);
    unsigned pointers = (h0 >> 16) & 15;
    unsigned sends = (h0 >> 20) & 15;
    unsigned receives = (h0 >> 24) & 15;
    unsigned receive_mode = (h1 >> 10) & 15;
    bool c_output = output_mode == POINTER_OUTPUT;
    if (second_pointer && (pointers != 2 || sends || receives || (h1 & UINT32_C(0xfffffc00))))
        return false;
    if (pointers > (second_pointer ? 2u : 1u) || sends > 1 || (h0 >> 28))
        return false;
    if (output_mode == INPUT_OUTPUT && (pointers || sends != 1 || receives != 1 ||
        (h1 & UINT32_C(0x7ffffc00))))
        return false;
    if (output_mode == AUTO_OUTPUT || c_output) {
        uint32_t type = h0 & 0xffff;
        if (receive_mode != 3 || receives != (c_output ? 0u : 1u) || (h1 >> 14) ||
            (type != 4 && type != 6) || (c_output && (pointers || sends)))
            return false;
    } else if (receive_mode) {
        return false;
    }
    if (receives && (output_mode == NO_OUTPUT || receives != 1 || pointers ||
        (sends && output_mode != INPUT_OUTPUT)))
        return false;

    *request = (HznCmifRequest){ .type = h0 & 0xffff,
                                 .has_buffer_descriptors = pointers || sends || receives || c_output,
                                 .has_output_buffer = receives != 0 || c_output };
    size_t pos = 8;
    if (h1 >> 31) {
        if (size - pos < 4)
            return false;
        uint32_t special = hzn_cmif_read32(tls + pos);
        if (special > 3)
            return false; /* At most one copy handle, no moved handles. */
        pos += 4;
        if (special & 1) {
            if (size - pos < 8)
                return false;
            request->has_pid = true;
            pos += 8; /* The kernel supplies the PID, not the guest. */
        }
        if (special & 2) {
            if (size - pos < 4)
                return false;
            request->has_copy_handle = true;
            request->copy_handle = hzn_cmif_read32(tls + pos);
            pos += 4;
        }
    }

    for (unsigned i = 0; i < pointers; ++i) {
        if (size - pos < 8)
            return false;
        uint32_t bits = hzn_cmif_read32(tls + pos);
        if (second_pointer && (bits & 15) != i)
            return false;
        HznGuestBuffer *pointer = i ? second_pointer : &request->input;
        *pointer = (HznGuestBuffer){
            hzn_cmif_read32(tls + pos + 4) | ((uint64_t)((bits >> 12) & 15) << 32) |
                                            ((uint64_t)((bits >> 6) & 7) << 36),
            bits >> 16,
        };
        pos += 8;
    }
    if (sends) {
        if (size - pos < 12)
            return false;
        uint32_t bits = hzn_cmif_read32(tls + pos + 8);
        if (output_mode == INPUT_OUTPUT && (bits & UINT32_C(0x00ffffe3)))
            return false;
        uint64_t address = hzn_cmif_read32(tls + pos + 4) |
                           ((uint64_t)((bits >> 28) & 15) << 32) |
                           ((uint64_t)((bits >> 2) & 7) << 36);
        if (address)
            request->input = (HznGuestBuffer){
                address, hzn_cmif_read32(tls + pos) | ((uint64_t)((bits >> 24) & 15) << 32),
            };
        pos += 12;
    }
    if (receives) {
        if (size - pos < 12)
            return false;
        uint32_t bits = hzn_cmif_read32(tls + pos + 8);
        if ((bits & 3) > (output_mode == NONSECURE_OUTPUT ? 1u : 0u))
            return false;
        if (output_mode == INPUT_OUTPUT && (bits & UINT32_C(0x00ffffe0)))
            return false;
        request->output = (HznGuestBuffer){
            hzn_cmif_read32(tls + pos + 4) | ((uint64_t)((bits >> 28) & 15) << 32) |
                                            ((uint64_t)((bits >> 2) & 0x3fffff) << 36),
            hzn_cmif_read32(tls + pos) | ((uint64_t)((bits >> 24) & 15) << 32),
        };
        pos += 12;
    }

    size_t bytes = (h1 & 0x3ff) * 4;
    size_t pad = (16 - pos % 16) % 16;
    if (bytes > size - pos || pad > bytes)
        return false;
    request->raw = tls + pos + pad;
    request->raw_size = bytes - pad;
    if (output_mode == AUTO_OUTPUT || c_output) {
        /* A single variable C descriptor follows the HIPC data words. Its
         * u16 CMIF size entry occupies the start of the final data word. */
        if (request->raw_size < 4 || size - pos - bytes < 8)
            return false;
        const uint8_t *entry = tls + pos + bytes;
        uint32_t high_and_size = hzn_cmif_read32(entry + 4);
        HznGuestBuffer pointer = {
            hzn_cmif_read32(entry) | ((uint64_t)(high_and_size & 0xffff) << 32),
            high_and_size >> 16,
        };
        bool have_alias = request->output.address || request->output.size;
        if ((have_alias && (pointer.address || pointer.size)) ||
            (request->output.size && !request->output.address) || (pointer.size && !pointer.address))
            return false;
        if (!have_alias) {
            uint16_t pointer_size;
            memcpy(&pointer_size, entry - 4, sizeof pointer_size);
            if ((pointer.address || pointer.size) && pointer_size != pointer.size)
                return false;
            request->output = pointer;
        }
        request->raw_size -= 4;
    }
    return true;
}

bool hzn_cmif_parse(const uint8_t *tls, size_t size, HznCmifRequest *request)
{
    return parse_request(tls, size, request, NO_OUTPUT, NULL);
}

bool hzn_cmif_parse_with_output(const uint8_t *tls, size_t size, HznCmifRequest *request)
{
    return parse_request(tls, size, request, NORMAL_OUTPUT, NULL);
}

bool hzn_cmif_parse_with_input_output(const uint8_t *tls, size_t size, HznCmifRequest *request)
{
    return parse_request(tls, size, request, INPUT_OUTPUT, NULL);
}

bool hzn_cmif_parse_with_nonsecure_output(const uint8_t *tls, size_t size, HznCmifRequest *request)
{
    return parse_request(tls, size, request, NONSECURE_OUTPUT, NULL);
}

bool hzn_cmif_parse_with_auto_output(const uint8_t *tls, size_t size, HznCmifRequest *request)
{
    return parse_request(tls, size, request, AUTO_OUTPUT, NULL);
}

bool hzn_cmif_parse_with_pointer_output(const uint8_t *tls, size_t size, HznCmifRequest *request)
{
    return parse_request(tls, size, request, POINTER_OUTPUT, NULL);
}

bool hzn_cmif_parse_with_two_pointers(const uint8_t *tls, size_t size, HznCmifRequest *request,
                                      HznGuestBuffer *second)
{
    return second && parse_request(tls, size, request, NO_OUTPUT, second);
}

static void write32(uint8_t *p, uint32_t value)
{
    memcpy(p, &value, sizeof value);
}

static bool write_reply(uint8_t *tls, size_t size, bool domain, uint32_t result,
                        const void *payload, size_t payload_size, uint32_t objects,
                        uint32_t handle, uint32_t special)
{
    /* A single handle ends on the raw data's 16-byte boundary. The entire
     * alignment budget then follows the payload instead of straddling it. */
    size_t headers = domain ? 32 : 16;
    if (payload_size > 0x3ff * 4 - 16 - headers)
        return false;
    size_t raw_bytes = 16 + headers + ((payload_size + 3) & ~(size_t)3);
    size_t total = (special ? 16 : 8) + raw_bytes;
    if (size < total)
        return false;

    memset(tls, 0, total);
    write32(tls + 4, (uint32_t)(raw_bytes / 4) | (special ? 0x80000000u : 0));
    if (special) {
        write32(tls + 8, special);
        write32(tls + 12, handle);
    }
    if (domain)
        write32(tls + 16, objects);
    uint8_t *sfco = tls + (domain ? 32 : 16);
    write32(sfco, HZN_SFCO);
    write32(sfco + 8, result);
    if (payload_size)
        memcpy(sfco + 16, payload, payload_size);
    return true;
}

bool hzn_cmif_reply(uint8_t *tls, size_t size, bool domain, uint32_t result,
                    const uint32_t *output)
{
    return write_reply(tls, size, domain, result, output, output ? sizeof *output : 0,
                       domain && output ? 1 : 0, 0, 0);
}

bool hzn_cmif_reply_data(uint8_t *tls, size_t size, bool domain, uint32_t result,
                         const void *payload, size_t payload_size)
{
    return write_reply(tls, size, domain, result, payload, payload_size, 0, 0, 0);
}

bool hzn_cmif_reply_copy_handle(uint8_t *tls, size_t size, bool domain,
                               uint32_t result, uint32_t handle)
{
    return write_reply(tls, size, domain, result, NULL, 0, 0, handle, result ? 0 : 2);
}

bool hzn_cmif_reply_copy_handle_data(uint8_t *tls, size_t size, uint32_t result,
                                   uint32_t handle, const void *payload, size_t payload_size)
{
    if (result)
        return hzn_cmif_reply(tls, size, false, result, NULL);
    if (!handle || (!payload && payload_size))
        return false;
    return write_reply(tls, size, false, 0, payload, payload_size, 0, handle, 2);
}

bool hzn_cmif_reply_move_handle(uint8_t *tls, size_t size, bool domain,
                               uint32_t result, uint32_t handle)
{
    return write_reply(tls, size, domain, result, NULL, 0, 0, handle, result ? 0 : 0x20);
}

bool hzn_cmif_reply_move_handle_data(uint8_t *tls, size_t size, uint32_t result,
                                   uint32_t handle, const void *payload, size_t payload_size)
{
    if (result)
        return hzn_cmif_reply(tls, size, false, result, NULL);
    if (!handle || (!payload && payload_size))
        return false;
    return write_reply(tls, size, false, 0, payload, payload_size, 0, handle, 0x20);
}

/* Link Play (ldn:u and the game's sockets): every buffer descriptor of a request, for services whose commands mix them. */
bool hzn_hipc_parse(const uint8_t *tls, size_t size, HznHipcRequest *request)
{
    if (size < 8)
        return false;
    const uint32_t h0 = hzn_cmif_read32(tls), h1 = hzn_cmif_read32(tls + 4);
    const unsigned pointers = (h0 >> 16) & 15, sends = (h0 >> 20) & 15, receives = (h0 >> 24) & 15,
                   exchanges = (h0 >> 28) & 15, receive_mode = (h1 >> 10) & 15;
    if (pointers > HZN_HIPC_MAX_BUFFERS || sends > HZN_HIPC_MAX_BUFFERS || receives > HZN_HIPC_MAX_BUFFERS || exchanges ||
        receive_mode == 1 || (receive_mode > 2 && receive_mode - 2 > HZN_HIPC_MAX_BUFFERS))
        return false;
    *request = (HznHipcRequest){ .type = h0 & 0xffff };
    size_t pos = 8;
    if (h1 >> 31) {
        if (size - pos < 4)
            return false;
        const uint32_t special = hzn_cmif_read32(tls + pos);
        const unsigned copies = (special >> 1) & 15, moves = (special >> 5) & 15;
        if (copies > 1 || moves)
            return false;
        pos += 4;
        if (special & 1) {
            if (size - pos < 8)
                return false;
            request->has_pid = true;
            pos += 8;
        }
        if (copies) {
            if (size - pos < 4)
                return false;
            request->has_copy_handle = true;
            request->copy_handle = hzn_cmif_read32(tls + pos);
            pos += 4;
        }
    }
    for (unsigned i = 0; i < pointers; ++i, pos += 8) {
        if (size - pos < 8)
            return false;
        const uint32_t bits = hzn_cmif_read32(tls + pos);
        request->x[i] = (HznGuestBuffer){ hzn_cmif_read32(tls + pos + 4) | ((uint64_t)((bits >> 12) & 15) << 32) |
                                              ((uint64_t)((bits >> 6) & 7) << 36),
                                          bits >> 16 };
    }
    for (unsigned i = 0; i < sends + receives; ++i, pos += 12) {
        if (size - pos < 12)
            return false;
        const uint32_t bits = hzn_cmif_read32(tls + pos + 8);
        const HznGuestBuffer buffer = { hzn_cmif_read32(tls + pos + 4) | ((uint64_t)((bits >> 28) & 15) << 32) |
                                            ((uint64_t)((bits >> 2) & 7) << 36),
                                        hzn_cmif_read32(tls + pos) | ((uint64_t)((bits >> 24) & 15) << 32) };
        if (i < sends)
            request->a[i] = buffer;
        else
            request->b[i - sends] = buffer;
    }
    request->pointers = pointers;
    request->sends = sends;
    request->receives = receives;
    const size_t bytes = (h1 & 0x3ff) * 4, pad = (16 - pos % 16) % 16;
    if (bytes > size - pos || pad > bytes)
        return false;
    request->raw = tls + pos + pad;
    request->raw_size = bytes - pad;
    const unsigned lists = receive_mode == 2 ? 1 : receive_mode > 2 ? receive_mode - 2 : 0;
    size_t list_pos = pos + bytes;
    for (unsigned i = 0; i < lists; ++i, list_pos += 8) {
        if (size - list_pos < 8)
            return false;
        const uint32_t high_and_size = hzn_cmif_read32(tls + list_pos + 4);
        request->c[i] = (HznGuestBuffer){ hzn_cmif_read32(tls + list_pos) | ((uint64_t)(high_and_size & 0xffff) << 32),
                                          high_and_size >> 16 };
    }
    request->lists = lists;
    return true;
}

HznGuestBuffer hzn_hipc_in(const HznHipcRequest *request, unsigned index)
{
    if (index < request->sends && request->a[index].address && request->a[index].size)
        return request->a[index];
    if (index < request->pointers)
        return request->x[index];
    return index < request->sends ? request->a[index] : (HznGuestBuffer){0};
}

HznGuestBuffer hzn_hipc_out(const HznHipcRequest *request, unsigned index)
{
    if (index < request->receives && request->b[index].address && request->b[index].size)
        return request->b[index];
    if (index < request->lists)
        return request->c[index];
    return index < request->receives ? request->b[index] : (HznGuestBuffer){0};
}

bool hzn_cmif_reply_copy_handles(uint8_t *tls, size_t size, bool domain, uint32_t result,
                                 const uint32_t *handles, unsigned count, const void *payload, size_t payload_size)
{
    if (result || !count)
        return write_reply(tls, size, domain, result, result ? NULL : payload, result ? 0 : payload_size, 0, 0, 0);
    if (count > 4 || !handles || payload_size > 0x100)
        return false;
    const size_t start = 8 + 4 + 4 * count, pad = (16 - start % 16) % 16, headers = domain ? 32 : 16;
    const size_t raw_bytes = pad + headers + ((payload_size + 3) & ~(size_t)3), total = start + raw_bytes;
    if (size < total)
        return false;
    memset(tls, 0, total);
    write32(tls + 4, (uint32_t)(raw_bytes / 4) | 0x80000000u);
    write32(tls + 8, count << 1);
    for (unsigned i = 0; i < count; ++i)
        write32(tls + 12 + 4 * i, handles[i]);
    uint8_t *data = tls + start + pad;
    uint8_t *sfco = data + (domain ? 16 : 0);
    write32(sfco, HZN_SFCO);
    write32(sfco + 8, 0);
    if (payload_size)
        memcpy(sfco + 16, payload, payload_size);
    return true;
}
