/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runtime side of ps5/game-api: load the game module (an x86-64 ELF shared object
 * built by the builder from the player's dump) and bind it to this runtime.
 *
 * The PS5 refuses JIT memory and writable+executable mappings to a homebrew title,
 * but lets it map direct memory read/write, fill it, and then make it read+execute
 * with sceKernelMprotect (Phase 0, docs/PS5_RECOMPSTORE_PLAN.md). Direct memory also
 * leaves the title's flexible-memory budget alone. So:
 *
 *   1. read the ELF and program headers; reserve one direct-memory block for every
 *      PT_LOAD at its link-time offset;
 *   2. copy the segments in and zero their BSS;
 *   3. apply the dynamic relocations, binding the module's imports to this runtime
 *      (POKOPIA_GAME_IMPORTS; anything else is refused);
 *   4. set each segment's final protection (R+X code, R read-only data, R+W data);
 *   5. run DT_INIT / DT_INIT_ARRAY, find `pokopia_game_exports`, check its API version.
 */
#ifdef POKOPIA_GAME_MODULE
#include "pokopia_game_api.h"

#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../gfx-bridge/data_root.h"

int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length, size_t alignment,
                                      int memory_type, int64_t *physical_start);
int32_t sceKernelMapDirectMemory(void **address, size_t length, int protection, int flags, int64_t direct_start,
                                 size_t alignment);
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
int32_t sceKernelMunmap(void *address, size_t length);
int32_t sceKernelMprotect(const void *address, size_t length, int protection);
int64_t sceKernelGetDirectMemorySize(void);

enum {
    PROT_CPU_READ = 0x01,
    PROT_CPU_WRITE = 0x02,
    PROT_CPU_EXEC = 0x04,
    DIRECT_TYPE_CPU = 12,
};
/* x86-64 relocation types (FreeBSD's elf.h names JUMP_SLOT differently). */
enum { RELOC_NONE = 0, RELOC_64 = 1, RELOC_GLOB_DAT = 6, RELOC_JUMP_SLOT = 7, RELOC_RELATIVE = 8 };
#define PAGE ((uint64_t)0x4000)
#define DIRECT_ALIGN ((uint64_t)0x10000)
#define GUEST_LIMIT ((uintptr_t)1 << 39)      /* loader_native.c guest_limit */
#define GAME_LOAD_HINT ((uintptr_t)0x9000000000) /* above the guest range */

const PokopiaGameExports *pokopia_game;
static uintptr_t pokopia_game_base;

/* The runtime functions the game module may import. */
/* Declared by address only (an asm label each), so their C prototypes, some from
 * system headers, do not matter here. */
#define DECLARE_IMPORT(name) extern char pokopia_import_##name[] __asm__(#name);
POKOPIA_GAME_IMPORTS(DECLARE_IMPORT)
#undef DECLARE_IMPORT
static const struct {
    const char *name;
    void *address;
} runtime_imports[] = {
#define LIST_IMPORT(name) { #name, (void *)pokopia_import_##name },
    POKOPIA_GAME_IMPORTS(LIST_IMPORT)
#undef LIST_IMPORT
};

typedef struct {
    int fd;
    Elf64_Ehdr header;
    Elf64_Phdr *phdrs;
    uint8_t *base; /* where link-time address 0 lands */
    uint64_t span;
    int64_t physical;
    const Elf64_Dyn *dynamic;
    char *error;
    size_t error_size;
} Loader;

static bool fail(Loader *l, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(l->error, l->error_size, format, args);
    va_end(args);
    return false;
}

static bool read_at(Loader *l, void *destination, size_t bytes, uint64_t offset)
{
    uint8_t *out = destination;
    while (bytes) {
        ssize_t got = pread(l->fd, out, bytes > (1u << 26) ? (1u << 26) : bytes, (off_t)offset);
        if (got <= 0)
            return false;
        out += got;
        bytes -= (size_t)got;
        offset += (uint64_t)got;
    }
    return true;
}

static uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

static bool read_headers(Loader *l)
{
    const Elf64_Ehdr *h = &l->header;
    if (!read_at(l, &l->header, sizeof l->header, 0))
        return fail(l, "cannot read the ELF header");
    if (memcmp(h->e_ident, ELFMAG, SELFMAG) || h->e_ident[EI_CLASS] != ELFCLASS64 ||
        h->e_ident[EI_DATA] != ELFDATA2LSB || h->e_machine != EM_X86_64 || h->e_type != ET_DYN)
        return fail(l, "not an x86-64 ELF shared object");
    if (h->e_phentsize != sizeof(Elf64_Phdr) || h->e_phnum == 0 || h->e_phnum > 64)
        return fail(l, "bad program header table");
    l->phdrs = calloc(h->e_phnum, sizeof(Elf64_Phdr));
    if (!l->phdrs || !read_at(l, l->phdrs, h->e_phnum * sizeof(Elf64_Phdr), h->e_phoff))
        return fail(l, "cannot read the program headers");
    for (unsigned i = 0; i < h->e_phnum; ++i) {
        const Elf64_Phdr *p = &l->phdrs[i];
        if (p->p_type == PT_TLS)
            return fail(l, "the game module uses TLS, which this loader does not support");
        if (p->p_type == PT_LOAD) {
            if (p->p_filesz > p->p_memsz)
                return fail(l, "PT_LOAD %u: file size exceeds memory size", i);
            /* Each segment gets its own protection, so none may share a page
             * (link with -z separate-loadable-segments). */
            if (p->p_vaddr % PAGE)
                return fail(l, "PT_LOAD %u is not page aligned (link with -z separate-loadable-segments)", i);
            uint64_t end = round_up(p->p_vaddr + p->p_memsz, PAGE);
            if (end > l->span)
                l->span = end;
        }
    }
    if (!l->span)
        return fail(l, "no loadable segments");
    l->span = round_up(l->span, DIRECT_ALIGN);
    return true;
}

static bool map_image(Loader *l)
{
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), l->span, DIRECT_ALIGN, DIRECT_TYPE_CPU,
                                      &l->physical))
        return fail(l, "not enough direct memory for the game module (%" PRIu64 " MB)", l->span >> 20);
    /* The guest's Horizon address space is mapped 1:1 below GUEST_LIMIT (modules at
     * 0x7100000000.., heap, stacks, TLS), so the game module must live above it: ask
     * for GAME_LOAD_HINT and refuse anything inside the guest range. */
    void *address = (void *)(uintptr_t)GAME_LOAD_HINT;
    if (sceKernelMapDirectMemory(&address, l->span, PROT_CPU_READ | PROT_CPU_WRITE, 0, l->physical,
                                 DIRECT_ALIGN)) {
        sceKernelReleaseDirectMemory(l->physical, l->span);
        l->physical = -1;
        return fail(l, "cannot map direct memory for the game module");
    }
    l->base = address;
    if ((uintptr_t)address < GUEST_LIMIT)
        return fail(l, "the game module was placed at %p, inside the guest address range", address);
    pokopia_game_base = (uintptr_t)address;
    /* Direct memory is not guaranteed to be zero: clear gaps and BSS. */
    memset(l->base, 0, l->span);
    for (unsigned i = 0; i < l->header.e_phnum; ++i) {
        const Elf64_Phdr *p = &l->phdrs[i];
        if (p->p_type == PT_LOAD && p->p_filesz && !read_at(l, l->base + p->p_vaddr, p->p_filesz, p->p_offset))
            return fail(l, "cannot read PT_LOAD %u", i);
        if (p->p_type == PT_DYNAMIC)
            l->dynamic = (const Elf64_Dyn *)(l->base + p->p_vaddr);
    }
    if (!l->dynamic)
        return fail(l, "no PT_DYNAMIC");
    return true;
}

typedef struct {
    const Elf64_Sym *symbols;
    const char *strings;
    size_t symbol_count;
    const Elf64_Rela *rela, *plt;
    size_t rela_size, plt_size;
    const uint64_t *relr;
    size_t relr_size;
    void (*init)(void);
    void (**init_array)(void);
    size_t init_array_size;
} Dynamic;

static bool read_dynamic(Loader *l, Dynamic *d)
{
    memset(d, 0, sizeof *d);
    const uint32_t *hash = NULL;
    for (const Elf64_Dyn *e = l->dynamic; e->d_tag != DT_NULL; ++e) {
        uint8_t *p = l->base + e->d_un.d_ptr;
        switch (e->d_tag) {
        case DT_SYMTAB: d->symbols = (const Elf64_Sym *)p; break;
        case DT_STRTAB: d->strings = (const char *)p; break;
        case DT_HASH: hash = (const uint32_t *)p; break;
        case DT_RELA: d->rela = (const Elf64_Rela *)p; break;
        case DT_RELASZ: d->rela_size = e->d_un.d_val; break;
        case DT_RELAENT:
            if (e->d_un.d_val != sizeof(Elf64_Rela))
                return fail(l, "unexpected DT_RELAENT");
            break;
        case DT_JMPREL: d->plt = (const Elf64_Rela *)p; break;
        case DT_PLTRELSZ: d->plt_size = e->d_un.d_val; break;
        case DT_PLTREL:
            if (e->d_un.d_val != DT_RELA)
                return fail(l, "PLT relocations are not RELA");
            break;
#ifdef DT_RELR
        case DT_RELR: d->relr = (const uint64_t *)p; break;
        case DT_RELRSZ: d->relr_size = e->d_un.d_val; break;
#endif
        case DT_INIT: d->init = (void (*)(void))p; break;
        case DT_INIT_ARRAY: d->init_array = (void (**)(void))p; break;
        case DT_INIT_ARRAYSZ: d->init_array_size = e->d_un.d_val / sizeof(void *); break;
        case DT_NEEDED: return fail(l, "the game module needs another library (DT_NEEDED)");
        case DT_TEXTREL: return fail(l, "the game module has text relocations");
        default: break;
        }
    }
    if (!d->symbols || !d->strings || !hash)
        return fail(l, "missing dynamic symbol table (link with --hash-style=sysv or both)");
    d->symbol_count = hash[1]; /* nchain */
    return true;
}

static void *runtime_symbol(const char *name)
{
    for (size_t i = 0; i < sizeof runtime_imports / sizeof runtime_imports[0]; ++i)
        if (!strcmp(runtime_imports[i].name, name))
            return runtime_imports[i].address;
    return NULL;
}

/* Address of symbol `index` for a relocation: the module's own definition, or the
 * runtime's function of that name. */
static bool symbol_address(Loader *l, const Dynamic *d, uint32_t index, uint64_t *address)
{
    if (index >= d->symbol_count)
        return fail(l, "relocation names symbol %u of %zu", index, d->symbol_count);
    const Elf64_Sym *s = &d->symbols[index];
    const char *name = d->strings + s->st_name;
    if (s->st_shndx != SHN_UNDEF) {
        *address = (uint64_t)(uintptr_t)l->base + s->st_value;
        return true;
    }
    void *runtime = runtime_symbol(name);
    if (!runtime) {
        if (ELF64_ST_BIND(s->st_info) == STB_WEAK) {
            *address = 0;
            return true;
        }
        return fail(l, "the game module needs \"%s\", which this runtime does not provide", name);
    }
    *address = (uint64_t)(uintptr_t)runtime;
    return true;
}

static bool in_image(Loader *l, uint64_t offset, size_t bytes) { return offset <= l->span && bytes <= l->span - offset; }

static bool relocate(Loader *l, const Dynamic *d, const Elf64_Rela *table, size_t size)
{
    const uint64_t base = (uint64_t)(uintptr_t)l->base;
    for (size_t i = 0; i < size / sizeof(Elf64_Rela); ++i) {
        const Elf64_Rela *r = &table[i];
        if (!in_image(l, r->r_offset, 8))
            return fail(l, "relocation %zu outside the image", i);
        uint64_t *where = (uint64_t *)(l->base + r->r_offset);
        uint64_t symbol = 0;
        switch (ELF64_R_TYPE(r->r_info)) {
        case RELOC_NONE:
            break;
        case RELOC_RELATIVE:
            *where = base + (uint64_t)r->r_addend;
            break;
        case RELOC_64:
            if (!symbol_address(l, d, ELF64_R_SYM(r->r_info), &symbol))
                return false;
            *where = symbol + (uint64_t)r->r_addend;
            break;
        case RELOC_GLOB_DAT:
        case RELOC_JUMP_SLOT:
            if (!symbol_address(l, d, ELF64_R_SYM(r->r_info), &symbol))
                return false;
            *where = symbol;
            break;
        default:
            return fail(l, "unsupported relocation type %u", (unsigned)ELF64_R_TYPE(r->r_info));
        }
    }
    return true;
}

static bool relocate_relr(Loader *l, const Dynamic *d)
{
    const uint64_t base = (uint64_t)(uintptr_t)l->base;
    uint64_t *where = NULL;
    for (size_t i = 0; i < d->relr_size / sizeof(uint64_t); ++i) {
        uint64_t entry = d->relr[i];
        if (!(entry & 1)) {
            if (!in_image(l, entry, 8))
                return fail(l, "RELR entry outside the image");
            where = (uint64_t *)(l->base + entry);
            *where++ += base;
        } else {
            if (!where)
                return fail(l, "RELR bitmap before an address");
            for (unsigned bit = 0; (entry >>= 1) != 0; ++bit)
                if (entry & 1)
                    where[bit] += base;
            where += 63;
        }
    }
    return true;
}

static bool protect_segments(Loader *l)
{
    for (unsigned i = 0; i < l->header.e_phnum; ++i) {
        const Elf64_Phdr *p = &l->phdrs[i];
        if (p->p_type != PT_LOAD)
            continue;
        uint64_t start = p->p_vaddr & ~(PAGE - 1), end = round_up(p->p_vaddr + p->p_memsz, PAGE);
        int protection = PROT_CPU_READ;
        if (p->p_flags & PF_X)
            protection |= PROT_CPU_EXEC;
        else if (p->p_flags & PF_W)
            protection |= PROT_CPU_WRITE;
        if (sceKernelMprotect(l->base + start, end - start, protection))
            return fail(l, "cannot set protection on PT_LOAD %u", i);
    }
    return true;
}

static const PokopiaGameExports *find_exports(Loader *l, const Dynamic *d)
{
    for (size_t i = 0; i < d->symbol_count; ++i) {
        const Elf64_Sym *s = &d->symbols[i];
        if (s->st_shndx != SHN_UNDEF && !strcmp(d->strings + s->st_name, POKOPIA_GAME_EXPORTS_SYMBOL))
            return (const PokopiaGameExports *)(l->base + s->st_value);
    }
    fail(l, "the game module has no %s", POKOPIA_GAME_EXPORTS_SYMBOL);
    return NULL;
}

bool pokopia_game_load(const char *path, char *error, size_t error_size)
{
    Loader l = { .fd = -1, .physical = -1, .error = error, .error_size = error_size };
    Dynamic d;
    bool ok = false;
    if (error_size)
        error[0] = 0;
    l.fd = open(path, O_RDONLY);
    if (l.fd < 0) {
        fail(&l, "cannot open %s", path);
        goto done;
    }
    if (!read_headers(&l) || !map_image(&l) || !read_dynamic(&l, &d) || !relocate(&l, &d, d.rela, d.rela_size) ||
        !relocate(&l, &d, d.plt, d.plt_size) || !relocate_relr(&l, &d))
        goto done;
    /* Find the exports while the image is still writable-readable, before the
     * initializers run: a bad version is refused without running game code. */
    const PokopiaGameExports *exports = find_exports(&l, &d);
    if (!exports)
        goto done;
    if (exports->api_version != POKOPIA_GAME_API_VERSION) {
        fail(&l, "the game module was built for game API %u; this runtime needs %u (rebuild it with the matching builder)",
             exports->api_version, POKOPIA_GAME_API_VERSION);
        goto done;
    }
    if (exports->size != sizeof(PokopiaGameExports)) {
        fail(&l, "the game module's export table is %u bytes, expected %zu", exports->size, sizeof(PokopiaGameExports));
        goto done;
    }
    if (!protect_segments(&l))
        goto done;
    if (d.init)
        d.init();
    for (size_t i = 0; i < d.init_array_size; ++i)
        if (d.init_array[i] && d.init_array[i] != (void (*)(void))(intptr_t)-1)
            d.init_array[i]();
    pokopia_game = exports;
    ok = true;
done:
    if (!ok && l.base) {
        sceKernelMunmap(l.base, l.span);
        if (l.physical >= 0)
            sceKernelReleaseDirectMemory(l.physical, l.span);
    }
    if (l.fd >= 0)
        close(l.fd);
    free(l.phdrs);
    return ok;
}

/* --- module images from the player's exefs ----------------------------------- */

const char *pokopia_game_exefs_dir;
const char *pokopia_game_romfs_dir;

/* The exact files the shipped modules were made from (loader-probe/prepare.py): game 2.0.1 (update 655360) and
 * 3.0.0. Only main differs between them. */
static const struct {
    const char *name, *sha256, *sha256_300;
} exefs_files[] = {
    { "main", "8a8ce87b4edfce88c6260da5dd80d6cafc03a761eebc842d7a3476e353a8336f",
              "2e56e2bdb6336fe244580a9c18d34997c4bdabbe6f2af688c4acb46bde701e1a" },
    { "sdk", "7c12078e9f853f5d77f395155f7308f264fa6e93fadaeba8dca525f4483c09b2", NULL },
    { "subsdk0", "2e91ffc8b6f036ffd34fdb3c3dc280dec80956308e34ea866167650842c9f3be", NULL },
    { "rtld", "166d3b75ec5559cd241cbacf03dbf16c267a2cbfc95c33c41ba02d3a03c5616f", NULL },
};

static bool pread_full(int fd, void *buffer, size_t bytes, uint64_t offset);

/* Which game the player's exefs is, from main's build id: 201 (2.0.1, update 655360), 300 (3.0.0) or 0. */
static int exefs_game;

static int exefs_game_of(const char *dir)
{
    static const uint8_t build_201[20] = {0x76, 0xa4, 0x89, 0xf3, 0xbd, 0x36, 0x42, 0xfa, 0x5e, 0x18,
                                          0xbd, 0x83, 0xd3, 0x2c, 0x98, 0xba, 0xcc, 0x5f, 0x7d, 0x0e};
    static const uint8_t build_300[20] = {0x24, 0xb7, 0xf2, 0x79, 0x35, 0x53, 0xd9, 0xd2, 0x74, 0x60,
                                          0x9f, 0xdd, 0x0d, 0xb4, 0xb9, 0x0f, 0x03, 0x2c, 0x50, 0xdb};
    char path[600];
    snprintf(path, sizeof path, "%s/main", dir);
    uint8_t head[0x54];
    const int fd = open(path, O_RDONLY);
    const bool read = fd >= 0 && pread_full(fd, head, sizeof head, 0);
    if (fd >= 0)
        close(fd);
    if (!read || memcmp(head, "NSO0", 4) != 0)
        return 0;
    return !memcmp(head + 0x40, build_201, 20) ? 201 : !memcmp(head + 0x40, build_300, 20) ? 300 : 0;
}

static const char *exefs_digest(size_t i)
{
    return exefs_game == 300 && exefs_files[i].sha256_300 ? exefs_files[i].sha256_300 : exefs_files[i].sha256;
}

typedef struct {
    uint32_t state[8];
    uint64_t length;
    uint8_t block[64];
    size_t used;
} Sha256;

static const uint32_t sha256_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2,
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(Sha256 *s, const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->state[0], b = s->state[1], c = s->state[2], d = s->state[3], e = s->state[4], f = s->state[5],
             g = s->state[6], h = s->state[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t t1 = h + (ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25)) + ((e & f) ^ (~e & g)) + sha256_k[i] + w[i];
        const uint32_t t2 = (ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    s->state[0] += a, s->state[1] += b, s->state[2] += c, s->state[3] += d;
    s->state[4] += e, s->state[5] += f, s->state[6] += g, s->state[7] += h;
}

static void sha256_init(Sha256 *s)
{
    static const uint32_t initial[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->state, initial, sizeof initial);
    s->length = 0;
    s->used = 0;
}

static void sha256_update(Sha256 *s, const uint8_t *p, size_t n)
{
    s->length += n;
    if (s->used) {
        const size_t take = n < 64 - s->used ? n : 64 - s->used;
        memcpy(s->block + s->used, p, take);
        s->used += take, p += take, n -= take;
        if (s->used < 64)
            return;
        sha256_block(s, s->block);
        s->used = 0;
    }
    for (; n >= 64; p += 64, n -= 64)
        sha256_block(s, p);
    memcpy(s->block, p, n);
    s->used = n;
}

static void sha256_hex(Sha256 *s, char out[65])
{
    const uint64_t bits = s->length * 8;
    uint8_t pad[72] = { 0x80 };
    const size_t pad_bytes = (s->used < 56 ? 56 : 120) - s->used;
    for (int i = 0; i < 8; ++i)
        pad[pad_bytes + i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, pad, pad_bytes + 8);
    for (int i = 0; i < 32; ++i)
        snprintf(out + i * 2, 3, "%02x", (unsigned)(s->state[i / 4] >> (24 - 8 * (i % 4))) & 0xff);
}

/* LZ4 block format. false on any malformed or overlong input. */
static bool lz4_block(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size)
{
    const uint8_t *ip = in, *const in_end = in + in_size;
    uint8_t *op = out, *const out_end = out + out_size;
    while (ip < in_end) {
        const unsigned token = *ip++;
        size_t literals = token >> 4;
        if (literals == 15)
            for (unsigned byte = 255; byte == 255 && ip < in_end;)
                literals += byte = *ip++;
        if (literals > (size_t)(in_end - ip) || literals > (size_t)(out_end - op))
            return false;
        memcpy(op, ip, literals);
        ip += literals, op += literals;
        if (ip == in_end)
            break; /* the last sequence has literals only */
        if (in_end - ip < 2)
            return false;
        const size_t offset = ip[0] | (size_t)ip[1] << 8;
        ip += 2;
        if (!offset || offset > (size_t)(op - out))
            return false;
        size_t match = (token & 15) + 4;
        if ((token & 15) == 15)
            for (unsigned byte = 255; byte == 255 && ip < in_end;)
                match += byte = *ip++;
        if (match > (size_t)(out_end - op))
            return false;
        const uint8_t *from = op - offset;
        for (size_t i = 0; i < match; ++i) /* may overlap its own output */
            op[i] = from[i];
        op += match;
    }
    return op == out_end;
}

/* Whole NSO files are read into direct memory and released right after, so the title's small
 * flexible-memory pool (about 330 MB) never has to hold a 29 MB read of main. */
typedef struct {
    void *base;
    size_t span;
    int64_t physical;
} Scratch;

static bool scratch_map(Scratch *s, size_t size)
{
    s->span = (size + DIRECT_ALIGN - 1) & ~(size_t)(DIRECT_ALIGN - 1);
    s->base = NULL;
    s->physical = -1;
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), s->span, DIRECT_ALIGN, DIRECT_TYPE_CPU,
                                      &s->physical))
        return false;
    void *address = (void *)(uintptr_t)(GAME_LOAD_HINT + ((uintptr_t)0x800000000)); /* above the guest range */
    if (sceKernelMapDirectMemory(&address, s->span, PROT_CPU_READ | PROT_CPU_WRITE, 0, s->physical, DIRECT_ALIGN)) {
        sceKernelReleaseDirectMemory(s->physical, s->span);
        s->physical = -1;
        return false;
    }
    s->base = address;
    return true;
}

static void scratch_unmap(Scratch *s)
{
    if (s->base)
        sceKernelMunmap(s->base, s->span);
    if (s->physical >= 0)
        sceKernelReleaseDirectMemory(s->physical, s->span);
    *s = (Scratch){ .physical = -1 };
}

/* "<size> <mtime>" of each file already checked, so a boot hashes the NSOs only once. */
#define EXEFS_CHECKED "/data/pokopia/exefs-checked.txt"

static bool exefs_already_checked(const char *name, const struct stat *st)
{
    FILE *file = fopen(EXEFS_CHECKED, "r");
    if (!file)
        return false;
    char line[256], want[256];
    snprintf(want, sizeof want, "%s %lld %lld\n", name, (long long)st->st_size, (long long)st->st_mtime);
    bool found = false;
    while (!found && fgets(line, sizeof line, file))
        found = !strcmp(line, want);
    fclose(file);
    return found;
}

static void exefs_mark_checked(const char *name, const struct stat *st)
{
    mkdir("/data/pokopia", 0777);
    FILE *file = fopen(EXEFS_CHECKED, "a");
    if (!file)
        return;
    fprintf(file, "%s %lld %lld\n", name, (long long)st->st_size, (long long)st->st_mtime);
    fclose(file);
}

/* Whole reads by pread: plain descriptors, no stdio. (The SDK's fileno() macro reads the FILE
 * with FreeBSD's layout while the process has one thread, which is wrong for the PS5 libc: the
 * check failed with EBADF whenever it ran before any other thread existed.) */
static bool pread_full(int fd, void *buffer, size_t bytes, uint64_t offset)
{
    uint8_t *p = buffer;
    while (bytes) {
        const ssize_t got = pread(fd, p, bytes, (off_t)offset);
        if (got <= 0) {
            if (got < 0 && errno == EINTR)
                continue;
            return false;
        }
        p += got, bytes -= (size_t)got, offset += (uint64_t)got;
    }
    return true;
}

/* The file is a plain NSO and the exact build: false with the reason otherwise. The hash is read
 * in small pieces (no large allocation). */
static bool exefs_file_ok(const char *name, const char *digest, int fd, size_t size, const struct stat *st,
                          char *why, size_t why_size)
{
    uint8_t raw[16];
    if (size < 0x100 || !pread_full(fd, raw, sizeof raw, 0) || memcmp(raw, "NSO0", 4) != 0) {
        snprintf(why, why_size, "exefs/%s is not an NSO; the exefs must be decrypted", name);
        return false;
    }
    uint32_t flags;
    memcpy(&flags, raw + 0xc, 4);
    if (flags & 0x80) {
        snprintf(why, why_size, "exefs/%s is ZBIC-compressed; the exefs needs plain NSOs", name);
        return false;
    }
    if (exefs_already_checked(name, st))
        return true;
    static uint8_t chunk[256 * 1024];
    Sha256 sha;
    char hex[65];
    sha256_init(&sha);
    for (uint64_t at = 0; at < size;) {
        const size_t want = size - at < sizeof chunk ? (size_t)(size - at) : sizeof chunk;
        if (!pread_full(fd, chunk, want, at)) {
            snprintf(why, why_size, "exefs/%s could not be read", name);
            return false;
        }
        sha256_update(&sha, chunk, want);
        at += want;
    }
    sha256_hex(&sha, hex);
    if (strcmp(hex, digest) != 0) {
        snprintf(why, why_size, "exefs/%s is not from Pokopia %s", name,
                 exefs_game == 300 ? "3.0.0" : "2.0.1 (update 655360)");
        return false;
    }
    exefs_mark_checked(name, st);
    return true;
}

/* Every exefs file the shipped module needs is there and the exact build. */
static bool exefs_verify(const char *dir, char *why, size_t why_size)
{
    exefs_game = exefs_game_of(dir);
    if (!exefs_game) {
        snprintf(why, why_size, "exefs/main is not Pokopia 2.0.1 (update 655360) or 3.0.0 (or not a decrypted NSO)");
        return false;
    }
    for (size_t i = 0; i < sizeof exefs_files / sizeof exefs_files[0]; ++i) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s", dir, exefs_files[i].name);
        const int fd = open(path, O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > (1ll << 31)) {
            snprintf(why, why_size, "exefs/%s is missing or unreadable (error %d)", exefs_files[i].name, errno);
            if (fd >= 0)
                close(fd);
            return false;
        }
        const bool ok = exefs_file_ok(exefs_files[i].name, exefs_digest(i), fd, (size_t)st.st_size, &st, why,
                                      why_size);
        close(fd);
        if (!ok)
            return false;
    }
    return true;
}

bool pokopia_nso_image(const char *name, void *image, size_t image_size, FILE *log)
{
    const char *digest = NULL;
    for (size_t i = 0; i < sizeof exefs_files / sizeof exefs_files[0]; ++i)
        if (!strcmp(exefs_files[i].name, name))
            digest = exefs_digest(i);
    char path[600];
    snprintf(path, sizeof path, "%s/%s", pokopia_game_exefs_dir ? pokopia_game_exefs_dir : "", name);
    if (!digest || !pokopia_game_exefs_dir) {
        fprintf(log, "Module %s: no exefs file for it\n", name);
        return false;
    }
    const int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 0x100 || st.st_size > (1ll << 31)) {
        fprintf(log, "Module %s: cannot read %s (errno %d)\n", name, path, errno);
        if (fd >= 0)
            close(fd);
        return false;
    }
    const size_t size = (size_t)st.st_size;
    char why[300];
    if (!exefs_file_ok(name, digest, fd, size, &st, why, sizeof why)) {
        fprintf(log, "Module %s: %s\n", name, why);
        close(fd);
        return false;
    }
    Scratch scratch;
    if (!scratch_map(&scratch, size)) {
        fprintf(log, "Module %s: no memory to read %s\n", name, path);
        close(fd);
        return false;
    }
    uint8_t *raw = scratch.base;
    const bool read_ok = pread_full(fd, raw, size, 0);
    close(fd);
    bool ok = false;
    if (!read_ok) {
        fprintf(log, "Module %s: short read of %s\n", name, path);
        goto done;
    }
    uint32_t flags;
    memcpy(&flags, raw + 0xc, 4);
    memset(image, 0, image_size);
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t header[3], stored;
        memcpy(header, raw + 0x10 + i * 0x10, sizeof header);
        memcpy(&stored, raw + 0x60 + i * 4, 4);
        const uint32_t file_offset = header[0], address = header[1], bytes = header[2];
        if ((uint64_t)file_offset + stored > size || (uint64_t)address + bytes > image_size) {
            fprintf(log, "Module %s: segment %u lies outside the file or image\n", name, i);
            goto done;
        }
        uint8_t *dest = (uint8_t *)image + address;
        if (flags & (1u << i) ? !lz4_block(raw + file_offset, stored, dest, bytes)
                              : (stored != bytes || !memcpy(dest, raw + file_offset, bytes))) {
            fprintf(log, "Module %s: segment %u did not decompress to %u bytes\n", name, i, bytes);
            goto done;
        }
        if (i == 2 && (uint64_t)address + bytes != image_size) {
            fprintf(log, "Module %s: image is %#llx bytes, the game module expects %#zx\n", name,
                    (unsigned long long)address + bytes, image_size);
            goto done;
        }
    }
    ok = true;
done:
    scratch_unmap(&scratch);
    return ok;
}

/* <root>/<sub> for the first of these places that has <sub>/<marker>: the player may
 * copy exefs/ and romfs/ themselves, the update folder, or the whole dump. */
static const char *find_dump_folder(const char *sub, const char *marker)
{
    static const char *const prefixes[] = { "", "655360/", "updates/655360/" };
    /* The setup screen's folder first, then the one RecompStore and FTP use. */
    static const char *const roots[] = { POKOPIA_SETUP_GAME_ROOT, POKOPIA_GAME_PACKAGE_ROOT };
    char path[600];
    for (size_t r = 0; r < sizeof roots / sizeof roots[0]; ++r) {
        if (r == 0 && access(POKOPIA_SETUP_GAME_COMPLETE, R_OK) != 0)
            continue; /* an upload there is not finished */
        for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i) {
            snprintf(path, sizeof path, "%s/%s%s/%s", roots[r], prefixes[i], sub, marker);
            if (access(path, R_OK) == 0) {
                path[strlen(path) - strlen(marker) - 1] = '\0';
                return strdup(path);
            }
        }
    }
    /* One folder deeper: a dump copied in under its own name (game/<name>/updates/655360). */
    DIR *root = opendir(POKOPIA_GAME_PACKAGE_ROOT);
    const char *found = NULL;
    if (root) {
        struct dirent *entry;
        while (!found && (entry = readdir(root)) != NULL) {
            if (entry->d_name[0] == '.')
                continue;
            snprintf(path, sizeof path, "%s/%s/updates/655360/%s/%s", POKOPIA_GAME_PACKAGE_ROOT, entry->d_name, sub,
                     marker);
            if (access(path, R_OK) == 0) {
                path[strlen(path) - strlen(marker) - 1] = '\0';
                found = strdup(path);
            }
        }
        closedir(root);
    }
    return found;
}

bool pokopia_game_dump_check(bool *exefs_found, bool *romfs_found, char *why, size_t why_size)
{
    const char *exefs = find_dump_folder("exefs", "main");
    const char *romfs = find_dump_folder("romfs", "LI_C0_R.IDX");
    *exefs_found = exefs != NULL;
    *romfs_found = romfs != NULL;
    why[0] = '\0';
    bool ok = exefs && romfs && exefs_verify(exefs, why, why_size);
    if (exefs && romfs && ok)
        why[0] = '\0';
    free((void *)exefs);
    free((void *)romfs);
    return ok;
}

/* --- choosing the package at boot ------------------------------------------- */

/* The system notification request (the layout homebrew uses with
 * sceKernelSendNotificationRequest; libkernel exports it, the SDK declares no
 * prototype). */
typedef struct {
    int type, request_id, priority, message_id, target_id, user_id, unknown1, unknown2, app_id, error_number,
        unknown3;
    unsigned char use_icon_image_uri;
    char message[1024];
    char icon_uri[1024];
    char unknown4[1024];
} NotificationRequest;
int sceKernelSendNotificationRequest(int device, NotificationRequest *request, size_t size, int blocking);

static void notify(const char *message)
{
    NotificationRequest request;
    memset(&request, 0, sizeof request);
    request.target_id = -1;
    snprintf(request.message, sizeof request.message, "%s", message);
    sceKernelSendNotificationRequest(0, &request, sizeof request, 0);
}

static int newest_first(const void *a, const void *b)
{
    return strcmp(*(char *const *)b, *(char *const *)a);
}

bool pokopia_game_boot(FILE *log)
{
    enum { MAX_PACKAGES = 32 };
    char *names[MAX_PACKAGES];
    size_t count = 0;
    char error[512] = "";
    char path[512];

    DIR *root = opendir(POKOPIA_GAME_PACKAGE_ROOT);
    if (root) {
        struct dirent *entry;
        while (count < MAX_PACKAGES && (entry = readdir(root)) != NULL) {
            if (entry->d_name[0] == '.')
                continue;
            snprintf(path, sizeof path, "%s/%s/%s", POKOPIA_GAME_PACKAGE_ROOT, entry->d_name, POKOPIA_GAME_MODULE_FILE);
            if (access(path, R_OK) == 0 && (names[count] = strdup(entry->d_name)) != NULL)
                ++count;
        }
        closedir(root);
    }
    /* Package folder names start with the build time (builder: YYYYMMDD-HHMMSS-...),
     * so the newest sorts first. An older package that still matches is a fallback. */
    qsort(names, count, sizeof names[0], newest_first);

    bool loaded = false;
    /* The module shipped with the store release runs on the player's own exefs and romfs. */
    /* One shipped module per game version: pokopia-game.elf (2.0.1) and pokopia-game-300.elf (3.0.0), picked by
     * the player's exefs. */
    char port[600], port_300[600];
    snprintf(port, sizeof port, "%s/%s", POKOPIA_PORT_DIR, POKOPIA_GAME_MODULE_FILE);
    snprintf(port_300, sizeof port_300, "%s/%s", POKOPIA_PORT_DIR, POKOPIA_GAME_MODULE_FILE_300);
    const bool have_port = access(port, R_OK) == 0 || access(port_300, R_OK) == 0;
    const char *exefs = have_port ? find_dump_folder("exefs", "main") : NULL;
    const char *romfs = have_port ? find_dump_folder("romfs", "LI_C0_R.IDX") : NULL;
    if (have_port && log)
        fprintf(log, "Pokopia: your exefs: %s, romfs: %s\n", exefs ? exefs : "not found", romfs ? romfs : "not found");
    bool dump_ok = exefs && romfs;
    if (dump_ok && !(dump_ok = exefs_verify(exefs, error, sizeof error)) && log)
        fprintf(log, "Pokopia: your exefs can't be used: %s\n", error);
    if (dump_ok && exefs_game == 300) {
        memcpy(port, port_300, sizeof port);
        if (log)
            fprintf(log, "Pokopia: your game files are version 3.0.0\n");
    }
    if (dump_ok) {
        if (pokopia_game_load(port, error, sizeof error)) {
            pokopia_game_dir = POKOPIA_PORT_DIR;
            pokopia_game_exefs_dir = exefs;
            pokopia_game_romfs_dir = romfs;
            loaded = true;
            if (log)
                fprintf(log, "Pokopia: shipped game module (game %s, API %u) loaded at %#" PRIxPTR "\n",
                        pokopia_game->game_version, pokopia_game->api_version, pokopia_game_base);
        } else if (log) {
            fprintf(log, "Pokopia: shipped game module skipped: %s\n", error);
        }
    }
    for (size_t i = 0; i < count && !loaded; ++i) {
        snprintf(path, sizeof path, "%s/%s/%s", POKOPIA_GAME_PACKAGE_ROOT, names[i], POKOPIA_GAME_MODULE_FILE);
        if (pokopia_game_load(path, error, sizeof error)) {
            static char directory[512];
            snprintf(directory, sizeof directory, "%s/%s", POKOPIA_GAME_PACKAGE_ROOT, names[i]);
            pokopia_game_dir = directory;
            loaded = true;
            if (log)
                fprintf(log, "Pokopia: game package %s (game %s, API %u) loaded at %#" PRIxPTR "\n", names[i],
                        pokopia_game->game_version, pokopia_game->api_version, pokopia_game_base);
        } else if (log) {
            fprintf(log, "Pokopia: game package %s skipped: %s\n", names[i], error);
        }
    }
    for (size_t i = 0; i < count; ++i)
        free(names[i]);
    if (loaded)
        return true;

    char message[700];
    if (have_port && count == 0)
        snprintf(message, sizeof message,
                 "Pokopia: your game files are not set up (%s).\nAdd your Pokopia 2.0.1 or 3.0.0 dump's exefs and "
                 "romfs folders in RecompStore > Pokopia > Your game files, or copy both by FTP into "
                 "/data/homebrew/PPSA94011/game.",
                 !exefs && !romfs ? "no exefs or romfs" : !exefs ? "no exefs" : !romfs ? "no romfs" : error);
    else if (count == 0)
        snprintf(message, sizeof message,
                 "Pokopia: your game files are not set up.\nBuild the game package with the Pokopia PS5 Builder "
                 "(game API %u), then add it in RecompStore under Pokopia > Your game files.",
                 POKOPIA_GAME_API_VERSION);
    else
        snprintf(message, sizeof message, "Pokopia: your game package could not be used.\n%s", error);
    if (log) {
        fprintf(log, "%s\n", message);
        fflush(log);
    }
    notify(message);
    return false;
}
#endif
