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
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
    if (count == 0)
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
