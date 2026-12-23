/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Issue #19: cuts a save off at every file operation, then cuts off the recovery at every operation too. What the next
 * run reads must be the whole old save or the whole new one. PC test (Linux):
 *     cc -D_GNU_SOURCE -I. horizon/test_save_store.c -o /tmp/test_save_store && /tmp/test_save_store /tmp/save-test */
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static long steps_left = -1; /* the operation to die at; -1 never */
static void step(void)
{
    if (steps_left >= 0 && steps_left-- == 0)
        _exit(9);
}
static ssize_t cut_write(int fd, const void *data, size_t bytes)
{
    if (steps_left == 0 && bytes > 1)
        (void)!write(fd, data, bytes / 2); /* cut off half way through */
    step();
    return write(fd, data, bytes);
}
static size_t cut_fwrite(const void *data, size_t size, size_t count, FILE *file)
{
    if (steps_left == 0 && size * count > 1) {
        (void)!fwrite(data, 1, size * count / 2, file);
        fflush(file);
    }
    step();
    return fwrite(data, size, count, file);
}
static int cut_rename(const char *a, const char *b) { step(); return rename(a, b); }
static int cut_unlink(const char *a) { step(); return unlink(a); }
static int cut_fsync(int fd) { step(); return fsync(fd); }
static int cut_mkdir(const char *a, mode_t m) { step(); return mkdir(a, m); }
static int cut_ftruncate(int fd, off_t n) { step(); return ftruncate(fd, n); }
#define write cut_write
#define fwrite cut_fwrite
#define rename cut_rename
#define unlink cut_unlink
#define fsync cut_fsync
#define mkdir cut_mkdir
#define ftruncate cut_ftruncate
#include "save_store.c"
#undef write
#undef fwrite
#undef rename
#undef unlink
#undef fsync
#undef mkdir
#undef ftruncate

#define USER 0x1234, 0x5678
static const char *const names[] = {"/G00/CMNDAT.BIN", "/G00/STGDAT01.BIN", "/G00/SCSHDAT.BIN", "/E00/EXT00.BIN"};
static char root[200];

/* Save number n: each file holds n over and over; its length differs from save to save. */
static size_t content(int n, int file, char *out)
{
    const size_t size = (size_t)(3000 + 700 * file + 37 * (n % 5));
    for (size_t i = 0; i < size; ++i)
        out[i] = (char)('A' + (n + (int)(i % 3) * 7 + file) % 26);
    return size;
}

static void save(int n) /* the game's own order of calls */
{
    static char data[1 << 16];
    for (int i = 0; i < 3; ++i) {
        const size_t size = content(n, i, data);
        FILE *file;
        assert(!hzn_save_open_write(root, USER, names[i], &file));
        assert(!hzn_save_set_size(root, USER, names[i], file, size));
        assert(!hzn_save_write_file(root, USER, file, 0, data, size, true, false));
        fclose(file);
    }
    const size_t size = content(n, 3, data);
    assert(!hzn_save_delete_file(root, USER, names[3]));
    assert(!hzn_save_create_file(root, USER, names[3], size));
    FILE *file;
    assert(!hzn_save_open_write(root, USER, names[3], &file));
    assert(!hzn_save_write_file(root, USER, file, 0, data, size, false, false));
    fclose(file);
    assert(!hzn_save_commit(root, USER));
}

static bool is_save(int n)
{
    static char want[1 << 16], got[1 << 16];
    for (int i = 0; i < 4; ++i) {
        const size_t size = content(n, i, want);
        FILE *file;
        if (hzn_save_open_read(root, USER, names[i], &file))
            return false;
        const size_t read = fread(got, 1, sizeof got, file);
        fclose(file);
        if (read != size || memcmp(want, got, size))
            return false;
    }
    return true;
}

static int run(void (*what)(int), int n, long cut)
{
    fflush(NULL);
    const pid_t child = fork();
    if (!child) {
        steps_left = cut;
        what(n);
        _exit(0);
    }
    int status;
    waitpid(child, &status, 0);
    assert(WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 9));
    return WEXITSTATUS(status);
}

static void setup(int n)
{
    (void)n;
    assert(!hzn_save_ensure_account(root, USER));
    assert(!hzn_save_create_directory(root, USER, "/G00") && !hzn_save_create_directory(root, USER, "/E00"));
    for (int i = 0; i < 4; ++i)
        assert(!hzn_save_create_file(root, USER, names[i], 0));
    save(0);
}
static void open_save(int n) { char path[HZN_SAVE_PATH_MAX]; (void)n; assert(!hzn_save_open_account(root, USER, path)); }
static int found;
static void check(int n)
{
    const bool old = is_save(n), new = is_save(n + 1);
    char path[300];
    snprintf(path, sizeof path, "%s/pending/commit", root);
    assert(old != new && access(path, F_OK)); /* and nothing left half done */
    _exit(new ? 9 : 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    snprintf(root, sizeof root, "%s", argv[1]);
    run(setup, 0, -1);
    int n = 0, kept = 0, switched = 0, recoveries = 0;
    for (long cut = 0;; ++cut) {
        const int cut_off = run(save, n + 1, cut);
        /* die in the recovery as well, one operation later each time, until one gets through */
        for (long again = 0; run(open_save, 0, again); ++again)
            ++recoveries;
        found = run(check, n, -1);
        if (found) {
            ++switched;
            ++n;
        } else {
            ++kept;
        }
        if (!cut_off) {
            assert(found);
            printf("%ld cut-off points: %d kept the old save, %d had the new one; %d cut-off recoveries\n", cut, kept,
                   switched, recoveries);
            break;
        }
    }
    /* put a whole other folder in place of the save, with a file the save has and the folder does not */
    char from[300], path[600];
    snprintf(from, sizeof from, "%s/other", root);
    mkdir(from, 0777);
    snprintf(path, sizeof path, "%s/G00", from);
    mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", from);
    FILE *file = fopen(path, "wb");
    fputs("other", file);
    fclose(file);
    assert(!hzn_save_replace(root, USER, from));
    uint32_t type;
    assert(!hzn_save_get_entry_type(root, USER, names[0], &type) && hzn_save_get_entry_type(root, USER, names[1], &type));
    char text[8] = {0};
    assert(!hzn_save_open_read(root, USER, names[0], &file) && fread(text, 1, 7, file) == 5 && !strcmp(text, "other"));
    fclose(file);
    puts("save store: ok");
    return 0;
}
