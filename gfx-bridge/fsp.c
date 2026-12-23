/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "fsp.h"
#include "romfs.h"
#include "dlc.h"
#include "../horizon/cmif.h"
#include "../horizon/account_identity.h"
#include "../horizon/save_store.h"
#include "../horizon/save_backup.h"
#ifdef POKOPIA_SPARSE_HEAP
#include "../horizon/heap_sparse.h"
#endif

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* RomFS bytes served. Updated under the loader's kernel lock; read by its load stats. */
uint64_t hzn_fsp_romfs_bytes;
/* R70: RomFS read count, and a per-read trace (launch-relative time, latency,
 * size, file) for the first reads, to see where startup waits. */
uint64_t hzn_fsp_romfs_reads;
#if defined(__PROSPERO__)
#include <time.h>
extern uint64_t pokopia_boot_monotonic_ns(void);
/* R71: the guest thread issuing the read and the return address of its IPC call. */
extern uint64_t pokopia_trace_guest_tid(void);
extern uint64_t pokopia_trace_guest_lr(void);
enum { FSP_TRACE_READS = 60000 };
static FILE *fsp_trace;
static unsigned fsp_trace_count;
#endif

#ifdef _WIN32
#define seek_file _fseeki64
#define tell_file _ftelli64
#else
#define seek_file fseeko
#define tell_file ftello
#endif

enum {
    INVALID_ADDRESS = 0xcc01,
    OUT_OF_RESOURCE = 0xce01,
    INVALID_COMBINATION = 0xe801,
    INVALID_OBJECT = 0xf601,
    FS_GENERIC_FAILURE = 0x3e802,
    FS_TARGET_NOT_FOUND = 0x7d402,
    FS_OUT_OF_RANGE = 0x177a02,
    FS_INVALID_ARGUMENT = 0x2ee202,
    FS_READ_NOT_PERMITTED = 0x307402,
    FS_WRITE_NOT_PERMITTED = 0x307602,
    SAVE_OPEN_READ = 1,
    SAVE_OPEN_WRITE = 2,
    SAVE_OPEN_ALLOW_APPEND = 4,
    SAVE_WRITE_FLUSH = 1,
    DOMAIN_ROOT = 1,
    SAVE_PATH_BYTES = 0x301,
};

static const char proxy_type[] = "IFileSystemProxy";
static const char storage_type[] = "IStorage";
static const char save_type[] = "IFileSystem";
static const char file_type[] = "IFile";

void hzn_fsp_init(HznFsp *fsp, const char *romfs_root, HznFspWriteGuest write_guest,
                  HznFspClone clone, void *opaque)
{
    hzn_romfs_root = romfs_root; /* 1.5.0: mods' patches read the game's files */
    *fsp = (HznFsp){ .romfs_root = romfs_root, .write_guest = write_guest, .clone = clone,
                     .opaque = opaque, .next_object_id = DOMAIN_ROOT + 1 };
}

void hzn_fsp_set_read_log(HznFsp *fsp, FILE *log)
{
    fsp->read_log = log;
}

void hzn_fsp_set_save_root(HznFsp *fsp, const char *save_root, HznFspReadGuest read_guest)
{
    fsp->save_root = save_root;
    fsp->read_guest = read_guest;
}

static void close_save_file(HznSaveFile *file)
{
    if (file->stream)
        fclose(file->stream);
    *file = (HznSaveFile){0};
}

void hzn_fsp_close(HznFsp *fsp)
{
    for (size_t i = 0; i < sizeof fsp->files / sizeof fsp->files[0]; ++i)
        close_save_file(&fsp->files[i]);
}

static HznFspReply svc_result(uint32_t result)
{
    return (HznFspReply){ .kind = HZN_FSP_REPLY, .result = result };
}

static HznFspReply boundary(uint32_t command, uint32_t id, const char *type)
{
    return (HznFspReply){ .kind = HZN_FSP_BOUNDARY, .command = command,
                          .object_id = id, .object_type = type };
}

/* R74: failing FS replies are logged with the session kind and command. */
FILE *hzn_fsp_error_log;

/* R75: every save-filesystem operation, capped, so a run shows whether the
 * game saved and whether the boot-time read found it. 1.5.1: commits and failures past the cap too (a cap of their own):
 * a long session's log still shows whether its last save was finished. */
static void trace_save(const char *what, const char *path, uint64_t a, uint64_t b, uint32_t result)
{
    static unsigned lines, late_lines;
    if (!hzn_fsp_error_log)
        return;
    if (lines < 400)
        ++lines;
    else if ((result || !strcmp(what, "commit")) && late_lines < 2000)
        ++late_lines;
    else
        return;
    fprintf(hzn_fsp_error_log, "fsp save %s %s %#" PRIx64 " %#" PRIx64 " result=%#x\n", what, path ? path : "-", a, b,
            result);
    fflush(hzn_fsp_error_log);
}
static char fsp_current_kind = '?';
static uint32_t fsp_current_command;

static HznFspReply reply_cmif(uint8_t *tls, size_t size, bool domain, uint32_t result,
                              const uint32_t *output)
{
    static unsigned logged;
    if (result && hzn_fsp_error_log && logged < 64) {
        ++logged;
        fprintf(hzn_fsp_error_log, "fsp: %c command %u failed result=%#x\n", fsp_current_kind,
                fsp_current_command, result);
        fflush(hzn_fsp_error_log);
    }
    return svc_result(hzn_cmif_reply(tls, size, domain, result, output) ? 0 : INVALID_COMBINATION);
}

static HznFspReply control(HznFsp *fsp, uint8_t *tls, size_t size, const HznCmifRequest *request)
{
    const uint8_t *raw = request->raw;
    if (request->raw_size < 16 || hzn_cmif_read32(raw) != HZN_SFCI ||
        request->has_pid || request->has_copy_handle || request->has_buffer_descriptors)
        return svc_result(INVALID_COMBINATION);
    uint32_t command = hzn_cmif_read32(raw + 8);
    if (command == 3) {
        const uint16_t bytes = 0x8000;
        return svc_result(hzn_cmif_reply_data(tls, size, false, 0, &bytes, sizeof bytes)
                          ? 0 : INVALID_COMBINATION);
    }
    if (command == 0) {
        const uint32_t id = DOMAIN_ROOT;
        HznFspReply reply = reply_cmif(tls, size, false, 0, &id);
        if (!reply.result && !fsp->domain) {
            fsp->domain = true;
            fsp->root_open = true;
        }
        return reply;
    }
    if (command == 2 || command == 4) {
        if (request->raw_size < (command == 4 ? 20u : 16u) || size < HZN_CMIF_SESSION_REPLY_BYTES + 8)
            return svc_result(INVALID_COMBINATION);
        if (!fsp->clone)
            return boundary(command, 0, proxy_type);
        uint32_t handle = fsp->clone(fsp->opaque, fsp);
        return svc_result(hzn_cmif_reply_move_handle(tls, size, false,
                          handle ? 0 : OUT_OF_RESOURCE, handle) ? 0 : INVALID_COMBINATION);
    }
    return boundary(command, 0, proxy_type);
}

static uint32_t *find_object(uint32_t *objects, size_t count, uint32_t id)
{
    for (size_t i = 0; i < count; ++i)
        if (objects[i] == id)
            return &objects[i];
    return NULL;
}

#define FIND_OBJECT(objects, id) find_object((objects), sizeof (objects) / sizeof (objects)[0], (id))

static HznFspReply add_object(HznFsp *fsp, uint8_t *tls, size_t size, uint32_t *slot)
{
    if (!slot || fsp->next_object_id == UINT32_MAX)
        return reply_cmif(tls, size, true, OUT_OF_RESOURCE, NULL);
    uint32_t id = fsp->next_object_id;
    HznFspReply reply = reply_cmif(tls, size, true, 0, &id);
    if (!reply.result) {
        *slot = id;
        ++fsp->next_object_id;
    }
    return reply;
}

static HznFspReply open_storage(HznFsp *fsp, uint8_t *tls, size_t size)
{
    if (!fsp->romfs_verified) {
        if (!hzn_romfs_verify_logged(fsp->romfs_root, fsp->read_log))
            return reply_cmif(tls, size, true, FS_TARGET_NOT_FOUND, NULL);
        fsp->romfs_verified = true;
    }
    return add_object(fsp, tls, size, FIND_OBJECT(fsp->storage_objects, 0));
}

/* OpenDataStorageByDataId (u8 storage id, u64 data id): an installed add-on's RomFS, else not found. */
static HznFspReply open_add_on(HznFsp *fsp, uint8_t *tls, size_t size, const HznCmifRequest *request, size_t in_size)
{
    if (in_size < 32 || request->has_pid || request->has_copy_handle || request->has_buffer_descriptors)
        return svc_result(INVALID_COMBINATION);
    const uint64_t data_id = hzn_cmif_read64(request->raw + 40);
    if (fsp->read_log) {
        fprintf(fsp->read_log, "fsp: open data storage %#" PRIx64 " (storage %u): %s\n", data_id,
                (unsigned)request->raw[32], pokopia_dlc_find(data_id) ? "installed add-on" : "not installed");
        fflush(fsp->read_log);
    }
    if (!pokopia_dlc_find(data_id))
        return reply_cmif(tls, size, true, FS_TARGET_NOT_FOUND, NULL);
    for (size_t i = 0; i < sizeof fsp->aoc_objects / sizeof fsp->aoc_objects[0]; ++i) {
        if (fsp->aoc_objects[i])
            continue;
        HznFspReply reply = add_object(fsp, tls, size, &fsp->aoc_objects[i]);
        if (!reply.result)
            fsp->aoc_ids[i] = data_id;
        return reply;
    }
    return reply_cmif(tls, size, true, OUT_OF_RESOURCE, NULL);
}

/* IStorage on an add-on: Read (offset, size; output buffer), Flush, GetSize. */
static HznFspReply add_on_storage(HznFsp *fsp, uint8_t *tls, size_t size, const HznCmifRequest *request,
                                  size_t in_size, uint32_t command, uint64_t data_id)
{
    const PokopiaDlc *dlc = pokopia_dlc_find(data_id);
    if (!dlc)
        return reply_cmif(tls, size, true, FS_TARGET_NOT_FOUND, NULL);
    if (command == 0) {
        if (in_size != 32 || !request->has_output_buffer || request->has_pid || request->has_copy_handle)
            return svc_result(INVALID_COMBINATION);
        const uint64_t offset = hzn_cmif_read64(request->raw + 32), bytes = hzn_cmif_read64(request->raw + 40);
        if (offset > dlc->size || bytes > dlc->size - offset)
            return reply_cmif(tls, size, true, FS_OUT_OF_RANGE, NULL);
        if (bytes > request->output.size || bytes > SIZE_MAX)
            return reply_cmif(tls, size, true, FS_INVALID_ARGUMENT, NULL);
        if (bytes) {
            void *output = fsp->write_guest ? fsp->write_guest(fsp->opaque, request->output.address, (size_t)bytes) : NULL;
            if (!output)
                return svc_result(INVALID_ADDRESS);
            if (!pokopia_dlc_read(data_id, offset, output, (size_t)bytes))
                return reply_cmif(tls, size, true, FS_GENERIC_FAILURE, NULL);
        }
        return reply_cmif(tls, size, true, 0, NULL);
    }
    if (command == 2 || command == 4) {
        if (in_size != 16 || request->has_pid || request->has_copy_handle || request->has_buffer_descriptors)
            return svc_result(INVALID_COMBINATION);
        if (command == 2)
            return reply_cmif(tls, size, true, 0, NULL);
        const uint64_t bytes = dlc->size;
        return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &bytes, sizeof bytes) ? 0 : INVALID_COMBINATION);
    }
    return boundary(command, 0, storage_type);
}

static HznFspReply open_save(HznFsp *fsp, uint8_t *tls, size_t size,
                             const HznCmifRequest *request, size_t in_size)
{
    if (in_size != 88 || request->has_pid || request->has_copy_handle || request->has_buffer_descriptors)
        return svc_result(INVALID_COMBINATION);
    const uint8_t *args = request->raw + 32;
    const uint8_t *attr = args + 8;
    uint64_t title_id = hzn_cmif_read64(attr);
    uint64_t uid_hi = hzn_cmif_read64(attr + 8), uid_lo = hzn_cmif_read64(attr + 16);
    /* SaveDataAttribute: program id, user id, system save id, then type (u8),
     * rank (u8) and index (u16). R74: the game opens a second save after
     * character creation; R73 accepted only type 1 / rank 0 / index 0 and the
     * game aborted on the invalid-argument reply. Log every open, and accept
     * account (1) and device (3) saves of any rank and index into the same
     * folder until each gets its own. */
    const uint8_t type = attr[32], rank = attr[33];
    const uint16_t index = (uint16_t)(attr[34] | attr[35] << 8);
    if (hzn_fsp_error_log) {
        fprintf(hzn_fsp_error_log, "fsp: open save space=%u program=%#" PRIx64 " uid=%016" PRIx64 "%016" PRIx64
                " system=%#" PRIx64 " type=%u rank=%u index=%u\n", args[0], title_id, uid_hi, uid_lo,
                hzn_cmif_read64(attr + 24), type, rank, index);
        fflush(hzn_fsp_error_log);
    }
    if (type == 3 && !uid_hi && !uid_lo) {
        uid_hi = HZN_OFFLINE_UID_WORD0;
        uid_lo = HZN_OFFLINE_UID_WORD1;
    }
    /* R74: after character creation the game probes other titles' saves
     * (0x010003F003A34000, 0x0100187003A36000: linked-game bonuses). Real FS
     * answers "not found" for a save that does not exist and the game moves
     * on; invalid-argument made it abort. */
    if (fsp->process_set && title_id && title_id != HZN_SAVE_TITLE_ID)
        return reply_cmif(tls, size, true, FS_TARGET_NOT_FOUND, NULL);
    if (!fsp->process_set || hzn_cmif_read64(attr + 24) || (type != 1 && type != 3))
        return reply_cmif(tls, size, true, FS_INVALID_ARGUMENT, NULL);
    if (!fsp->save_root || args[0] != 1 || uid_hi != HZN_OFFLINE_UID_WORD0 || uid_lo != HZN_OFFLINE_UID_WORD1)
        return reply_cmif(tls, size, true, FS_TARGET_NOT_FOUND, NULL);
    char path[HZN_SAVE_PATH_MAX];
    uint32_t result = hzn_save_open_account(fsp->save_root, uid_hi, uid_lo, path);
    if (result)
        return reply_cmif(tls, size, true, result, NULL);
    return add_object(fsp, tls, size, FIND_OBJECT(fsp->save_objects, 0));
}

static HznSaveFile *find_save_file(HznFsp *fsp, uint32_t id)
{
    for (size_t i = 0; i < sizeof fsp->files / sizeof fsp->files[0]; ++i)
        if (fsp->files[i].id == id)
            return &fsp->files[i];
    return NULL;
}

static bool is_save_path_request(const HznFsp *fsp, const uint8_t *tls,
                                 const HznCmifRequest *request)
{
    return hzn_cmif_read32(tls) >> 16 == 1 && !request->has_pid && !request->has_copy_handle &&
           request->input.size == SAVE_PATH_BYTES && fsp->read_guest;
}

static const char *read_save_path(const HznFsp *fsp, const HznCmifRequest *request)
{
    const char *path = fsp->read_guest(fsp->opaque, request->input.address, SAVE_PATH_BYTES);
    return path && memchr(path, '\0', SAVE_PATH_BYTES) ? path : NULL;
}

static HznFspReply create_save_file(const HznFsp *fsp, uint8_t *tls, size_t size,
                                    const HznCmifRequest *request, size_t in_size)
{
    if (in_size != 32 || size < HZN_CMIF_DOMAIN_REPLY_BYTES || !is_save_path_request(fsp, tls, request))
        return svc_result(INVALID_COMBINATION);
    if (hzn_cmif_read32(request->raw + 32))
        return reply_cmif(tls, size, true, FS_INVALID_ARGUMENT, NULL);
    const char *path = read_save_path(fsp, request);
    if (!path)
        return svc_result(INVALID_ADDRESS);
    const uint64_t bytes = hzn_cmif_read64(request->raw + 40);
    const uint32_t result = hzn_save_create_file(fsp->save_root, HZN_OFFLINE_UID_WORD0,
                                                 HZN_OFFLINE_UID_WORD1, path, bytes);
    trace_save("create-file", path, bytes, 0, result);
    return reply_cmif(tls, size, true, result, NULL);
}

static HznFspReply create_save_directory(const HznFsp *fsp, uint8_t *tls, size_t size,
                                         const HznCmifRequest *request, size_t in_size)
{
    if (in_size != 16 || size < HZN_CMIF_DOMAIN_REPLY_BYTES || !is_save_path_request(fsp, tls, request))
        return svc_result(INVALID_COMBINATION);
    const char *path = read_save_path(fsp, request);
    if (!path)
        return svc_result(INVALID_ADDRESS);
    const uint32_t result = hzn_save_create_directory(fsp->save_root, HZN_OFFLINE_UID_WORD0,
                                                      HZN_OFFLINE_UID_WORD1, path);
    trace_save("create-dir", path, 0, 0, result);
    return reply_cmif(tls, size, true, result, NULL);
}

static HznFspReply get_save_entry_type(const HznFsp *fsp, uint8_t *tls, size_t size,
                                      const HznCmifRequest *request, size_t in_size)
{
    if (in_size != 16 || !is_save_path_request(fsp, tls, request))
        return svc_result(INVALID_COMBINATION);
    const char *path = read_save_path(fsp, request);
    if (!path)
        return svc_result(INVALID_ADDRESS);
    uint32_t type = 0;
    uint32_t result = hzn_save_get_entry_type(fsp->save_root, HZN_OFFLINE_UID_WORD0,
                                               HZN_OFFLINE_UID_WORD1, path, &type);
    trace_save("entry-type", path, type, 0, result);
    if (result)
        return reply_cmif(tls, size, true, result, NULL);
    return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &type, sizeof type)
                      ? 0 : INVALID_COMBINATION);
}

static HznFspReply get_save_free_space(const HznFsp *fsp, uint8_t *tls, size_t size,
                                       const HznCmifRequest *request, size_t in_size)
{
    if (in_size != 16 || !is_save_path_request(fsp, tls, request))
        return svc_result(INVALID_COMBINATION);
    const char *path = read_save_path(fsp, request);
    if (!path)
        return svc_result(INVALID_ADDRESS);
    uint64_t bytes;
    const uint32_t result = hzn_save_free_space(fsp->save_root, HZN_OFFLINE_UID_WORD0,
                                                HZN_OFFLINE_UID_WORD1, path, &bytes);
    if (result)
        return reply_cmif(tls, size, true, result, NULL);
    return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &bytes, sizeof bytes)
                      ? 0 : INVALID_COMBINATION);
}

/* A file's stream, opened again when the store has moved the file since (a commit, or another handle's change). */
static uint32_t refresh_save_file(const HznFsp *fsp, HznSaveFile *file)
{
    if (file->stream && file->generation == hzn_save_generation())
        return 0;
    if (file->stream)
        fclose(file->stream);
    file->stream = NULL;
    const uint32_t result = file->mode & SAVE_OPEN_WRITE ?
        hzn_save_open_write(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1, file->guest_path, &file->stream) :
        hzn_save_open_read(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1, file->guest_path, &file->stream);
    file->generation = hzn_save_generation();
    return result;
}

static HznFspReply open_save_file(HznFsp *fsp, uint8_t *tls, size_t size,
                                  const HznCmifRequest *request, size_t in_size)
{
    if (in_size != 20 || !is_save_path_request(fsp, tls, request))
        return svc_result(INVALID_COMBINATION);
    const uint32_t mode = hzn_cmif_read32(request->raw + 32);
    if (!(mode & (SAVE_OPEN_READ | SAVE_OPEN_WRITE)) ||
        (mode & ~(SAVE_OPEN_READ | SAVE_OPEN_WRITE | SAVE_OPEN_ALLOW_APPEND)) ||
        ((mode & SAVE_OPEN_ALLOW_APPEND) && !(mode & SAVE_OPEN_WRITE)))
        return reply_cmif(tls, size, true, FS_INVALID_ARGUMENT, NULL);
    const char *path = read_save_path(fsp, request);
    if (!path)
        return svc_result(INVALID_ADDRESS);
    HznSaveFile *file = find_save_file(fsp, 0);
    if (!file)
        return reply_cmif(tls, size, true, OUT_OF_RESOURCE, NULL);
    const uint32_t result = mode & SAVE_OPEN_WRITE ?
        hzn_save_open_write(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1, path, &file->stream) :
        hzn_save_open_read(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1, path, &file->stream);
    trace_save("open-file", path, mode, 0, result);
    if (result)
        return reply_cmif(tls, size, true, result, NULL);
    file->mode = mode;
    file->generation = hzn_save_generation();
    snprintf(file->guest_path, sizeof file->guest_path, "%s", path);
    HznFspReply reply = add_object(fsp, tls, size, &file->id);
    if (!file->id)
        close_save_file(file);
    return reply;
}

static HznFspReply read_save_file(HznFsp *fsp, uint8_t *tls, size_t size, const HznCmifRequest *request,
                                  size_t in_size, FILE *file)
{
    if (in_size != 40 || request->has_pid || request->has_copy_handle || !request->has_output_buffer)
        return svc_result(INVALID_COMBINATION);
    uint64_t offset = hzn_cmif_read64(request->raw + 40), bytes = hzn_cmif_read64(request->raw + 48);
    if (offset > INT64_MAX || bytes > SIZE_MAX || bytes > request->output.size)
        return reply_cmif(tls, size, true, FS_OUT_OF_RANGE, NULL);
    uint64_t bytes_read = 0;
    if (bytes) {
        void *output = fsp->write_guest ? fsp->write_guest(fsp->opaque, request->output.address, (size_t)bytes) : NULL;
        if (!output)
            return svc_result(INVALID_ADDRESS);
        clearerr(file);
        if (seek_file(file, (int64_t)offset, SEEK_SET))
            return reply_cmif(tls, size, true, FS_GENERIC_FAILURE, NULL);
#ifdef POKOPIA_SPARSE_HEAP
        if (!hzn_heap_sparse_prepare_io(output, (size_t)bytes))
            return svc_result(INVALID_ADDRESS);
#endif
        bytes_read = fread(output, 1, (size_t)bytes, file);
        if (ferror(file))
            return reply_cmif(tls, size, true, FS_GENERIC_FAILURE, NULL);
    }
    return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &bytes_read, sizeof bytes_read)
                      ? 0 : INVALID_COMBINATION);
}

static HznFspReply write_save_file(const HznFsp *fsp, uint8_t *tls, size_t size,
                                   const HznCmifRequest *request, size_t in_size, const HznSaveFile *file)
{
    if (in_size != 40 || size < HZN_CMIF_DOMAIN_REPLY_BYTES || request->has_pid ||
        request->has_copy_handle || hzn_cmif_read32(tls) >> 16 != 0x10 || !fsp->read_guest)
        return svc_result(INVALID_COMBINATION);
    if (!(file->mode & SAVE_OPEN_WRITE))
        return reply_cmif(tls, size, true, FS_WRITE_NOT_PERMITTED, NULL);
    const uint32_t options = hzn_cmif_read32(request->raw + 32);
    const uint64_t offset = hzn_cmif_read64(request->raw + 40);
    const uint64_t bytes = hzn_cmif_read64(request->raw + 48);
    if ((options & ~SAVE_WRITE_FLUSH) || offset > INT64_MAX || bytes > SIZE_MAX || bytes > request->input.size)
        return reply_cmif(tls, size, true, FS_INVALID_ARGUMENT, NULL);
    const void *source = bytes ? fsp->read_guest(fsp->opaque, request->input.address, (size_t)bytes) : NULL;
    if (bytes && !source)
        return svc_result(INVALID_ADDRESS);
#ifdef POKOPIA_SPARSE_HEAP
    if (bytes && !hzn_heap_sparse_prepare_io((void *)source, (size_t)bytes))
        return svc_result(INVALID_ADDRESS);
#endif
    const uint32_t result = hzn_save_write_file(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1,
        file->stream, offset, source, (size_t)bytes, (file->mode & SAVE_OPEN_ALLOW_APPEND) != 0,
        (options & SAVE_WRITE_FLUSH) != 0);
    trace_save("write", NULL, offset, bytes, result);
    return reply_cmif(tls, size, true, result, NULL);
}

/* 1.3.2: DeleteFile (1), DeleteDirectory (3), DeleteDirectoryRecursively (4), GetTotalSpaceSize (12),
 * CleanDirectoryRecursively (13) and GetFileTimeStampRaw (14): one path each. Some save command the game reaches
 * after hours of play stopped six players' games; which one the logs did not keep. */
static HznFspReply save_path_command(const HznFsp *fsp, uint8_t *tls, size_t size,
                                     const HznCmifRequest *request, size_t in_size, uint32_t command)
{
    if (in_size != 16 || size < HZN_CMIF_DOMAIN_REPLY_BYTES || !is_save_path_request(fsp, tls, request))
        return svc_result(INVALID_COMBINATION);
    const char *path = read_save_path(fsp, request);
    if (!path)
        return svc_result(INVALID_ADDRESS);
    const uint64_t hi = HZN_OFFLINE_UID_WORD0, lo = HZN_OFFLINE_UID_WORD1;
    uint32_t result;
    if (command == 1) {
        result = hzn_save_delete_file(fsp->save_root, hi, lo, path);
        trace_save("delete-file", path, 0, 0, result);
    } else if (command == 3 || command == 4 || command == 13) {
        const int how = command == 3 ? HZN_SAVE_DELETE_EMPTY :
                        command == 4 ? HZN_SAVE_DELETE_RECURSIVE : HZN_SAVE_DELETE_CONTENTS;
        result = hzn_save_delete_directory(fsp->save_root, hi, lo, path, how);
        trace_save("delete-dir", path, command, 0, result);
    } else if (command == 12) {
        uint64_t bytes;
        result = hzn_save_total_space(fsp->save_root, hi, lo, path, &bytes);
        if (!result)
            return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &bytes, sizeof bytes) ? 0 : INVALID_COMBINATION);
    } else {
        /* FileTimeStampRaw: created, modified, accessed, is-local-time flag, padding */
        struct { uint64_t times[3]; uint8_t local, pad[7]; } stamp = {0};
        result = hzn_save_timestamps(fsp->save_root, hi, lo, path, stamp.times);
        trace_save("timestamp", path, 0, 0, result);
        if (!result)
            return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &stamp, sizeof stamp) ? 0 : INVALID_COMBINATION);
    }
    return reply_cmif(tls, size, true, result, NULL);
}

/* 1.3.2: RenameFile (5) and RenameDirectory (6): two paths, which the usual parser rejects. */
static bool save_rename(HznFsp *fsp, uint8_t *tls, size_t size, HznFspReply *out);

static HznFspReply commit_save(const HznFsp *fsp, uint8_t *tls, size_t size,
                               const HznCmifRequest *request, size_t in_size)
{
    if (in_size != 16 || size < HZN_CMIF_DOMAIN_REPLY_BYTES || request->has_pid ||
        request->has_copy_handle || request->has_buffer_descriptors)
        return svc_result(INVALID_COMBINATION);
    for (size_t i = 0; i < sizeof fsp->files / sizeof fsp->files[0]; ++i) {
        const HznSaveFile *file = &fsp->files[i];
        if (file->id && file->stream && (file->mode & SAVE_OPEN_WRITE)) {
            const uint32_t result = hzn_save_flush(file->stream);
            if (result)
                return reply_cmif(tls, size, true, result, NULL);
        }
    }
    const uint32_t result = hzn_save_commit(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1);
    trace_save("commit", NULL, 0, 0, result);
#ifndef _WIN32
    if (!result)
        hzn_save_backup_commit();
#endif
    return reply_cmif(tls, size, true, result, NULL);
}

static HznFspReply storage_read(HznFsp *fsp, uint8_t *tls, size_t size,
                                const HznCmifRequest *request, size_t in_size, uint32_t id)
{
    if (in_size != 32 || !request->has_output_buffer || request->has_pid || request->has_copy_handle ||
        size < HZN_CMIF_DOMAIN_REPLY_BYTES)
        return svc_result(INVALID_COMBINATION);
    uint64_t offset = hzn_cmif_read64(request->raw + 32);
    uint64_t bytes = hzn_cmif_read64(request->raw + 40);
    uint64_t image_size = hzn_romfs_size();
    if (offset > image_size || bytes > image_size - offset)
        return reply_cmif(tls, size, true, FS_OUT_OF_RANGE, NULL);
    if (bytes > request->output.size || bytes > SIZE_MAX)
        return reply_cmif(tls, size, true, FS_INVALID_ARGUMENT, NULL);
    if (!bytes)
        return reply_cmif(tls, size, true, 0, NULL);
    if (!fsp->write_guest)
        return boundary(0, id, storage_type);
    void *output = fsp->write_guest(fsp->opaque, request->output.address, (size_t)bytes);
    if (!output)
        return svc_result(INVALID_ADDRESS);
    uintptr_t dest = (uintptr_t)output, reply = (uintptr_t)tls;
    if (dest >= reply ? dest - reply < size : reply - dest < bytes)
        return svc_result(INVALID_ADDRESS);
    HznRomfsPayload payload = {0};
    HznRomfsPayload *trace = fsp->read_log && !fsp->first_asset_read ? &payload : NULL;
#if defined(__PROSPERO__)
    const bool tracing = fsp_trace_count < FSP_TRACE_READS;
    HznRomfsPayload traced = {0};
    if (tracing && !trace)
        trace = &traced;
    const uint64_t read_start = pokopia_boot_monotonic_ns();
#endif
#ifdef POKOPIA_SPARSE_HEAP
    if (!hzn_heap_sparse_prepare_io(output, (size_t)bytes))
        return svc_result(INVALID_ADDRESS);
#endif
    uint32_t result = hzn_romfs_read_payload(fsp->romfs_root, offset, output, (size_t)bytes, trace)
                    ? 0 : FS_GENERIC_FAILURE;
    if (!result) {
        hzn_fsp_romfs_bytes += bytes;
        ++hzn_fsp_romfs_reads;
    }
#if defined(__PROSPERO__)
    if (tracing) {
        const uint64_t read_end = pokopia_boot_monotonic_ns();
        if (!fsp_trace)
            fsp_trace = fopen("/data/pokopia/ps5-fsp.txt", "w");
        if (fsp_trace) {
            const HznRomfsPayload *seen = trace;
            fprintf(fsp_trace, "%.4f %.3fms %" PRIu64 " %s+%#" PRIx64 " t%" PRIu64 " lr=%#" PRIx64 "\n",
                    read_start * 1e-9, (read_end - read_start) * 1e-6, bytes,
                    seen && seen->path ? seen->path : "?", seen ? seen->file_offset : offset,
                    pokopia_trace_guest_tid(), pokopia_trace_guest_lr());
            if (++fsp_trace_count % 256 == 0 || fsp_trace_count == FSP_TRACE_READS)
                fflush(fsp_trace);
        }
    }
#endif
    HznFspReply response = reply_cmif(tls, size, true, result, NULL);
    if (!result && !response.result && payload.path && trace == &payload) {
        fsp->first_asset_read = true;
        fprintf(fsp->read_log, "Pokopia RomFS first asset read path=\"%s\" file_offset=%#" PRIx64 " bytes=%zu\n",
                payload.path, payload.file_offset, payload.bytes);
        fflush(fsp->read_log);
    }
    return response;
}

HznFspReply hzn_fsp_send_sync(HznFsp *fsp, void *buffer, size_t size)
{
    if (!buffer)
        return svc_result(INVALID_ADDRESS);
    if (size < 8)
        return svc_result(INVALID_COMBINATION);
    uint8_t *tls = buffer;
    uint32_t type = hzn_cmif_read32(tls);
    if ((type == 2 || type == 15) && !hzn_cmif_read32(tls + 4)) {
        memset(tls, 0, 8);
        return svc_result(0);
    }

    HznCmifRequest request;
    if (!hzn_cmif_parse_with_nonsecure_output(tls, size, &request)) {
        HznFspReply renamed;
        if (save_rename(fsp, tls, size, &renamed))
            return renamed;
        return svc_result(INVALID_COMBINATION);
    }
    if (request.type == 5 || request.type == 7)
        return control(fsp, tls, size, &request);
    const uint8_t *raw = request.raw;
    if (request.type != 4 && request.type != 6)
        return boundary(UINT32_MAX, 0, proxy_type);
    if (!fsp->domain)
        return boundary(request.raw_size >= 16 && hzn_cmif_read32(raw) == HZN_SFCI
                        ? hzn_cmif_read32(raw + 8) : UINT32_MAX, 0, proxy_type);
    if (request.raw_size < 16)
        return svc_result(INVALID_COMBINATION);

    uint32_t id = hzn_cmif_read32(raw + 4);
    bool root = id == DOMAIN_ROOT && fsp->root_open;
    uint32_t *object = id > DOMAIN_ROOT ? FIND_OBJECT(fsp->storage_objects, id) : NULL;
    uint32_t *add_on = id > DOMAIN_ROOT ? FIND_OBJECT(fsp->aoc_objects, id) : NULL;
    uint32_t *save = id > DOMAIN_ROOT ? FIND_OBJECT(fsp->save_objects, id) : NULL;
    HznSaveFile *file = id > DOMAIN_ROOT ? find_save_file(fsp, id) : NULL;
    uint32_t header = hzn_cmif_read32(raw);
    if (header == 2) {
        if (size < HZN_CMIF_DOMAIN_REPLY_BYTES || request.has_pid || request.has_copy_handle ||
            request.has_buffer_descriptors)
            return svc_result(INVALID_COMBINATION);
        if (file && file->stream && (file->mode & SAVE_OPEN_WRITE)) {
            const uint32_t result = hzn_save_flush(file->stream);
            if (result)
                return reply_cmif(tls, size, true, result, NULL);
        }
        HznFspReply reply = reply_cmif(tls, size, true, root || object || add_on || save || file ? 0 : INVALID_OBJECT, NULL);
        if (!reply.result) {
            if (root)
                fsp->root_open = false;
            if (object)
                *object = 0;
            if (add_on)
                *add_on = 0;
            if (save)
                *save = 0;
            if (file)
                close_save_file(file);
        }
        return reply;
    }
    size_t in_size = header >> 16;
    if ((header & 0xffff) != 1 || in_size < 16 || in_size > request.raw_size - 16 ||
        hzn_cmif_read32(raw + 16) != HZN_SFCI)
        return svc_result(INVALID_COMBINATION);
    uint32_t command = hzn_cmif_read32(raw + 24);
    fsp_current_kind = root ? 'r' : save ? 's' : file ? 'f' : 'o';
    fsp_current_command = command;
    if (root) {
        if (command == 1) {
            if (in_size != 24 || !request.has_pid || request.has_copy_handle ||
                request.has_buffer_descriptors || hzn_cmif_read64(raw + 32) != 0)
                return svc_result(INVALID_COMBINATION);
            HznFspReply reply = reply_cmif(tls, size, true, 0, NULL);
            if (!reply.result)
                fsp->process_set = true;
            return reply;
        }
        if (command == 51)  /* OpenSaveDataFileSystem */
            return open_save(fsp, tls, size, &request, in_size);
        if (command == 202) /* OpenDataStorageByDataId: DLC */
            return open_add_on(fsp, tls, size, &request, in_size);
        if (command == 200) {
            if (in_size != 16 || request.has_pid || request.has_copy_handle || request.has_buffer_descriptors)
                return svc_result(INVALID_COMBINATION);
            if (!fsp->process_set)
                return reply_cmif(tls, size, true, FS_INVALID_ARGUMENT, NULL);
            return open_storage(fsp, tls, size);
        }
        if (command == 1005) {  /* GetGlobalAccessLogMode */
            if (in_size != 16 || request.has_pid || request.has_copy_handle || request.has_buffer_descriptors)
                return svc_result(INVALID_COMBINATION);
            /* This service has no filesystem access-log sink. */
            const uint32_t mode = 0;
            return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &mode, sizeof mode)
                              ? 0 : INVALID_COMBINATION);
        }
        return boundary(command, id, proxy_type);
    }
    if (save) {
        if (command == 0)
            return create_save_file(fsp, tls, size, &request, in_size);
        if (command == 2)
            return create_save_directory(fsp, tls, size, &request, in_size);
        if (command == 7)
            return get_save_entry_type(fsp, tls, size, &request, in_size);
        if (command == 8)
            return open_save_file(fsp, tls, size, &request, in_size);
        if (command == 10)
            return commit_save(fsp, tls, size, &request, in_size);
        if (command == 11)
            return get_save_free_space(fsp, tls, size, &request, in_size);
        if (command == 1 || command == 3 || command == 4 || command == 12 || command == 13 || command == 14)
            return save_path_command(fsp, tls, size, &request, in_size, command);
        return boundary(command, id, save_type);
    }
    if (file) {
        if (command == 0 || command == 1 || command == 3 || command == 4) {
            const uint32_t result = refresh_save_file(fsp, file);
            if (result)
                return reply_cmif(tls, size, true, result, NULL);
        }
        if (command == 0) {
            if (!(file->mode & SAVE_OPEN_READ))
                return reply_cmif(tls, size, true, FS_READ_NOT_PERMITTED, NULL);
            return read_save_file(fsp, tls, size, &request, in_size, file->stream);
        }
        if (command == 1)
            return write_save_file(fsp, tls, size, &request, in_size, file);
        if (command == 2) {
            /* 1.2.6: Flush (no handler before; it would have stopped the game). */
            if (request.has_pid || request.has_copy_handle || request.has_buffer_descriptors)
                return svc_result(INVALID_COMBINATION);
            const uint32_t result = file->stream && (file->mode & SAVE_OPEN_WRITE) ? hzn_save_flush(file->stream) : 0;
            return reply_cmif(tls, size, true, result, NULL);
        }
        if (command == 3) { /* 1.3.2: SetSize */
            if (in_size != 24 || request.has_pid || request.has_copy_handle || request.has_buffer_descriptors)
                return svc_result(INVALID_COMBINATION);
            if (!(file->mode & SAVE_OPEN_WRITE))
                return reply_cmif(tls, size, true, FS_WRITE_NOT_PERMITTED, NULL);
            const uint64_t bytes = hzn_cmif_read64(request.raw + 32);
            const uint32_t result = hzn_save_set_size(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1,
                                                      file->guest_path, file->stream, bytes);
            trace_save("set-size", file->guest_path, bytes, 0, result);
            return reply_cmif(tls, size, true, result, NULL);
        }
        if (command == 4) {
            if (in_size != 16 || request.has_pid || request.has_copy_handle || request.has_buffer_descriptors)
                return svc_result(INVALID_COMBINATION);
            int64_t bytes = seek_file(file->stream, 0, SEEK_END) ? -1 : tell_file(file->stream);
            if (bytes < 0)
                return reply_cmif(tls, size, true, FS_GENERIC_FAILURE, NULL);
            return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &bytes, sizeof bytes)
                              ? 0 : INVALID_COMBINATION);
        }
        return boundary(command, id, file_type);
    }
    if (add_on)
        return add_on_storage(fsp, tls, size, &request, in_size, command,
                              fsp->aoc_ids[add_on - fsp->aoc_objects]);
    if (!object)
        return reply_cmif(tls, size, true, INVALID_OBJECT, NULL);
    if (command == 0)
        return storage_read(fsp, tls, size, &request, in_size, id);
    if (command == 2 || command == 4) {
        if (in_size != 16 || request.has_pid || request.has_copy_handle || request.has_buffer_descriptors)
            return svc_result(INVALID_COMBINATION);
        if (command == 2)
            return reply_cmif(tls, size, true, 0, NULL);
        uint64_t bytes = hzn_romfs_size();
        return svc_result(hzn_cmif_reply_data(tls, size, true, 0, &bytes, sizeof bytes)
                          ? 0 : INVALID_COMBINATION);
    }
    return boundary(command, id, storage_type);
}

static bool save_rename(HznFsp *fsp, uint8_t *tls, size_t size, HznFspReply *out)
{
    HznCmifRequest request;
    HznGuestBuffer second;
    if (!fsp->domain || !fsp->read_guest || !hzn_cmif_parse_with_two_pointers(tls, size, &request, &second) ||
        (request.type != 4 && request.type != 6) || request.raw_size < 32)
        return false;
    const uint8_t *raw = request.raw;
    const uint32_t id = hzn_cmif_read32(raw + 4);
    const size_t in_size = hzn_cmif_read32(raw) >> 16;
    if (raw[0] != 1 || id <= DOMAIN_ROOT || !FIND_OBJECT(fsp->save_objects, id) || in_size != 16 ||
        hzn_cmif_read32(raw + 16) != HZN_SFCI)
        return false;
    const uint32_t command = hzn_cmif_read32(raw + 24);
    if (command != 5 && command != 6)
        return false;
    if (request.input.size != SAVE_PATH_BYTES || second.size != SAVE_PATH_BYTES) {
        *out = svc_result(INVALID_COMBINATION);
        return true;
    }
    char from[SAVE_PATH_BYTES], to[SAVE_PATH_BYTES];
    const char *a = fsp->read_guest(fsp->opaque, request.input.address, SAVE_PATH_BYTES);
    const char *b = a ? (memcpy(from, a, SAVE_PATH_BYTES), fsp->read_guest(fsp->opaque, second.address, SAVE_PATH_BYTES))
                      : NULL;
    if (!a || !b || !memchr(from, '\0', SAVE_PATH_BYTES) || !memchr(b, '\0', SAVE_PATH_BYTES)) {
        *out = svc_result(INVALID_ADDRESS);
        return true;
    }
    memcpy(to, b, SAVE_PATH_BYTES);
    const uint32_t result = hzn_save_rename(fsp->save_root, HZN_OFFLINE_UID_WORD0, HZN_OFFLINE_UID_WORD1, from, to,
                                            command == 6);
    trace_save(command == 6 ? "rename-dir" : "rename-file", from, 0, 0, result);
    *out = reply_cmif(tls, size, true, result, NULL);
    return true;
}
