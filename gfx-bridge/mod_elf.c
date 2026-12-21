/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: loads a Modtopia mod's linux-x64 library (bin/linux-x64/mod.so in a .pkmod) on the PS5, for the Modtopia core
 * (third_party/modtopia: mt_lib_open / mt_lib_sym). The PS5 runs the same x86-64 code with the same calling convention;
 * only the C library differs, so the library's imports are bound to a short list of the runtime's own functions (a Linux
 * clock_gettime is translated) and anything else is refused with its name.
 *
 * As ps5/game-api/game_loader.c: one direct-memory block for every PT_LOAD at its link-time offset, filled read/write,
 * relocated, then each 16 KB page made read+execute or read(+write). A Linux library is laid out for 4 KB pages, so a PS5
 * page can hold the end of the code and the start of the data: that is fine when the data there is read-only once relocated
 * (PT_GNU_RELRO), and refused when it would need to be writable and executable at once (the PS5 allows no such page). */
#ifdef __PROSPERO__
#include <ctype.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length, size_t alignment,
                                      int memory_type, int64_t *physical);
int32_t sceKernelMapDirectMemory(void **address, size_t length, int protection, int flags, int64_t direct_start,
                                 size_t alignment);
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
int32_t sceKernelMunmap(void *address, size_t length);
int32_t sceKernelMprotect(const void *address, size_t length, int protection);
int64_t sceKernelGetDirectMemorySize(void);

enum { PROT_CPU_READ = 0x01, PROT_CPU_WRITE = 0x02, PROT_CPU_EXEC = 0x04, DIRECT_TYPE_CPU = 12 };
enum { RELOC_NONE = 0, RELOC_64 = 1, RELOC_GLOB_DAT = 6, RELOC_JUMP_SLOT = 7, RELOC_RELATIVE = 8 };
#define PAGE ((uint64_t)0x4000)
#define DIRECT_ALIGN ((uint64_t)0x10000)
#define GUEST_LIMIT ((uintptr_t)1 << 39)       /* the guest's address space is mapped 1:1 below this */
#define MOD_LOAD_HINT ((uintptr_t)0xa000000000) /* above the guest range and the game module (0x9000000000) */
#define MAX_PAGES 4096                          /* 64 MB of library */

/* --- what a mod's library may import ------------------------------------------------------------------------------ */

/* Linux clock ids -> this system's */
static int linux_clock_gettime(int clock, struct timespec *out)
{
    clockid_t id;
    switch (clock) {
    case 0: /* REALTIME */
    case 5: /* REALTIME_COARSE */
        id = CLOCK_REALTIME;
        break;
    default: /* MONOTONIC, MONOTONIC_RAW, MONOTONIC_COARSE, BOOTTIME and the CPU-time clocks */
        id = CLOCK_MONOTONIC;
        break;
    }
    return clock_gettime(id, out);
}

static uintptr_t mod_stack_guard = 0x2f8d3a61c5e94b07u;
static void mod_stack_chk_fail(void) { abort(); }

/* glibc's names for the same things: errno through a function, stdio's streams as data, and the C99/C23 and fortified
 * (_FORTIFY_SOURCE) entry points a Linux build calls instead of the plain ones */
static int *linux_errno_location(void) { return &errno; }
static FILE *linux_stdin, *linux_stdout, *linux_stderr; /* set when a library is loaded */
static int linux_snprintf_chk(char *s, size_t n, int flag, size_t slen, const char *format, ...)
{
    (void)flag;
    (void)slen;
    va_list args;
    va_start(args, format);
    const int r = vsnprintf(s, n, format, args);
    va_end(args);
    return r;
}
static int linux_vsnprintf_chk(char *s, size_t n, int flag, size_t slen, const char *format, va_list args)
{
    (void)flag;
    (void)slen;
    return vsnprintf(s, n, format, args);
}
static int linux_sprintf_chk(char *s, int flag, size_t slen, const char *format, ...)
{
    (void)flag;
    va_list args;
    va_start(args, format);
    const int r = vsnprintf(s, slen, format, args);
    va_end(args);
    return r;
}
static int linux_fprintf_chk(FILE *f, int flag, const char *format, ...)
{
    (void)flag;
    va_list args;
    va_start(args, format);
    const int r = vfprintf(f, format, args);
    va_end(args);
    return r;
}
static int linux_printf_chk(int flag, const char *format, ...)
{
    (void)flag;
    va_list args;
    va_start(args, format);
    const int r = vprintf(format, args);
    va_end(args);
    return r;
}
static void *linux_memcpy_chk(void *d, const void *s, size_t n, size_t dn) { (void)dn; return memcpy(d, s, n); }
static void *linux_memmove_chk(void *d, const void *s, size_t n, size_t dn) { (void)dn; return memmove(d, s, n); }
static void *linux_memset_chk(void *d, int c, size_t n, size_t dn) { (void)dn; return memset(d, c, n); }
static char *linux_strcpy_chk(char *d, const char *s, size_t dn) { (void)dn; return strcpy(d, s); }
static char *linux_strncpy_chk(char *d, const char *s, size_t n, size_t dn) { (void)dn; return strncpy(d, s, n); }
static char *linux_strcat_chk(char *d, const char *s, size_t dn) { (void)dn; return strcat(d, s); }
static void linux_chk_fail(void) { abort(); }
static char *linux_getenv(const char *name) { (void)name; return NULL; } /* mods see no environment */

static const struct {
    const char *name;
    void *address;
} mod_imports[] = {
    {"clock_gettime", (void *)linux_clock_gettime},
    {"memset", (void *)memset}, {"memcpy", (void *)memcpy}, {"memmove", (void *)memmove}, {"memcmp", (void *)memcmp},
    {"memchr", (void *)memchr}, {"strlen", (void *)strlen}, {"strnlen", (void *)strnlen}, {"strcmp", (void *)strcmp},
    {"strncmp", (void *)strncmp}, {"strchr", (void *)strchr}, {"strrchr", (void *)strrchr}, {"strstr", (void *)strstr},
    {"strcpy", (void *)strcpy}, {"strncpy", (void *)strncpy}, {"strcat", (void *)strcat}, {"strncat", (void *)strncat},
    {"strtol", (void *)strtol}, {"strtoul", (void *)strtoul}, {"strtoll", (void *)strtoll},
    {"strtoull", (void *)strtoull}, {"strtod", (void *)strtod}, {"strtof", (void *)strtof}, {"atoi", (void *)atoi},
    {"snprintf", (void *)snprintf}, {"vsnprintf", (void *)vsnprintf}, {"sprintf", (void *)sprintf},
    {"vsprintf", (void *)vsprintf},
    {"malloc", (void *)malloc}, {"calloc", (void *)calloc}, {"realloc", (void *)realloc}, {"free", (void *)free},
    {"qsort", (void *)qsort}, {"abs", (void *)abs}, {"labs", (void *)labs},
    {"sin", (void *)sin}, {"cos", (void *)cos}, {"tan", (void *)tan}, {"asin", (void *)asin}, {"acos", (void *)acos},
    {"atan", (void *)atan}, {"atan2", (void *)atan2}, {"sqrt", (void *)sqrt}, {"pow", (void *)pow}, {"exp", (void *)exp},
    {"log", (void *)log}, {"fmod", (void *)fmod}, {"floor", (void *)floor}, {"ceil", (void *)ceil},
    {"round", (void *)round}, {"fabs", (void *)fabs}, {"sinf", (void *)sinf}, {"cosf", (void *)cosf},
    {"tanf", (void *)tanf}, {"atan2f", (void *)atan2f}, {"sqrtf", (void *)sqrtf}, {"powf", (void *)powf},
    {"fmodf", (void *)fmodf}, {"floorf", (void *)floorf}, {"ceilf", (void *)ceilf}, {"roundf", (void *)roundf},
    {"fabsf", (void *)fabsf}, {"expf", (void *)expf}, {"logf", (void *)logf},
    {"__stack_chk_fail", (void *)mod_stack_chk_fail}, {"__stack_chk_guard", (void *)&mod_stack_guard},
    {"lround", (void *)lround}, {"llround", (void *)llround}, {"lroundf", (void *)lroundf}, {"trunc", (void *)trunc},
    {"truncf", (void *)truncf}, {"hypot", (void *)hypot}, {"hypotf", (void *)hypotf}, {"fmin", (void *)fmin},
    {"fmax", (void *)fmax}, {"fminf", (void *)fminf}, {"fmaxf", (void *)fmaxf}, {"asinf", (void *)asinf},
    {"acosf", (void *)acosf}, {"atanf", (void *)atanf}, {"log10", (void *)log10}, {"log2", (void *)log2},
    {"exp2", (void *)exp2}, {"ldexp", (void *)ldexp}, {"frexp", (void *)frexp}, {"modf", (void *)modf},
    {"strdup", (void *)strdup}, {"strndup", (void *)strndup}, {"strtok", (void *)strtok}, {"strtok_r", (void *)strtok_r},
    {"strspn", (void *)strspn}, {"strcspn", (void *)strcspn}, {"strpbrk", (void *)strpbrk},
    {"strcasecmp", (void *)strcasecmp}, {"strncasecmp", (void *)strncasecmp}, {"bsearch", (void *)bsearch},
    {"rand", (void *)rand}, {"srand", (void *)srand}, {"atol", (void *)atol}, {"atof", (void *)atof},
    {"toupper", (void *)toupper}, {"tolower", (void *)tolower}, {"isalpha", (void *)isalpha},
    {"isdigit", (void *)isdigit}, {"isalnum", (void *)isalnum}, {"isspace", (void *)isspace},
    {"isupper", (void *)isupper}, {"islower", (void *)islower}, {"isxdigit", (void *)isxdigit},
    {"isprint", (void *)isprint}, {"ispunct", (void *)ispunct},
    {"sscanf", (void *)sscanf}, {"vsscanf", (void *)vsscanf}, {"__isoc99_sscanf", (void *)sscanf},
    {"__isoc99_vsscanf", (void *)vsscanf}, {"__isoc23_sscanf", (void *)sscanf}, {"__isoc23_strtol", (void *)strtol},
    {"__isoc23_strtoul", (void *)strtoul}, {"__isoc23_strtoll", (void *)strtoll},
    {"__isoc23_strtoull", (void *)strtoull},
    {"fopen", (void *)fopen}, {"fclose", (void *)fclose}, {"fread", (void *)fread}, {"fwrite", (void *)fwrite},
    {"fgets", (void *)fgets}, {"fputs", (void *)fputs}, {"fputc", (void *)fputc}, {"fgetc", (void *)fgetc},
    {"fseek", (void *)fseek}, {"ftell", (void *)ftell}, {"fflush", (void *)fflush}, {"fprintf", (void *)fprintf},
    {"vfprintf", (void *)vfprintf}, {"printf", (void *)printf}, {"vprintf", (void *)vprintf}, {"puts", (void *)puts},
    {"putchar", (void *)putchar}, {"remove", (void *)remove}, {"rename", (void *)rename},
    {"time", (void *)time}, {"localtime", (void *)localtime}, {"localtime_r", (void *)localtime_r},
    {"gmtime", (void *)gmtime}, {"gmtime_r", (void *)gmtime_r}, {"mktime", (void *)mktime},
    {"strftime", (void *)strftime}, {"difftime", (void *)difftime},
    {"getenv", (void *)linux_getenv}, {"__errno_location", (void *)linux_errno_location},
    {"stdin", (void *)&linux_stdin}, {"stdout", (void *)&linux_stdout}, {"stderr", (void *)&linux_stderr},
    {"__snprintf_chk", (void *)linux_snprintf_chk}, {"__vsnprintf_chk", (void *)linux_vsnprintf_chk},
    {"__sprintf_chk", (void *)linux_sprintf_chk}, {"__fprintf_chk", (void *)linux_fprintf_chk},
    {"__printf_chk", (void *)linux_printf_chk}, {"__memcpy_chk", (void *)linux_memcpy_chk},
    {"__memmove_chk", (void *)linux_memmove_chk}, {"__memset_chk", (void *)linux_memset_chk},
    {"__strcpy_chk", (void *)linux_strcpy_chk}, {"__strncpy_chk", (void *)linux_strncpy_chk},
    {"__strcat_chk", (void *)linux_strcat_chk}, {"__chk_fail", (void *)linux_chk_fail},
};

void pokopia_mods_trace(const char *format, ...);

/* --- the loader --------------------------------------------------------------------------------------------------- */

typedef struct ModLib {
    uint8_t *base;
    uint64_t span;
    int64_t physical;
    const Elf64_Sym *symbols;
    const char *strings;
    size_t symbol_count;
    /* Data moved up a page (see shift_data): link-time addresses from moved_from on are shift bytes higher here */
    uint64_t moved_from, shift;
} ModLib;

/* A link-time address in the library as loaded (after shift_data). */
static uint64_t moved(const ModLib *m, uint64_t address)
{
    return m->shift && address >= m->moved_from ? address + m->shift : address;
}

typedef struct {
    int fd;
    Elf64_Ehdr header;
    Elf64_Phdr phdrs[16];
    ModLib *lib;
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
        const ssize_t got = pread(l->fd, out, bytes, (off_t)offset);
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
    if (!read_at(l, &l->header, sizeof l->header, 0) || memcmp(l->header.e_ident, ELFMAG, SELFMAG) ||
        l->header.e_ident[EI_CLASS] != ELFCLASS64 || l->header.e_machine != EM_X86_64 || l->header.e_type != ET_DYN)
        return fail(l, "not an x86-64 shared library");
    if (l->header.e_phentsize != sizeof(Elf64_Phdr) || l->header.e_phnum > 16 ||
        !read_at(l, l->phdrs, sizeof(Elf64_Phdr) * l->header.e_phnum, l->header.e_phoff))
        return fail(l, "bad program headers");
    uint64_t span = 0;
    for (unsigned i = 0; i < l->header.e_phnum; ++i) {
        const Elf64_Phdr *p = &l->phdrs[i];
        if (p->p_type == PT_TLS)
            return fail(l, "the library uses thread-local storage, which mods cannot here");
        if (p->p_type == PT_LOAD) {
            if (p->p_filesz > p->p_memsz)
                return fail(l, "bad PT_LOAD %u", i);
            if (p->p_vaddr + p->p_memsz > span)
                span = p->p_vaddr + p->p_memsz;
        }
    }
    if (!span || span > MAX_PAGES * PAGE)
        return fail(l, "no loadable segments, or too large");
    /* A library laid out for 4 KB pages may put writable data in the 16 KB page where its code ends (a small one always
     * does). Then the data, and everything after it, moves up to the next 16 KB page (shift_data fixes the references). */
    uint64_t code_end = 0, data_start = UINT64_MAX, writable_start = UINT64_MAX, relro_start = 0, relro_end = 0;
    for (unsigned i = 0; i < l->header.e_phnum; ++i)
        if (l->phdrs[i].p_type == PT_GNU_RELRO) {
            relro_start = l->phdrs[i].p_vaddr;
            relro_end = relro_start + l->phdrs[i].p_memsz;
        }
    for (unsigned i = 0; i < l->header.e_phnum; ++i) {
        const Elf64_Phdr *p = &l->phdrs[i];
        if (p->p_type != PT_LOAD || !p->p_memsz)
            continue;
        if (p->p_flags & PF_X) {
            if (p->p_vaddr + p->p_memsz > code_end)
                code_end = p->p_vaddr + p->p_memsz;
        } else if (p->p_flags & PF_W) {
            if (p->p_vaddr < data_start)
                data_start = p->p_vaddr;
            uint64_t start = p->p_vaddr;
            const uint64_t end = p->p_vaddr + p->p_memsz;
            if (start >= relro_start && start < relro_end)
                start = relro_end < end ? relro_end : UINT64_MAX; /* read-only once relocated */
            if (start < writable_start)
                writable_start = start;
        }
    }
    if (code_end && writable_start != UINT64_MAX && (code_end - 1) / PAGE >= writable_start / PAGE) {
        if (data_start < code_end)
            return fail(l, "the library's code and data are interleaved");
        l->lib->moved_from = data_start;
        l->lib->shift = round_up(code_end, PAGE) - (data_start & ~(PAGE - 1));
        for (unsigned i = 0; i < l->header.e_phnum; ++i) {
            Elf64_Phdr *p = &l->phdrs[i];
            if ((p->p_type == PT_LOAD || p->p_type == PT_DYNAMIC || p->p_type == PT_GNU_RELRO) && p->p_vaddr >= data_start)
                p->p_vaddr += l->lib->shift;
        }
        span += l->lib->shift;
    }
    l->lib->span = round_up(span, DIRECT_ALIGN);
    return true;
}

/* --- shift_data: x86-64 instruction lengths, to find the code's RIP-relative operands ------------------------------
 * The code reaches its data only RIP-relative (position-independent code), so after the data moved up by `shift`, every
 * RIP-relative operand whose target is in the moved part gets `shift` added. Only sections marked executable are read,
 * instruction by instruction (compilers put no data there on x86-64). */

/* The length of the instruction at p (at most `room` bytes), and in *rip the offset of its RIP-relative displacement or
 * -1. 0 when it cannot be decoded. */
static size_t x86_length(const uint8_t *p, size_t room, int *rip)
{
    size_t i = 0;
    bool opsize = false, rex_w = false;
    *rip = -1;
    for (;; ++i) { /* legacy prefixes */
        if (i >= room)
            return 0;
        const uint8_t b = p[i];
        if (b == 0x66)
            opsize = true;
        else if (!(b == 0xf0 || b == 0xf2 || b == 0xf3 || b == 0x2e || b == 0x36 || b == 0x3e || b == 0x26 ||
                   b == 0x64 || b == 0x65 || b == 0x67))
            break;
    }
    if ((p[i] & 0xf0) == 0x40) { /* REX */
        rex_w = (p[i] & 8) != 0;
        if (++i >= room)
            return 0;
    }
    int map = 0;          /* 0: one-byte opcodes, 1: 0F, 2: 0F 38, 3: 0F 3A */
    bool vex = false;
    uint8_t op = p[i];
    if (op == 0xc4 || op == 0xc5 || op == 0x62) { /* VEX (3 or 2 bytes) or EVEX (4): always these in 64-bit code */
        vex = true;
        if (op == 0xc5) {
            map = 1;
            i += 2;
        } else if (op == 0xc4) {
            if (i + 1 >= room)
                return 0;
            map = p[i + 1] & 0x1f;
            i += 3;
        } else {
            if (i + 1 >= room)
                return 0;
            map = p[i + 1] & 0x07;
            i += 4;
        }
        if (i >= room || map < 1 || map > 3)
            return 0;
        op = p[i++];
    } else if (op == 0x0f) {
        if (++i >= room)
            return 0;
        op = p[i];
        map = 1;
        if (op == 0x38 || op == 0x3a) {
            map = op == 0x38 ? 2 : 3;
            if (++i >= room)
                return 0;
            op = p[i];
        }
        ++i;
    } else {
        ++i;
    }
    const size_t imm_z = opsize ? 2 : 4;
    bool modrm = false;
    size_t imm = 0;
    if (vex) {
        modrm = true;
        if (map == 3 || (map == 1 && ((op >= 0x70 && op <= 0x73) || op == 0xc2 || op == 0xc4 || op == 0xc5 || op == 0xc6)))
            imm = 1;
    } else if (map == 0) {
        const uint8_t lo = op & 7;
        if (op < 0x40 && lo < 4)
            modrm = true; /* ALU r/m forms */
        else if (op < 0x40 && lo == 4)
            imm = 1;
        else if (op < 0x40 && lo == 5)
            imm = imm_z;
        else if (op == 0x63 || (op >= 0x84 && op <= 0x8f) || op == 0xd0 || op == 0xd1 || op == 0xd2 || op == 0xd3 ||
                 (op >= 0xd8 && op <= 0xdf) || op == 0xfe || op == 0xff)
            modrm = true;
        else if (op == 0x69 || op == 0x81 || op == 0xc7) {
            modrm = true;
            imm = imm_z;
        } else if (op == 0x6b || op == 0x80 || op == 0x83 || op == 0xc0 || op == 0xc1 || op == 0xc6) {
            modrm = true;
            imm = 1;
        } else if (op == 0xf6 || op == 0xf7) {
            modrm = true;
            if (i >= room)
                return 0;
            if (((p[i] >> 3) & 7) < 2) /* TEST r/m, imm */
                imm = op == 0xf6 ? 1 : imm_z;
        } else if (op == 0x68 || op == 0xa9 || op == 0xe8 || op == 0xe9)
            imm = op == 0xe8 || op == 0xe9 ? 4 : imm_z;
        else if (op == 0x6a || op == 0xa8 || (op >= 0x70 && op <= 0x7f) || (op >= 0xb0 && op <= 0xb7) || op == 0xcd ||
                 (op >= 0xe0 && op <= 0xe7) || op == 0xeb)
            imm = 1;
        else if (op >= 0xb8 && op <= 0xbf)
            imm = rex_w ? 8 : imm_z;
        else if (op >= 0xa0 && op <= 0xa3)
            imm = 8; /* moffs */
        else if (op == 0xc2 || op == 0xca)
            imm = 2;
        else if (op == 0xc8)
            imm = 3;
        else if (op == 0x8f)
            modrm = true;
    } else if (map == 1) {
        if ((op >= 0x80 && op <= 0x8f))
            imm = 4; /* Jcc rel32 */
        else if (!(op == 0x05 || op == 0x06 || op == 0x07 || op == 0x08 || op == 0x09 || op == 0x0b || op == 0x0e ||
                   (op >= 0x30 && op <= 0x37) || op == 0x77 || op == 0xa0 || op == 0xa1 || op == 0xa2 || op == 0xa8 ||
                   op == 0xa9 || op == 0xaa || (op >= 0xc8 && op <= 0xcf))) {
            modrm = true;
            if ((op >= 0x70 && op <= 0x73) || op == 0xa4 || op == 0xac || op == 0xba || op == 0xc2 || op == 0xc4 ||
                op == 0xc5 || op == 0xc6 || op == 0x0f)
                imm = 1;
        }
    } else {
        modrm = true;
        imm = map == 3 ? 1 : 0;
    }
    if (modrm) {
        if (i >= room)
            return 0;
        const uint8_t m = p[i++], mod = m >> 6, rm = m & 7;
        if (mod != 3) {
            if (rm == 4) {
                if (i >= room)
                    return 0;
                const uint8_t sib = p[i++];
                if (mod == 0 && (sib & 7) == 5)
                    i += 4;
            } else if (mod == 0 && rm == 5) {
                *rip = (int)i; /* [rip + disp32] */
                i += 4;
            }
            if (mod == 1)
                i += 1;
            else if (mod == 2)
                i += 4;
        }
    }
    i += imm;
    return i <= room && i <= 15 ? i : 0;
}

/* After the data moved: RIP-relative operands in the code that reach it, read from the executable sections. */
static bool shift_data(Loader *l)
{
    ModLib *m = l->lib;
    if (!m->shift)
        return true;
    if (l->header.e_shentsize != sizeof(Elf64_Shdr) || !l->header.e_shnum || l->header.e_shnum > 256)
        return fail(l, "the library's code and data share a page and it has no section headers to move them apart");
    static Elf64_Shdr sections[256];
    if (!read_at(l, sections, sizeof(Elf64_Shdr) * l->header.e_shnum, l->header.e_shoff))
        return fail(l, "cannot read section headers");
    unsigned fixed = 0;
    for (unsigned s = 0; s < l->header.e_shnum; ++s) {
        const Elf64_Shdr *sh = &sections[s];
        if (sh->sh_type != SHT_PROGBITS || !(sh->sh_flags & SHF_EXECINSTR) || !sh->sh_size)
            continue;
        if (sh->sh_addr + sh->sh_size > m->moved_from)
            return fail(l, "executable section past the moved data");
        uint8_t *code = m->base + sh->sh_addr;
        for (uint64_t at = 0; at < sh->sh_size;) {
            int rip;
            const size_t n = x86_length(code + at, (size_t)(sh->sh_size - at), &rip);
            if (!n)
                return fail(l, "cannot read the instruction at %#" PRIx64 " to move the data", sh->sh_addr + at);
            if (rip >= 0) {
                int32_t disp;
                memcpy(&disp, code + at + rip, 4);
                const uint64_t target = sh->sh_addr + at + n + (int64_t)disp;
                if (target >= m->moved_from) {
                    const int64_t moved_disp = (int64_t)disp + (int64_t)m->shift;
                    if (moved_disp > INT32_MAX)
                        return fail(l, "moved data out of reach");
                    disp = (int32_t)moved_disp;
                    memcpy(code + at + rip, &disp, 4);
                    ++fixed;
                }
            }
            at += n;
        }
    }
    pokopia_mods_trace("lib: data moved up %#" PRIx64 " bytes for 16 KB pages (%u references)", m->shift, fixed);
    return true;
}

static bool map_image(Loader *l)
{
    ModLib *m = l->lib;
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), m->span, DIRECT_ALIGN, DIRECT_TYPE_CPU,
                                      &m->physical)) {
        m->physical = -1;
        return fail(l, "not enough direct memory (%" PRIu64 " KB)", m->span >> 10);
    }
    static uintptr_t next_hint = MOD_LOAD_HINT;
    void *address = (void *)next_hint;
    if (sceKernelMapDirectMemory(&address, m->span, PROT_CPU_READ | PROT_CPU_WRITE, 0, m->physical, DIRECT_ALIGN)) {
        sceKernelReleaseDirectMemory(m->physical, m->span);
        m->physical = -1;
        return fail(l, "cannot map direct memory");
    }
    m->base = address;
    next_hint = (uintptr_t)address + m->span + DIRECT_ALIGN;
    if ((uintptr_t)address < GUEST_LIMIT)
        return fail(l, "placed at %p, inside the guest address range", address);
    memset(m->base, 0, m->span);
    for (unsigned i = 0; i < l->header.e_phnum; ++i) {
        const Elf64_Phdr *p = &l->phdrs[i];
        if (p->p_type == PT_LOAD && p->p_filesz && !read_at(l, m->base + p->p_vaddr, p->p_filesz, p->p_offset))
            return fail(l, "cannot read PT_LOAD %u", i);
    }
    return true;
}

typedef struct {
    const Elf64_Rela *rela, *plt;
    size_t rela_size, plt_size;
    void (*init)(void);
    void (**init_array)(void);
    size_t init_array_size;
} Dynamic;

/* The number of dynamic symbols from DT_HASH, or from DT_GNU_HASH's chains (the highest symbol in any bucket, then its
 * chain to the end). */
static size_t gnu_hash_symbols(const uint32_t *gnu)
{
    const uint32_t buckets = gnu[0], first = gnu[1], bloom = gnu[2];
    const uint32_t *bucket = gnu + 4 + bloom * 2; /* 64-bit bloom words */
    const uint32_t *chain = bucket + buckets;
    uint32_t last = 0;
    for (uint32_t i = 0; i < buckets; ++i)
        if (bucket[i] > last)
            last = bucket[i];
    if (last < first)
        return first;
    while (!(chain[last - first] & 1))
        ++last;
    return last + 1;
}

static bool read_dynamic(Loader *l, Dynamic *d)
{
    ModLib *m = l->lib;
    const Elf64_Dyn *dynamic = NULL;
    for (unsigned i = 0; i < l->header.e_phnum; ++i)
        if (l->phdrs[i].p_type == PT_DYNAMIC)
            dynamic = (const Elf64_Dyn *)(m->base + l->phdrs[i].p_vaddr);
    if (!dynamic)
        return fail(l, "no PT_DYNAMIC");
    const uint32_t *hash = NULL, *gnu_hash = NULL;
    for (const Elf64_Dyn *e = dynamic; e->d_tag != DT_NULL; ++e) {
        uint8_t *p = m->base + moved(m, e->d_un.d_ptr);
        switch (e->d_tag) {
        case DT_SYMTAB: m->symbols = (const Elf64_Sym *)p; break;
        case DT_STRTAB: m->strings = (const char *)p; break;
        case DT_HASH: hash = (const uint32_t *)p; break;
        case DT_GNU_HASH: gnu_hash = (const uint32_t *)p; break;
        case DT_RELA: d->rela = (const Elf64_Rela *)p; break;
        case DT_RELASZ: d->rela_size = e->d_un.d_val; break;
        case DT_JMPREL: d->plt = (const Elf64_Rela *)p; break;
        case DT_PLTRELSZ: d->plt_size = e->d_un.d_val; break;
        case DT_INIT: d->init = (void (*)(void))p; break;
        case DT_INIT_ARRAY: d->init_array = (void (**)(void))p; break;
        case DT_INIT_ARRAYSZ: d->init_array_size = e->d_un.d_val / sizeof(void *); break;
        case DT_TEXTREL: return fail(l, "the library has text relocations");
        default: break; /* DT_NEEDED (libc.so.6) and the rest: the imports are bound below */
        }
    }
    if (!m->symbols || !m->strings)
        return fail(l, "no dynamic symbols");
    m->symbol_count = hash ? hash[1] : gnu_hash ? gnu_hash_symbols(gnu_hash) : 0;
    return true;
}

static bool symbol_address(Loader *l, uint32_t index, uint64_t *address)
{
    ModLib *m = l->lib;
    if (index >= m->symbol_count)
        return fail(l, "bad symbol index %u", index);
    const Elf64_Sym *s = &m->symbols[index];
    if (s->st_shndx != SHN_UNDEF) {
        *address = (uint64_t)(uintptr_t)m->base + moved(m, s->st_value);
        return true;
    }
    const char *name = m->strings + s->st_name;
    for (size_t i = 0; i < sizeof mod_imports / sizeof mod_imports[0]; ++i)
        if (!strcmp(mod_imports[i].name, name)) {
            *address = (uint64_t)(uintptr_t)mod_imports[i].address;
            return true;
        }
    if (ELF64_ST_BIND(s->st_info) == STB_WEAK) { /* an optional import (__cxa_finalize, ...): absent */
        *address = 0;
        return true;
    }
    return fail(l, "the library needs %s, which the PS5 port does not offer mods", name);
}

static bool relocate(Loader *l, const Elf64_Rela *table, size_t size)
{
    ModLib *m = l->lib;
    const uint64_t base = (uint64_t)(uintptr_t)m->base;
    for (size_t i = 0; i < size / sizeof(Elf64_Rela); ++i) {
        const Elf64_Rela *r = &table[i];
        const uint64_t offset = moved(m, r->r_offset);
        if (offset > m->span - 8)
            return fail(l, "relocation %zu outside the library", i);
        uint64_t *where = (uint64_t *)(m->base + offset), symbol = 0;
        switch (ELF64_R_TYPE(r->r_info)) {
        case RELOC_NONE:
            break;
        case RELOC_RELATIVE:
            *where = base + moved(m, (uint64_t)r->r_addend);
            break;
        case RELOC_64:
            if (!symbol_address(l, ELF64_R_SYM(r->r_info), &symbol))
                return false;
            *where = symbol + (uint64_t)r->r_addend;
            break;
        case RELOC_GLOB_DAT:
        case RELOC_JUMP_SLOT:
            if (!symbol_address(l, ELF64_R_SYM(r->r_info), &symbol))
                return false;
            *where = symbol;
            break;
        default:
            return fail(l, "unsupported relocation type %u", (unsigned)ELF64_R_TYPE(r->r_info));
        }
    }
    return true;
}

/* Each 16 KB page: executable when any code is in it, writable when any data that stays writable is (PT_GNU_RELRO's
 * becomes read-only); both at once is refused. */
static bool protect_pages(Loader *l)
{
    ModLib *m = l->lib;
    const size_t pages = (size_t)(m->span / PAGE);
    static uint8_t flags[MAX_PAGES];
    memset(flags, 0, pages);
    uint64_t relro_start = 0, relro_end = 0;
    for (unsigned i = 0; i < l->header.e_phnum; ++i)
        if (l->phdrs[i].p_type == PT_GNU_RELRO) {
            relro_start = l->phdrs[i].p_vaddr;
            relro_end = relro_start + l->phdrs[i].p_memsz;
        }
    for (unsigned i = 0; i < l->header.e_phnum; ++i) {
        const Elf64_Phdr *p = &l->phdrs[i];
        if (p->p_type != PT_LOAD || !p->p_memsz)
            continue;
        uint64_t start = p->p_vaddr, end = p->p_vaddr + p->p_memsz;
        if (p->p_flags & PF_X) {
            for (uint64_t page = start / PAGE; page <= (end - 1) / PAGE; ++page)
                flags[page] |= PROT_CPU_EXEC;
        } else if (p->p_flags & PF_W) {
            /* the part outside RELRO stays writable */
            if (start >= relro_start && end <= relro_end)
                continue;
            if (start < relro_end && end > relro_end)
                start = relro_end;
            for (uint64_t page = start / PAGE; page <= (end - 1) / PAGE; ++page)
                flags[page] |= PROT_CPU_WRITE;
        }
    }
    for (size_t page = 0; page < pages;) {
        const uint8_t f = flags[page];
        if ((f & PROT_CPU_EXEC) && (f & PROT_CPU_WRITE))
            return fail(l, "code and writable data share a 16 KB page (at %#" PRIx64 "), which the PS5 does not allow",
                        (uint64_t)page * PAGE);
        size_t run = page + 1;
        while (run < pages && flags[run] == f)
            ++run;
        if (sceKernelMprotect(m->base + page * PAGE, (run - page) * PAGE, PROT_CPU_READ | f))
            return fail(l, "cannot protect the library's pages");
        page = run;
    }
    return true;
}

static void unload(ModLib *m)
{
    if (m->base)
        sceKernelMunmap(m->base, m->span);
    if (m->physical >= 0)
        sceKernelReleaseDirectMemory(m->physical, m->span);
    free(m);
}

void *pokopia_mod_lib_open(const char *path, char *err, size_t errn)
{
    char scratch[8];
    Loader l = {.error = err ? err : scratch, .error_size = err ? errn : sizeof scratch};
    l.lib = calloc(1, sizeof *l.lib);
    if (!l.lib)
        return NULL;
    l.lib->physical = -1;
    linux_stdin = stdin;
    linux_stdout = stdout;
    linux_stderr = stderr;
    l.fd = open(path, O_RDONLY);
    if (l.fd < 0) {
        fail(&l, "cannot open %s", path);
        free(l.lib);
        return NULL;
    }
    Dynamic d = {0};
    pokopia_mods_trace("lib %s: open", path);
    bool ok = read_headers(&l) && map_image(&l);
    pokopia_mods_trace("lib: mapped at %p, %" PRIu64 " KB: %s", (void *)l.lib->base, l.lib->span >> 10, ok ? "ok" : l.error);
    ok = ok && shift_data(&l) && read_dynamic(&l, &d) && relocate(&l, d.rela, d.rela_size) &&
         relocate(&l, d.plt, d.plt_size);
    pokopia_mods_trace("lib: relocated (%zu symbols): %s", l.lib->symbol_count, ok ? "ok" : l.error);
    ok = ok && protect_pages(&l);
    pokopia_mods_trace("lib: protected: %s", ok ? "ok" : l.error);
    close(l.fd);
    if (!ok) {
        unload(l.lib);
        return NULL;
    }
    if (d.init)
        d.init();
    for (size_t i = 0; i < d.init_array_size; ++i)
        if (d.init_array[i] && d.init_array[i] != (void (*)(void))(uintptr_t)-1)
            d.init_array[i]();
    pokopia_mods_trace("lib: initialised (%zu init functions)", d.init_array_size);
    return l.lib;
}

void *pokopia_mod_lib_sym(void *lib, const char *name)
{
    const ModLib *m = lib;
    for (size_t i = 1; i < m->symbol_count; ++i) {
        const Elf64_Sym *s = &m->symbols[i];
        if (s->st_shndx != SHN_UNDEF && ELF64_ST_BIND(s->st_info) != STB_LOCAL && !strcmp(m->strings + s->st_name, name))
            return m->base + moved(m, s->st_value);
    }
    return NULL;
}
#endif
