/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_HORIZON_CMIF_H
#define POKOPIA_HORIZON_CMIF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    HZN_SFCI = 0x49434653,
    HZN_SFCO = 0x4f434653,
    HZN_CMIF_SESSION_REPLY_BYTES = 40,
    HZN_CMIF_DOMAIN_REPLY_BYTES = 56,
};

typedef struct {
    uint64_t address, size;
} HznGuestBuffer;

typedef struct {
    uint32_t type, copy_handle;
    bool has_pid, has_copy_handle, has_buffer_descriptors;
    bool has_output_buffer;
    const uint8_t *raw;
    size_t raw_size;
    HznGuestBuffer input, output;
} HznCmifRequest;

uint32_t hzn_cmif_read32(const uint8_t *p);
uint64_t hzn_cmif_read64(const uint8_t *p);

bool hzn_cmif_parse(const uint8_t *tls, size_t size, HznCmifRequest *request);
/* Also accepts one normal receive (B) descriptor without input descriptors. */
bool hzn_cmif_parse_with_output(const uint8_t *tls, size_t size, HznCmifRequest *request);
/* Requires exactly one normal A input and one normal B output. */
bool hzn_cmif_parse_with_input_output(const uint8_t *tls, size_t size, HznCmifRequest *request);
/* Also permits mode 1 (nonsecure) for the receive descriptor. */
bool hzn_cmif_parse_with_nonsecure_output(const uint8_t *tls, size_t size, HznCmifRequest *request);
/* Accepts exactly one normal auto-select output (one B and one C descriptor).
 * Both may be empty for a zero-byte transfer. The selected guest range is
 * returned in output, with the CMIF size entry excluded from raw_size. */
bool hzn_cmif_parse_with_auto_output(const uint8_t *tls, size_t size, HznCmifRequest *request);
/* Accepts one variable C output pointer and no other descriptors. */
bool hzn_cmif_parse_with_pointer_output(const uint8_t *tls, size_t size, HznCmifRequest *request);
/* Accepts exactly two ordered X input pointers and no special/output descriptors. */
bool hzn_cmif_parse_with_two_pointers(const uint8_t *tls, size_t size, HznCmifRequest *request,
                                      HznGuestBuffer *second);
/* Link Play: every buffer descriptor of a request. Inputs are A (send) or X (pointer) buffers, outputs B (receive)
 * or C (receive list) buffers; an auto-select buffer comes as one of each, the empty one unused. raw is the data
 * words after the alignment padding (the CMIF or domain header starts there). */
enum { HZN_HIPC_MAX_BUFFERS = 4 };
typedef struct {
    uint32_t type, copy_handle;
    bool has_pid, has_copy_handle;
    unsigned pointers, sends, receives, lists;
    HznGuestBuffer x[HZN_HIPC_MAX_BUFFERS], a[HZN_HIPC_MAX_BUFFERS], b[HZN_HIPC_MAX_BUFFERS], c[HZN_HIPC_MAX_BUFFERS];
    const uint8_t *raw;
    size_t raw_size;
} HznHipcRequest;
bool hzn_hipc_parse(const uint8_t *tls, size_t size, HznHipcRequest *request);
/* Input or output buffer number index, whichever descriptor kind carries it. */
HznGuestBuffer hzn_hipc_in(const HznHipcRequest *request, unsigned index);
HznGuestBuffer hzn_hipc_out(const HznHipcRequest *request, unsigned index);

bool hzn_cmif_reply(uint8_t *tls, size_t size, bool domain, uint32_t result,
                    const uint32_t *output);

/* Data bytes belong to the SFCO payload, not the domain object list. */
bool hzn_cmif_reply_data(uint8_t *tls, size_t size, bool domain, uint32_t result,
                         const void *payload, size_t payload_size);
bool hzn_cmif_reply_copy_handle(uint8_t *tls, size_t size, bool domain,
                               uint32_t result, uint32_t handle);
bool hzn_cmif_reply_copy_handle_data(uint8_t *tls, size_t size, uint32_t result,
                                   uint32_t handle, const void *payload, size_t payload_size);
/* Up to four copied handles and an optional payload. */
bool hzn_cmif_reply_copy_handles(uint8_t *tls, size_t size, bool domain, uint32_t result,
                                 const uint32_t *handles, unsigned count, const void *payload, size_t payload_size);
bool hzn_cmif_reply_move_handle(uint8_t *tls, size_t size, bool domain,
                               uint32_t result, uint32_t handle);
bool hzn_cmif_reply_move_handle_data(uint8_t *tls, size_t size, uint32_t result,
                                   uint32_t handle, const void *payload, size_t payload_size);

#endif

