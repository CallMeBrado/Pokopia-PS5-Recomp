/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 1.5.0: the C library a mod's linux-x64 library sees on the PS5 (gfx-bridge/mod_elf.c binds its imports here).
 *
 * The PS5's libc is FreeBSD's. The calling convention is the same as Linux's, and so are most functions, but some structs
 * and constants differ: those calls go through a translation here (stat, dirent, open flags, sockets and their options,
 * pthread mutex attributes and once, glibc's ctype tables). glibc's own entry points (the C99/C23 and fortified names,
 * errno, the stdio streams, __xstat) map to the plain ones. Sleeping goes through sceKernelUsleep (libc sleep ends the
 * title on the PS5). Mods written in C++ get the basic runtime: new and delete, guards, atexit, pure virtuals and the
 * throw helpers (a throw ends the title: mods cannot unwind here). Anything else is refused with its name. */
#ifdef __PROSPERO__
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "data_root.h"

int32_t sceKernelUsleep(unsigned int microseconds);
/* the PS5's values of BSD names the runtime's _XOPEN_SOURCE hides (sys/socket.h) */
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x80
#endif
#ifndef SOCK_NONBLOCK
#define SOCK_NONBLOCK 0x20000000
#endif
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0x10000000
#endif
#ifndef SO_REUSEPORT
#define SO_REUSEPORT 0x0200
#endif
void pokopia_mods_trace(const char *format, ...);
void *pokopia_mod_tls_get_addr(const void *index); /* mod_elf.c */

/* --- glibc's names ------------------------------------------------------------------------------------------------ */

static int *linux_errno_location(void) { return &errno; }
static FILE *linux_stdin, *linux_stdout, *linux_stderr;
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
static int linux_vsprintf_chk(char *s, int flag, size_t slen, const char *format, va_list args)
{
    (void)flag;
    return vsnprintf(s, slen, format, args);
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
static int linux_vfprintf_chk(FILE *f, int flag, const char *format, va_list args)
{
    (void)flag;
    return vfprintf(f, format, args);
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
static char *linux_strncat_chk(char *d, const char *s, size_t n, size_t dn) { (void)dn; return strncat(d, s, n); }
static void linux_chk_fail(void)
{
    pokopia_mods_trace("a mod overflowed a buffer (__chk_fail)");
    abort();
}
static void linux_stack_chk_fail(void)
{
    pokopia_mods_trace("a mod's stack was overwritten (__stack_chk_fail)");
    abort();
}
static uintptr_t linux_stack_guard = 0x2f8d3a61c5e94b07u;
static void linux_assert_fail(const char *what, const char *file, unsigned line, const char *function)
{
    pokopia_mods_trace("a mod's assertion failed: %s (%s:%u, %s)", what, file, line, function ? function : "?");
    abort();
}
static char *linux_getenv(const char *name) { (void)name; return NULL; } /* mods see no environment */
static int linux_isthreaded = 1;

/* glibc's ctype tables: an unsigned short of class bits for each of -128..255 (in its byte-swapped bit order), and the
 * tolower / toupper tables; ctype.h's macros index them through these functions. */
static const unsigned short *ctype_b_table;
static const int32_t *ctype_lower_table, *ctype_upper_table;
static void ctype_tables(void)
{
    static unsigned short b[384];
    static int32_t lower[384], upper[384];
    for (int c = -128; c < 256; ++c) {
        unsigned bits = 0;
        const int u = c & 0xff;
        if (c >= 0 && c < 128) {
            /* glibc: _ISbit(n) = n < 8 ? (1 << n) << 8 : (1 << n) >> 8 */
#define GLIBC_BIT(n) ((n) < 8 ? (1u << (n)) << 8 : (1u << (n)) >> 8)
            if (isupper(c)) bits |= GLIBC_BIT(0);
            if (islower(c)) bits |= GLIBC_BIT(1);
            if (isalpha(c)) bits |= GLIBC_BIT(2);
            if (isdigit(c)) bits |= GLIBC_BIT(3);
            if (isxdigit(c)) bits |= GLIBC_BIT(4);
            if (isspace(c)) bits |= GLIBC_BIT(5);
            if (isprint(c)) bits |= GLIBC_BIT(6);
            if (isgraph(c)) bits |= GLIBC_BIT(7);
            if (c == ' ' || c == '\t') bits |= GLIBC_BIT(8);
            if (iscntrl(c)) bits |= GLIBC_BIT(9);
            if (ispunct(c)) bits |= GLIBC_BIT(10);
            if (isalnum(c)) bits |= GLIBC_BIT(11);
#undef GLIBC_BIT
        }
        b[c + 128] = (unsigned short)bits;
        lower[c + 128] = c >= 'A' && c <= 'Z' ? c + 32 : c;
        upper[c + 128] = c >= 'a' && c <= 'z' ? c - 32 : c;
        (void)u;
    }
    ctype_b_table = b + 128;
    ctype_lower_table = lower + 128;
    ctype_upper_table = upper + 128;
}
static const unsigned short **linux_ctype_b_loc(void) { return &ctype_b_table; }
static const int32_t **linux_ctype_tolower_loc(void) { return &ctype_lower_table; }
static const int32_t **linux_ctype_toupper_loc(void) { return &ctype_upper_table; }

/* timegm (the PS5's libc has none): a UTC date and time in seconds since 1970 */
static time_t linux_timegm(struct tm *tm)
{
    int64_t y = tm->tm_year + 1900, m = tm->tm_mon + 1;
    y += (m - 1) / 12;
    m = (m - 1) % 12 + 1;
    if (m <= 0) {
        m += 12;
        --y;
    }
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + tm->tm_mday - 1;
    const int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return (time_t)(days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec);
}
static void *linux_aligned_alloc(size_t align, size_t n)
{
    void *p = NULL;
    return posix_memalign(&p, align < sizeof(void *) ? sizeof(void *) : align, n) ? NULL : p;
}
static size_t linux_fread_chk(void *d, size_t dn, size_t size, size_t n, FILE *f)
{
    (void)dn;
    return fread(d, size, n, f);
}
static int linux_fileno(FILE *f) { return fileno(f); }
static size_t linux_malloc_usable_size(void *p) { (void)p; return 0; } /* unknown here: callers fall back to their own size */
static ssize_t linux_getdelim(char **line, size_t *room, int delim, FILE *f)
{
    if (!line || !room || !f) {
        errno = EINVAL;
        return -1;
    }
    size_t n = 0;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (n + 2 > *room) {
            const size_t grown = *room ? *room * 2 : 128;
            char *bigger = realloc(*line, grown);
            if (!bigger)
                return -1;
            *line = bigger;
            *room = grown;
        }
        (*line)[n++] = (char)c;
        if (c == delim)
            break;
    }
    if (!n)
        return -1;
    (*line)[n] = 0;
    return (ssize_t)n;
}
static ssize_t linux_getline(char **line, size_t *room, FILE *f) { return linux_getdelim(line, room, '\n', f); }
static int linux_pthread_tryjoin_np(pthread_t thread, void **result)
{
    (void)thread;
    (void)result;
    return 16; /* EBUSY (Linux): still running as far as the caller can tell; it joins later */
}
/* mkstemp (the PS5's libc has none): XXXXXX at the end of the template becomes a fresh name */
static int linux_mkstemp(char *template)
{
    const size_t n = strlen(template);
    if (n < 6 || strcmp(template + n - 6, "XXXXXX")) {
        errno = EINVAL;
        return -1;
    }
    static const char letters[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (int attempt = 0; attempt < 100; ++attempt) {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        uint64_t seed = (uint64_t)t.tv_nsec * 6364136223846793005u + (uint64_t)attempt * 1442695040888963407u;
        for (size_t i = n - 6; i < n; ++i) {
            seed = seed * 6364136223846793005u + 1442695040888963407u;
            template[i] = letters[(seed >> 33) % 36];
        }
        const int fd = open(template, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }
    return -1;
}
static ssize_t linux_readlink(const char *path, char *out, size_t n)
{
    (void)path;
    (void)out;
    (void)n;
    errno = EINVAL; /* no symbolic links here (mods ask for /proc/self/exe: there is none) */
    return -1;
}
static void linux_sincos(double x, double *s, double *c)
{
    *s = sin(x);
    *c = cos(x);
}
static void linux_sincosf(float x, float *s, float *c)
{
    *s = sinf(x);
    *c = cosf(x);
}

/* --- files --------------------------------------------------------------------------------------------------------- */

typedef struct {
    uint64_t st_dev, st_ino, st_nlink;
    uint32_t st_mode, st_uid, st_gid;
    int32_t pad0;
    uint64_t st_rdev;
    int64_t st_size, st_blksize, st_blocks;
    struct timespec st_atim, st_mtim, st_ctim;
    int64_t unused[3];
} LinuxStat; /* 144 bytes, as x86-64 Linux has it */

static void to_linux_stat(const struct stat *s, LinuxStat *out)
{
    memset(out, 0, sizeof *out);
    out->st_dev = s->st_dev;
    out->st_ino = s->st_ino;
    out->st_nlink = s->st_nlink;
    out->st_mode = s->st_mode; /* the type and permission bits are the same */
    out->st_uid = s->st_uid;
    out->st_gid = s->st_gid;
    out->st_rdev = s->st_rdev;
    out->st_size = s->st_size;
    out->st_blksize = s->st_blksize;
    out->st_blocks = s->st_blocks;
    out->st_atim = s->st_atim;
    out->st_mtim = s->st_mtim;
    out->st_ctim = s->st_ctim;
}
static int linux_stat(const char *path, LinuxStat *out)
{
    struct stat s;
    const int r = stat(path, &s);
    if (!r)
        to_linux_stat(&s, out);
    return r;
}
static int linux_lstat(const char *path, LinuxStat *out)
{
    struct stat s;
    const int r = lstat(path, &s);
    if (!r)
        to_linux_stat(&s, out);
    return r;
}
static int linux_fstat(int fd, LinuxStat *out)
{
    struct stat s;
    const int r = fstat(fd, &s);
    if (!r)
        to_linux_stat(&s, out);
    return r;
}
static int linux_xstat(int ver, const char *path, LinuxStat *out) { (void)ver; return linux_stat(path, out); }
static int linux_lxstat(int ver, const char *path, LinuxStat *out) { (void)ver; return linux_lstat(path, out); }
static int linux_fxstat(int ver, int fd, LinuxStat *out) { (void)ver; return linux_fstat(fd, out); }

/* Linux open flags -> these */
static int open_flags(int linux_flags)
{
    int f = linux_flags & 3; /* O_RDONLY / O_WRONLY / O_RDWR are the same */
    if (linux_flags & 0x40) f |= O_CREAT;
    if (linux_flags & 0x80) f |= O_EXCL;
    if (linux_flags & 0x200) f |= O_TRUNC;
    if (linux_flags & 0x400) f |= O_APPEND;
    if (linux_flags & 0x800) f |= O_NONBLOCK;
    if (linux_flags & 0x10000) f |= O_DIRECTORY;
    if (linux_flags & 0x80000) f |= O_CLOEXEC;
    return f;
}
static int linux_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & 0x40) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    return open(path, open_flags(flags), mode);
}
static int linux_fcntl(int fd, int cmd, ...)
{
    va_list args;
    va_start(args, cmd);
    long arg = va_arg(args, long);
    va_end(args);
    if (cmd == 3) { /* F_GETFL */
        const int f = fcntl(fd, F_GETFL);
        if (f < 0)
            return f;
        return (f & 3) | (f & O_NONBLOCK ? 0x800 : 0) | (f & O_APPEND ? 0x400 : 0);
    }
    if (cmd == 4) /* F_SETFL */
        return fcntl(fd, F_SETFL, open_flags((int)arg));
    if (cmd == 1 || cmd == 2) /* F_GETFD / F_SETFD (FD_CLOEXEC is 1 on both) */
        return fcntl(fd, cmd, arg);
    errno = EINVAL;
    return -1;
}

typedef struct {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[256];
} LinuxDirent; /* glibc's struct dirent (and dirent64) */

/* readdir's answer, one per directory stream as glibc's is (until the next call on it) */
typedef struct {
    DIR *dir;
    LinuxDirent entry;
} LinuxDir;
static void *linux_opendir(const char *path)
{
    DIR *d = opendir(path);
    if (!d)
        return NULL;
    LinuxDir *l = calloc(1, sizeof *l);
    if (!l) {
        closedir(d);
        errno = ENOMEM;
        return NULL;
    }
    l->dir = d;
    return l;
}
static LinuxDirent *linux_readdir(void *handle)
{
    LinuxDir *l = handle;
    struct dirent *e = readdir(l->dir);
    if (!e)
        return NULL;
    memset(&l->entry, 0, sizeof l->entry);
    l->entry.d_ino = e->d_fileno;
    l->entry.d_reclen = sizeof l->entry;
    l->entry.d_type = e->d_type; /* DT_DIR, DT_REG and the rest are the same */
    snprintf(l->entry.d_name, sizeof l->entry.d_name, "%s", e->d_name);
    return &l->entry;
}
static int linux_closedir(void *handle)
{
    LinuxDir *l = handle;
    const int r = closedir(l->dir);
    free(l);
    return r;
}

/* --- time and sleeping --------------------------------------------------------------------------------------------- */

static int linux_clock_gettime(int clock, struct timespec *out)
{
    /* REALTIME (0) and REALTIME_COARSE (5); the rest (MONOTONIC, _RAW, _COARSE, BOOTTIME, CPU time) count up */
    return clock_gettime(clock == 0 || clock == 5 ? CLOCK_REALTIME : CLOCK_MONOTONIC, out);
}
static unsigned linux_sleep(unsigned seconds)
{
    sceKernelUsleep(seconds * 1000000u);
    return 0;
}
static int linux_usleep(unsigned microseconds) { return sceKernelUsleep(microseconds) ? -1 : 0; }
static int linux_nanosleep(const struct timespec *wait, struct timespec *left)
{
    if (left)
        memset(left, 0, sizeof *left);
    const uint64_t us = (uint64_t)wait->tv_sec * 1000000u + (uint64_t)wait->tv_nsec / 1000u;
    return sceKernelUsleep(us > 0xffffffffu ? 0xffffffffu : (unsigned)us) ? -1 : 0;
}

/* --- threads ------------------------------------------------------------------------------------------------------- */

/* A mod's thread: 1 MB of stack unless it asks (the PS5's default is small). */
static int linux_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg)
{
    if (attr)
        return pthread_create(thread, attr, start, arg);
    pthread_attr_t own;
    pthread_attr_init(&own);
    pthread_attr_setstacksize(&own, 1u << 20);
    const int r = pthread_create(thread, &own, start, arg);
    pthread_attr_destroy(&own);
    return r;
}

/* glibc's mutex and condition attributes are 4 bytes (the PS5's are pointers): kept here as the type alone */
static int linux_mutexattr_init(int *attr) { *attr = 0; return 0; }
static int linux_mutexattr_destroy(int *attr) { (void)attr; return 0; }
static int linux_mutexattr_settype(int *attr, int type) { *attr = type; return 0; } /* 0 normal, 1 recursive, 2 checked */
static int linux_mutexattr_gettype(const int *attr, int *type) { *type = *attr; return 0; }
static int linux_condattr_init(int *attr) { *attr = 0; return 0; }
static int linux_condattr_destroy(int *attr) { (void)attr; return 0; }
static int linux_condattr_setclock(int *attr, int clock) { (void)attr; (void)clock; return 0; }
static int linux_mutex_init(pthread_mutex_t *mutex, const int *attr)
{
    if (!attr || !*attr)
        return pthread_mutex_init(mutex, NULL);
    pthread_mutexattr_t own;
    pthread_mutexattr_init(&own);
    pthread_mutexattr_settype(&own, *attr == 1 ? PTHREAD_MUTEX_RECURSIVE : PTHREAD_MUTEX_ERRORCHECK);
    const int r = pthread_mutex_init(mutex, &own);
    pthread_mutexattr_destroy(&own);
    return r;
}
static int linux_cond_init(pthread_cond_t *cond, const int *attr)
{
    (void)attr;
    return pthread_cond_init(cond, NULL);
}
/* glibc's pthread_once_t is an int */
static int linux_pthread_once(atomic_int *once, void (*init)(void))
{
    int state = atomic_load(once);
    if (state == 2)
        return 0;
    state = 0;
    if (atomic_compare_exchange_strong(once, &state, 1)) {
        init();
        atomic_store(once, 2);
        return 0;
    }
    while (atomic_load(once) != 2)
        sceKernelUsleep(100);
    return 0;
}

/* --- sockets ------------------------------------------------------------------------------------------------------- */

/* Linux socket addresses start with a 16-bit family; the PS5's with a length byte, then the family */
static bool from_linux_addr(const void *in, socklen_t n, struct sockaddr_storage *out, socklen_t *out_n)
{
    if (!in || n < 2)
        return false;
    uint16_t family;
    memcpy(&family, in, 2);
    memset(out, 0, sizeof *out);
    const size_t rest = n - 2 < sizeof *out - 2 ? n - 2 : sizeof *out - 2;
    memcpy((uint8_t *)out + 2, (const uint8_t *)in + 2, rest);
    out->ss_family = family == 10 ? AF_INET6 : (sa_family_t)family; /* AF_INET 2 and AF_UNIX 1 are the same */
    if (family == 1) { /* sun_path: 108 bytes on Linux, 104 here */
        ((struct sockaddr_un *)out)->sun_path[sizeof ((struct sockaddr_un *)out)->sun_path - 1] = 0;
        out->ss_len = sizeof(struct sockaddr_un);
    } else {
        out->ss_len = family == 10 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
    }
    *out_n = out->ss_len;
    return true;
}
static void to_linux_addr(const struct sockaddr_storage *in, void *out, socklen_t *n)
{
    if (!out || !n)
        return;
    uint8_t buffer[128];
    memset(buffer, 0, sizeof buffer);
    const uint16_t family = in->ss_family == AF_INET6 ? 10 : in->ss_family;
    memcpy(buffer, &family, 2);
    const size_t have = in->ss_len > 2 ? in->ss_len - 2 : 0;
    memcpy(buffer + 2, (const uint8_t *)in + 2, have < sizeof buffer - 2 ? have : sizeof buffer - 2);
    const socklen_t linux_size = family == 10 ? 28 : family == 1 ? 110 : 16;
    memcpy(out, buffer, *n < linux_size ? *n : linux_size);
    *n = linux_size;
}
/* Linux errno values for what networking code tests */
static void linux_net_errno(void)
{
    switch (errno) {
    case EAGAIN: errno = 11; break;
    case EINPROGRESS: errno = 115; break;
    case EALREADY: errno = 114; break;
    case ECONNREFUSED: errno = 111; break;
    case ECONNRESET: errno = 104; break;
    case ETIMEDOUT: errno = 110; break;
    case ENOTCONN: errno = 107; break;
    case EISCONN: errno = 106; break;
    case EADDRINUSE: errno = 98; break;
    case ENETUNREACH: errno = 101; break;
    case EHOSTUNREACH: errno = 113; break;
    case EPIPE: break; /* 32 on both */
    default: break;
    }
}
static int msg_flags(int linux_flags)
{
    int f = linux_flags & 3; /* MSG_OOB, MSG_PEEK */
    if (linux_flags & 0x40) f |= MSG_DONTWAIT;
    if (linux_flags & 0x100) f |= MSG_WAITALL;
    if (linux_flags & 0x4000) f |= MSG_NOSIGNAL;
    return f;
}
static int linux_socket(int domain, int type, int protocol)
{
    int t = type & 0xf;
    if (type & 0x800) t |= SOCK_NONBLOCK;
    if (type & 0x80000) t |= SOCK_CLOEXEC;
    const int r = socket(domain == 10 ? AF_INET6 : domain, t, protocol);
    if (r < 0)
        linux_net_errno();
    return r;
}
static int linux_connect(int fd, const void *addr, socklen_t n)
{
    struct sockaddr_storage a;
    socklen_t an;
    if (!from_linux_addr(addr, n, &a, &an)) {
        errno = EINVAL;
        return -1;
    }
    const int r = connect(fd, (struct sockaddr *)&a, an);
    if (r < 0)
        linux_net_errno();
    return r;
}
static int linux_bind(int fd, const void *addr, socklen_t n)
{
    struct sockaddr_storage a;
    socklen_t an;
    if (!from_linux_addr(addr, n, &a, &an)) {
        errno = EINVAL;
        return -1;
    }
    const int r = bind(fd, (struct sockaddr *)&a, an);
    if (r < 0)
        linux_net_errno();
    return r;
}
static int linux_accept(int fd, void *addr, socklen_t *n)
{
    struct sockaddr_storage a;
    socklen_t an = sizeof a;
    const int r = accept(fd, (struct sockaddr *)&a, &an);
    if (r < 0)
        linux_net_errno();
    else
        to_linux_addr(&a, addr, n);
    return r;
}
static ssize_t linux_send(int fd, const void *data, size_t n, int flags)
{
    const ssize_t r = send(fd, data, n, msg_flags(flags));
    if (r < 0)
        linux_net_errno();
    return r;
}
static ssize_t linux_recv(int fd, void *data, size_t n, int flags)
{
    const ssize_t r = recv(fd, data, n, msg_flags(flags));
    if (r < 0)
        linux_net_errno();
    return r;
}
static ssize_t linux_sendto(int fd, const void *data, size_t n, int flags, const void *addr, socklen_t an)
{
    struct sockaddr_storage a;
    socklen_t al = 0;
    if (addr && !from_linux_addr(addr, an, &a, &al)) {
        errno = EINVAL;
        return -1;
    }
    const ssize_t r = sendto(fd, data, n, msg_flags(flags), addr ? (struct sockaddr *)&a : NULL, al);
    if (r < 0)
        linux_net_errno();
    return r;
}
static ssize_t linux_recvfrom(int fd, void *data, size_t n, int flags, void *addr, socklen_t *an)
{
    struct sockaddr_storage a;
    socklen_t al = sizeof a;
    const ssize_t r = recvfrom(fd, data, n, msg_flags(flags), (struct sockaddr *)&a, &al);
    if (r < 0)
        linux_net_errno();
    else
        to_linux_addr(&a, addr, an);
    return r;
}
/* SOL_SOCKET options: Linux's numbers -> these */
static bool sock_option(int level, int name, int *out_level, int *out_name)
{
    *out_level = level;
    *out_name = name;
    if (level != 1)
        return true; /* IPPROTO_TCP (6) and TCP_NODELAY (1) are the same */
    *out_level = SOL_SOCKET;
    switch (name) {
    case 2: *out_name = SO_REUSEADDR; return true;
    case 4: *out_name = SO_ERROR; return true;
    case 6: *out_name = SO_BROADCAST; return true;
    case 7: *out_name = SO_SNDBUF; return true;
    case 8: *out_name = SO_RCVBUF; return true;
    case 9: *out_name = SO_KEEPALIVE; return true;
    case 15: *out_name = SO_REUSEPORT; return true;
    case 20: *out_name = SO_RCVTIMEO; return true;
    case 21: *out_name = SO_SNDTIMEO; return true;
    default: return false;
    }
}
static int linux_setsockopt(int fd, int level, int name, const void *value, socklen_t n)
{
    int l, o;
    if (!sock_option(level, name, &l, &o)) {
        errno = ENOPROTOOPT;
        return -1;
    }
    return setsockopt(fd, l, o, value, n);
}
static int linux_getsockopt(int fd, int level, int name, void *value, socklen_t *n)
{
    int l, o;
    if (!sock_option(level, name, &l, &o)) {
        errno = ENOPROTOOPT;
        return -1;
    }
    const int r = getsockopt(fd, l, o, value, n);
    if (!r && l == SOL_SOCKET && o == SO_ERROR && value) {
        const int saved = errno;
        errno = *(int *)value;
        linux_net_errno();
        *(int *)value = errno;
        errno = saved;
    }
    return r;
}
static int linux_shutdown(int fd, int how) { return shutdown(fd, how); } /* SHUT_RD/WR/RDWR are the same */

/* --- C++ ------------------------------------------------------------------------------------------------------------ */

static void *cxx_new(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        pokopia_mods_trace("a mod ran out of memory (operator new)");
        abort();
    }
    return p;
}
static void cxx_delete(void *p) { free(p); }
static void cxx_delete_sized(void *p, size_t n) { (void)n; free(p); }
static void *cxx_new_aligned(size_t n, size_t align)
{
    void *p = NULL;
    if (posix_memalign(&p, align < sizeof(void *) ? sizeof(void *) : align, n ? n : 1)) {
        pokopia_mods_trace("a mod ran out of memory (aligned operator new)");
        abort();
    }
    return p;
}
static void cxx_delete_aligned(void *p, size_t align) { (void)align; free(p); }
static void cxx_delete_sized_aligned(void *p, size_t n, size_t align) { (void)n; (void)align; free(p); }
static int cxx_atexit(void (*fn)(void *), void *arg, void *dso) { (void)fn; (void)arg; (void)dso; return 0; } /* mods never unload */
static int cxx_guard_acquire(uint64_t *guard)
{
    /* one thread runs the initializer: byte 0 set when done, byte 1 while in progress */
    uint8_t *g = (uint8_t *)guard;
    for (;;) {
        if (__atomic_load_n(&g[0], __ATOMIC_ACQUIRE))
            return 0;
        uint8_t idle = 0;
        if (__atomic_compare_exchange_n(&g[1], &idle, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 1;
        sceKernelUsleep(50);
    }
}
static void cxx_guard_release(uint64_t *guard)
{
    uint8_t *g = (uint8_t *)guard;
    __atomic_store_n(&g[0], 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g[1], 0, __ATOMIC_RELEASE);
}
static void cxx_guard_abort(uint64_t *guard) { __atomic_store_n(&((uint8_t *)guard)[1], 0, __ATOMIC_RELEASE); }
static void cxx_pure_virtual(void)
{
    pokopia_mods_trace("a mod called a pure virtual function");
    abort();
}
static void cxx_throw(void)
{
    pokopia_mods_trace("a mod threw a C++ exception, which mods cannot here");
    abort();
}

/* --- the table ----------------------------------------------------------------------------------------------------- */

static const struct {
    const char *name;
    void *address;
} imports[] = {
#define SAME(f) {#f, (void *)f}
#define AS(n, f) {n, (void *)f}
    /* memory and strings */
    SAME(memset), SAME(memcpy), SAME(memmove), SAME(memcmp), SAME(memchr), AS("bcmp", memcmp), SAME(strlen),
    SAME(strnlen), SAME(strcmp), SAME(strncmp), SAME(strchr), SAME(strrchr), SAME(strstr), SAME(strcpy), SAME(strncpy),
    SAME(strcat), SAME(strncat), SAME(strdup), SAME(strndup), SAME(strtok), SAME(strtok_r), SAME(strspn), SAME(strcspn),
    SAME(strpbrk), SAME(strcasecmp), SAME(strncasecmp), SAME(strerror), SAME(strcoll), SAME(stpcpy),
    /* numbers */
    SAME(strtol), SAME(strtoul), SAME(strtoll), SAME(strtoull), SAME(strtod), SAME(strtof), SAME(atoi), SAME(atol),
    SAME(atoll), SAME(atof), SAME(abs), SAME(labs), SAME(llabs), SAME(rand), SAME(srand), SAME(qsort), SAME(bsearch),
    AS("__isoc23_strtol", strtol), AS("__isoc23_strtoul", strtoul), AS("__isoc23_strtoll", strtoll),
    AS("__isoc23_strtoull", strtoull), AS("__strtol_internal", strtol),
    /* formatting */
    SAME(snprintf), SAME(vsnprintf), SAME(sprintf), SAME(vsprintf), SAME(sscanf), SAME(vsscanf),
    AS("__isoc99_sscanf", sscanf), AS("__isoc99_vsscanf", vsscanf), AS("__isoc23_sscanf", sscanf),
    AS("__isoc23_vsscanf", vsscanf), AS("__isoc99_fscanf", fscanf), AS("__isoc23_fscanf", fscanf), SAME(fscanf),
    AS("__snprintf_chk", linux_snprintf_chk), AS("__vsnprintf_chk", linux_vsnprintf_chk),
    AS("__sprintf_chk", linux_sprintf_chk), AS("__vsprintf_chk", linux_vsprintf_chk),
    AS("__fprintf_chk", linux_fprintf_chk), AS("__vfprintf_chk", linux_vfprintf_chk),
    AS("__printf_chk", linux_printf_chk), AS("__memcpy_chk", linux_memcpy_chk), AS("__memmove_chk", linux_memmove_chk),
    AS("__memset_chk", linux_memset_chk), AS("__strcpy_chk", linux_strcpy_chk), AS("__strncpy_chk", linux_strncpy_chk),
    AS("__strcat_chk", linux_strcat_chk), AS("__strncat_chk", linux_strncat_chk), AS("__chk_fail", linux_chk_fail),
    /* memory */
    SAME(malloc), SAME(calloc), SAME(realloc), SAME(free), SAME(posix_memalign),
    AS("malloc_usable_size", linux_malloc_usable_size), AS("aligned_alloc", linux_aligned_alloc),
    /* maths */
    SAME(sin), SAME(cos), SAME(tan), SAME(asin), SAME(acos), SAME(atan), SAME(atan2), SAME(sqrt), SAME(pow), SAME(exp),
    SAME(log), SAME(log10), SAME(log2), SAME(exp2), SAME(fmod), SAME(floor), SAME(ceil), SAME(round), SAME(trunc),
    SAME(fabs), SAME(hypot), SAME(fmin), SAME(fmax), SAME(ldexp), SAME(frexp), SAME(modf), SAME(lround), SAME(llround),
    SAME(sinf), SAME(cosf), SAME(tanf), SAME(asinf), SAME(acosf), SAME(atanf), SAME(atan2f), SAME(sqrtf), SAME(powf),
    SAME(expf), SAME(logf), SAME(fmodf), SAME(floorf), SAME(ceilf), SAME(roundf), SAME(truncf), SAME(fabsf),
    SAME(hypotf), SAME(fminf), SAME(fmaxf), SAME(lroundf), SAME(tanhf), SAME(sinhf), SAME(coshf), SAME(acosh),
    SAME(asinh), SAME(atanh), SAME(cbrt), SAME(cosh), SAME(sinh), SAME(tanh), SAME(expm1), SAME(log1p), SAME(lrint),
    SAME(lrintf), SAME(rint), SAME(rintf), SAME(nearbyint), SAME(scalbn), SAME(scalbnf), SAME(cbrtf), SAME(log1pf),
    SAME(expm1f), SAME(copysign), SAME(copysignf), SAME(fma), SAME(fmaf), SAME(remainder), SAME(nan), SAME(nanf), AS("sincos", linux_sincos), AS("sincosf", linux_sincosf),
    /* ctype */
    SAME(toupper), SAME(tolower), SAME(isalpha), SAME(isdigit), SAME(isalnum), SAME(isspace), SAME(isupper),
    SAME(islower), SAME(isxdigit), SAME(isprint), SAME(ispunct), SAME(isgraph), SAME(iscntrl),
    AS("__ctype_b_loc", linux_ctype_b_loc), AS("__ctype_tolower_loc", linux_ctype_tolower_loc),
    AS("__ctype_toupper_loc", linux_ctype_toupper_loc),
    /* stdio */
    SAME(fopen), SAME(fclose), SAME(fread), SAME(fwrite), SAME(fgets), SAME(fputs), SAME(fputc), SAME(fgetc), SAME(fseek),
    SAME(ftell), SAME(fflush), SAME(feof), SAME(ferror), SAME(clearerr), SAME(rewind), SAME(fprintf), SAME(vfprintf),
    SAME(printf), SAME(vprintf), SAME(puts), SAME(putchar), SAME(getc), SAME(putc), SAME(ungetc), SAME(setvbuf),
    AS("fopen64", fopen), AS("fseeko", fseeko), AS("ftello", ftello), AS("fseeko64", fseeko), AS("ftello64", ftello),
    SAME(perror), SAME(fdopen), AS("fileno", linux_fileno), AS("__fread_chk", linux_fread_chk),
    AS("getdelim", linux_getdelim), AS("__getdelim", linux_getdelim), AS("getline", linux_getline), AS("mkstemp", linux_mkstemp), AS("stdin", &linux_stdin), AS("stdout", &linux_stdout), AS("stderr", &linux_stderr),
    /* files */
    AS("open", linux_open), AS("open64", linux_open), SAME(close), SAME(read), SAME(write), SAME(lseek),
    AS("lseek64", lseek), SAME(pread), SAME(pwrite), SAME(fsync), SAME(ftruncate), SAME(unlink), SAME(remove),
    SAME(rename), SAME(mkdir), SAME(rmdir), AS("access", pokopia_data_access), SAME(getcwd), SAME(chdir), AS("fcntl", linux_fcntl),
    AS("stat", linux_stat), AS("stat64", linux_stat), AS("lstat", linux_lstat), AS("lstat64", linux_lstat),
    AS("fstat", linux_fstat), AS("fstat64", linux_fstat), AS("__xstat", linux_xstat), AS("__xstat64", linux_xstat),
    AS("__lxstat", linux_lxstat), AS("__lxstat64", linux_lxstat), AS("__fxstat", linux_fxstat),
    AS("__fxstat64", linux_fxstat), AS("opendir", linux_opendir), AS("readdir", linux_readdir),
    AS("readdir64", linux_readdir), AS("closedir", linux_closedir), AS("readlink", linux_readlink),
    /* time */
    AS("clock_gettime", linux_clock_gettime), SAME(time), SAME(gettimeofday), SAME(localtime), SAME(localtime_r),
    SAME(gmtime), SAME(gmtime_r), SAME(mktime), AS("timegm", linux_timegm), SAME(strftime), SAME(difftime), SAME(clock),
    AS("sleep", linux_sleep), AS("usleep", linux_usleep), AS("nanosleep", linux_nanosleep),
    /* threads */
    AS("pthread_create", linux_pthread_create), SAME(pthread_join), AS("pthread_tryjoin_np", linux_pthread_tryjoin_np),
    SAME(pthread_detach), SAME(pthread_self),
    SAME(pthread_equal), SAME(pthread_exit), SAME(pthread_mutex_lock), SAME(pthread_mutex_trylock),
    SAME(pthread_mutex_unlock), SAME(pthread_mutex_destroy), AS("pthread_mutex_init", linux_mutex_init),
    AS("pthread_mutexattr_init", linux_mutexattr_init), AS("pthread_mutexattr_destroy", linux_mutexattr_destroy),
    AS("pthread_mutexattr_settype", linux_mutexattr_settype), AS("pthread_mutexattr_gettype", linux_mutexattr_gettype),
    AS("pthread_cond_init", linux_cond_init), SAME(pthread_cond_destroy), SAME(pthread_cond_wait),
    SAME(pthread_cond_timedwait), SAME(pthread_cond_signal), SAME(pthread_cond_broadcast),
    AS("pthread_condattr_init", linux_condattr_init), AS("pthread_condattr_destroy", linux_condattr_destroy),
    AS("pthread_condattr_setclock", linux_condattr_setclock), AS("pthread_once", linux_pthread_once),
    SAME(pthread_key_create), SAME(pthread_key_delete), SAME(pthread_getspecific), SAME(pthread_setspecific),
    SAME(pthread_attr_init), SAME(pthread_attr_destroy), SAME(pthread_attr_setstacksize),
    SAME(pthread_attr_setdetachstate), SAME(pthread_rwlock_init), SAME(pthread_rwlock_destroy),
    SAME(pthread_rwlock_rdlock), SAME(pthread_rwlock_wrlock), SAME(pthread_rwlock_unlock), SAME(sched_yield),
    /* sockets */
    AS("socket", linux_socket), AS("connect", linux_connect), AS("bind", linux_bind), AS("accept", linux_accept),
    SAME(listen), AS("send", linux_send), AS("recv", linux_recv), AS("sendto", linux_sendto),
    AS("recvfrom", linux_recvfrom), AS("setsockopt", linux_setsockopt), AS("getsockopt", linux_getsockopt),
    AS("shutdown", linux_shutdown), SAME(poll), SAME(htons), SAME(htonl), SAME(ntohs), SAME(ntohl), SAME(inet_pton),
    SAME(inet_ntop),
    /* the process */
    SAME(getpid), SAME(abort), SAME(exit), AS("getenv", linux_getenv), AS("secure_getenv", linux_getenv),
    AS("__errno_location", linux_errno_location), AS("__isthreaded", &linux_isthreaded),
    AS("__stack_chk_fail", linux_stack_chk_fail), AS("__stack_chk_guard", &linux_stack_guard),
    AS("__assert_fail", linux_assert_fail),
    AS("__tls_get_addr", pokopia_mod_tls_get_addr),
    /* C++ */
    AS("_Znwm", cxx_new), AS("_Znam", cxx_new), AS("_ZnwmRKSt9nothrow_t", cxx_new), AS("_ZnamRKSt9nothrow_t", cxx_new),
    AS("_ZdlPv", cxx_delete), AS("_ZdaPv", cxx_delete), AS("_ZdlPvm", cxx_delete_sized), AS("_ZdaPvm", cxx_delete_sized),
    AS("_ZnwmSt11align_val_t", cxx_new_aligned), AS("_ZnamSt11align_val_t", cxx_new_aligned),
    AS("_ZdlPvSt11align_val_t", cxx_delete_aligned), AS("_ZdaPvSt11align_val_t", cxx_delete_aligned),
    AS("_ZdlPvmSt11align_val_t", cxx_delete_sized_aligned), AS("_ZdaPvmSt11align_val_t", cxx_delete_sized_aligned),
    AS("__cxa_atexit", cxx_atexit), AS("__cxa_guard_acquire", cxx_guard_acquire),
    AS("__cxa_guard_release", cxx_guard_release), AS("__cxa_guard_abort", cxx_guard_abort),
    AS("__cxa_pure_virtual", cxx_pure_virtual), AS("__cxa_deleted_virtual", cxx_pure_virtual),
    AS("__cxa_throw", cxx_throw), AS("__cxa_allocate_exception", cxx_throw), AS("__cxa_rethrow", cxx_throw),
    AS("_ZSt9terminatev", cxx_throw), AS("_ZSt17__throw_bad_allocv", cxx_throw),
    AS("_ZSt20__throw_length_errorPKc", cxx_throw), AS("_ZSt24__throw_out_of_range_fmtPKcz", cxx_throw),
    AS("_ZSt20__throw_out_of_rangePKc", cxx_throw), AS("_ZSt19__throw_logic_errorPKc", cxx_throw),
    AS("_ZSt28__throw_bad_array_new_lengthv", cxx_throw), AS("_ZSt25__throw_bad_function_callv", cxx_throw),
    AS("_ZSt21__throw_bad_optional_accessv", cxx_throw), AS("_ZSt16__throw_bad_castv", cxx_throw),
    AS("_ZSt20__throw_system_errori", cxx_throw), AS("_ZSt21__throw_runtime_errorPKc", cxx_throw),
    AS("_ZSt24__throw_invalid_argumentPKc", cxx_throw),
#undef SAME
#undef AS
};

void *pokopia_mod_libc(const char *name)
{
    static bool ready;
    if (!ready) {
        ready = true;
        ctype_tables();
        linux_stdin = stdin;
        linux_stdout = stdout;
        linux_stderr = stderr;
        for (size_t i = 0; i < sizeof imports / sizeof imports[0]; ++i)
            if (!imports[i].address) /* a function the PS5's libc only declares */
                pokopia_mods_trace("C library: %s is missing on this system", imports[i].name);
    }
    for (size_t i = 0; i < sizeof imports / sizeof imports[0]; ++i)
        if (!strcmp(imports[i].name, name))
            return imports[i].address;
    return NULL;
}
#endif
