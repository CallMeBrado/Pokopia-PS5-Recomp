/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nup-extract: the PC Builder's .nup reader. Writes a .nup's game exefs/ and romfs/ (the newest program's exefs; the
 * base's romfs under an update's, the update's files winning) into a folder, unpacking zstd-compressed files.
 *
 *     nup-extract <game.nup> <out folder>
 *
 * .nup format 1 (github.com/a55uka/nup): a 0x80-byte superblock, a table of contents (package records 0x40, folder
 * records 0x18, file records 0x50, a u32 children array, a string pool) and stored files at absolute offsets; a file
 * is stored as is (codec 0) or as one zstd frame (codec 1). The same rules as gfx-bridge/setup_page.html's sendNup.
 * Prints "file <n>/<count> <path>" for each file and "done" at the end; exit status 0 only when everything was
 * written. Built on Windows by build-nup-extract.cmd (and the builder workflow). */
#define _CRT_SECURE_NO_WARNINGS
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <direct.h>
#include <io.h>
#include <windows.h>

#define ZSTDLIB_VISIBLE static
#define ZSTDLIB_HIDDEN static
#define ZSTDERRORLIB_VISIBLE static
#define ZSTDERRORLIB_HIDDEN static
#undef ZSTD_MULTITHREAD
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "../../third_party/zstd/zstddeclib.c"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#define NO_DIR 0xFFFFFFFFu
enum { BUF = 4 << 20, MAX_FILES = 1 << 20, MAX_DEPTH = 64 };

static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }

static void fail(const char *what)
{
    fprintf(stderr, "nup-extract: %s\n", what);
    exit(1);
}

static uint8_t *toc;
static uint64_t toc_size, dirs, files, pool;
static uint64_t dir_at, file_at, child_at;

static const uint8_t *at(uint64_t offset, uint64_t size)
{
    if (offset > toc_size || size > toc_size - offset)
        fail("the .nup table of contents is damaged");
    return toc + offset;
}

/* a name from the pool, checked: no separators, no . or .. */
static void name_of(const uint8_t *record, char *out, size_t room)
{
    const uint32_t off = u32(record), n = u32(record + 4);
    if (n == 0 || n >= room)
        fail("a name in the .nup is too long");
    memcpy(out, at(pool + off, n), n);
    out[n] = '\0';
    if (!strcmp(out, ".") || !strcmp(out, "..") || strpbrk(out, "/\\:") || memchr(out, 0, n))
        fail("a name in the .nup is not a plain file name");
}

typedef struct {
    char path[1024]; /* exefs/... or romfs/... (UTF-8, / separators) */
    uint64_t size, offset, stored;
    uint8_t codec;
} Entry;

static Entry *entries;
static size_t entry_count;

static void add(const char *path, const uint8_t *record)
{
    Entry e;
    snprintf(e.path, sizeof e.path, "%s", path);
    e.size = u64(record + 8);
    e.offset = u64(record + 0x10);
    e.stored = u64(record + 0x18);
    e.codec = record[0x40];
    if (e.codec > 1)
        fail("a file in the .nup uses a compression this tool does not know");
    if (e.codec == 0)
        e.stored = e.size;
    for (size_t i = 0; i < entry_count; ++i)
        if (!strcmp(entries[i].path, path)) { /* the update's file wins over the base's */
            entries[i] = e;
            return;
        }
    if (entry_count == MAX_FILES)
        fail("the .nup has too many files");
    entries[entry_count++] = e;
}

static void walk(uint32_t dir, const char *prefix, int depth)
{
    if (depth > MAX_DEPTH || dir >= dirs)
        fail("the .nup folder tree is damaged");
    const uint8_t *d = at(dir_at + 0x18ull * dir, 0x18);
    const uint32_t first = u32(d + 8), count = u32(d + 12);
    for (uint64_t s = first; s < (uint64_t)first + count; ++s) {
        const uint32_t id = u32(at(child_at + 4 * s, 4));
        char name[512], path[1024];
        if (id < dirs) {
            name_of(at(dir_at + 0x18ull * id, 0x18), name, sizeof name);
            snprintf(path, sizeof path, "%s%s/", prefix, name);
            walk(id, path, depth + 1);
        } else {
            if (id - dirs >= files)
                fail("the .nup folder tree is damaged");
            const uint8_t *f = at(file_at + 0x50ull * (id - dirs), 0x50);
            name_of(f, name, sizeof name);
            snprintf(path, sizeof path, "%s%s", prefix, name);
            add(path, f);
        }
    }
}

static wchar_t *wide(const char *utf8)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc(sizeof(wchar_t) * (size_t)n) : NULL;
    if (!w || !MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, n))
        fail("a file name could not be converted");
    return w;
}

static void make_parents(wchar_t *path)
{
    for (wchar_t *p = path + 3; *p; ++p)
        if (*p == L'\\' || *p == L'/') {
            const wchar_t c = *p;
            *p = 0;
            _wmkdir(path);
            *p = c;
        }
}

static uint8_t *in_buf, *out_buf;

static void extract(FILE *nup, const wchar_t *out_dir, const Entry *e)
{
    wchar_t *rel = wide(e->path);
    for (wchar_t *p = rel; *p; ++p)
        if (*p == L'/')
            *p = L'\\';
    const size_t n = wcslen(out_dir) + wcslen(rel) + 8;
    wchar_t *target = malloc(sizeof(wchar_t) * n), *part = malloc(sizeof(wchar_t) * n);
    swprintf(target, n, L"%ls\\%ls", out_dir, rel);
    swprintf(part, n, L"%ls.part", target);
    make_parents(target);
    FILE *out = _wfopen(part, L"wb");
    if (!out)
        fail("could not write a file (is the disk full?)");
    if (_fseeki64(nup, (long long)e->offset, SEEK_SET) != 0)
        fail("could not read the .nup");
    uint64_t left = e->stored, written = 0;
    ZSTD_DCtx *z = NULL;
    size_t hint = 1;
    if (e->codec == 1) {
        z = ZSTD_createDCtx();
        if (!z)
            fail("out of memory");
        ZSTD_DCtx_setParameter(z, ZSTD_d_windowLogMax, 31);
    }
    while (left) {
        const size_t want = left < BUF ? (size_t)left : BUF;
        if (fread(in_buf, 1, want, nup) != want)
            fail("the .nup ends early (is it complete?)");
        left -= want;
        if (!z) {
            if (fwrite(in_buf, 1, want, out) != want)
                fail("could not write a file (is the disk full?)");
            written += want;
            continue;
        }
        ZSTD_inBuffer in = {in_buf, want, 0};
        while (in.pos < in.size || (hint && !left)) {
            ZSTD_outBuffer o = {out_buf, BUF, 0};
            hint = ZSTD_decompressStream(z, &o, &in);
            if (ZSTD_isError(hint))
                fail("a compressed file in the .nup is damaged");
            if (o.pos && fwrite(out_buf, 1, o.pos, out) != o.pos)
                fail("could not write a file (is the disk full?)");
            written += o.pos;
            if (in.pos == in.size && o.pos < o.size)
                break;
        }
    }
    if (z) {
        if (hint != 0)
            fail("a compressed file in the .nup ends early");
        ZSTD_freeDCtx(z);
    }
    if (fclose(out) != 0 || written != e->size)
        fail("a file did not come out at the size the .nup gives");
    _wremove(target);
    if (_wrename(part, target) != 0)
        fail("could not finish a file");
    free(rel);
    free(target);
    free(part);
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: nup-extract <game.nup> <out folder>\n");
        return 2;
    }
    FILE *nup = _wfopen(argv[1], L"rb");
    if (!nup)
        fail("could not open the .nup");
    uint8_t sb[0x80];
    if (fread(sb, 1, sizeof sb, nup) != sizeof sb || memcmp(sb, "NUP\x01", 4) != 0)
        fail("this is not a .nup package (format 1)");
    const uint64_t toc_off = u64(sb + 8);
    toc_size = u64(sb + 0x10);
    _fseeki64(nup, 0, SEEK_END);
    const uint64_t real_size = (uint64_t)_ftelli64(nup);
    if (u64(sb + 0x40) != real_size)
        fail("the .nup file is incomplete (its size does not match its header)");
    if (u32(sb + 0x4C))
        fail("this .nup is a newer format than this tool knows");
    if (toc_size < 0x30 || toc_size > (1u << 30) || toc_off + toc_size > real_size)
        fail("the .nup file is damaged");
    toc = malloc((size_t)toc_size);
    if (!toc || _fseeki64(nup, (long long)toc_off, SEEK_SET) != 0 || fread(toc, 1, (size_t)toc_size, nup) != toc_size)
        fail("could not read the .nup table of contents");
    if (memcmp(toc, "TOC\x01", 4) != 0)
        fail("the .nup table of contents is invalid");
    const uint32_t pkgs = u32(toc + 4);
    dirs = u64(toc + 8), files = u64(toc + 0x10), pool = u64(toc + 0x18);
    dir_at = 0x30 + 0x40ull * pkgs;
    file_at = dir_at + 0x18 * dirs;
    child_at = file_at + 0x50 * files;

    /* the program: the newest update (kind 1) or the base (kind 0) that has an exefs */
    int program = -1, base = -1;
    uint32_t best_version = 0;
    for (uint32_t i = 0; i < pkgs; ++i) {
        const uint8_t *p = at(0x30 + 0x40ull * i, 0x40);
        const uint8_t kind = p[0x18];
        if (kind == 0 && u32(p + 0x10) != NO_DIR && base < 0)
            base = (int)i;
        if ((kind == 0 || kind == 1) && u32(p + 0xC) != NO_DIR && (program < 0 || u32(p + 0x14) > best_version)) {
            program = (int)i;
            best_version = u32(p + 0x14);
        }
    }
    if (program < 0)
        fail("this .nup holds no game");
    entries = malloc(sizeof *entries * MAX_FILES);
    in_buf = malloc(BUF);
    out_buf = malloc(BUF);
    if (!entries || !in_buf || !out_buf)
        fail("out of memory");
    const uint8_t *g = at(0x30 + 0x40ull * (uint32_t)program, 0x40);
    walk(u32(g + 0xC), "exefs/", 0);
    if (g[0x18] == 1 && !(g[0x19] & 1) && base >= 0)
        walk(u32(at(0x30 + 0x40ull * (uint32_t)base, 0x40) + 0x10), "romfs/", 0); /* the base underneath */
    if (u32(g + 0x10) != NO_DIR)
        walk(u32(g + 0x10), "romfs/", 0);
    size_t romfs = 0;
    for (size_t i = 0; i < entry_count; ++i)
        romfs += !strncmp(entries[i].path, "romfs/", 6);
    if (!romfs)
        fail("this .nup has no RomFS for the game");
    for (size_t i = 0; i < entry_count; ++i)
        if (entries[i].offset > real_size || entries[i].stored > real_size - entries[i].offset)
            fail("the .nup file is damaged (a file runs past its end)");

    _wmkdir(argv[2]);
    for (size_t i = 0; i < entry_count; ++i) {
        printf("file %zu/%zu %s\n", i + 1, entry_count, entries[i].path);
        fflush(stdout);
        extract(nup, argv[2], &entries[i]);
    }
    fclose(nup);
    printf("done\n");
    return 0;
}
