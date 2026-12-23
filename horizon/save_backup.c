/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "save_backup.h"
#include "save_store.h"

#ifndef _WIN32
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* zlib's, from the graphics toolkit's library (its headers are not on the include path; as in shader_cache.c) */
extern int uncompress(unsigned char *dest, unsigned long *dest_len, const unsigned char *source, unsigned long source_len);

enum { PATH_ROOM = 1024, COPY_BUFFER = 1 << 20, INTERVAL_S = 30 * 60, KEEP_NEWEST = 3, KEEP_DAYS = 4 };

static char save_root[HZN_SAVE_PATH_MAX], account[HZN_SAVE_PATH_MAX];
static FILE *backup_log;
static time_t last_backup;
static int running, damaged;

static bool exists(const char *path)
{
    struct stat info;
    return stat(path, &info) == 0;
}

static bool is_folder(const char *path)
{
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

static bool copy_file(const char *from, const char *to)
{
    char *buffer = malloc(COPY_BUFFER);
    const int in = buffer ? open(from, O_RDONLY) : -1;
    const int out = in >= 0 ? open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666) : -1;
    bool ok = out >= 0;
    while (ok) {
        const ssize_t got = read(in, buffer, COPY_BUFFER);
        if (got <= 0) {
            ok = got == 0;
            break;
        }
        for (ssize_t done = 0; ok && done < got;) {
            const ssize_t put = write(out, buffer + done, (size_t)(got - done));
            ok = put > 0;
            done += ok ? put : 0;
        }
    }
    ok = ok && fsync(out) == 0;
    if (in >= 0)
        close(in);
    if (out >= 0 && close(out))
        ok = false;
    free(buffer);
    chmod(to, 0666);
    return ok;
}

static bool copy_folder(const char *from, const char *to, int depth)
{
    if (depth > 4 || (mkdir(to, 0777) && errno != EEXIST))
        return false;
    chmod(to, 0777);
    DIR *dir = opendir(from);
    if (!dir)
        return false;
    bool ok = true;
    for (struct dirent *item; ok && (item = readdir(dir));) {
        if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, ".."))
            continue;
        char a[PATH_ROOM], b[PATH_ROOM];
        ok = snprintf(a, sizeof a, "%s/%s", from, item->d_name) < (int)sizeof a &&
             snprintf(b, sizeof b, "%s/%s", to, item->d_name) < (int)sizeof b &&
             (is_folder(a) ? copy_folder(a, b, depth + 1) : copy_file(a, b));
    }
    closedir(dir);
    return ok;
}

static void remove_folder(const char *path, int depth)
{
    DIR *dir = depth > 4 ? NULL : opendir(path);
    if (!dir)
        return;
    for (struct dirent *item; (item = readdir(dir));) {
        char below[PATH_ROOM];
        if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, "..") ||
            snprintf(below, sizeof below, "%s/%s", path, item->d_name) >= (int)sizeof below)
            continue;
        if (is_folder(below))
            remove_folder(below, depth + 1);
        else
            unlink(below);
    }
    closedir(dir);
    rmdir(path);
}

static unsigned char *read_file(const char *path, size_t *size)
{
    *size = 0;
    struct stat info;
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;
    unsigned char *data = fstat(fd, &info) || info.st_size <= 0 || info.st_size > (64 << 20)
                              ? NULL : malloc((size_t)info.st_size);
    while (data && *size < (size_t)info.st_size) {
        const ssize_t got = read(fd, data + *size, (size_t)info.st_size - *size);
        if (got <= 0) {
            free(data);
            data = NULL;
            break;
        }
        *size += (size_t)got;
    }
    close(fd);
    return data;
}

/* CMNDAT.BIN: the length of the save at 0x10, then at 0x130 a zlib stream with its checksum. The file can be longer
 * than the save in it. Anything laid out otherwise is not judged. */
bool hzn_save_folder_whole(const char *folder)
{
    char path[PATH_ROOM];
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", folder);
    size_t size;
    unsigned char *data = read_file(path, &size);
    if (!data)
        return true; /* a new save */
    static const unsigned char magic[4] = {0x87, 0x76, 0x22, 0x31};
    enum { START = 0x130 };
    bool whole = true;
    if (size > START + 2 && !memcmp(data, magic, 4) && data[START] == 0x78) {
        const size_t length = data[0x10] | data[0x11] << 8 | data[0x12] << 16 | (size_t)data[0x13] << 24;
        /* About 4.7 MB unpacked. uncompress fails with -5 when the room is too small or the data ends early, so only a
         * wrong checksum or bad data (-3) counts, besides a file shorter than its save. */
        whole = length <= size;
        unsigned long room = 32u << 20;
        unsigned char *out = whole ? malloc(room) : NULL;
        if (out)
            whole = uncompress(out, &room, data + START, size - START) != -3;
        free(out);
    }
    free(data);
    return whole;
}

static bool name_ok(const char *name) /* 2026-12-22_21-05-33 */
{
    static const char form[] = "dddd-dd-dd_dd-dd-dd";
    for (size_t i = 0; i < sizeof form; ++i)
        if (form[i] == 'd' ? name[i] < '0' || name[i] > '9' : name[i] != form[i])
            return false;
    return true;
}

static int newest_first(const void *a, const void *b) { return strcmp(b, a); }

static unsigned list(char names[][HZN_BACKUP_NAME], unsigned room)
{
    char path[PATH_ROOM];
    snprintf(path, sizeof path, "%s/backups", save_root);
    DIR *dir = save_root[0] ? opendir(path) : NULL;
    unsigned count = 0;
    for (struct dirent *item; dir && count < room && (item = readdir(dir));)
        if (name_ok(item->d_name))
            snprintf(names[count++], HZN_BACKUP_NAME, "%s", item->d_name);
    if (dir)
        closedir(dir);
    qsort(names, count, HZN_BACKUP_NAME, newest_first);
    return count;
}

unsigned hzn_save_backup_list(char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME])
{
    return list(names, HZN_BACKUPS_LISTED);
}

static void prune(void)
{
    static char names[64][HZN_BACKUP_NAME];
    const unsigned count = list(names, 64);
    unsigned days = 0;
    for (unsigned i = KEEP_NEWEST; i < count; ++i) {
        if (strncmp(names[i], names[i - 1], 10) && days < KEEP_DAYS) { /* the newest of its day */
            ++days;
            continue;
        }
        char path[PATH_ROOM];
        snprintf(path, sizeof path, "%s/backups/%s", save_root, names[i]);
        remove_folder(path, 0);
    }
}

static bool same_player_file(const char *a, const char *b)
{
    char path[PATH_ROOM];
    size_t size_a, size_b;
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", a);
    unsigned char *data_a = read_file(path, &size_a);
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", b);
    unsigned char *data_b = read_file(path, &size_b);
    const bool same = data_a && data_b && size_a == size_b && !memcmp(data_a, data_b, size_a);
    free(data_a);
    free(data_b);
    return same;
}

static const char meanwhile[] = "the game saved meanwhile", have_it[] = "there is one of this save";

/* "" on success, else why there is no new backup. */
static const char *make_backup(void)
{
    char path[PATH_ROOM], partial[PATH_ROOM], final[PATH_ROOM], name[HZN_BACKUP_NAME];
    static char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME];
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", account);
    if (!exists(path))
        return "no save yet";
    const unsigned commits = hzn_save_commits();
    if (commits & 1)
        return meanwhile;
    if (!hzn_save_folder_whole(account)) {
        __atomic_store_n(&damaged, 1, __ATOMIC_RELEASE);
        return "the save's player file is damaged";
    }
    const unsigned count = list(names, HZN_BACKUPS_LISTED);
    for (unsigned i = 0; i < count; ++i) {
        snprintf(path, sizeof path, "%s/backups/%s", save_root, names[i]);
        if (same_player_file(path, account))
            return have_it;
    }
    snprintf(path, sizeof path, "%s/backups", save_root);
    mkdir(path, 0777);
    chmod(path, 0777);
    snprintf(partial, sizeof partial, "%s/backups/partial", save_root);
    remove_folder(partial, 0);
    if (!copy_folder(account, partial, 0)) {
        remove_folder(partial, 0);
        return "the save could not be copied";
    }
    if (commits != hzn_save_commits()) { /* a mix of two saves */
        remove_folder(partial, 0);
        return meanwhile;
    }
    const time_t now = time(NULL);
    struct tm when;
    if (!gmtime_r(&now, &when) || !strftime(name, sizeof name, "%Y-%m-%d_%H-%M-%S", &when))
        return "no clock";
    snprintf(final, sizeof final, "%s/backups/%s", save_root, name);
    if (rename(partial, final)) {
        remove_folder(partial, 0);
        return "it could not be put in place";
    }
    return "";
}

static void *backup_main(void *unused)
{
    (void)unused;
    const char *const why = make_backup();
    if (!*why)
        prune();
    if (backup_log) {
        fprintf(backup_log, "Save backup: %s\n", *why ? why : "made");
        fflush(backup_log);
    }
    /* a copy the game saved over is tried again after the next save */
    if (why == meanwhile)
        __atomic_store_n(&last_backup, (time_t)0, __ATOMIC_RELEASE);
    __atomic_store_n(&running, 0, __ATOMIC_RELEASE);
    return NULL;
}

static void begin(void)
{
    if (__atomic_exchange_n(&running, 1, __ATOMIC_ACQ_REL))
        return;
    __atomic_store_n(&last_backup, time(NULL), __ATOMIC_RELEASE);
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attr, backup_main, NULL))
        __atomic_store_n(&running, 0, __ATOMIC_RELEASE);
    pthread_attr_destroy(&attr);
}

static void restore(uint64_t uid_hi, uint64_t uid_lo)
{
    char request[PATH_ROOM], from[PATH_ROOM], name[HZN_BACKUP_NAME] = {0};
    snprintf(request, sizeof request, "%s/restore.txt", save_root);
    FILE *file = fopen(request, "r");
    if (!file)
        return;
    const bool read = fgets(name, sizeof name, file) != NULL;
    fclose(file);
    name[strcspn(name, "\r\n")] = '\0';
    const char *result = "no such backup";
    snprintf(from, sizeof from, "%s/backups/%s", save_root, name);
    if (read && name_ok(name) && is_folder(from)) {
        /* The save replaced stays too: as a backup, or in before-restore when it is damaged. Not pruned here: the one
         * asked for must still be there. */
        char aside[PATH_ROOM];
        snprintf(aside, sizeof aside, "%s/before-restore", save_root);
        remove_folder(aside, 0);
        const bool whole = hzn_save_folder_whole(account);
        const char *const why = whole ? make_backup() : "";
        if (whole ? *why && why != have_it && strcmp(why, "no save yet")
                  : !copy_folder(account, aside, 0))
            result = "the current save could not be copied, so nothing was changed";
        else
            result = hzn_save_replace(save_root, uid_hi, uid_lo, from) ? "failed" : "done";
    }
    unlink(request);
    if (backup_log)
        fprintf(backup_log, "Save restore %s: %s\n", name, result);
}

void hzn_save_backup_start(const char *root, uint64_t uid_hi, uint64_t uid_lo, FILE *log)
{
    backup_log = log;
    hzn_save_log = log;
    snprintf(save_root, sizeof save_root, "%s", root);
    if (hzn_save_open_account(root, uid_hi, uid_lo, account)) /* finishes a commit that was cut off, too */
        return; /* no save yet; account is its path all the same */
    restore(uid_hi, uid_lo);
    begin();
}

void hzn_save_backup_commit(void)
{
    if (save_root[0] && account[0] &&
        time(NULL) - __atomic_load_n(&last_backup, __ATOMIC_ACQUIRE) >= INTERVAL_S)
        begin();
}

void hzn_save_backup_label(const char *name, char *out, size_t room)
{
    struct tm when = {0}, local;
    if (!name_ok(name)) {
        snprintf(out, room, "-");
        return;
    }
    when.tm_year = atoi(name) - 1900;
    when.tm_mon = atoi(name + 5) - 1;
    when.tm_mday = atoi(name + 8);
    /* Days since 1970 by hand: timegm is not everywhere. */
    int y = when.tm_year + 1900, m = when.tm_mon + 1;
    y -= m <= 2;
    const int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + when.tm_mday - 1;
    const long days = era * 146097L + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    const time_t utc = (time_t)days * 86400 + atoi(name + 11) * 3600 + atoi(name + 14) * 60 + atoi(name + 17);
    if (!localtime_r(&utc, &local) || !strftime(out, room, "%b %d, %H:%M", &local))
        snprintf(out, room, "%s", name);
}

bool hzn_save_backup_request(const char *name)
{
    char path[PATH_ROOM];
    if (!save_root[0] || !name_ok(name))
        return false;
    snprintf(path, sizeof path, "%s/restore.txt", save_root);
    FILE *file = fopen(path, "w");
    if (!file)
        return false;
    const bool written = fprintf(file, "%s\n", name) > 0;
    return fclose(file) == 0 && written;
}

bool hzn_save_backup_damaged(void) { return __atomic_exchange_n(&damaged, 0, __ATOMIC_ACQ_REL) != 0; }
#endif
