/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: Windows mods (bin/windows-x64/mod.dll) on the PS5. Some Modtopia mods ship only a Windows build; their code
 * is x86-64 like the PS5's, so it runs here once:
 *  - the DLL is mapped into 16 KB pages (its 4 KB sections laid out as the PS5 allows: code and writable data never
 *    share a page; when they would, the data moves up a page and the code's RIP-relative references follow, as for
 *    Linux libraries in mod_elf.c), its base relocations applied and its imports resolved from the Windows calls
 *    below (the few that mods' C runtimes use: memory, locks, thread storage, text output);
 *  - it is called the Microsoft way (ms_abi) through the host table of mod_pe_host.inc (generated from modtopia.h), and
 *    the functions it hands the host (hooks, event handlers, answers) are called back the same way;
 *  - each thread that runs its code gets a small Windows thread block (TEB) at the gs segment, which the runtimes read
 *    (gs:0x30 itself, gs:0x10 the stack limit, gs:0x58 the thread storage of __declspec(thread) / native TLS).
 * C++ exceptions thrown through Windows unwinding are not supported: a mod that throws ends the game with a log line. */
#include "../ps5/game-api/pokopia_game_api.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "modtopia/modtopia.h"
#include "modtopia/modtopia_host.h"

#if defined(__PROSPERO__)
#define PE_MS __attribute__((ms_abi))

int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length, size_t alignment,
                                      int memory_type, int64_t *physical_address);
int32_t sceKernelMapDirectMemory(void **address, size_t length, int protection, int flags, int64_t direct_start,
                                 size_t alignment);
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
int32_t sceKernelMunmap(void *address, size_t length);
int32_t sceKernelMprotect(const void *address, size_t length, int protection);
int64_t sceKernelGetDirectMemorySize(void);
int sysarch(int number, void *args);
size_t pokopia_x86_length(const uint8_t *p, size_t room, int *rip); /* mod_elf.c */
void pokopia_mods_trace(const char *format, ...);

enum { PROT_CPU_READ = 0x01, PROT_CPU_WRITE = 0x02, PROT_CPU_EXEC = 0x04, DIRECT_TYPE_CPU = 12 };
enum { AMD64_SET_GSBASE = 131 };
#define PAGE ((uint64_t)0x4000)
#define DIRECT_ALIGN ((uint64_t)0x10000)
#define GUEST_LIMIT ((uintptr_t)1 << 39)
#define PE_LOAD_HINT ((uintptr_t)0xb000000000) /* above the Linux mods' libraries (0xa000000000) */

enum { SCN_EXEC = 0x20000000, SCN_READ = 0x40000000, SCN_WRITE = 0x80000000 };

typedef struct PeLib {
    uint32_t magic; /* PE_MAGIC: mod_elf.c's lib_sym asks pokopia_pe_is first */
    uint8_t *base;
    uint64_t span, image_base, size_of_image;
    int64_t physical;
    uint64_t moved_from, shift; /* sections from moved_from (RVA) are shift bytes higher, see map_image */
    uint32_t export_rva, export_size;
    /* native thread storage (the TLS directory): the template, this DLL's slot in the TEB's array, its callbacks */
    uint64_t tls_start, tls_end, tls_zero, tls_callbacks;
    uint32_t tls_slot;
    uint64_t entry;
    bool started; /* DllMain ran: new threads are announced to it (DLL_THREAD_ATTACH) */
    uint8_t page_prot[4096];
} PeLib;
#define PE_MAGIC 0x31455050u

static PeLib *pe_libs[32];
static unsigned pe_count;

static uint64_t moved(const PeLib *m, uint64_t rva)
{
    return m->shift && rva >= m->moved_from ? rva + m->shift : rva;
}

static void *at(const PeLib *m, uint64_t rva)
{
    return m->base + moved(m, rva);
}

/* --- the Windows thread block ---------------------------------------------------------------------------------- */
enum { TEB_SIZE = 0x2000, TLS_SLOTS = 32 };
static _Thread_local uint8_t *thread_teb;
static _Thread_local uint32_t last_error;
static uint8_t fake_peb[0x400];
static bool gs_failed;

typedef PE_MS void (*TlsCallback)(void *base, uint32_t reason, void *reserved);

/* This thread's TEB, made and put at gs on first use; the DLLs' native thread storage made with it. */
static void pe_enter(void)
{
    if (thread_teb || gs_failed)
        return;
    uint8_t *teb = calloc(1, TEB_SIZE);
    void **slots = calloc(TLS_SLOTS, sizeof *slots);
    if (!teb || !slots)
        abort();
    const uint64_t self = (uint64_t)(uintptr_t)teb, minus_one = UINT64_MAX, stack_base = UINT64_MAX >> 1,
                   peb = (uint64_t)(uintptr_t)fake_peb, storage = (uint64_t)(uintptr_t)slots;
    const uint64_t pid = (uint64_t)getpid(), tid = (uint64_t)(uintptr_t)pthread_self() & 0xffffffff;
    memcpy(teb + 0x00, &minus_one, 8);  /* ExceptionList */
    memcpy(teb + 0x08, &stack_base, 8); /* StackBase: high; StackLimit 0, so __chkstk never probes */
    memcpy(teb + 0x30, &self, 8);       /* Self */
    memcpy(teb + 0x40, &pid, 8);
    memcpy(teb + 0x48, &tid, 8);
    memcpy(teb + 0x58, &storage, 8); /* ThreadLocalStoragePointer */
    memcpy(teb + 0x60, &peb, 8);
    for (unsigned i = 0; i < pe_count; ++i) {
        const PeLib *m = pe_libs[i];
        if (!m->tls_end)
            continue;
        const uint64_t raw = m->tls_end - m->tls_start;
        uint8_t *block = calloc(1, raw + m->tls_zero + 16);
        if (!block)
            abort();
        memcpy(block, (void *)(uintptr_t)m->tls_start, raw);
        slots[m->tls_slot] = block;
    }
    uint64_t gs_base = self;
    if (sysarch(AMD64_SET_GSBASE, &gs_base) != 0) {
        gs_failed = true;
        pokopia_mods_trace("Windows mods: the gs segment cannot be set (%d): Windows mods that read it will stop", errno);
        free(teb);
        free(slots);
        return;
    }
    thread_teb = teb;
    /* a new thread: the DLLs' thread-storage callbacks are told (DLL_THREAD_ATTACH) */
    for (unsigned i = 0; i < pe_count; ++i) {
        const PeLib *m = pe_libs[i];
        if (!m->tls_callbacks || !m->started)
            continue;
        for (const uint64_t *cb = (const uint64_t *)(uintptr_t)m->tls_callbacks; *cb; ++cb)
            ((TlsCallback)(uintptr_t)*cb)(m->base, 2, NULL);
    }
}

/* --- the Windows calls a mod may import ------------------------------------------------------------------------ */
typedef struct {
    const char *name;
    void *fn;
} Import;

static PE_MS uint32_t w_GetLastError(void) { return last_error; }
static PE_MS void w_SetLastError(uint32_t e) { last_error = e; }
int sceKernelUsleep(unsigned int microseconds); /* libc's sleep ends a PS5 title */
static PE_MS void w_Sleep(uint32_t ms) { sceKernelUsleep(ms * 1000u); }

/* CRITICAL_SECTION (40 bytes, the caller's): its first 8 bytes hold a recursive mutex of ours */
static pthread_mutex_t cs_make_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *cs_mutex(void *cs)
{
    pthread_mutex_t *m;
    memcpy(&m, cs, sizeof m);
    if (m)
        return m;
    pthread_mutex_lock(&cs_make_lock);
    memcpy(&m, cs, sizeof m);
    if (!m) {
        m = malloc(sizeof *m);
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(m, &a);
        pthread_mutexattr_destroy(&a);
        memcpy(cs, &m, sizeof m);
    }
    pthread_mutex_unlock(&cs_make_lock);
    return m;
}
static PE_MS void w_InitializeCriticalSection(void *cs) { memset(cs, 0, 40); cs_mutex(cs); }
static PE_MS int w_InitializeCriticalSectionEx(void *cs, uint32_t spin, uint32_t flags)
{
    (void)spin, (void)flags;
    w_InitializeCriticalSection(cs);
    return 1;
}
static PE_MS int w_InitializeCriticalSectionAndSpinCount(void *cs, uint32_t spin) { (void)spin; w_InitializeCriticalSection(cs); return 1; }
static PE_MS void w_EnterCriticalSection(void *cs) { pthread_mutex_lock(cs_mutex(cs)); }
static PE_MS void w_LeaveCriticalSection(void *cs) { pthread_mutex_unlock(cs_mutex(cs)); }
static PE_MS void w_DeleteCriticalSection(void *cs) { (void)cs; }

/* TlsAlloc / FlsAlloc: pthread keys */
static PE_MS uint32_t w_TlsAlloc(void)
{
    pthread_key_t k;
    return pthread_key_create(&k, NULL) ? 0xffffffffu : (uint32_t)k;
}
static PE_MS uint32_t w_FlsAlloc(void *callback) { (void)callback; return w_TlsAlloc(); }
static PE_MS void *w_TlsGetValue(uint32_t k) { last_error = 0; return pthread_getspecific((pthread_key_t)k); }
static PE_MS int w_TlsSetValue(uint32_t k, void *v) { return pthread_setspecific((pthread_key_t)k, v) == 0; }
static PE_MS int w_TlsFree(uint32_t k) { return pthread_key_delete((pthread_key_t)k) == 0; }

/* VirtualProtect / VirtualQuery: on a DLL's own pages (MinGW's pseudo-relocations patch its data) */
enum { PAGE_NOACCESS = 1, PAGE_READONLY = 2, PAGE_READWRITE = 4, PAGE_EXECUTE = 0x10, PAGE_EXECUTE_READ = 0x20,
       PAGE_EXECUTE_READWRITE = 0x40 };
static PeLib *lib_at(uint64_t address)
{
    for (unsigned i = 0; i < pe_count; ++i)
        if (address >= (uint64_t)(uintptr_t)pe_libs[i]->base &&
            address < (uint64_t)(uintptr_t)pe_libs[i]->base + pe_libs[i]->span)
            return pe_libs[i];
    return NULL;
}
static uint32_t win_prot(int prot)
{
    return (prot & PROT_CPU_EXEC) ? ((prot & PROT_CPU_WRITE) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ)
                                  : ((prot & PROT_CPU_WRITE) ? PAGE_READWRITE : PAGE_READONLY);
}
static PE_MS int w_VirtualProtect(void *address, size_t size, uint32_t prot, uint32_t *old)
{
    PeLib *m = lib_at((uint64_t)(uintptr_t)address);
    if (!m || !size)
        return 0;
    const uint64_t first = ((uint64_t)(uintptr_t)address - (uint64_t)(uintptr_t)m->base) / PAGE;
    const uint64_t last = ((uint64_t)(uintptr_t)address + size - 1 - (uint64_t)(uintptr_t)m->base) / PAGE;
    if (old)
        *old = win_prot(m->page_prot[first]);
    /* writable wins over executable: the PS5 has no page that is both (the patch is done before the code runs) */
    const int want = prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE ? PROT_CPU_READ | PROT_CPU_WRITE
                     : prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE    ? PROT_CPU_READ | PROT_CPU_EXEC
                                                                            : PROT_CPU_READ;
    if (sceKernelMprotect(m->base + first * PAGE, (last - first + 1) * PAGE, want))
        return 0;
    for (uint64_t p = first; p <= last; ++p)
        m->page_prot[p] = (uint8_t)want;
    return 1;
}
static PE_MS size_t w_VirtualQuery(const void *address, void *info, size_t size)
{
    PeLib *m = lib_at((uint64_t)(uintptr_t)address);
    if (!m || size < 48)
        return 0;
    const uint64_t page = ((uint64_t)(uintptr_t)address - (uint64_t)(uintptr_t)m->base) / PAGE;
    uint8_t out[48] = {0};
    const uint64_t base = (uint64_t)(uintptr_t)m->base + page * PAGE, alloc = (uint64_t)(uintptr_t)m->base,
                   region = PAGE;
    const uint32_t prot = win_prot(m->page_prot[page]), state = 0x1000 /* MEM_COMMIT */, type = 0x1000000 /* MEM_IMAGE */;
    memcpy(out + 0, &base, 8);
    memcpy(out + 8, &alloc, 8);
    memcpy(out + 16, &prot, 4);
    memcpy(out + 24, &region, 8);
    memcpy(out + 32, &state, 4);
    memcpy(out + 36, &prot, 4);
    memcpy(out + 40, &type, 4);
    memcpy(info, out, 48);
    return 48;
}

/* the heap */
static PE_MS void *w_GetProcessHeap(void) { return (void *)1; }
static PE_MS void *w_HeapAlloc(void *heap, uint32_t flags, size_t n)
{
    (void)heap;
    return (flags & 8) ? calloc(1, n ? n : 1) : malloc(n ? n : 1);
}
size_t malloc_usable_size(void *p);
static PE_MS void *w_HeapReAlloc(void *heap, uint32_t flags, void *p, size_t n)
{
    (void)heap;
    const size_t had = p ? malloc_usable_size(p) : 0;
    void *q = realloc(p, n ? n : 1);
    if (q && (flags & 8) && n > had)
        memset((uint8_t *)q + had, 0, n - had);
    return q;
}
static PE_MS int w_HeapFree(void *heap, uint32_t flags, void *p) { (void)heap, (void)flags; free(p); return 1; }
static PE_MS size_t w_HeapSize(void *heap, uint32_t flags, const void *p) { (void)heap, (void)flags; return malloc_usable_size((void *)p); }

/* time and identity */
static PE_MS int w_QueryPerformanceCounter(int64_t *out)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    *out = (int64_t)t.tv_sec * 10000000 + t.tv_nsec / 100;
    return 1;
}
static PE_MS int w_QueryPerformanceFrequency(int64_t *out) { *out = 10000000; return 1; }
static PE_MS void w_GetSystemTimeAsFileTime(uint64_t *out)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    *out = ((uint64_t)t.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)t.tv_nsec / 100;
}
static PE_MS uint32_t w_GetCurrentProcessId(void) { return (uint32_t)getpid(); }
static PE_MS uint32_t w_GetCurrentThreadId(void) { return (uint32_t)((uintptr_t)pthread_self() & 0xffffffff); }
static PE_MS void *w_GetCurrentProcess(void) { return (void *)(intptr_t)-1; }
static PE_MS uint32_t w_GetTickCount(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

/* the process and its modules: a mod's runtime asks, and does without */
static PE_MS void *w_SetUnhandledExceptionFilter(void *f) { (void)f; return NULL; }
static PE_MS int32_t w_UnhandledExceptionFilter(void *e) { (void)e; return 0; }
static PE_MS void w_GetStartupInfoW(void *info) { memset(info, 0, 104); }
static PE_MS void *w_GetModuleHandleW(const uint16_t *name) { return name ? NULL : (pe_count ? pe_libs[0]->base : NULL); }
static PE_MS int w_GetModuleHandleExW(uint32_t flags, const uint16_t *name, void **out)
{
    (void)flags, (void)name;
    if (out)
        *out = NULL;
    return 0;
}
static PE_MS uint32_t w_GetModuleFileNameW(void *module, uint16_t *out, uint32_t n)
{
    (void)module;
    static const char name[] = "mod.dll";
    uint32_t i = 0;
    for (; n && i + 1 < n && name[i]; ++i)
        out[i] = (uint16_t)name[i];
    if (n)
        out[i] = 0;
    return i;
}
static PE_MS void *w_GetProcAddress(void *module, const char *name) { (void)module, (void)name; return NULL; }
static PE_MS void *w_LoadLibraryExW(const uint16_t *name, void *file, uint32_t flags) { (void)name, (void)file, (void)flags; return NULL; }
static PE_MS int w_FreeLibrary(void *module) { (void)module; return 1; }
static PE_MS int w_IsProcessorFeaturePresent(uint32_t feature) { (void)feature; return 0; }
static PE_MS int w_IsDebuggerPresent(void) { return 0; }
static PE_MS void *w_EncodePointer(void *p) { return p; }
static PE_MS void *w_DecodePointer(void *p) { return p; }
static PE_MS void w_InitializeSListHead(void *head) { memset(head, 0, 16); }
static PE_MS void *w_InterlockedFlushSList(void *head)
{
    void *first;
    memcpy(&first, (uint8_t *)head + 8, 8);
    memset(head, 0, 16);
    return first;
}
static PE_MS __attribute__((noreturn)) void w_ExitProcess(uint32_t code)
{
    pokopia_mods_trace("Windows mod: ExitProcess(%u): the game ends", code);
    abort();
}
static PE_MS int w_TerminateProcess(void *process, uint32_t code) { (void)process; w_ExitProcess(code); }
static PE_MS __attribute__((noreturn)) void w_RaiseException(uint32_t code, uint32_t flags, uint32_t n, const void *args)
{
    (void)flags, (void)n, (void)args;
    pokopia_mods_trace("Windows mod: exception %#x (C++ exceptions are not supported here): the game ends", code);
    abort();
}
static PE_MS void w_RtlCaptureContext(void *context) { memset(context, 0, 1232); }
static PE_MS void *w_RtlLookupFunctionEntry(uint64_t pc, uint64_t *base, void *history)
{
    (void)pc, (void)history;
    if (base)
        *base = 0;
    return NULL;
}
static PE_MS void *w_RtlVirtualUnwind(uint32_t type, uint64_t base, uint64_t pc, void *entry, void *context,
                                      void **data, uint64_t *frame, void *pointers)
{
    (void)type, (void)base, (void)pc, (void)entry, (void)context, (void)data, (void)frame, (void)pointers;
    return NULL;
}
static PE_MS void w_RtlUnwindEx(void *frame, void *target, void *record, void *value, void *context, void *history)
{
    (void)frame, (void)target, (void)record, (void)value, (void)context, (void)history;
    pokopia_mods_trace("Windows mod: unwinding (C++ exceptions are not supported here): the game ends");
    abort();
}
static PE_MS void *w_RtlPcToFileHeader(void *pc, void **base)
{
    PeLib *m = lib_at((uint64_t)(uintptr_t)pc);
    *base = m ? m->base : NULL;
    return *base;
}

/* text: UTF-8 <-> UTF-16, the code pages (UTF-8), the environment and the command line (empty) */
static PE_MS int w_MultiByteToWideChar(uint32_t page, uint32_t flags, const char *in, int n, uint16_t *out, int room)
{
    (void)page, (void)flags;
    if (n < 0)
        n = (int)strlen(in) + 1;
    int count = 0;
    for (int i = 0; i < n;) {
        uint32_t c = (uint8_t)in[i++];
        if (c >= 0xc0) {
            const int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
            c &= more == 3 ? 7 : more == 2 ? 15 : 31;
            for (int k = 0; k < more && i < n; ++k)
                c = c << 6 | ((uint8_t)in[i++] & 63);
        }
        const int units = c >= 0x10000 ? 2 : 1;
        if (room) {
            if (count + units > room) {
                last_error = 122; /* ERROR_INSUFFICIENT_BUFFER */
                return 0;
            }
            if (units == 2) {
                c -= 0x10000;
                out[count] = (uint16_t)(0xd800 | c >> 10);
                out[count + 1] = (uint16_t)(0xdc00 | (c & 0x3ff));
            } else {
                out[count] = (uint16_t)c;
            }
        }
        count += units;
    }
    return count;
}
static PE_MS int w_WideCharToMultiByte(uint32_t page, uint32_t flags, const uint16_t *in, int n, char *out, int room,
                                       const char *def, int *used)
{
    (void)page, (void)flags, (void)def;
    if (used)
        *used = 0;
    if (n < 0) {
        n = 0;
        while (in[n])
            ++n;
        ++n;
    }
    int count = 0;
    for (int i = 0; i < n; ++i) {
        uint32_t c = in[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n)
            c = 0x10000 + ((c - 0xd800) << 10) + (in[++i] - 0xdc00);
        char b[4];
        int k = 0;
        if (c < 0x80) b[k++] = (char)c;
        else if (c < 0x800) b[k++] = (char)(0xc0 | c >> 6), b[k++] = (char)(0x80 | (c & 63));
        else if (c < 0x10000) b[k++] = (char)(0xe0 | c >> 12), b[k++] = (char)(0x80 | (c >> 6 & 63)), b[k++] = (char)(0x80 | (c & 63));
        else b[k++] = (char)(0xf0 | c >> 18), b[k++] = (char)(0x80 | (c >> 12 & 63)), b[k++] = (char)(0x80 | (c >> 6 & 63)), b[k++] = (char)(0x80 | (c & 63));
        if (room) {
            if (count + k > room) {
                last_error = 122;
                return 0;
            }
            memcpy(out + count, b, (size_t)k);
        }
        count += k;
    }
    return count;
}
static PE_MS int w_IsValidCodePage(uint32_t page) { (void)page; return 1; }
static PE_MS uint32_t w_GetACP(void) { return 65001; }
static PE_MS uint32_t w_GetOEMCP(void) { return 65001; }
static PE_MS int w_GetCPInfo(uint32_t page, uint8_t *info)
{
    (void)page;
    memset(info, 0, 20);
    info[0] = 4;  /* MaxCharSize */
    info[4] = '?';
    return 1;
}
static uint16_t empty_wide[2];
static char empty_narrow[2];
static PE_MS char *w_GetCommandLineA(void) { return empty_narrow; }
static PE_MS uint16_t *w_GetCommandLineW(void) { return empty_wide; }
static PE_MS uint16_t *w_GetEnvironmentStringsW(void) { return empty_wide; }
static PE_MS int w_FreeEnvironmentStringsW(uint16_t *p) { (void)p; return 1; }
static PE_MS int w_LCMapStringW(const uint16_t *locale, uint32_t flags, const uint16_t *in, int n, uint16_t *out, int room)
{
    (void)locale;
    if (n < 0) {
        n = 0;
        while (in[n])
            ++n;
        ++n;
    }
    if (!room)
        return n;
    if (n > room)
        return 0;
    for (int i = 0; i < n; ++i) {
        uint16_t c = in[i];
        if ((flags & 0x200) && c >= 'a' && c <= 'z') c -= 32; /* LCMAP_UPPERCASE */
        if ((flags & 0x100) && c >= 'A' && c <= 'Z') c += 32; /* LCMAP_LOWERCASE */
        out[i] = c;
    }
    return n;
}
static PE_MS int w_GetStringTypeW(uint32_t type, const uint16_t *in, int n, uint16_t *out)
{
    (void)type;
    if (n < 0) {
        n = 0;
        while (in[n])
            ++n;
    }
    for (int i = 0; i < n; ++i) {
        const uint16_t c = in[i];
        uint16_t f = 0;
        if (c >= 'A' && c <= 'Z') f |= 0x1 | 0x100;              /* C1_UPPER | C1_ALPHA */
        if (c >= 'a' && c <= 'z') f |= 0x2 | 0x100;              /* C1_LOWER | C1_ALPHA */
        if (c >= '0' && c <= '9') f |= 0x4;                      /* C1_DIGIT */
        if (c == ' ' || (c >= 9 && c <= 13)) f |= 0x8;           /* C1_SPACE */
        if (c < 32 || c == 127) f |= 0x20;                       /* C1_CNTRL */
        if (c == ' ') f |= 0x40;                                 /* C1_BLANK */
        if (c > 32 && c < 127 && !(f & 0x104)) f |= 0x10;        /* C1_PUNCT */
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) f |= 0x80; /* C1_XDIGIT */
        out[i] = f;
    }
    return 1;
}

/* files and the console: a mod's runtime sets up its standard handles; anything it writes there goes to the log */
static PE_MS void *w_GetStdHandle(uint32_t which) { return (void *)(uintptr_t)(0x100 + (which & 0xff)); }
static PE_MS int w_SetStdHandle(uint32_t which, void *h) { (void)which, (void)h; return 1; }
static PE_MS uint32_t w_GetFileType(void *h) { (void)h; return 2; /* FILE_TYPE_CHAR */ }
static PE_MS uint32_t w_GetConsoleOutputCP(void) { return 65001; }
static PE_MS int w_GetConsoleMode(void *h, uint32_t *mode) { (void)h; *mode = 0; return 0; }
static void log_text(const char *p, size_t n)
{
    char line[512];
    size_t k = n < sizeof line - 1 ? n : sizeof line - 1;
    memcpy(line, p, k);
    while (k && (line[k - 1] == '\n' || line[k - 1] == '\r'))
        --k;
    line[k] = '\0';
    if (k)
        pokopia_mods_trace("Windows mod: %s", line);
}
static PE_MS int w_WriteFile(void *h, const void *data, uint32_t n, uint32_t *written, void *overlapped)
{
    (void)h, (void)overlapped;
    log_text(data, n);
    if (written)
        *written = n;
    return 1;
}
static PE_MS int w_WriteConsoleW(void *h, const uint16_t *data, uint32_t n, uint32_t *written, void *reserved)
{
    (void)h, (void)reserved;
    char text[512];
    const int k = w_WideCharToMultiByte(65001, 0, data, (int)n, text, sizeof text - 1, NULL, NULL);
    log_text(text, k > 0 ? (size_t)k : 0);
    if (written)
        *written = n;
    return 1;
}
static PE_MS int w_FlushFileBuffers(void *h) { (void)h; return 1; }
static PE_MS int w_SetFilePointerEx(void *h, int64_t to, int64_t *now, uint32_t how) { (void)h, (void)to, (void)how; if (now) *now = 0; return 0; }
static PE_MS int w_CloseHandle(void *h) { (void)h; return 1; }
static PE_MS void *w_CreateFileW(const uint16_t *name, uint32_t a, uint32_t s, void *sa, uint32_t c, uint32_t f, void *t)
{
    (void)name, (void)a, (void)s, (void)sa, (void)c, (void)f, (void)t;
    last_error = 2; /* ERROR_FILE_NOT_FOUND */
    return (void *)(intptr_t)-1;
}
static PE_MS void *w_FindFirstFileExW(const uint16_t *name, int level, void *data, int op, void *filter, uint32_t flags)
{
    (void)name, (void)level, (void)data, (void)op, (void)filter, (void)flags;
    last_error = 2;
    return (void *)(intptr_t)-1;
}
static PE_MS int w_FindNextFileW(void *h, void *data) { (void)h, (void)data; last_error = 18; return 0; }
static PE_MS int w_FindClose(void *h) { (void)h; return 1; }

/* --- the Universal C Runtime (api-ms-win-crt-*): what MinGW-built mods import ------------------------------------ */
typedef PE_MS void (*VoidFn)(void);
typedef PE_MS int (*IntFn)(void);
static PE_MS void c_initterm(VoidFn *first, VoidFn *last)
{
    for (; first < last; ++first)
        if (*first)
            (*first)();
}
static PE_MS int c_initterm_e(IntFn *first, IntFn *last)
{
    for (; first < last; ++first)
        if (*first) {
            const int r = (*first)();
            if (r)
                return r;
        }
    return 0;
}
/* _onexit tables: a mod is never unloaded, so what it registers is kept and not run */
static PE_MS int c_initialize_onexit_table(void *table) { memset(table, 0, 24); return 0; }
static PE_MS int c_register_onexit_function(void *table, void *fn) { (void)table, (void)fn; return 0; }
static PE_MS int c_execute_onexit_table(void *table) { (void)table; return 0; }
static PE_MS __attribute__((noreturn)) void c_exit(int code)
{
    pokopia_mods_trace("Windows mod: exit(%d): the game ends", code);
    abort();
}
static PE_MS __attribute__((noreturn)) void c_abort(void)
{
    pokopia_mods_trace("Windows mod: abort(): the game ends");
    abort();
}
static PE_MS void *c_calloc(size_t n, size_t size) { return calloc(n, size); }
static PE_MS void *c_malloc(size_t n) { return malloc(n); }
static PE_MS void *c_realloc(void *p, size_t n) { return realloc(p, n); }
static PE_MS void c_free(void *p) { free(p); }
static PE_MS void *c_memchr(const void *p, int c, size_t n) { return memchr(p, c, n); }
static PE_MS int c_strcmp(const char *a, const char *b) { return strcmp(a, b); }
static PE_MS int c_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
static PE_MS size_t c_strlen(const char *s) { return strlen(s); }
static PE_MS void *c_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
static PE_MS void *c_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
static PE_MS void *c_memset(void *d, int c, size_t n) { return memset(d, c, n); }
static PE_MS int c_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }

/* stdio: stdin/stdout/stderr are three tokens; what goes to them is logged */
static uint8_t iob[3][16];
static PE_MS void *c_acrt_iob_func(unsigned i) { return iob[i < 3 ? i : 2]; }
static PE_MS size_t c_fwrite(const void *p, size_t size, size_t n, void *file)
{
    (void)file;
    log_text(p, size * n);
    return n;
}

/* printf over a Microsoft va_list (a pointer to 8-byte slots): the common conversions */
static size_t ms_format(char *out, size_t room, const char *f, __builtin_ms_va_list ap)
{
    size_t n = 0;
#define PUT(c) do { if (n + 1 < room) out[n] = (c); ++n; } while (0)
    for (; *f; ++f) {
        if (*f != '%') {
            PUT(*f);
            continue;
        }
        char spec[32] = "%";
        size_t s = 1;
        ++f;
        while (*f && strchr("-+ #0", *f) && s < 8)
            spec[s++] = *f++;
        if (*f == '*') {
            s += (size_t)snprintf(spec + s, sizeof spec - s, "%d", __builtin_va_arg(ap, int));
            ++f;
        }
        while (*f >= '0' && *f <= '9' && s < 16)
            spec[s++] = *f++;
        if (*f == '.') {
            spec[s++] = *f++;
            if (*f == '*') {
                s += (size_t)snprintf(spec + s, sizeof spec - s, "%d", __builtin_va_arg(ap, int));
                ++f;
            }
            while (*f >= '0' && *f <= '9' && s < 24)
                spec[s++] = *f++;
        }
        int longs = 0;
        bool size_t_arg = false;
        while (*f == 'l' || *f == 'h' || *f == 'z' || *f == 'j' || *f == 't' || *f == 'I' || *f == 'L') {
            if (*f == 'l' || *f == 'L') ++longs;
            if (*f == 'z' || *f == 'j' || *f == 't') size_t_arg = true;
            if (*f == 'I') { /* I64, I32, I */
                if (f[1] == '6' && f[2] == '4') { longs = 2; f += 2; }
                else if (f[1] == '3' && f[2] == '2') { f += 2; }
                else size_t_arg = true;
            }
            ++f;
        }
        char piece[128];
        int k = 0;
        switch (*f) {
        case 'd': case 'i':
            strcpy(spec + s, "lld");
            k = snprintf(piece, sizeof piece, spec, longs >= 1 || size_t_arg ? __builtin_va_arg(ap, long long) : (long long)__builtin_va_arg(ap, int));
            break;
        case 'u': case 'x': case 'X': case 'o':
            spec[s] = 'l', spec[s + 1] = 'l', spec[s + 2] = *f, spec[s + 3] = '\0';
            k = snprintf(piece, sizeof piece, spec, longs >= 1 || size_t_arg ? __builtin_va_arg(ap, unsigned long long) : (unsigned long long)__builtin_va_arg(ap, unsigned));
            break;
        case 'p':
            k = snprintf(piece, sizeof piece, "%016llX", (unsigned long long)(uintptr_t)__builtin_va_arg(ap, void *));
            break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            spec[s] = *f, spec[s + 1] = '\0';
            k = snprintf(piece, sizeof piece, spec, __builtin_va_arg(ap, double));
            break;
        case 'c':
            spec[s] = 'c', spec[s + 1] = '\0';
            k = snprintf(piece, sizeof piece, spec, __builtin_va_arg(ap, int));
            break;
        case 's': {
            const void *p = __builtin_va_arg(ap, const void *);
            if (longs) { /* wide */
                char text[256];
                const int m = p ? w_WideCharToMultiByte(65001, 0, p, -1, text, sizeof text, NULL, NULL) : 0;
                if (m > 0) text[m - 1] = '\0'; else strcpy(text, "(null)");
                spec[s] = 's', spec[s + 1] = '\0';
                k = snprintf(piece, sizeof piece, spec, text);
            } else {
                spec[s] = 's', spec[s + 1] = '\0';
                const char *text = p ? p : "(null)";
                if (s == 1) { /* plain %s: no length limit */
                    for (const char *t = text; *t; ++t)
                        PUT(*t);
                    continue;
                }
                k = snprintf(piece, sizeof piece, spec, text);
            }
            break;
        }
        case '%':
            PUT('%');
            continue;
        case 'n':
            (void)__builtin_va_arg(ap, void *);
            continue;
        default:
            PUT('%');
            if (*f)
                PUT(*f);
            else
                --f;
            continue;
        }
        for (int i = 0; i < k && i < (int)sizeof piece - 1; ++i)
            PUT(piece[i]);
    }
    if (room)
        out[n < room ? n : room - 1] = '\0';
#undef PUT
    return n;
}
static PE_MS int c_stdio_common_vfprintf(uint64_t options, void *file, const char *format, void *locale,
                                         __builtin_ms_va_list ap)
{
    (void)options, (void)locale;
    char text[1024];
    const size_t n = ms_format(text, sizeof text, format, ap);
    c_fwrite(text, 1, n < sizeof text ? n : sizeof text - 1, file);
    return (int)n;
}
static PE_MS int c_stdio_common_vsprintf(uint64_t options, char *buffer, size_t count, const char *format, void *locale,
                                         __builtin_ms_va_list ap)
{
    (void)locale;
    const size_t n = ms_format(buffer, buffer ? count : 0, format, ap);
    /* the standard snprintf behaviour (option 2) returns the full length; the legacy one -1 when it did not fit */
    if (!(options & 2) && buffer && n >= count)
        return -1;
    return (int)n;
}

static const Import imports[] = {
#define W(f) {#f, (void *)w_##f}
    W(GetLastError), W(SetLastError), W(Sleep), W(InitializeCriticalSection), W(InitializeCriticalSectionEx),
    W(InitializeCriticalSectionAndSpinCount), W(EnterCriticalSection), W(LeaveCriticalSection), W(DeleteCriticalSection),
    W(TlsAlloc), W(TlsGetValue), W(TlsSetValue), W(TlsFree), {"FlsAlloc", (void *)w_FlsAlloc},
    {"FlsGetValue", (void *)w_TlsGetValue}, {"FlsSetValue", (void *)w_TlsSetValue}, {"FlsFree", (void *)w_TlsFree},
    W(VirtualProtect), W(VirtualQuery), W(GetProcessHeap), W(HeapAlloc), W(HeapReAlloc), W(HeapFree), W(HeapSize),
    W(QueryPerformanceCounter), W(QueryPerformanceFrequency), W(GetSystemTimeAsFileTime), W(GetCurrentProcessId),
    W(GetCurrentThreadId), W(GetCurrentProcess), W(GetTickCount), W(SetUnhandledExceptionFilter),
    W(UnhandledExceptionFilter), W(GetStartupInfoW), W(GetModuleHandleW), W(GetModuleHandleExW), W(GetModuleFileNameW),
    W(GetProcAddress), W(LoadLibraryExW), W(FreeLibrary), W(IsProcessorFeaturePresent), W(IsDebuggerPresent),
    W(EncodePointer), W(DecodePointer), W(InitializeSListHead), W(InterlockedFlushSList), W(ExitProcess),
    W(TerminateProcess), W(RaiseException), W(RtlCaptureContext), W(RtlLookupFunctionEntry), W(RtlVirtualUnwind),
    W(RtlUnwindEx), W(RtlPcToFileHeader), W(MultiByteToWideChar), W(WideCharToMultiByte), W(IsValidCodePage), W(GetACP),
    W(GetOEMCP), W(GetCPInfo), W(GetCommandLineA), W(GetCommandLineW), W(GetEnvironmentStringsW),
    W(FreeEnvironmentStringsW), W(LCMapStringW), W(GetStringTypeW), W(GetStdHandle), W(SetStdHandle), W(GetFileType),
    W(GetConsoleOutputCP), W(GetConsoleMode), W(WriteFile), W(WriteConsoleW), W(FlushFileBuffers), W(SetFilePointerEx),
    W(CloseHandle), W(CreateFileW), W(FindFirstFileExW), W(FindNextFileW), W(FindClose),
#undef W
    {"_initterm", (void *)c_initterm}, {"_initterm_e", (void *)c_initterm_e},
    {"_initialize_onexit_table", (void *)c_initialize_onexit_table},
    {"_register_onexit_function", (void *)c_register_onexit_function},
    {"_execute_onexit_table", (void *)c_execute_onexit_table}, {"_exit", (void *)c_exit}, {"exit", (void *)c_exit},
    {"abort", (void *)c_abort}, {"calloc", (void *)c_calloc}, {"malloc", (void *)c_malloc},
    {"realloc", (void *)c_realloc}, {"free", (void *)c_free}, {"memchr", (void *)c_memchr},
    {"strcmp", (void *)c_strcmp}, {"strncmp", (void *)c_strncmp}, {"strlen", (void *)c_strlen},
    {"memcpy", (void *)c_memcpy}, {"memmove", (void *)c_memmove}, {"memset", (void *)c_memset},
    {"memcmp", (void *)c_memcmp}, {"__acrt_iob_func", (void *)c_acrt_iob_func}, {"fwrite", (void *)c_fwrite},
    {"__stdio_common_vfprintf", (void *)c_stdio_common_vfprintf},
    {"__stdio_common_vsprintf", (void *)c_stdio_common_vsprintf},
};

static void *import_named(const char *dll, const char *name)
{
    (void)dll; /* KERNEL32, api-ms-win-crt-*, ucrtbase, msvcrt: one table */
    for (size_t i = 0; i < sizeof imports / sizeof imports[0]; ++i)
        if (!strcmp(imports[i].name, name))
            return imports[i].fn;
    return NULL;
}

/* --- loading ---------------------------------------------------------------------------------------------------- */
static bool fail(char *err, size_t errn, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(err, errn, format, ap);
    va_end(ap);
    return false;
}

static uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

typedef struct {
    char name[9];
    uint32_t va, vsize, raw, rawsize, flags;
} Section;

static void unload(PeLib *m)
{
    if (m->base)
        sceKernelMunmap(m->base, m->span);
    if (m->physical >= 0)
        sceKernelReleaseDirectMemory(m->physical, m->span);
    free(m);
}

int pokopia_pe_is(const void *lib)
{
    return lib && *(const uint32_t *)lib == PE_MAGIC;
}

void *pokopia_pe_open(const uint8_t *file, size_t size, char *err, size_t errn)
{
#define U16(o) (*(const uint16_t *)(file + (o)))
#define U32(o) (*(const uint32_t *)(file + (o)))
#define U64(o) (*(const uint64_t *)(file + (o)))
    if (size < 0x200 || U16(0) != 0x5a4d || U32(0x3c) + 0x108 > size || U32(U32(0x3c)) != 0x4550) {
        fail(err, errn, "not a Windows DLL");
        return NULL;
    }
    const uint32_t pe = U32(0x3c), opt = pe + 24;
    if (U16(pe + 4) != 0x8664 || U16(opt) != 0x20b) {
        fail(err, errn, "not a 64-bit x86 DLL");
        return NULL;
    }
    const unsigned nsec = U16(pe + 6);
    const uint32_t optsize = U16(pe + 20);
    if (!nsec || nsec > 32 || opt + optsize + nsec * 40u > size) {
        fail(err, errn, "bad section table");
        return NULL;
    }
    static Section sec[32];
    for (unsigned i = 0; i < nsec; ++i) {
        const uint32_t o = opt + optsize + i * 40;
        memcpy(sec[i].name, file + o, 8);
        sec[i].name[8] = '\0';
        sec[i].vsize = U32(o + 8), sec[i].va = U32(o + 12), sec[i].rawsize = U32(o + 16), sec[i].raw = U32(o + 20);
        sec[i].flags = U32(o + 36);
        if ((uint64_t)sec[i].raw + sec[i].rawsize > size) {
            fail(err, errn, "section %s past the end of the file", sec[i].name);
            return NULL;
        }
    }
    PeLib *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->magic = PE_MAGIC;
    m->physical = -1;
    m->image_base = U64(opt + 24);
    m->size_of_image = U32(opt + 56);
    m->entry = U32(opt + 16);
    const uint32_t dd = opt + 112;
    m->export_rva = U32(dd), m->export_size = U32(dd + 4);
    const uint32_t import_rva = U32(dd + 8), reloc_rva = U32(dd + 40), reloc_size = U32(dd + 44), tls_rva = U32(dd + 72);

    /* 16 KB pages: where code ends, and the first writable section that would share a page with it */
    uint64_t code_end = 0;
    for (unsigned i = 0; i < nsec; ++i)
        if (sec[i].flags & SCN_EXEC)
            code_end = code_end > (uint64_t)sec[i].va + sec[i].vsize ? code_end : (uint64_t)sec[i].va + sec[i].vsize;
    for (unsigned i = 0; i < nsec; ++i)
        if ((sec[i].flags & SCN_WRITE) && sec[i].va / PAGE <= (code_end - 1) / PAGE) {
            m->moved_from = sec[i].va;
            m->shift = round_up(code_end, PAGE) - (sec[i].va & ~(PAGE - 1));
            break;
        }
    if (m->shift)
        for (unsigned i = 0; i < nsec; ++i)
            if ((sec[i].flags & SCN_EXEC) && sec[i].va >= m->moved_from) {
                fail(err, errn, "code after its writable data");
                free(m);
                return NULL;
            }
    m->span = round_up(m->size_of_image + m->shift, PAGE);
    if (m->span / PAGE > sizeof m->page_prot) {
        fail(err, errn, "too large");
        free(m);
        return NULL;
    }
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), m->span, DIRECT_ALIGN, DIRECT_TYPE_CPU,
                                      &m->physical)) {
        m->physical = -1;
        fail(err, errn, "not enough direct memory");
        unload(m);
        return NULL;
    }
    static uintptr_t next_hint = PE_LOAD_HINT;
    void *address = (void *)next_hint;
    if (sceKernelMapDirectMemory(&address, m->span, PROT_CPU_READ | PROT_CPU_WRITE, 0, m->physical, DIRECT_ALIGN)) {
        fail(err, errn, "cannot map direct memory");
        unload(m);
        return NULL;
    }
    m->base = address;
    next_hint = (uintptr_t)address + m->span + DIRECT_ALIGN;
    if ((uintptr_t)address < GUEST_LIMIT) {
        fail(err, errn, "placed inside the guest address range");
        unload(m);
        return NULL;
    }
    memset(m->base, 0, m->span);
    memcpy(m->base, file, U32(opt + 60) < size ? U32(opt + 60) : size); /* the headers */
    for (unsigned i = 0; i < nsec; ++i) {
        const uint32_t n = sec[i].rawsize < sec[i].vsize || !sec[i].vsize ? sec[i].rawsize : sec[i].vsize;
        memcpy(at(m, sec[i].va), file + sec[i].raw, n);
    }
    pokopia_mods_trace("lib: Windows DLL mapped at %p, %" PRIu64 " KB%s", (void *)m->base, m->span >> 10,
                       m->shift ? ", data moved up for 16 KB pages" : "");

    /* the code's RIP-relative references to the moved data */
    if (m->shift) {
        unsigned fixed = 0;
        for (unsigned i = 0; i < nsec; ++i) {
            if (!(sec[i].flags & SCN_EXEC))
                continue;
            uint8_t *code = m->base + sec[i].va;
            const uint64_t n = sec[i].vsize ? sec[i].vsize : sec[i].rawsize;
            for (uint64_t o = 0; o < n;) {
                int rip;
                const size_t len = pokopia_x86_length(code + o, (size_t)(n - o), &rip);
                if (!len) {
                    /* padding between functions (int3 or zero bytes) */
                    if (code[o] == 0xcc || code[o] == 0x00) {
                        ++o;
                        continue;
                    }
                    fail(err, errn, "cannot read the instruction at RVA %#" PRIx64 " to move the data", sec[i].va + o);
                    unload(m);
                    return NULL;
                }
                if (rip >= 0) {
                    int32_t disp;
                    memcpy(&disp, code + o + rip, 4);
                    const uint64_t target = sec[i].va + o + len + (int64_t)disp;
                    if (target >= m->moved_from && target < m->size_of_image) {
                        disp += (int32_t)m->shift;
                        memcpy(code + o + rip, &disp, 4);
                        ++fixed;
                    }
                }
                o += len;
            }
        }
        pokopia_mods_trace("lib: %u references moved", fixed);
    }

    /* base relocations (DIR64): the image is not at its preferred base */
    for (uint32_t o = 0; reloc_rva && o + 8 <= reloc_size;) {
        const uint8_t *block = at(m, reloc_rva + o);
        uint32_t page, bytes;
        memcpy(&page, block, 4);
        memcpy(&bytes, block + 4, 4);
        if (bytes < 8)
            break;
        for (uint32_t k = 8; k + 2 <= bytes; k += 2) {
            uint16_t e;
            memcpy(&e, block + k, 2);
            if (e >> 12 == 10) { /* IMAGE_REL_BASED_DIR64 */
                uint64_t *slot = at(m, page + (e & 0xfff)), v = *slot;
                *slot = (uint64_t)(uintptr_t)m->base + moved(m, v - m->image_base);
            } else if (e >> 12) {
                fail(err, errn, "relocation type %u", e >> 12);
                unload(m);
                return NULL;
            }
        }
        o += bytes;
    }

    /* imports */
    for (uint32_t o = import_rva; import_rva; o += 20) {
        const uint8_t *d = at(m, o);
        uint32_t ilt, name, iat;
        memcpy(&ilt, d, 4);
        memcpy(&name, d + 12, 4);
        memcpy(&iat, d + 16, 4);
        if (!name)
            break;
        const char *dll = at(m, name);
        uint64_t *slot = at(m, iat);
        const uint64_t *lookup = at(m, ilt ? ilt : iat);
        for (; *lookup; ++lookup, ++slot) {
            if (*lookup >> 63) {
                fail(err, errn, "%s imports by number (%u), which is not offered", dll, (unsigned)(*lookup & 0xffff));
                unload(m);
                return NULL;
            }
            const char *fn = (const char *)at(m, (*lookup & 0x7fffffff) + 2);
            void *address_of = import_named(dll, fn);
            if (!address_of) {
                fail(err, errn, "%s's %s is not offered on the PS5", dll, fn);
                unload(m);
                return NULL;
            }
            *slot = (uint64_t)(uintptr_t)address_of;
        }
    }

    /* native thread storage: a slot of the TEB's array, its index written where the DLL reads it */
    if (tls_rva) {
        const uint64_t *t = at(m, tls_rva); /* already relocated VAs */
        m->tls_start = t[0], m->tls_end = t[1];
        const uint32_t zero = (uint32_t)t[4];
        m->tls_zero = zero;
        static uint32_t next_slot = 1;
        m->tls_slot = next_slot++;
        if (m->tls_slot >= TLS_SLOTS) {
            fail(err, errn, "too many Windows mods with thread storage");
            unload(m);
            return NULL;
        }
        if (t[2])
            *(uint32_t *)(uintptr_t)t[2] = m->tls_slot;
        m->tls_callbacks = t[3];
    }

    /* the pages' protection: per section, code wins over read-only, writable stays writable */
    for (unsigned i = 0; i < nsec; ++i) {
        const uint64_t start = moved(m, sec[i].va), end = start + (sec[i].vsize ? sec[i].vsize : sec[i].rawsize);
        if (end <= start)
            continue;
        const uint8_t f = (sec[i].flags & SCN_EXEC) ? PROT_CPU_EXEC : (sec[i].flags & SCN_WRITE) ? PROT_CPU_WRITE : 0;
        for (uint64_t p = start / PAGE; p <= (end - 1) / PAGE; ++p)
            m->page_prot[p] |= f;
    }
    const size_t pages = (size_t)(m->span / PAGE);
    for (size_t p = 0; p < pages; ++p) {
        if ((m->page_prot[p] & PROT_CPU_EXEC) && (m->page_prot[p] & PROT_CPU_WRITE)) {
            fail(err, errn, "code and writable data share a 16 KB page");
            unload(m);
            return NULL;
        }
        m->page_prot[p] |= PROT_CPU_READ;
    }
    for (size_t p = 0; p < pages;) {
        size_t run = p + 1;
        while (run < pages && m->page_prot[run] == m->page_prot[p])
            ++run;
        if (sceKernelMprotect(m->base + p * PAGE, (run - p) * PAGE, m->page_prot[p])) {
            fail(err, errn, "cannot protect its pages");
            unload(m);
            return NULL;
        }
        p = run;
    }
    if (pe_count >= sizeof pe_libs / sizeof pe_libs[0]) {
        fail(err, errn, "too many Windows mods");
        unload(m);
        return NULL;
    }
    pe_libs[pe_count++] = m;
    pokopia_mods_trace("lib: relocated, %s imports resolved, protected", import_rva ? "its" : "no");

    /* this thread's block (its thread storage now includes this DLL), the storage callbacks, then DllMain */
    if (thread_teb && m->tls_end) {
        void **slots;
        memcpy(&slots, thread_teb + 0x58, 8);
        const uint64_t raw = m->tls_end - m->tls_start;
        uint8_t *block = calloc(1, raw + m->tls_zero + 16);
        memcpy(block, (void *)(uintptr_t)m->tls_start, raw);
        slots[m->tls_slot] = block;
    }
    pe_enter();
    if (gs_failed) {
        fail(err, errn, "the PS5 did not let the gs segment be set");
        return NULL;
    }
    if (m->tls_callbacks)
        for (const uint64_t *cb = (const uint64_t *)(uintptr_t)m->tls_callbacks; *cb; ++cb)
            ((TlsCallback)(uintptr_t)*cb)(m->base, 1, NULL);
    if (m->entry) {
        typedef PE_MS int (*DllMain)(void *, uint32_t, void *);
        const int ok = ((DllMain)(void *)(m->base + moved(m, m->entry)))(m->base, 1 /* DLL_PROCESS_ATTACH */, NULL);
        if (!ok) {
            fail(err, errn, "its DllMain refused to start");
            return NULL;
        }
    }
    m->started = true;
    pokopia_mods_trace("lib: Windows DLL started");
    return m;
#undef U16
#undef U32
#undef U64
}

void *pokopia_pe_sym(void *lib, const char *name)
{
    PeLib *m = lib;
    if (!m->export_rva)
        return NULL;
    const uint8_t *e = at(m, m->export_rva);
    uint32_t count, functions, names, ordinals;
    memcpy(&count, e + 24, 4);
    memcpy(&functions, e + 28, 4);
    memcpy(&names, e + 32, 4);
    memcpy(&ordinals, e + 36, 4);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t n;
        memcpy(&n, (const uint8_t *)at(m, names) + 4 * i, 4);
        if (strcmp(at(m, n), name))
            continue;
        uint16_t ordinal;
        uint32_t rva;
        memcpy(&ordinal, (const uint8_t *)at(m, ordinals) + 2 * i, 2);
        memcpy(&rva, (const uint8_t *)at(m, functions) + 4 * ordinal, 4);
        return at(m, rva);
    }
    return NULL;
}

/* --- the host table the Microsoft way, and the mods' functions called back the same way --------------------------- */
static const MtHost *pe_host;
static MtHost ms_host;

typedef struct {
    void *fn, *user;
} Wrapped;
static void *pe_wrap_record(void *fn, void *user)
{
    Wrapped *w = malloc(sizeof *w);
    if (!w)
        abort();
    w->fn = fn;
    w->user = user;
    return w;
}
#define pe_wrap(f, u) pe_wrap_record((void *)(uintptr_t)(f), (u))

static int pe_hook_tramp(MtHookCtx *ctx, void *user)
{
    const Wrapped *w = user;
    pe_enter();
    return ((PE_MS int (*)(MtHookCtx *, void *))w->fn)(ctx, w->user);
}
static int pe_event_tramp(MtMod *mod, const MtEvent *ev, void *user)
{
    const Wrapped *w = user;
    pe_enter();
    return ((PE_MS int (*)(MtMod *, const MtEvent *, void *))w->fn)(mod, ev, w->user);
}
static void pe_net_tramp(MtMod *mod, int status, const char *body, size_t n, void *user)
{
    const Wrapped *w = user;
    pe_enter();
    ((PE_MS void (*)(MtMod *, int, const char *, size_t, void *))w->fn)(mod, status, body, n, w->user);
}
static void pe_answer_tramp(MtMod *mod, int ok, const char *text, void *user)
{
    const Wrapped *w = user;
    pe_enter();
    ((PE_MS void (*)(MtMod *, int, const char *, void *))w->fn)(mod, ok, text, w->user);
}
static void pe_config_tramp(MtMod *mod, const char *key, void *user)
{
    const Wrapped *w = user;
    pe_enter();
    ((PE_MS void (*)(MtMod *, const char *, void *))w->fn)(mod, key, w->user);
}
static void pe_defer_tramp(MtMod *mod, void *user)
{
    const Wrapped *w = user;
    pe_enter();
    ((PE_MS void (*)(MtMod *, void *))w->fn)(mod, w->user);
}

#include "mod_pe_host.inc"

/* The mod's entry point (mod_init), called the Microsoft way with the host table it can call. */
int pokopia_pe_call_init(void *init, const MtHost *host, MtMod *mod)
{
    if (!pe_host) {
        pe_host = host;
        ms_host = *host; /* size, version, names */
        pe_fill_host(&ms_host);
    }
    pe_enter();
    if (gs_failed)
        return MT_ERR;
    return ((PE_MS int (*)(const MtHost *, MtMod *))init)(&ms_host, mod);
}
#endif
