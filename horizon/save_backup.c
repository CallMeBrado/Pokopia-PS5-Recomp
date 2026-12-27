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

/* A new backup's name, the time now; a second or more later when that one is taken (a start can make two at once). */
static bool new_name(char name[HZN_BACKUP_NAME])
{
    char path[PATH_ROOM];
    time_t clock = time(NULL);
    for (int i = 0; i < 10; ++i, ++clock) {
        struct tm when;
        if (!gmtime_r(&clock, &when) || !strftime(name, HZN_BACKUP_NAME, "%Y-%m-%d_%H-%M-%S", &when))
            return false;
        snprintf(path, sizeof path, "%s/backups/%s", save_root, name);
        if (!exists(path))
            return true;
    }
    return false;
}

static const char meanwhile[] = "the game saved meanwhile", have_it[] = "there is one of this save";
static char have_name[HZN_BACKUP_NAME]; /* that one */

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
        if (same_player_file(path, account)) {
            snprintf(have_name, sizeof have_name, "%s", names[i]);
            return have_it;
        }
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
    if (!new_name(name)) {
        remove_folder(partial, 0);
        return "no clock";
    }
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

/* The save that is about to be replaced stays: as a backup, or in before-restore when it is damaged. When there is a
 * backup of it already, that one becomes the newest: an old one would be thinned out (prune) by the next backup, which
 * starts right after this. Not the one `asked` for, which is about to be put in place. */
static bool keep_current(const char *asked)
{
    char aside[PATH_ROOM];
    snprintf(aside, sizeof aside, "%s/before-restore", save_root);
    remove_folder(aside, 0);
    if (!hzn_save_folder_whole(account))
        return copy_folder(account, aside, 0);
    const char *const why = make_backup();
    if (why == have_it && (!asked || strcmp(asked, have_name))) {
        char old[PATH_ROOM], now[PATH_ROOM], name[HZN_BACKUP_NAME];
        if (!new_name(name))
            return false;
        snprintf(old, sizeof old, "%s/backups/%s", save_root, have_name);
        snprintf(now, sizeof now, "%s/backups/%s", save_root, name);
        return !rename(old, now);
    }
    return !*why || why == have_it || !strcmp(why, "no save yet");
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
        /* Not pruned here: the one asked for must still be there. */
        if (!keep_current(name))
            result = "the current save could not be copied, so nothing was changed";
        else
            result = hzn_save_replace(save_root, uid_hi, uid_lo, from) ? "failed" : "done";
    }
    unlink(request);
    if (backup_log)
        fprintf(backup_log, "Save restore %s: %s\n", name, result);
}

/* --- a save from an emulator ------------------------------------------------------------------------------------- */

static const char *import_base = "/data"; /* the test's own folder there */
static const struct {
    const char *name, *saves, *profiles;
} emulators[] = {
    /* /data/mariachii/save/<title id>/ for the first player, profiles/<number>/save/ for the others */
    {"Mariachii", "mariachii/save", "mariachii/profiles"},
    /* Eden's: save/0000000000000000/<user id>/<title id>/ */
    {"ProsperoEden", "prosperoeden/user/nand/user/save", NULL},
};
static const char *const save_folders[] = {"G00", "S00", "B00", "E00"}; /* E00 since game 3.0.0 */
static unsigned game_version;
static char import_said[200];
static int import_offer;

static bool player_header(const char *folder, HznFoundSave *save)
{
    char path[PATH_ROOM];
    unsigned char head[0x14];
    struct stat info;
    if (snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", folder) >= (int)sizeof path)
        return false;
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    const bool ok = !fstat(fd, &info) && S_ISREG(info.st_mode) && read(fd, head, sizeof head) == (ssize_t)sizeof head &&
                    !memcmp(head, "\x87\x76\x22\x31", 4);
    close(fd);
    if (ok) {
        save->played = info.st_mtime;
        save->version = head[4] | (unsigned)head[5] << 8;
    }
    return ok;
}

/* Folders below `folder` that hold a Pokopia save; `left` bounds the folders looked at. */
static void look_in(const char *folder, const char *from, int depth, unsigned *left, HznFoundSave *found, unsigned *count)
{
    if (*count >= HZN_IMPORTS_LISTED || !*left)
        return;
    --*left;
    if (player_header(folder, &found[*count])) {
        if ((size_t)snprintf(found[*count].folder, sizeof found->folder, "%s", folder) < sizeof found->folder) {
            snprintf(found[*count].from, sizeof found->from, "%s", from);
            ++*count;
        }
        return;
    }
    errno = 0;
    DIR *dir = depth < 5 ? opendir(folder) : NULL;
    static bool said;
    if (!dir && errno && errno != ENOENT && backup_log && !said) { /* else it would look like there is no save */
        said = true;
        fprintf(backup_log, "Save import: %s can't be read (error %d)\n", folder, errno);
    }
    for (struct dirent *item; dir && (item = readdir(dir));) {
        char below[PATH_ROOM];
        struct stat info;
        if (item->d_name[0] == '.' ||
            snprintf(below, sizeof below, "%s/%s", folder, item->d_name) >= (int)sizeof below || stat(below, &info) ||
            !S_ISDIR(info.st_mode))
            continue;
        look_in(below, from, depth + 1, left, found, count);
    }
    if (dir)
        closedir(dir);
}

static int last_played_first(const void *a, const void *b)
{
    const time_t x = ((const HznFoundSave *)a)->played, y = ((const HznFoundSave *)b)->played;
    return x < y ? 1 : x > y ? -1 : 0;
}

static unsigned look_for_saves(HznFoundSave *found)
{
    unsigned count = 0;
    for (size_t i = 0; i < sizeof emulators / sizeof emulators[0]; ++i) {
        char path[PATH_ROOM], from[sizeof found->from];
        unsigned left = 2000;
        snprintf(path, sizeof path, "%s/%s", import_base, emulators[i].saves);
        look_in(path, emulators[i].name, 0, &left, found, &count);
        if (!emulators[i].profiles)
            continue;
        snprintf(path, sizeof path, "%s/%s", import_base, emulators[i].profiles);
        DIR *dir = opendir(path);
        for (struct dirent *item; dir && (item = readdir(dir));) {
            if (item->d_name[0] == '.' || strlen(item->d_name) > 8)
                continue;
            snprintf(path, sizeof path, "%s/%s/%.8s/save", import_base, emulators[i].profiles, item->d_name);
            snprintf(from, sizeof from, "%s profile %.8s", emulators[i].name, item->d_name);
            look_in(path, from, 0, &left, found, &count);
        }
        if (dir)
            closedir(dir);
    }
    qsort(found, count, sizeof *found, last_played_first);
    return count;
}

unsigned hzn_save_import_list(HznFoundSave found[HZN_IMPORTS_LISTED])
{
    static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; /* the menu asks on the pad's thread and the drawing one */
    static HznFoundSave known[HZN_IMPORTS_LISTED];
    static unsigned count;
    static time_t looked;
    pthread_mutex_lock(&mutex);
    const time_t now = time(NULL);
    if (!looked || now - looked >= 5 || now < looked) {
        count = look_for_saves(known);
        looked = now;
    }
    memcpy(found, known, count * sizeof *found);
    const unsigned n = count;
    pthread_mutex_unlock(&mutex);
    return n;
}

void hzn_save_import_when(const HznFoundSave *save, char *out, size_t room)
{
    struct tm local;
    if (!localtime_r(&save->played, &local) || !strftime(out, room, "%b %d, %H:%M", &local))
        snprintf(out, room, "-");
}

void hzn_save_import_game(const char *version)
{
    game_version = !version ? 0 : !strncmp(version, "2.0.1", 5) ? 381 : !strncmp(version, "3.0.0", 5) ? 600 : 0;
}

/* A game can't read a save made by a newer one. */
static bool too_new(unsigned version, char *why, size_t room)
{
    if (!game_version || version <= game_version)
        return false;
    snprintf(why, room, "That save is from %s, and this is Pokopia %s. Update your game files first.",
             version == 600 ? "Pokopia 3.0.0" : "a newer Pokopia", game_version == 600 ? "3.0.0" : "2.0.1");
    return true;
}

void hzn_save_import_cancel(const char *root)
{
    char path[PATH_ROOM];
    /* first the note that it is complete */
    snprintf(path, sizeof path, "%s/import/from.txt", root);
    unlink(path);
    snprintf(path, sizeof path, "%s/import", root);
    remove_folder(path, 0);
}

bool hzn_save_import_request(const char *root, const HznFoundSave *save, char *why, size_t room)
{
    char path[PATH_ROOM], to[PATH_ROOM];
    HznFoundSave now;
    why[0] = '\0';
    if (too_new(save->version, why, room))
        return false;
    hzn_save_import_cancel(root);
    snprintf(path, sizeof path, "%s/import", root);
    bool ok = !mkdir(path, 0777) || errno == EEXIST;
    chmod(path, 0777);
    snprintf(path, sizeof path, "%s/import/save", root);
    ok = ok && (!mkdir(path, 0777) || errno == EEXIST);
    chmod(path, 0777);
    for (size_t i = 0; ok && i < sizeof save_folders / sizeof save_folders[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", save->folder, save_folders[i]);
        snprintf(to, sizeof to, "%s/import/save/%s", root, save_folders[i]);
        if (is_folder(path))
            ok = copy_folder(path, to, 1);
    }
    snprintf(to, sizeof to, "%s/import/save", root);
    if (!ok) {
        snprintf(why, room, "The save from %s could not be copied.", save->from);
    } else if (!player_header(to, &now) || !hzn_save_folder_whole(to)) {
        snprintf(why, room, "The save from %s is damaged, so it was not copied.", save->from);
        ok = false;
    }
    if (ok) { /* only now does the next start use it */
        snprintf(path, sizeof path, "%s/import/from.txt", root);
        FILE *file = fopen(path, "w");
        ok = file && fprintf(file, "%s\n", save->from) > 0;
        if (file && fclose(file))
            ok = false;
        if (!ok)
            snprintf(why, room, "The save could not be copied: the save folder can't be written.");
    }
    if (!ok)
        hzn_save_import_cancel(root);
    return ok;
}

static void import_requested(uint64_t uid_hi, uint64_t uid_lo)
{
    char path[PATH_ROOM], from[sizeof ((HznFoundSave *)0)->from] = {0};
    HznFoundSave save;
    snprintf(path, sizeof path, "%s/import/from.txt", save_root);
    FILE *file = fopen(path, "r");
    if (!file)
        return;
    const bool read = fgets(from, sizeof from, file) != NULL;
    fclose(file);
    from[strcspn(from, "\r\n")] = '\0';
    snprintf(path, sizeof path, "%s/import/save", save_root);
    if (!read || !player_header(path, &save) || !hzn_save_folder_whole(path))
        snprintf(import_said, sizeof import_said, "The emulator's save could not be read, so nothing was changed.");
    else if (too_new(save.version, import_said, sizeof import_said))
        ;
    else if (hzn_save_ensure_account(save_root, uid_hi, uid_lo) ||
             hzn_save_open_account(save_root, uid_hi, uid_lo, account) || !keep_current(NULL))
        snprintf(import_said, sizeof import_said, "Your current save could not be backed up, so nothing was changed.");
    else if (hzn_save_replace(save_root, uid_hi, uid_lo, path))
        snprintf(import_said, sizeof import_said, "The save from %s could not be put in place.", from);
    else
        snprintf(import_said, sizeof import_said, "Your save from %s is ready.", from);
    hzn_save_import_cancel(save_root);
    if (backup_log)
        fprintf(backup_log, "Save import (%s, version %u): %s\n", from, save.version, import_said);
}

bool hzn_save_import_result(char *out, size_t room)
{
    if (!import_said[0])
        return false;
    snprintf(out, room, "%s", import_said);
    import_said[0] = '\0';
    return true;
}

static void offer_import(void)
{
    char path[PATH_ROOM];
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", account);
    if (account[0] && exists(path))
        return;
    snprintf(path, sizeof path, "%s/import-declined.txt", save_root);
    if (!exists(path))
        __atomic_store_n(&import_offer, 1, __ATOMIC_RELEASE);
}

bool hzn_save_import_offer(HznFoundSave *save)
{
    if (!__atomic_exchange_n(&import_offer, 0, __ATOMIC_ACQ_REL))
        return false;
    HznFoundSave found[HZN_IMPORTS_LISTED];
    const unsigned count = hzn_save_import_list(found);
    for (unsigned i = 0; i < count; ++i)
        if (!game_version || found[i].version <= game_version) {
            *save = found[i];
            return true;
        }
    return false;
}

void hzn_save_import_decline(void)
{
    char path[PATH_ROOM];
    snprintf(path, sizeof path, "%s/import-declined.txt", save_root);
    FILE *file = fopen(path, "w");
    if (file)
        fclose(file);
}

void hzn_save_backup_start(const char *root, uint64_t uid_hi, uint64_t uid_lo, FILE *log)
{
    backup_log = log;
    hzn_save_log = log;
    snprintf(save_root, sizeof save_root, "%s", root);
    const bool none = hzn_save_open_account(root, uid_hi, uid_lo, account) != 0; /* finishes a commit cut off, too */
    import_requested(uid_hi, uid_lo);
    offer_import();
    if (none && hzn_save_open_account(root, uid_hi, uid_lo, account))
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
