/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "dlc.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define seek64 _fseeki64
#define make_dir(p) _mkdir(p)
#else
#include <dirent.h>
#include <unistd.h>
#define seek64 fseeko
#define make_dir(p) mkdir((p), 0777)
#endif

enum { MEDIA = 0x200, NCA_HEADER = 0xc00, CONTENT_DATA = 4, MAX_ADDON_BYTES = 1 << 30 };

static PokopiaDlc installed[POKOPIA_DLC_MAX];
static unsigned installed_count;

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const uint8_t *p)
{
    return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;
}

static void store_path(char *out, size_t room, const char *store, uint64_t id)
{
    snprintf(out, room, "%s/%016" PRIX64 ".romfs", store, id);
}

/* --- installed add-ons --------------------------------------------------------------------------------------- */

#ifndef _WIN32
unsigned pokopia_dlc_scan(void)
{
    installed_count = 0;
    DIR *dir = opendir(POKOPIA_DLC_STORE);
    if (!dir)
        return 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) && installed_count < POKOPIA_DLC_MAX) {
        const char *name = entry->d_name;
        if (strlen(name) != 22 || strcmp(name + 16, ".romfs"))
            continue;
        char *end = NULL;
        const uint64_t id = strtoull(name, &end, 16);
        if (end != name + 16 || id >> 12 != POKOPIA_AOC_BASE_ID >> 12 || (id & 0xfff) == 0)
            continue;
        char path[128];
        store_path(path, sizeof path, POKOPIA_DLC_STORE, id);
        struct stat info;
        if (stat(path, &info) || info.st_size < 0x50)
            continue;
        installed[installed_count++] = (PokopiaDlc){ .id = id, .size = (uint64_t)info.st_size };
    }
    closedir(dir);
    return installed_count;
}
#else
unsigned pokopia_dlc_scan(void)
{
    installed_count = 0;
    return 0;
}
#endif

unsigned pokopia_dlc_count(void)
{
    return installed_count;
}

const PokopiaDlc *pokopia_dlc_at(unsigned i)
{
    return i < installed_count ? &installed[i] : NULL;
}

const PokopiaDlc *pokopia_dlc_find(uint64_t id)
{
    for (unsigned i = 0; i < installed_count; ++i)
        if (installed[i].id == id)
            return &installed[i];
    return NULL;
}

bool pokopia_dlc_read(uint64_t id, uint64_t offset, void *out, size_t size)
{
    const PokopiaDlc *dlc = pokopia_dlc_find(id);
    if (!dlc || offset > dlc->size || size > dlc->size - offset)
        return false;
    if (!size)
        return true;
    char path[128];
    store_path(path, sizeof path, POKOPIA_DLC_STORE, id);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    const bool ok = seek64(f, (int64_t)offset, SEEK_SET) == 0 && fread(out, 1, size, f) == size;
    fclose(f);
    return ok;
}

/* --- import ------------------------------------------------------------------------------------------------- */

static bool read_at(FILE *f, uint64_t offset, void *out, size_t size)
{
    return seek64(f, (int64_t)offset, SEEK_SET) == 0 && fread(out, 1, size, f) == size;
}

/* Copies [start, start + size) of src to path through a temporary file. */
static bool copy_range(FILE *src, uint64_t start, uint64_t size, const char *path)
{
    char temp[160];
    snprintf(temp, sizeof temp, "%s.part", path);
    FILE *out = fopen(temp, "wb");
    if (!out)
        return false;
    bool ok = seek64(src, (int64_t)start, SEEK_SET) == 0;
    static uint8_t buffer[1 << 16];
    for (uint64_t left = size; ok && left;) {
        const size_t n = left < sizeof buffer ? (size_t)left : sizeof buffer;
        ok = fread(buffer, 1, n, src) == n && fwrite(buffer, 1, n, out) == n;
        left -= n;
    }
    ok = fclose(out) == 0 && ok;
    if (ok) {
        remove(path); /* rename does not replace on every system */
        ok = rename(temp, path) == 0;
    }
    if (!ok)
        remove(temp);
    return ok;
}

int pokopia_dlc_import_file(const char *nsp_path, const char *store, char *message, size_t room)
{
    FILE *f = fopen(nsp_path, "rb");
    if (!f) {
        snprintf(message, room, "Cannot open the file.");
        return -1;
    }
    seek64(f, 0, SEEK_END);
#ifdef _WIN32
    const uint64_t length = (uint64_t)_ftelli64(f);
#else
    const uint64_t length = (uint64_t)ftello(f);
#endif
    uint8_t head[16];
    if (!read_at(f, 0, head, sizeof head) || memcmp(head, "PFS0", 4)) {
        fclose(f);
        snprintf(message, room, "This is not an .nsp file.");
        return -1;
    }
    const uint32_t count = le32(head + 4), strings = le32(head + 8);
    const uint64_t table = 16 + (uint64_t)count * 24 + strings;
    if (count == 0 || count > 64 || table > length) {
        fclose(f);
        snprintf(message, room, "The .nsp file is damaged or incomplete.");
        return -1;
    }
    uint8_t *toc = malloc((size_t)table);
    if (!toc || !read_at(f, 0, toc, (size_t)table)) {
        free(toc);
        fclose(f);
        snprintf(message, room, "The .nsp file is damaged or incomplete.");
        return -1;
    }
    int done = 0;
    bool cut = false; /* an NCA the file is too short for: damaged or incomplete */
    message[0] = '\0';
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = toc + 16 + (size_t)i * 24;
        const uint64_t start = table + le64(e), size = le64(e + 8);
        const uint32_t name_at = le32(e + 16);
        if (name_at >= strings)
            continue;
        const char *name = (const char *)toc + 16 + (size_t)count * 24 + name_at;
        if (start > length || size > length - start) {
            cut = true;
            continue;
        }
        const size_t name_len = strnlen(name, strings - name_at);
        if (name_len < 4 || strcmp(name + name_len - 4, ".nca") || (name_len > 9 && !strcmp(name + name_len - 9, ".cnmt.nca")) ||
            size < NCA_HEADER)
            continue;
        uint8_t h[NCA_HEADER];
        if (!read_at(f, start, h, sizeof h))
            continue;
        if (memcmp(h + 0x200, "NCA3", 4)) {
            snprintf(message, room, "This .nsp is still encrypted. Dump the DLC decrypted, as for the game.");
            done = -1;
            break;
        }
        bool rights = false;
        for (int k = 0x230; k < 0x240; ++k)
            rights |= h[k] != 0;
        if (h[0x205] != CONTENT_DATA || rights)
            continue; /* not add-on data, or tied to a ticket (encrypted) */
        const uint64_t id = le64(h + 0x210);
        if (id >> 12 != POKOPIA_AOC_BASE_ID >> 12) {
            snprintf(message, room, "Add-on %016" PRIX64 " is not for this game.", id);
            done = -1;
            break;
        }
        const uint64_t first = (uint64_t)le32(h + 0x240) * MEDIA, last = (uint64_t)le32(h + 0x244) * MEDIA;
        const uint8_t *fs = h + 0x400;
        if (!last || fs[2] != 0 || fs[3] != 3 || memcmp(fs + 8, "IVFC", 4)) {
            snprintf(message, room, "The add-on in this .nsp has no RomFS.");
            done = -1;
            break;
        }
        if (fs[4] != 1) {
            snprintf(message, room, "This .nsp is still encrypted. Dump the DLC decrypted, as for the game.");
            done = -1;
            break;
        }
        const uint32_t levels = le32(fs + 0x14);
        if (levels < 2 || levels > 7) {
            snprintf(message, room, "The .nsp file is damaged or incomplete.");
            done = -1;
            break;
        }
        const uint8_t *level = fs + 0x18 + (levels - 2) * 24; /* the data level */
        const uint64_t off = le64(level), bytes = le64(level + 8);
        const uint64_t end_limit = last < size ? last : size;
        if (bytes < 0x50 || bytes > MAX_ADDON_BYTES || first + off < first || first + off + bytes > end_limit) {
            snprintf(message, room, "The .nsp file is damaged or incomplete.");
            done = -1;
            break;
        }
        uint8_t romfs_head[8];
        if (!read_at(f, start + first + off, romfs_head, sizeof romfs_head) || le64(romfs_head) != 0x50) {
            snprintf(message, room, "The add-on's RomFS is damaged.");
            done = -1;
            break;
        }
        make_dir(store);
        char path[160];
        store_path(path, sizeof path, store, id);
        if (!copy_range(f, start + first + off, bytes, path)) {
            snprintf(message, room, "Could not write the add-on (is the storage full?).");
            done = -1;
            break;
        }
        ++done;
    }
    free(toc);
    fclose(f);
    if (done == 0)
        snprintf(message, room, cut ? "The .nsp file is damaged or incomplete."
                                    : "This .nsp holds no add-on content for this game.");
    return done == 0 ? -1 : done;
}

#ifndef _WIN32
int pokopia_dlc_import(char *message, size_t room)
{
    mkdir(POKOPIA_DLC_DROP, 0777);
    DIR *dir = opendir(POKOPIA_DLC_DROP);
    if (!dir) {
        snprintf(message, room, "Copy your DLC .nsp files to " POKOPIA_DLC_DROP " first.");
        return 0;
    }
    int installed_now = 0, files = 0, failed = 0;
    char last_problem[160] = "";
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const size_t n = strlen(entry->d_name);
        if (n < 5 || (strcmp(entry->d_name + n - 4, ".nsp") && strcmp(entry->d_name + n - 4, ".NSP")))
            continue;
        ++files;
        char path[300];
        snprintf(path, sizeof path, POKOPIA_DLC_DROP "/%s", entry->d_name);
        char why[160];
        const int r = pokopia_dlc_import_file(path, POKOPIA_DLC_STORE, why, sizeof why);
        if (r > 0)
            installed_now += r;
        else {
            ++failed;
            snprintf(last_problem, sizeof last_problem, "%s", why);
        }
    }
    closedir(dir);
    pokopia_dlc_scan();
    if (!files)
        snprintf(message, room, "No .nsp files in " POKOPIA_DLC_DROP ". Copy your DLC there by FTP.");
    else if (!failed)
        snprintf(message, room, "Installed %d add-on%s. Restart the game to use %s.", installed_now,
                 installed_now == 1 ? "" : "s", installed_now == 1 ? "it" : "them");
    else if (installed_now)
        snprintf(message, room, "Installed %d add-on%s; %d file%s failed: %s", installed_now, installed_now == 1 ? "" : "s",
                 failed, failed == 1 ? "" : "s", last_problem);
    else
        snprintf(message, room, "%s", last_problem);
    return installed_now;
}
#else
int pokopia_dlc_import(char *message, size_t room)
{
    snprintf(message, room, "Not on this system.");
    return 0;
}
#endif
