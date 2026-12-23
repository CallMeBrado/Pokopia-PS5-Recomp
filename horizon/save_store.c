/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#define _CRT_SECURE_NO_WARNINGS
#include "save_store.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../gfx-bridge/data_root.h"
#endif

enum {
    FS_PATH_NOT_FOUND = 0x202,
    FS_PATH_ALREADY_EXISTS = 0x402,
    FS_GENERIC_FAILURE = 0x3e802,
    FS_TARGET_NOT_FOUND = 0x7d402,
    FS_OUT_OF_RANGE = 0x177a02,
    FS_INVALID_ARGUMENT = 0x2ee202,
    FS_NO_APPEND = 0x307202,
};

typedef enum { NODE_ERROR, NODE_MISSING, NODE_DIRECTORY, NODE_FILE } SaveNode;
enum { SAVE_ENTRY_PATH_MAX = HZN_SAVE_PATH_MAX + 0x301 };

static SaveNode node(const char *path)
{
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? NODE_MISSING : NODE_ERROR;
    }
    if (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))
        return NODE_ERROR;
    return attrs & FILE_ATTRIBUTE_DIRECTORY ? NODE_DIRECTORY : NODE_FILE;
#elif defined(__PROSPERO__)
    /* PS5 run 5: the account save root was never created, so node() reported
     * something other than "missing" for it. Use stat() (no symlinks under
     * /data here) and record the first unexpected failure of each call. */
    struct stat status;
    if (stat(path, &status)) {
        const int stat_errno = errno;
        static int reported;
        if (stat_errno != ENOENT && !reported) {
            reported = 1;
            struct stat link_status;
            const int lstat_result = lstat(path, &link_status);
            const int lstat_errno = lstat_result ? errno : 0;
            FILE *diag = fopen("/data/pokopia/ps5-save-diag.txt", "a");
            if (diag) {
                fprintf(diag, "node(%s): stat errno=%d lstat result=%d errno=%d\n", path, stat_errno,
                        lstat_result, lstat_errno);
                fclose(diag);
            }
        }
        errno = stat_errno;
        return stat_errno == ENOENT ? NODE_MISSING : NODE_ERROR;
    }
    if (S_ISDIR(status.st_mode))
        return NODE_DIRECTORY;
    return S_ISREG(status.st_mode) ? NODE_FILE : NODE_ERROR;
#else
    struct stat status;
    if (lstat(path, &status))
        return errno == ENOENT ? NODE_MISSING : NODE_ERROR;
    if (S_ISDIR(status.st_mode))
        return NODE_DIRECTORY;
    return S_ISREG(status.st_mode) ? NODE_FILE : NODE_ERROR;
#endif
}

static int ensure_dir(const char *path)
{
    if (node(path) == NODE_MISSING) {
#ifdef _WIN32
        CreateDirectoryA(path, NULL);
#else
        mkdir(path, 0700);
#endif
    }
    return node(path) == NODE_DIRECTORY;
}

static int publish_meta(const char *path, const char *bytes, size_t length)
{
    SaveNode old = node(path);
    if (old != NODE_MISSING)
        return old == NODE_FILE;
    char temporary[HZN_SAVE_PATH_MAX + 28];
#ifdef _WIN32
    unsigned long pid = GetCurrentProcessId();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    for (unsigned suffix = 0; suffix < 16; ++suffix) {
        int name_length = snprintf(temporary, sizeof temporary, "%s.tmp-%lu-%u", path, pid, suffix);
        if (name_length < 0 || (size_t)name_length >= sizeof temporary)
            return 0;
#ifdef _WIN32
        HANDLE file = CreateFileA(temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS)
                continue;
            return 0;
        }
        DWORD done = 0;
        int written = WriteFile(file, bytes, (DWORD)length, &done, NULL) && done == length &&
                      FlushFileBuffers(file);
        if (!CloseHandle(file))
            written = 0;
        if (written && MoveFileExA(temporary, path, MOVEFILE_WRITE_THROUGH))
            return 1;
        DeleteFileA(temporary);
#else
        int file = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (file < 0) {
            if (errno == EEXIST)
                continue;
            return 0;
        }
        size_t offset = 0;
        while (offset < length) {
            ssize_t done = write(file, bytes + offset, length - offset);
            if (done < 0 && errno == EINTR)
                continue;
            if (done <= 0)
                break;
            offset += (size_t)done;
        }
        int written = offset == length && !fsync(file);
        if (close(file))
            written = 0;
        /* Applet and FSP dispatch are serialized in the single title process. */
        if (written && node(path) == NODE_MISSING && !rename(temporary, path))
            return 1;
        unlink(temporary);
#endif
        return node(path) == NODE_FILE;
    }
    return 0;
}

static void put_word(uint8_t *out, uint64_t word)
{
    for (unsigned i = 0; i < 8; ++i)
        out[i] = (uint8_t)(word >> (8 * i));
}

static void hex(char *out, const uint8_t *bytes, size_t count)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < count; ++i) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[2 * count] = '\0';
}

#ifndef _WIN32
static bool prepare(const char *root, const char *live);
#endif

static uint32_t account(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                        char path[HZN_SAVE_PATH_MAX], int create)
{
    if (!root || !*root || (!uid_hi && !uid_lo) || !path)
        return FS_INVALID_ARGUMENT;
    size_t length = strlen(root);
    if (length >= HZN_SAVE_PATH_MAX - sizeof "/account/00000000000000000000000000000000.meta" ||
        root[length - 1] == '/' || root[length - 1] == '\\')
        return FS_INVALID_ARGUMENT;
    uint8_t attr[64] = {0};
    put_word(attr, HZN_SAVE_TITLE_ID);
    put_word(attr + 8, uid_hi);
    put_word(attr + 16, uid_lo);
    attr[32] = 1;  /* Account save data. */
    char uid[33], parent[HZN_SAVE_PATH_MAX], meta[HZN_SAVE_PATH_MAX];
    hex(uid, attr + 8, 16);
    snprintf(parent, sizeof parent, "%s/account", root);
    snprintf(path, HZN_SAVE_PATH_MAX, "%s/%s", parent, uid);
    snprintf(meta, sizeof meta, "%s.meta", path);
#ifndef _WIN32
    if (!prepare(root, path))
        return FS_GENERIC_FAILURE;
#endif
    if (!create) {
        SaveNode root_type = node(root);
        SaveNode parent_type = root_type == NODE_DIRECTORY ? node(parent) : root_type;
        if (parent_type == NODE_MISSING)
            return FS_TARGET_NOT_FOUND;
        if (parent_type != NODE_DIRECTORY)
            return FS_GENERIC_FAILURE;
        SaveNode data = node(path), metadata = node(meta);
        if ((data != NODE_DIRECTORY && data != NODE_MISSING) ||
            (metadata != NODE_FILE && metadata != NODE_MISSING))
            return FS_GENERIC_FAILURE;
        return data == NODE_DIRECTORY && metadata == NODE_FILE ? 0 : FS_TARGET_NOT_FOUND;
    }
    if (!ensure_dir(root) || !ensure_dir(parent) || !ensure_dir(path))
        return FS_GENERIC_FAILURE;
    char attr_hex[129], contents[224];
    hex(attr_hex, attr, sizeof attr);
    int size = snprintf(contents, sizeof contents,
                        "size=%" PRId64 "\njournal=%" PRId64 "\nowner=400a3a01ee4c000\nattr=%s\n",
                        HZN_SAVE_ACCOUNT_DATA_LIMIT, HZN_SAVE_ACCOUNT_JOURNAL_LIMIT, attr_hex);
    return size > 0 && (size_t)size < sizeof contents && publish_meta(meta, contents, (size_t)size)
         ? 0 : FS_GENERIC_FAILURE;
}

uint32_t hzn_save_ensure_account(const char *root, uint64_t uid_hi, uint64_t uid_lo)
{
    char path[HZN_SAVE_PATH_MAX];
    return account(root, uid_hi, uid_lo, path, 1);
}

uint32_t hzn_save_open_account(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                               char path[HZN_SAVE_PATH_MAX])
{
    return account(root, uid_hi, uid_lo, path, 0);
}

static uint32_t open_regular_file(const char *path, FILE **stream, uint32_t not_found, bool write)
{
#ifdef _WIN32
    const DWORD access = GENERIC_READ | (write ? GENERIC_WRITE : 0);
    const DWORD flags = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT |
                        (write ? FILE_FLAG_WRITE_THROUGH : 0);
    HANDLE file = CreateFileA(path, access, FILE_SHARE_READ, NULL, OPEN_EXISTING, flags, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
             ? not_found : FS_GENERIC_FAILURE;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))) {
        CloseHandle(file);
        return FS_GENERIC_FAILURE;
    }
    int fd = _open_osfhandle((intptr_t)file, (write ? _O_RDWR : _O_RDONLY) | _O_BINARY);
    if (fd < 0) {
        CloseHandle(file);
        return FS_GENERIC_FAILURE;
    }
    *stream = _fdopen(fd, write ? "r+b" : "rb");
    if (!*stream)
        _close(fd);
#else
    /* No O_SYNC: a file opened for writing is a staged copy, synced when it is committed. */
    int fd = open(path, (write ? O_RDWR : O_RDONLY) | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return errno == ENOENT ? not_found : FS_GENERIC_FAILURE;
    struct stat status;
    if (!fstat(fd, &status) && S_ISREG(status.st_mode))
        *stream = fdopen(fd, write ? "r+b" : "rb");
    if (!*stream)
        close(fd);
#endif
    return *stream ? 0 : FS_GENERIC_FAILURE;
}

static bool parse_quota(const char *value, int64_t *quota)
{
    if (*value < '0' || *value > '9')
        return false;
    errno = 0;
    char *end;
    const long long parsed = strtoll(value, &end, 10);
    if (errno || parsed < 0 || (*end && strcmp(end, "\n") && strcmp(end, "\r\n")))
        return false;
    *quota = parsed;
    return true;
}

uint32_t hzn_save_account_size(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                               int64_t *normal, int64_t *journal)
{
    if (!normal || !journal)
        return FS_INVALID_ARGUMENT;
    char path[HZN_SAVE_PATH_MAX], meta[HZN_SAVE_PATH_MAX + sizeof ".meta"];
    uint32_t result = hzn_save_open_account(root, uid_hi, uid_lo, path);
    if (result)
        return result;
    snprintf(meta, sizeof meta, "%s.meta", path);
    FILE *stream = NULL;
    result = open_regular_file(meta, &stream, FS_TARGET_NOT_FOUND, false);
    if (result)
        return result;

    char line[224];
    int64_t quotas[2];
    unsigned seen = 0;
    while (fgets(line, sizeof line, stream)) {
        if (!strchr(line, '\n') && !feof(stream)) {
            result = FS_GENERIC_FAILURE;
            break;
        }
        unsigned field;
        size_t prefix;
        if (!strncmp(line, "size=", 5)) {
            field = 0;
            prefix = 5;
        } else if (!strncmp(line, "journal=", 8)) {
            field = 1;
            prefix = 8;
        } else {
            continue;
        }
        if ((seen & (1u << field)) || !parse_quota(line + prefix, &quotas[field])) {
            result = FS_GENERIC_FAILURE;
            break;
        }
        seen |= 1u << field;
    }
    if (ferror(stream) || seen != 3)
        result = FS_GENERIC_FAILURE;
    if (fclose(stream))
        result = FS_GENERIC_FAILURE;
    if (!result) {
        *normal = quotas[0];
        *journal = quotas[1];
    }
    return result;
}

FILE *hzn_save_log;
static uint32_t stage_generation = 1;
static unsigned stage_commits;

uint32_t hzn_save_generation(void) { return stage_generation; }
unsigned hzn_save_commits(void) { return __atomic_load_n(&stage_commits, __ATOMIC_ACQUIRE); }

#ifndef _WIN32
/* --- changes since the last commit (see save_store.h). Calls come from one thread at a time, as fsp.h says. --- */
typedef enum { STAGE_NEW, STAGE_PUT, STAGE_DELETE } StageState;
typedef struct {
    char guest[0x301];
    unsigned id; /* the copy is <root>/pending/<id> */
    StageState state;
} StagedFile;
enum { STAGE_FILES = 64, COPY_BUFFER = 1 << 20 };
static StagedFile staged_files[STAGE_FILES];
static unsigned staged_count, stage_next_id;
static char stage_root[HZN_SAVE_PATH_MAX]; /* the root prepared, "" before */
#define STAGE_FOLDER "/pending"
#define STAGE_RECORD "/pending/commit"

static bool remove_tree(char path[SAVE_ENTRY_PATH_MAX], bool keep);

static bool sync_directory(const char *path)
{
    const int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0)
        return false;
    const bool synced = fsync(fd) == 0;
    return close(fd) == 0 && synced;
}

static bool sync_parent(char *path)
{
    char *slash = strrchr(path, '/');
    if (!slash)
        return false;
    *slash = '\0';
    const bool synced = sync_directory(path);
    *slash = '/';
    return synced;
}

static void bump_generation(void) { ++stage_generation; }

static void stage_name(char out[SAVE_ENTRY_PATH_MAX], unsigned id)
{
    snprintf(out, SAVE_ENTRY_PATH_MAX, "%s" STAGE_FOLDER "/%u", stage_root, id);
}

static StagedFile *staged_find(const char *guest)
{
    for (unsigned i = 0; i < staged_count; ++i)
        if (!strcmp(staged_files[i].guest, guest))
            return &staged_files[i];
    return NULL;
}

/* What the game sees at a path: the staged file instead of the save's, or nothing for one deleted. */
static void staged_path(const char *guest, char path[SAVE_ENTRY_PATH_MAX], SaveNode *type)
{
    const StagedFile *entry = staged_find(guest);
    if (!entry)
        return;
    if (entry->state == STAGE_PUT) {
        stage_name(path, entry->id);
        *type = node(path);
    } else if (entry->state == STAGE_DELETE) {
        *type = NODE_MISSING;
    }
}

/* The file's entry, made (STAGE_NEW) when it has none. */
static StagedFile *stage_entry(const char *guest)
{
    StagedFile *entry = staged_find(guest);
    if (entry)
        return entry;
    if (staged_count == STAGE_FILES || strlen(guest) >= sizeof entry->guest || strchr(guest, '\n'))
        return NULL;
    char folder[SAVE_ENTRY_PATH_MAX];
    snprintf(folder, sizeof folder, "%s" STAGE_FOLDER, stage_root);
    if (!ensure_dir(folder))
        return NULL;
    chmod(folder, 0777); /* FTP apps can clear it, like the rest of the save folder */
    entry = &staged_files[staged_count++];
    *entry = (StagedFile){.id = stage_next_id++};
    snprintf(entry->guest, sizeof entry->guest, "%s", guest);
    return entry;
}

static void stage_drop(StagedFile *entry) { *entry = staged_files[--staged_count]; }

static bool copy_contents(const char *from, const char *to)
{
    char *buffer = malloc(COPY_BUFFER);
    const int in = buffer ? open(from, O_RDONLY | O_NOFOLLOW) : -1;
    const int out = in >= 0 ? open(to, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0666) : -1;
    bool ok = out >= 0;
    while (ok) {
        const ssize_t got = read(in, buffer, COPY_BUFFER);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0) {
            ok = got == 0;
            break;
        }
        for (ssize_t done = 0; ok && done < got;) {
            const ssize_t put = write(out, buffer + done, (size_t)(got - done));
            if (put < 0 && errno == EINTR)
                continue;
            ok = put > 0;
            done += ok ? put : 0;
        }
    }
    if (in >= 0)
        close(in);
    if (out >= 0 && close(out))
        ok = false;
    free(buffer);
    return ok;
}

/* Makes the staged copy of a file about to change, unless there is one; path becomes the copy's. */
static bool stage_file(const char *guest, char path[SAVE_ENTRY_PATH_MAX])
{
    StagedFile *entry = stage_entry(guest);
    if (!entry)
        return false;
    if (entry->state == STAGE_PUT)
        return true; /* path is the copy already (staged_path) */
    char copy[SAVE_ENTRY_PATH_MAX];
    stage_name(copy, entry->id);
    if (!copy_contents(path, copy)) {
        if (hzn_save_log) {
            fprintf(hzn_save_log, "Save: %s could not be staged (errno %d)\n", guest, errno);
            fflush(hzn_save_log);
        }
        unlink(copy);
        stage_drop(entry);
        return false;
    }
    entry->state = STAGE_PUT;
    bump_generation();
    memcpy(path, copy, sizeof copy);
    return true;
}

/* Empties <root>/pending, the record first: without it the rest means nothing. */
static void stage_discard(void)
{
    char path[SAVE_ENTRY_PATH_MAX];
    if (staged_count)
        bump_generation();
    staged_count = 0;
    snprintf(path, sizeof path, "%s" STAGE_RECORD, stage_root);
    unlink(path);
    snprintf(path, sizeof path, "%s" STAGE_FOLDER, stage_root);
    if (node(path) == NODE_DIRECTORY)
        remove_tree(path, true);
}

/* Moves the staged copies into place. Can be done again after being cut off: a copy that is gone was moved. */
static bool stage_apply(const char *live)
{
    for (unsigned i = 0; i < staged_count; ++i) {
        const StagedFile *entry = &staged_files[i];
        char to[SAVE_ENTRY_PATH_MAX], from[SAVE_ENTRY_PATH_MAX];
        if (snprintf(to, sizeof to, "%s%s", live, entry->guest) >= (int)sizeof to)
            return false;
        if (entry->state == STAGE_DELETE) {
            if (unlink(to) && errno != ENOENT)
                return false;
            continue;
        }
        stage_name(from, entry->id);
        if (node(from) == NODE_MISSING) {
            if (node(to) != NODE_FILE)
                return false;
            continue;
        }
        for (char *slash = to + strlen(live) + 1; (slash = strchr(slash, '/')); ++slash) {
            *slash = '\0';
            if (!ensure_dir(to))
                return false;
            *slash = '/';
        }
        if (rename(from, to)) {
            /* a drive whose file system does not replace files; the copy and the record are still there */
            if (unlink(to) || rename(from, to))
                return false;
        }
        chmod(to, 0666);
    }
    /* The folders' entries. Best effort: not every drive can sync a folder. */
    for (unsigned i = 0; i < staged_count; ++i) {
        char to[SAVE_ENTRY_PATH_MAX];
        if (snprintf(to, sizeof to, "%s%s", live, staged_files[i].guest) < (int)sizeof to)
            (void)sync_parent(to);
    }
    (void)sync_directory(live);
    return true;
}

static bool stage_commit(const char *live)
{
    if (!staged_count)
        return true;
    char path[SAVE_ENTRY_PATH_MAX], record[SAVE_ENTRY_PATH_MAX];
    size_t room = 16, used = 0;
    for (unsigned i = 0; i < staged_count; ++i) {
        room += strlen(staged_files[i].guest) + 32;
        if (staged_files[i].state != STAGE_PUT)
            continue;
        stage_name(path, staged_files[i].id);
        const int fd = open(path, O_RDWR | O_NOFOLLOW);
        const bool synced = fd >= 0 && fsync(fd) == 0;
        if (fd < 0 || close(fd) || !synced)
            return false;
    }
    char *text = malloc(room);
    if (!text)
        return false;
    for (unsigned i = 0; i < staged_count; ++i)
        used += (size_t)snprintf(text + used, room - used, "%s %u %s\n",
                                 staged_files[i].state == STAGE_PUT ? "put" : "delete", staged_files[i].id,
                                 staged_files[i].guest);
    used += (size_t)snprintf(text + used, room - used, "end\n");
    snprintf(path, sizeof path, "%s" STAGE_RECORD ".new", stage_root);
    snprintf(record, sizeof record, "%s" STAGE_RECORD, stage_root);
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0666);
    bool ok = fd >= 0 && write(fd, text, used) == (ssize_t)used && fsync(fd) == 0;
    if (fd >= 0 && close(fd))
        ok = false;
    free(text);
    (void)sync_parent(record); /* the copies' names are on the drive before the record is */
    if (!ok || rename(path, record))
        return false;
    (void)sync_parent(record);
    /* From here on the new save counts: a run cut off now has it finished by the next. */
    __atomic_add_fetch(&stage_commits, 1, __ATOMIC_ACQ_REL); /* odd: files are moving */
    const bool applied = stage_apply(live);
    __atomic_add_fetch(&stage_commits, 1, __ATOMIC_ACQ_REL);
    if (!applied) {
        stage_root[0] = '\0'; /* the next call tries again, from the record */
        staged_count = 0;
        bump_generation();
        return false;
    }
    stage_discard();
    return true;
}

/* Reads the record of a commit that was cut off into staged_files; false when there is none (or not a whole one). */
static bool stage_load(void)
{
    char path[SAVE_ENTRY_PATH_MAX], line[0x301 + 32];
    snprintf(path, sizeof path, "%s" STAGE_RECORD, stage_root);
    if (node(path) != NODE_FILE)
        return false;
    FILE *file = fopen(path, "rb");
    bool whole = false;
    while (file && !whole && fgets(line, sizeof line, file)) {
        char *end = strchr(line, '\n');
        if (!end)
            break;
        *end = '\0';
        if (!strcmp(line, "end")) {
            whole = true;
            break;
        }
        const bool put = !strncmp(line, "put ", 4);
        if ((!put && strncmp(line, "delete ", 7)) || staged_count == STAGE_FILES)
            break;
        char *guest;
        const unsigned long id = strtoul(line + (put ? 4 : 7), &guest, 10);
        if (guest[0] != ' ' || guest[1] != '/' || strstr(guest, "/..") || strlen(guest + 1) >= 0x301)
            break;
        StagedFile *entry = &staged_files[staged_count++];
        *entry = (StagedFile){.id = (unsigned)id, .state = put ? STAGE_PUT : STAGE_DELETE};
        snprintf(entry->guest, sizeof entry->guest, "%s", guest + 1);
    }
    if (file)
        fclose(file);
    if (!whole)
        staged_count = 0;
    return whole;
}

/* The first use of a save in a run: finishes a commit that was cut off, or drops changes that were not committed. */
static bool prepare(const char *root, const char *live)
{
    if (!strcmp(stage_root, root))
        return true;
    snprintf(stage_root, sizeof stage_root, "%s", root);
    staged_count = 0;
    bump_generation();
    char folder[SAVE_ENTRY_PATH_MAX];
    snprintf(folder, sizeof folder, "%s" STAGE_FOLDER, root);
    if (node(folder) != NODE_DIRECTORY)
        return true;
    if (stage_load()) {
        const bool finished = stage_apply(live);
        if (hzn_save_log) {
            fprintf(hzn_save_log, "Save: the last run was cut off while committing; %s\n",
                    finished ? "finished it" : "it could not be finished");
            fflush(hzn_save_log);
        }
        if (!finished) {
            stage_root[0] = '\0';
            staged_count = 0;
            return false;
        }
    }
    stage_discard();
    return true;
}

/* Every file below folder/below: staged as a copy, or as deleted when remove and not in keep. */
static bool stage_folder(const char *folder, const char *below, const char *keep, bool removing)
{
    char path[SAVE_ENTRY_PATH_MAX];
    if (snprintf(path, sizeof path, "%s%s", folder, below) >= (int)sizeof path)
        return false;
    DIR *dir = opendir(path);
    if (!dir)
        return false;
    bool ok = true;
    for (struct dirent *item; ok && (item = readdir(dir));) {
        if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, ".."))
            continue;
        char guest[0x301], other[SAVE_ENTRY_PATH_MAX];
        if (snprintf(guest, sizeof guest, "%s/%s", below, item->d_name) >= (int)sizeof guest ||
            snprintf(path, sizeof path, "%s%s", folder, guest) >= (int)sizeof path) {
            ok = false;
            break;
        }
        const SaveNode kind = node(path);
        if (kind == NODE_DIRECTORY) {
            ok = strlen(guest) < 64 && stage_folder(folder, guest, keep, removing);
        } else if (kind == NODE_FILE && removing) {
            snprintf(other, sizeof other, "%s%s", keep, guest);
            if (node(other) == NODE_FILE)
                continue;
            StagedFile *entry = stage_entry(guest);
            ok = entry != NULL;
            if (entry)
                entry->state = STAGE_DELETE;
        } else if (kind == NODE_FILE) {
            ok = stage_file(guest, path);
        } else {
            ok = false;
        }
    }
    closedir(dir);
    return ok;
}
#endif

static uint32_t resolve_entry(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                              const char *guest_path, char path[SAVE_ENTRY_PATH_MAX],
                              SaveNode *type, bool allow_missing_leaf)
{
    if (!guest_path || guest_path[0] != '/')
        return FS_INVALID_ARGUMENT;
    uint32_t result = hzn_save_open_account(root, uid_hi, uid_lo, path);
    if (result)
        return result == FS_TARGET_NOT_FOUND ? FS_PATH_NOT_FOUND : result;
    *type = NODE_DIRECTORY;
    size_t used = strlen(path);
    for (const char *part = guest_path + 1; *part;) {
        const char *separator = strchr(part, '/');
        size_t length = separator ? (size_t)(separator - part) : strlen(part);
        if (!length || length >= SAVE_ENTRY_PATH_MAX - used - 1 ||
            part[length - 1] == '.' || part[length - 1] == ' ' ||
            memchr(part, '\\', length) || memchr(part, ':', length))
            return FS_INVALID_ARGUMENT;
        path[used++] = '/';
        memcpy(path + used, part, length);
        used += length;
        path[used] = '\0';
        *type = node(path);
#ifndef _WIN32
        if (!separator)
            staged_path(guest_path, path, type);
#endif
        if (*type == NODE_ERROR)
            return FS_GENERIC_FAILURE;
        if (separator ? *type != NODE_DIRECTORY : (*type == NODE_MISSING && !allow_missing_leaf))
            return FS_PATH_NOT_FOUND;
        if (!separator)
            break;
        part = separator + 1;
        if (!*part)
            return FS_INVALID_ARGUMENT;
    }
    return 0;
}

uint32_t hzn_save_create_directory(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                                   const char *guest_path)
{
#ifndef _WIN32
    /* Not staged (the game does not use these while saving): what is staged goes first. */
    const uint32_t settled = hzn_save_commit(root, uid_hi, uid_lo);
    if (settled)
        return settled;
#endif
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &type, true);
    if (result)
        return result;
    if (type != NODE_MISSING)
        return FS_PATH_ALREADY_EXISTS;
#ifdef _WIN32
    if (CreateDirectoryA(path, NULL))
        return 0;
    const DWORD error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS)
        return FS_PATH_ALREADY_EXISTS;
    if (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND)
        return FS_PATH_NOT_FOUND;
#else
    if (!mkdir(path, 0700)) {
        if (sync_parent(path))
            return 0;
        rmdir(path);
        return FS_GENERIC_FAILURE;
    }
    if (errno == EEXIST)
        return FS_PATH_ALREADY_EXISTS;
    if (errno == ENOENT || errno == ENOTDIR)
        return FS_PATH_NOT_FOUND;
#endif
    return FS_GENERIC_FAILURE;
}

uint32_t hzn_save_create_file(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                              const char *guest_path, uint64_t size)
{
    if (size > INT64_MAX)
        return FS_OUT_OF_RANGE;
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &type, true);
    if (result)
        return result;
    if (type != NODE_MISSING)
        return FS_PATH_ALREADY_EXISTS;
    if (size) {
        uint64_t free_bytes;
        result = hzn_save_free_space(root, uid_hi, uid_lo, "/", &free_bytes);
        if (result)
            return result;
        if (size > free_bytes)
            return FS_GENERIC_FAILURE;
    }
#ifdef _WIN32
    HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS)
            return FS_PATH_ALREADY_EXISTS;
        if (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND)
            return FS_PATH_NOT_FOUND;
        return FS_GENERIC_FAILURE;
    }
    const LARGE_INTEGER end = {.QuadPart = (int64_t)size};
    const bool sized = !size || (SetFilePointerEx(file, end, NULL, FILE_BEGIN) && SetEndOfFile(file));
    const bool synced = sized && FlushFileBuffers(file);
    if (CloseHandle(file) && synced)
        return 0;
    DeleteFileA(path);
#else
    char staged[SAVE_ENTRY_PATH_MAX];
    StagedFile *entry = stage_entry(guest_path);
    if (!entry)
        return FS_GENERIC_FAILURE;
    stage_name(staged, entry->id);
    unlink(staged); /* never there; a leftover must not be taken for this file */
    int file = open(staged, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0666);
    const bool sized = file >= 0 && (!size || ftruncate(file, (off_t)size) == 0);
    if (file >= 0 && close(file) == 0 && sized) {
        entry->state = STAGE_PUT;
        bump_generation();
        return 0;
    }
    unlink(staged);
    if (entry->state == STAGE_NEW)
        stage_drop(entry);
#endif
    return FS_GENERIC_FAILURE;
}

uint32_t hzn_save_get_entry_type(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                                 const char *guest_path, uint32_t *type)
{
    if (!type)
        return FS_INVALID_ARGUMENT;
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode node_type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &node_type, false);
    if (!result)
        *type = node_type == NODE_DIRECTORY ? 0 : 1;
    return result;
}

static uint32_t open_save_file(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                               const char *guest_path, FILE **stream, bool write)
{
    if (!stream)
        return FS_INVALID_ARGUMENT;
    *stream = NULL;
    if (!guest_path || guest_path[0] != '/' || !guest_path[1])
        return FS_INVALID_ARGUMENT;
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode node_type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &node_type, false);
    if (result)
        return result;
    if (node_type != NODE_FILE)
        return FS_PATH_NOT_FOUND;
#ifndef _WIN32
    if (write && !stage_file(guest_path, path))
        return FS_GENERIC_FAILURE;
#endif
    return open_regular_file(path, stream, FS_PATH_NOT_FOUND, write);
}

uint32_t hzn_save_open_read(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                            const char *guest_path, FILE **stream)
{
    return open_save_file(root, uid_hi, uid_lo, guest_path, stream, false);
}

uint32_t hzn_save_open_write(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                             const char *guest_path, FILE **stream)
{
    return open_save_file(root, uid_hi, uid_lo, guest_path, stream, true);
}

uint32_t hzn_save_flush(FILE *stream)
{
    if (!stream)
        return FS_INVALID_ARGUMENT;
    if (fflush(stream))
        return FS_GENERIC_FAILURE;
#ifdef _WIN32
    return _commit(_fileno(stream)) == 0 ? 0 : FS_GENERIC_FAILURE;
#else
    return fsync(fileno(stream)) == 0 ? 0 : FS_GENERIC_FAILURE;
#endif
}

uint32_t hzn_save_write_file(const char *root, uint64_t uid_hi, uint64_t uid_lo, FILE *stream,
                             uint64_t offset, const void *data, size_t bytes, bool allow_append, bool flush)
{
    if (!stream || (!data && bytes))
        return FS_INVALID_ARGUMENT;
    if (offset > INT64_MAX || bytes > INT64_MAX - offset)
        return FS_OUT_OF_RANGE;

    clearerr(stream);
#ifdef _WIN32
    const int64_t length = _fseeki64(stream, 0, SEEK_END) ? -1 : _ftelli64(stream);
#else
    const int64_t length = fseeko(stream, 0, SEEK_END) ? -1 : ftello(stream);
#endif
    if (length < 0)
        return FS_GENERIC_FAILURE;
    const uint64_t end = offset + bytes;
    if (end > (uint64_t)length) {
        if (!allow_append)
            return FS_NO_APPEND;
        if (bytes) {
            uint64_t free_bytes;
            const uint32_t result = hzn_save_free_space(root, uid_hi, uid_lo, "/", &free_bytes);
            if (result)
                return result;
            if (end - (uint64_t)length > free_bytes)
                return FS_GENERIC_FAILURE;
        }
    }
    if (bytes) {
#ifdef _WIN32
        const int seek_error = _fseeki64(stream, (int64_t)offset, SEEK_SET);
#else
        const int seek_error = fseeko(stream, (off_t)offset, SEEK_SET);
#endif
        if (seek_error || fwrite(data, 1, bytes, stream) != bytes || fflush(stream))
            return FS_GENERIC_FAILURE;
    }
    return flush ? hzn_save_flush(stream) : 0;
}

enum { FS_DIRECTORY_NOT_EMPTY = 0x1002 };

uint32_t hzn_save_delete_file(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path)
{
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &type, false);
    if (result)
        return result;
    if (type != NODE_FILE)
        return FS_PATH_NOT_FOUND;
#ifdef _WIN32
    return DeleteFileA(path) ? 0 : FS_GENERIC_FAILURE;
#else
    StagedFile *entry = stage_entry(guest_path);
    if (!entry)
        return FS_GENERIC_FAILURE;
    char staged[SAVE_ENTRY_PATH_MAX];
    stage_name(staged, entry->id);
    unlink(staged);
    entry->state = STAGE_DELETE; /* harmless at the commit when the save never had the file */
    bump_generation();
    return 0;
#endif
}

/* Remove everything inside path (and path itself unless keep). */
static bool remove_tree(char path[SAVE_ENTRY_PATH_MAX], bool keep)
{
    const size_t used = strlen(path);
#ifdef _WIN32
    char pattern[SAVE_ENTRY_PATH_MAX + 2];
    snprintf(pattern, sizeof pattern, "%s/*", path);
    WIN32_FIND_DATAA entry;
    HANDLE find = FindFirstFileA(pattern, &entry);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const char *name = entry.cFileName;
            if (!strcmp(name, ".") || !strcmp(name, ".."))
                continue;
            const size_t length = strlen(name);
            if (used + 1 + length >= SAVE_ENTRY_PATH_MAX) {
                FindClose(find);
                return false;
            }
            path[used] = '/';
            memcpy(path + used + 1, name, length + 1);
            const bool ok = (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? remove_tree(path, false)
                                                                                : DeleteFileA(path) != 0;
            path[used] = '\0';
            if (!ok) {
                FindClose(find);
                return false;
            }
        } while (FindNextFileA(find, &entry));
        FindClose(find);
    }
    return keep || RemoveDirectoryA(path);
#else
    DIR *dir = opendir(path);
    if (!dir)
        return false;
    bool ok = true;
    for (struct dirent *entry; ok && (entry = readdir(dir));) {
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, ".."))
            continue;
        const size_t length = strlen(name);
        if (used + 1 + length >= SAVE_ENTRY_PATH_MAX) {
            ok = false;
            break;
        }
        path[used] = '/';
        memcpy(path + used + 1, name, length + 1);
        const SaveNode kind = node(path);
        ok = kind == NODE_DIRECTORY ? remove_tree(path, false) : kind == NODE_FILE ? unlink(path) == 0 : false;
        path[used] = '\0';
    }
    closedir(dir);
    return ok && (keep || rmdir(path) == 0);
#endif
}

uint32_t hzn_save_delete_directory(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                                   int how)
{
#ifndef _WIN32
    /* Not staged (the game does not use these while saving): what is staged goes first. */
    const uint32_t settled = hzn_save_commit(root, uid_hi, uid_lo);
    if (settled)
        return settled;
#endif
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &type, false);
    if (result)
        return result;
    if (type != NODE_DIRECTORY)
        return FS_PATH_NOT_FOUND;
    if (how == HZN_SAVE_DELETE_EMPTY) {
#ifdef _WIN32
        if (!RemoveDirectoryA(path))
            return GetLastError() == ERROR_DIR_NOT_EMPTY ? FS_DIRECTORY_NOT_EMPTY : FS_GENERIC_FAILURE;
        return 0;
#else
        if (rmdir(path))
            return errno == ENOTEMPTY || errno == EEXIST ? FS_DIRECTORY_NOT_EMPTY : FS_GENERIC_FAILURE;
        return sync_parent(path) ? 0 : FS_GENERIC_FAILURE;
#endif
    }
    if (!remove_tree(path, how == HZN_SAVE_DELETE_CONTENTS))
        return FS_GENERIC_FAILURE;
#ifndef _WIN32
    if (how == HZN_SAVE_DELETE_CONTENTS ? !sync_directory(path) : !sync_parent(path))
        return FS_GENERIC_FAILURE;
#endif
    return 0;
}

uint32_t hzn_save_rename(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *from, const char *to,
                         bool directory)
{
#ifndef _WIN32
    /* Not staged (the game does not use these while saving): what is staged goes first. */
    const uint32_t settled = hzn_save_commit(root, uid_hi, uid_lo);
    if (settled)
        return settled;
#endif
    char old_path[SAVE_ENTRY_PATH_MAX], new_path[SAVE_ENTRY_PATH_MAX];
    SaveNode old_type, new_type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, from, old_path, &old_type, false);
    if (result)
        return result;
    if (old_type != (directory ? NODE_DIRECTORY : NODE_FILE))
        return FS_PATH_NOT_FOUND;
    result = resolve_entry(root, uid_hi, uid_lo, to, new_path, &new_type, true);
    if (result)
        return result;
    if (new_type != NODE_MISSING)
        return FS_PATH_ALREADY_EXISTS;
#ifdef _WIN32
    return MoveFileExA(old_path, new_path, MOVEFILE_WRITE_THROUGH) ? 0 : FS_GENERIC_FAILURE;
#else
    if (rename(old_path, new_path))
        return FS_GENERIC_FAILURE;
    return sync_parent(old_path) && sync_parent(new_path) ? 0 : FS_GENERIC_FAILURE;
#endif
}

uint32_t hzn_save_set_size(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                           FILE *stream, uint64_t size)
{
    if (size > INT64_MAX)
        return FS_OUT_OF_RANGE;
    if (stream && fflush(stream))
        return FS_GENERIC_FAILURE;
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &type, false);
    if (result)
        return result;
    if (type != NODE_FILE)
        return FS_PATH_NOT_FOUND;
#ifdef _WIN32
    /* The open stream holds the file exclusively here; fileno() works on Windows. */
    if (!stream || _chsize_s(_fileno(stream), (long long)size))
        return FS_GENERIC_FAILURE;
    return 0;
#else
    if (!stage_file(guest_path, path) || truncate(path, (off_t)size))
        return FS_GENERIC_FAILURE;
    return 0;
#endif
}

uint32_t hzn_save_total_space(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                              uint64_t *bytes)
{
    if (!bytes)
        return FS_INVALID_ARGUMENT;
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode kind;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &kind, false);
    if (result)
        return result;
    int64_t normal, journal;
    result = hzn_save_account_size(root, uid_hi, uid_lo, &normal, &journal);
    if (result)
        return result;
    *bytes = (uint64_t)normal;
    return 0;
}

uint32_t hzn_save_timestamps(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                             uint64_t times[3])
{
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode type;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &type, false);
    if (result)
        return result;
    if (type != NODE_FILE)
        return FS_PATH_NOT_FOUND;
    struct stat status;
    if (stat(path, &status))
        return FS_GENERIC_FAILURE;
    times[0] = (uint64_t)status.st_ctime;
    times[1] = (uint64_t)status.st_mtime;
    times[2] = (uint64_t)status.st_atime;
    return 0;
}

uint32_t hzn_save_commit(const char *root, uint64_t uid_hi, uint64_t uid_lo)
{
    char path[HZN_SAVE_PATH_MAX];
    const uint32_t result = hzn_save_open_account(root, uid_hi, uid_lo, path);
#ifndef _WIN32
    if (!result && !stage_commit(path))
        return FS_GENERIC_FAILURE;
#endif
    return result;
}

#ifndef _WIN32
uint32_t hzn_save_replace(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *from)
{
    char live[HZN_SAVE_PATH_MAX];
    uint32_t result = hzn_save_open_account(root, uid_hi, uid_lo, live);
    if (result)
        return result;
    stage_discard();
    if (!stage_folder(live, "", from, true) || !stage_folder(from, "", NULL, false) || !stage_commit(live)) {
        stage_discard();
        return FS_GENERIC_FAILURE;
    }
    return 0;
}
#endif

static bool charge_file(uint64_t bytes, uint64_t *free_bytes)
{
    *free_bytes -= bytes < *free_bytes ? bytes : *free_bytes;
    return true;
}

static bool scan_save_usage(char path[SAVE_ENTRY_PATH_MAX], size_t used, uint64_t *free_bytes);

static bool scan_save_child(char path[SAVE_ENTRY_PATH_MAX], size_t used, const char *name,
                            uint64_t *free_bytes)
{
    if (!strcmp(name, ".") || !strcmp(name, ".."))
        return true;
    const size_t length = strlen(name);
    if (length >= SAVE_ENTRY_PATH_MAX - used - 1)
        return false;
    path[used] = '/';
    memcpy(path + used + 1, name, length + 1);
    bool result = false;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (GetFileAttributesExA(path, GetFileExInfoStandard, &info)) {
        if (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))
            result = true;
        else if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            result = scan_save_usage(path, used + length + 1, free_bytes);
        else
            result = charge_file((uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow, free_bytes);
    }
#else
    struct stat info;
    if (!lstat(path, &info)) {
        if (S_ISDIR(info.st_mode))
            result = scan_save_usage(path, used + length + 1, free_bytes);
        else if (S_ISREG(info.st_mode) && info.st_size >= 0)
            result = charge_file((uint64_t)info.st_size, free_bytes);
        else
            result = true;
    }
#endif
    path[used] = '\0';
    return result;
}

static bool scan_save_usage(char path[SAVE_ENTRY_PATH_MAX], size_t used, uint64_t *free_bytes)
{
    if (!*free_bytes)
        return true;
#ifdef _WIN32
    if (used > SAVE_ENTRY_PATH_MAX - 3)
        return false;
    memcpy(path + used, "/*", 3);
    WIN32_FIND_DATAA entry;
    HANDLE directory = FindFirstFileA(path, &entry);
    path[used] = '\0';
    if (directory == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool result = true;
    do {
        if (!scan_save_child(path, used, entry.cFileName, free_bytes)) {
            result = false;
            break;
        }
        if (!*free_bytes)
            break;
        if (!FindNextFileA(directory, &entry)) {
            result = GetLastError() == ERROR_NO_MORE_FILES;
            break;
        }
    } while (true);
    return FindClose(directory) && result;
#else
    DIR *directory = opendir(path);
    if (!directory)
        return false;
    bool result = true;
    while (*free_bytes) {
        errno = 0;
        const struct dirent *entry = readdir(directory);
        if (!entry) {
            result = errno == 0;
            break;
        }
        if (!scan_save_child(path, used, entry->d_name, free_bytes)) {
            result = false;
            break;
        }
    }
    return closedir(directory) == 0 && result;
#endif
}

uint32_t hzn_save_free_space(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                             const char *guest_path, uint64_t *bytes)
{
    if (!bytes)
        return FS_INVALID_ARGUMENT;
    char path[SAVE_ENTRY_PATH_MAX];
    SaveNode kind;
    uint32_t result = resolve_entry(root, uid_hi, uid_lo, guest_path, path, &kind, false);
    if (result)
        return result;
    int64_t normal, journal;
    result = hzn_save_account_size(root, uid_hi, uid_lo, &normal, &journal);
    if (result)
        return result;
    result = hzn_save_open_account(root, uid_hi, uid_lo, path);
    if (result)
        return result;
    uint64_t remaining = (uint64_t)normal;
    /* R74: the directory scan fails on the PS5 (opendir/readdir); free space
     * is advisory, so report the whole quota rather than failing the query. */
    if (!scan_save_usage(path, strlen(path), &remaining))
        remaining = (uint64_t)normal;
    *bytes = remaining;
    return 0;
}

#ifndef _WIN32
#ifndef DT_DIR
#define DT_DIR 4 /* FreeBSD dirent types: the PS5 SDK headers leave them out */
#define DT_REG 8
#endif
static int open_permissions(const char *path, int depth)
{
    if (depth > 8)
        return 0;
    DIR *dir = opendir(path);
    if (!dir)
        return -1;
    int changed = chmod(path, 0777) == 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        char child[HZN_SAVE_PATH_MAX];
        if (snprintf(child, sizeof child, "%s/%s", path, entry->d_name) >= (int)sizeof child)
            continue;
        /* The entry's own type first: lstat is not dependable in the PS5's sandbox. */
        bool is_dir = entry->d_type == DT_DIR, is_file = entry->d_type == DT_REG;
        struct stat info;
        if (!is_dir && !is_file) {
            if (stat(child, &info))
                continue;
            is_dir = S_ISDIR(info.st_mode);
            is_file = S_ISREG(info.st_mode);
        }
        if (is_dir) {
            const int below = open_permissions(child, depth + 1);
            if (below > 0)
                changed += below;
        } else if (is_file) {
            changed += chmod(child, 0666) == 0;
        }
    }
    closedir(dir);
    return changed;
}

int hzn_save_open_permissions(const char *root)
{
    return root ? open_permissions(root, 0) : -1;
}
#else
int hzn_save_open_permissions(const char *root)
{
    (void)root;
    return 0;
}
#endif
