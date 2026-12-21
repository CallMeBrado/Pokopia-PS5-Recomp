/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "romfs.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define seek_file _fseeki64
#define tell_file _ftelli64
#else
#define seek_file fseeko
#define tell_file ftello
#endif

#include "../ps5/game-api/pokopia_game_api.h"

/* The RomFS index is generated from the player's dump and lives in the game module. 1.5.0: mods' files can be laid
 * over it (hzn_romfs_overlay): then the image is a rebuilt one, whose header, tables and extents live here. */
typedef PokopiaGameRomfsFile RomfsExtent;
static struct {
    bool on;
    uint8_t *header, *tables;
    RomfsExtent *files;
    uint64_t table_start;
} overlay;
#define ROMFS_FILE_COUNT (pokopia_game->romfs_file_count)
#define romfs_table_start (overlay.on ? overlay.table_start : pokopia_game->romfs_table_start)
#define romfs_header (overlay.on ? (const uint8_t *)overlay.header : pokopia_game->romfs_header)
#define romfs_tables (overlay.on ? (const uint8_t *)overlay.tables : pokopia_game->romfs_tables)
#define romfs_files (overlay.on ? (const RomfsExtent *)overlay.files : pokopia_game->romfs_files)
#define romfs_header_size (pokopia_game->romfs_header_size)
#define romfs_tables_size (pokopia_game->romfs_tables_size)

const char *hzn_romfs_root;

static FILE *open_file(const char *root, const char *relative)
{
    char path[2048];
    if (relative[0] == '/') /* 1.5.0: a mod's file laid over the game's */
        return fopen(relative, "rb");
    int length = snprintf(path, sizeof path, "%s/%s", root, relative);
    if (length < 0 || (size_t)length >= sizeof path) {
        errno = ENAMETOOLONG;
        return NULL;
    }
#ifdef _WIN32
    wchar_t wide[2048];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide,
                             (int)(sizeof wide / sizeof wide[0]))) {
        errno = EINVAL;
        return NULL;
    }
    FILE *file = NULL;
    int error = _wfopen_s(&file, wide, L"rb");
    if (error != 0) {
        errno = error;
        return NULL;
    }
    return file;
#else
    return fopen(path, "rb");
#endif
}

uint64_t hzn_romfs_size(void)
{
    return romfs_table_start + romfs_tables_size;
}

static bool verify_error(FILE *log, const char *path, const char *operation, int error)
{
    if (log) {
        fprintf(log, "Pokopia RomFS verify failed path=\"%s\" operation=%s errno=%d\n",
                path, operation, error);
        fflush(log);
    }
    return false;
}

bool hzn_romfs_verify_logged(const char *root, FILE *log)
{
    if (!root || !*root)
        return verify_error(log, "", "root", EINVAL);
    size_t count = ROMFS_FILE_COUNT;
    for (size_t index = 0; index < count; ++index) {
        const RomfsExtent *extent = &romfs_files[index];
        FILE *file = open_file(root, extent->path);
        if (!file)
            return verify_error(log, extent->path, "open", errno);
        const int seek = seek_file(file, 0, SEEK_END);
        const int64_t bytes = seek == 0 ? tell_file(file) : -1;
        const int error = errno;
        fclose(file);
        if (bytes < 0)
            return verify_error(log, extent->path, seek == 0 ? "tell" : "seek", error);
        if ((uint64_t)bytes != extent->bytes) {
            if (log) {
                fprintf(log, "Pokopia RomFS verify failed path=\"%s\" bytes=%" PRIi64 " expected=%" PRIu64 "\n",
                        extent->path, bytes, extent->bytes);
                fflush(log);
            }
            return false;
        }
    }
    return true;
}

bool hzn_romfs_verify(const char *root)
{
    return hzn_romfs_verify_logged(root, NULL);
}

bool hzn_romfs_read_payload(const char *root, uint64_t offset, void *destination, size_t bytes,
                            HznRomfsPayload *first)
{
    HznRomfsPayload payload = {0};
    if (first)
        *first = payload;
    uint64_t size = hzn_romfs_size();
    if (offset > size || bytes > size - offset || (!destination && bytes))
        return false;
    uint8_t *output = destination;
    const uint64_t end = offset + bytes;
    size_t file_index = 0;
    size_t file_count = ROMFS_FILE_COUNT;

    while (offset < end) {
        const uint8_t *metadata = NULL;
        uint64_t stop = end;
        if (offset < romfs_header_size) {
            if (stop > romfs_header_size)
                stop = romfs_header_size;
            metadata = romfs_header + offset;
        } else if (offset >= romfs_table_start) {
            metadata = romfs_tables + (offset - romfs_table_start);
        } else {
            while (file_index < file_count &&
                   romfs_files[file_index].offset + romfs_files[file_index].bytes <= offset)
                ++file_index;
            if (file_index == file_count) {
                if (stop > romfs_table_start)
                    stop = romfs_table_start;
            } else {
                const RomfsExtent *extent = &romfs_files[file_index];
                if (offset >= extent->offset) {
                    if (stop > extent->offset + extent->bytes)
                        stop = extent->offset + extent->bytes;
                    if (!root || !*root)
                        return false;
                    FILE *file = open_file(root, extent->path);
                    if (!file)
                        return false;
                    size_t span = (size_t)(stop - offset);
                    const uint64_t file_offset = offset - extent->offset;
                    bool read = seek_file(file, (int64_t)file_offset, SEEK_SET) == 0 &&
                                fread(output, 1, span, file) == span;
                    fclose(file);
                    if (!read)
                        return false;
                    if (first && !payload.path)
                        payload = (HznRomfsPayload){extent->path, file_offset, span};
                    output += span;
                    offset = stop;
                    continue;
                }
                if (stop > extent->offset)
                    stop = extent->offset;
            }
        }
        size_t span = (size_t)(stop - offset);
        if (metadata)
            memcpy(output, metadata, span);
        else
            memset(output, 0, span);
        output += span;
        offset = stop;
    }
    if (first)
        *first = payload;
    return true;
}

bool hzn_romfs_read(const char *root, uint64_t offset, void *destination, size_t bytes)
{
    return hzn_romfs_read_payload(root, offset, destination, bytes, NULL);
}

#undef romfs_table_start
#undef romfs_header
#undef romfs_tables
#undef romfs_files
#undef romfs_header_size
#undef romfs_tables_size

/* --- 1.5.0: Modtopia data mods (LayeredFS) -----------------------------------------------------------------------
 * Each file of the game's RomFS that a mod's folder also has is served from the mod's copy, with its own size: the
 * files keep their order, the ones after a resized file move by the difference (16-byte aligned, as the game's
 * layout is), the tables after the data move by the total, and the header's table offsets and the file entries'
 * offsets and sizes are rewritten. Files a mod adds that the game does not have are not added (counted in *skipped). */
static uint64_t align16(uint64_t v) { return (v + 15) & ~(uint64_t)15; }
static uint64_t read64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void write64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t read32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static bool file_size_of(const char *path, uint64_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    bool ok = seek_file(f, 0, SEEK_END) == 0;
    const int64_t end = ok ? (int64_t)tell_file(f) : -1;
    fclose(f);
    if (end < 0)
        return false;
    *size = (uint64_t)end;
    return true;
}

int hzn_romfs_overlay(const char *const *roots, size_t root_count, FILE *log)
{
    if (overlay.on || !root_count || pokopia_game->romfs_header_size < 0x50)
        return 0;
    const size_t n = ROMFS_FILE_COUNT;
    const RomfsExtent *base = pokopia_game->romfs_files;
    RomfsExtent *files = calloc(n, sizeof *files);
    char **owned = calloc(n, sizeof *owned);
    if (!files || !owned) {
        free(files);
        free(owned);
        return -1;
    }
    int replaced = 0;
    uint64_t delta = 0;
    for (size_t i = 0; i < n; ++i) {
        files[i] = base[i];
        files[i].offset = base[i].offset + delta;
        for (size_t r = 0; r < root_count; ++r) {
            char path[2048];
            uint64_t size;
            if ((size_t)snprintf(path, sizeof path, "%s/%s", roots[r], base[i].path) >= sizeof path ||
                !file_size_of(path, &size))
                continue;
            owned[i] = strdup(path);
            if (!owned[i])
                break;
            files[i].path = owned[i];
            files[i].bytes = size;
            delta += align16(size) - align16(base[i].bytes);
            ++replaced;
            if (log)
                fprintf(log, "Mods: %s from %s (%" PRIu64 " bytes, the game's %" PRIu64 ")\n", base[i].path, roots[r],
                        size, base[i].bytes);
            break;
        }
    }
    if (!replaced) {
        free(files);
        free(owned);
        return 0;
    }
    uint8_t *header = malloc(pokopia_game->romfs_header_size), *tables = malloc(pokopia_game->romfs_tables_size);
    if (!header || !tables) {
        free(header);
        free(tables);
        for (size_t i = 0; i < n; ++i)
            free(owned[i]);
        free(owned);
        free(files);
        return -1;
    }
    memcpy(header, pokopia_game->romfs_header, pokopia_game->romfs_header_size);
    memcpy(tables, pokopia_game->romfs_tables, pokopia_game->romfs_tables_size);
    const uint64_t old_start = pokopia_game->romfs_table_start, data = read64(header + 0x48);
    for (int t = 0; t < 4; ++t) { /* dir hash, dir meta, file hash, file meta: absolute offsets past the data */
        const uint64_t at = read64(header + 0x08 + t * 0x10);
        if (at >= old_start)
            write64(header + 0x08 + t * 0x10, at + delta);
    }
    /* the file entries: {parent u32, sibling u32, data offset u64 (from the data start), size u64, hash u32, name size
     * u32, name padded to 4} */
    const uint64_t meta = read64(pokopia_game->romfs_header + 0x38), meta_size = read64(pokopia_game->romfs_header + 0x40);
    for (uint64_t at = meta - old_start; meta >= old_start && at + 0x20 <= meta - old_start + meta_size &&
                                          at + 0x20 <= pokopia_game->romfs_tables_size;) {
        uint8_t *entry = tables + at;
        const uint64_t absolute = data + read64(entry + 8);
        size_t lo = 0, hi = n;
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (base[mid].offset < absolute)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < n && base[lo].offset == absolute && read64(entry + 16) == base[lo].bytes) {
            write64(entry + 8, files[lo].offset - data);
            write64(entry + 16, files[lo].bytes);
        }
        at += 0x20 + ((read32(entry + 0x1c) + 3) & ~3u);
    }
    overlay.header = header;
    overlay.tables = tables;
    overlay.files = files;
    overlay.table_start = old_start + delta;
    overlay.on = true;
    free(owned); /* the strings stay, held by files[] */
    return replaced;
}

/* For mods' patches: a game file's size, and bytes of it, by its RomFS path (the game's own, not a mod's). */
int64_t hzn_romfs_file_size(const char *path)
{
    const RomfsExtent *base = pokopia_game->romfs_files;
    for (size_t i = 0; i < ROMFS_FILE_COUNT; ++i)
        if (!strcmp(base[i].path, path))
            return (int64_t)base[i].bytes;
    return -1;
}

int64_t hzn_romfs_file_read(const char *path, uint64_t offset, void *buffer, uint64_t n)
{
    if (!hzn_romfs_root || hzn_romfs_file_size(path) < 0)
        return -1;
    FILE *f = open_file(hzn_romfs_root, path);
    if (!f)
        return -1;
    int64_t got = -1;
    if (seek_file(f, (int64_t)offset, SEEK_SET) == 0)
        got = (int64_t)fread(buffer, 1, (size_t)n, f);
    fclose(f);
    return got;
}
