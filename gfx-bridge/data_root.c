/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "data_root.h"

#define CONSOLE_ROOT "/data/pokopia"
#define TITLE_ROOT "/app0/pokopia-data"
#define TITLE_IN_USE TITLE_ROOT "/in-use.txt" /* the title's folder is the one in use while this is there */
#define SWITCH_REQUEST CONSOLE_ROOT "/data-folder.req" /* "title" or "console": switch at the next start */
/* read by the restart payload (ps5/relaunch/main.c), which runs outside the title */
#define RELAUNCH_REQUEST CONSOLE_ROOT "/relaunch.req"

FILE *__real_fopen(const char *path, const char *mode);
int __real_open(const char *path, int flags, ...);
int __real_mkdir(const char *path, mode_t mode);
int __real_rename(const char *from, const char *to);
int __real_remove(const char *path);
int __real_unlink(const char *path);
int __real_rmdir(const char *path);
int __real_stat(const char *path, struct stat *out);
int __real_chmod(const char *path, mode_t mode);
int __real_truncate(const char *path, off_t length);
char *__real_realpath(const char *path, char *out);
/* opendir is the graphics toolkit's own (ps5_opendir), which opens the folder with open: redirected there */

/* hidden: the PS5 title format has no exports */
#pragma GCC visibility push(hidden)
FILE *__wrap_fopen(const char *path, const char *mode);
int __wrap_open(const char *path, int flags, ...);
int __wrap_mkdir(const char *path, mode_t mode);
int __wrap_rename(const char *from, const char *to);
int __wrap_remove(const char *path);
int __wrap_unlink(const char *path);
int __wrap_rmdir(const char *path);
int __wrap_stat(const char *path, struct stat *out);
int __wrap_chmod(const char *path, mode_t mode);
int __wrap_truncate(const char *path, off_t length);
char *__wrap_realpath(const char *path, char *out);
#pragma GCC visibility pop

static bool in_title;
/* Large folders are not copied: each stays where it is until the player moves it. */
static struct { const char *name; bool on_console; } large[] = {{"game", false}, {"romfs", false}, {"shaders", false}};
static char init_line[200], notice[300];

static bool exists(const char *path)
{
    struct stat info;
    return __real_stat(path, &info) == 0;
}

/* path, or where it is in the title's folder (written to buffer). */
static const char *located(const char *path, char *buffer, size_t size)
{
    enum { ROOT = sizeof CONSOLE_ROOT - 1 };
    if (!in_title || !path || strncmp(path, CONSOLE_ROOT, ROOT) || (path[ROOT] && path[ROOT] != '/') ||
        !strcmp(path, RELAUNCH_REQUEST) || !strcmp(path, SWITCH_REQUEST))
        return path;
    const char *rest = path + ROOT;
    for (size_t i = 0; i < sizeof large / sizeof large[0]; ++i) {
        const size_t n = strlen(large[i].name);
        if (large[i].on_console && rest[0] == '/' && !strncmp(rest + 1, large[i].name, n) &&
            (!rest[n + 1] || rest[n + 1] == '/'))
            return path;
    }
    const int length = snprintf(buffer, size, "%s%s", TITLE_ROOT, rest);
    return length > 0 && (size_t)length < size ? buffer : path;
}

enum { PATH_ROOM = 1024 };
#define LOCATED(path) located((path), (char[PATH_ROOM]){0}, PATH_ROOM)

FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (in_title && path && !strcmp(path, RELAUNCH_REQUEST))
        __real_mkdir(CONSOLE_ROOT, 0777); /* this console may never have had one */
    return __real_fopen(LOCATED(path), mode);
}
int __wrap_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    return __real_open(LOCATED(path), flags, mode);
}
int __wrap_mkdir(const char *path, mode_t mode) { return __real_mkdir(LOCATED(path), mode); }
int __wrap_rename(const char *from, const char *to) { return __real_rename(LOCATED(from), LOCATED(to)); }
int __wrap_remove(const char *path) { return __real_remove(LOCATED(path)); }
int __wrap_unlink(const char *path) { return __real_unlink(LOCATED(path)); }
int __wrap_rmdir(const char *path) { return __real_rmdir(LOCATED(path)); }
int __wrap_stat(const char *path, struct stat *out) { return __real_stat(LOCATED(path), out); }
int pokopia_data_lstat(const char *path, struct stat *out) { return (lstat)(LOCATED(path), out); }
int pokopia_data_access(const char *path, int mode) { return (access)(LOCATED(path), mode); }
int __wrap_chmod(const char *path, mode_t mode) { return __real_chmod(LOCATED(path), mode); }
int __wrap_truncate(const char *path, off_t length) { return __real_truncate(LOCATED(path), length); }
char *__wrap_realpath(const char *path, char *out) { return __real_realpath(LOCATED(path), out); }

/* --- switching: copies, so what was there stays as a backup --- */
/* Plain descriptors: the SDK's ferror and feof read the FILE wrongly while the process has one thread, as here. */
static bool copy_file(const char *from, const char *to)
{
    static char buffer[1 << 16];
    const int in = __real_open(from, O_RDONLY);
    const int out = in >= 0 ? __real_open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666) : -1;
    bool ok = out >= 0;
    while (ok) {
        const ssize_t n = read(in, buffer, sizeof buffer);
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        for (ssize_t done = 0; ok && done < n;) {
            const ssize_t put = write(out, buffer + done, (size_t)(n - done));
            ok = put > 0;
            done += put;
        }
    }
    struct stat a, b;
    ok = ok && fstat(in, &a) == 0 && fstat(out, &b) == 0 && a.st_size == b.st_size && fsync(out) == 0;
    const int error = errno; /* for the message */
    if (in >= 0)
        close(in);
    if (out >= 0 && close(out) != 0)
        ok = false;
    else if (!ok)
        errno = error;
    if (ok)
        __real_chmod(to, 0666); /* FTP apps can reach it too */
    return ok;
}

static bool copy_any(const char *from, const char *to, int depth)
{
    struct stat info;
    if (__real_stat(from, &info))
        return false;
    if (!S_ISDIR(info.st_mode))
        return copy_file(from, to);
    if (depth > 12 || (__real_mkdir(to, 0777) && errno != EEXIST))
        return false;
    __real_chmod(to, 0777);
    DIR *dir = opendir(from);
    if (!dir)
        return false;
    bool ok = true;
    struct dirent *entry;
    while (ok && (entry = readdir(dir))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        char a[PATH_ROOM], b[PATH_ROOM];
        ok = (size_t)snprintf(a, sizeof a, "%s/%s", from, entry->d_name) < sizeof a &&
             (size_t)snprintf(b, sizeof b, "%s/%s", to, entry->d_name) < sizeof b && copy_any(a, b, depth + 1);
    }
    closedir(dir);
    return ok;
}

/* A staging folder of ours after a copy that failed. */
static void remove_staged(const char *path, int depth)
{
    struct stat info;
    if (depth > 13 || __real_stat(path, &info))
        return;
    if (!S_ISDIR(info.st_mode)) {
        __real_unlink(path);
        return;
    }
    DIR *dir = opendir(path);
    struct dirent *entry;
    while (dir && (entry = readdir(dir))) {
        char below[PATH_ROOM];
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..") &&
            (size_t)snprintf(below, sizeof below, "%s/%s", path, entry->d_name) < sizeof below)
            remove_staged(below, depth + 1);
    }
    if (dir)
        closedir(dir);
    __real_rmdir(path);
}

/* Everything of the player's but the large folders above, the logs and the debug files. */
static const char *const copied[] = {
    "save-r40", "port-settings.ini", "mods", "mods-config", "aoc", "dlc", "Lossless.dll", "framegen.fgw", "screenshots",
    "install-id.txt", "linkplay-uid.txt", "save-request.txt", "telemetry-server.txt", "render-resolution.txt",
};

/* Copies each into <to>/moving first and puts them in place only when all are there; what they replace goes to
 * <to>/replaced-N. On a failure the folder in use stays the one it was. */
static bool copy_data(const char *from, const char *to, char *why, size_t room)
{
    char staged[PATH_ROOM], replaced[PATH_ROOM], a[PATH_ROOM], b[PATH_ROOM];
    __real_mkdir(to, 0777);
    __real_chmod(to, 0777);
    snprintf(staged, sizeof staged, "%s/moving", to);
    remove_staged(staged, 0); /* one a start left when it was cut off: only ever a copy */
    for (int n = 1;; ++n) {
        snprintf(replaced, sizeof replaced, "%s/replaced-%d", to, n);
        if (!exists(replaced))
            break;
    }
    if (__real_mkdir(staged, 0777)) {
        snprintf(why, room, "the folder can't be written (error %d)", errno);
        return false;
    }
    __real_chmod(staged, 0777);
    enum { ITEMS = sizeof copied / sizeof copied[0] };
    for (size_t i = 0; i < ITEMS; ++i) {
        snprintf(a, sizeof a, "%s/%s", from, copied[i]);
        snprintf(b, sizeof b, "%s/%s", staged, copied[i]);
        if (exists(a) && !copy_any(a, b, 0)) {
            snprintf(why, room, "%s could not be copied (error %d; is the drive full?)", copied[i], errno);
            remove_staged(staged, 0);
            return false;
        }
    }
    for (size_t i = 0; i < ITEMS; ++i) {
        snprintf(a, sizeof a, "%s/%s", staged, copied[i]);
        snprintf(b, sizeof b, "%s/%s", to, copied[i]);
        if (exists(b)) {
            char old[PATH_ROOM];
            __real_mkdir(replaced, 0777);
            __real_chmod(replaced, 0777);
            snprintf(old, sizeof old, "%s/%s", replaced, copied[i]);
            if (__real_rename(b, old)) {
                snprintf(why, room, "the old %s could not be set aside (error %d)", copied[i], errno);
                return false;
            }
        }
        if (exists(a) && __real_rename(a, b)) {
            snprintf(why, room, "%s could not be put in place (error %d)", copied[i], errno);
            return false;
        }
    }
    __real_rmdir(staged);
    return true;
}

static bool write_line(const char *path, const char *text)
{
    FILE *file = __real_fopen(path, "w");
    if (!file)
        return false;
    const bool ok = fputs(text, file) >= 0;
    return fclose(file) == 0 && ok;
}

void pokopia_data_root_init(void)
{
    bool title = exists(TITLE_IN_USE);
    char wanted[16] = "", why[160] = "";
    FILE *request = __real_fopen(SWITCH_REQUEST, "r");
    if (request) {
        if (!fgets(wanted, sizeof wanted, request))
            wanted[0] = '\0';
        fclose(request);
        __real_remove(SWITCH_REQUEST); /* before the copy: one that goes wrong is not tried again on every start */
        const bool to_title = !strncmp(wanted, "title", 5), to_console = !strncmp(wanted, "console", 7);
        if ((to_title && !title) || (to_console && title)) {
            bool ok = copy_data(title ? TITLE_ROOT : CONSOLE_ROOT, title ? CONSOLE_ROOT : TITLE_ROOT, why, sizeof why);
            if (ok && to_title)
                ok = write_line(TITLE_IN_USE, "Pokopia PS5 keeps its data in this folder. Change it in the game: Port "
                                              "settings > System > Data folder.\n");
            else if (ok)
                ok = __real_remove(TITLE_IN_USE) == 0;
            if (ok)
                title = to_title;
            else if (!why[0])
                snprintf(why, sizeof why, "the switch could not be noted (error %d)", errno);
            if (ok)
                snprintf(notice, sizeof notice, "Your saves, settings and mods are now in %s.",
                         title ? "the game's folder (pokopia-data)" : CONSOLE_ROOT);
            else
                snprintf(notice, sizeof notice, "The data folder was not changed: %s.", why);
        }
    }
    if (title)
        for (size_t i = 0; i < sizeof large / sizeof large[0]; ++i) {
            char here[PATH_ROOM], console[PATH_ROOM];
            snprintf(here, sizeof here, "%s/%s", TITLE_ROOT, large[i].name);
            snprintf(console, sizeof console, "%s/%s", CONSOLE_ROOT, large[i].name);
            large[i].on_console = !exists(here) && exists(console);
        }
    in_title = title;
    snprintf(init_line, sizeof init_line, "Data folder: %s%s%s%s%s%s", title ? TITLE_ROOT : CONSOLE_ROOT,
             large[0].on_console ? "; game files on the console" : "", large[2].on_console ? "; shaders on the console" : "",
             wanted[0] ? "; switch asked for" : "", why[0] ? ", failed: " : "", why);
}

void pokopia_data_root_log(FILE *log)
{
    if (log)
        fprintf(log, "%s\n", init_line);
}

const char *pokopia_data_root_notice(void) { return notice[0] ? notice : NULL; }
bool pokopia_data_in_title(void) { return in_title; }

bool pokopia_data_switch(char *why, size_t room)
{
    if (!in_title) {
        const char *probe = TITLE_ROOT "/write-test.tmp";
        __real_mkdir(TITLE_ROOT, 0777);
        __real_chmod(TITLE_ROOT, 0777);
        if (!write_line(probe, "test\n")) {
            snprintf(why, room, "The game's folder can't be written to (error %d), so the data stays in %s.", errno,
                     CONSOLE_ROOT);
            return false;
        }
        __real_remove(probe);
    }
    __real_mkdir(CONSOLE_ROOT, 0777);
    __real_chmod(CONSOLE_ROOT, 0777);
    if (!write_line(SWITCH_REQUEST, in_title ? "console\n" : "title\n")) {
        snprintf(why, room, "The change could not be saved (error %d).", errno);
        return false;
    }
    return true;
}
