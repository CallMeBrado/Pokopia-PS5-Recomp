/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Issue #19: automatic backups and going back to one. PC test (Linux):
 *     cc -D_GNU_SOURCE -I. horizon/test_save_backup.c horizon/save_store.c -lz -lpthread -o /tmp/test_save_backup
 *     /tmp/test_save_backup /tmp/backup-test
 * With a second argument (a folder holding G00), only says whether its player file is whole. */
#include "save_backup.c"
#include <assert.h>
#include <zlib.h>

#define USER 0x1234, 0x5678

static void idle(void)
{
    while (__atomic_load_n(&running, __ATOMIC_ACQUIRE))
        usleep(1000);
}

/* A player file as the game lays it out: magic, the game's number at 4, length at 0x10, zlib at 0x130. */
static size_t player_file(int n, unsigned char *out)
{
    static unsigned char plain[20000];
    for (size_t i = 0; i < sizeof plain; ++i)
        plain[i] = (unsigned char)((i * 2654435761u >> 13) + n);
    memset(out, 0, 0x130);
    memcpy(out, "\x87\x76\x22\x31", 4);
    unsigned long size = 40000;
    assert(compress(out + 0x130, &size, plain, sizeof plain) == Z_OK);
    size += 0x130;
    for (int i = 0; i < 4; ++i)
        out[0x10 + i] = (unsigned char)(size >> 8 * i);
    return size;
}

static void save(int n)
{
    static unsigned char data[50000];
    const size_t size = player_file(n, data);
    FILE *file;
    assert(!hzn_save_open_write(save_root, USER, "/G00/CMNDAT.BIN", &file));
    assert(!hzn_save_write_file(save_root, USER, file, 0, data, size, true, false));
    fclose(file);
    assert(!hzn_save_commit(save_root, USER));
}

static bool holds(const char *folder, int n)
{
    static unsigned char data[50000];
    const size_t size = player_file(n, data);
    char path[PATH_ROOM];
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", folder);
    size_t got;
    unsigned char *there = read_file(path, &got);
    const bool same = there && got >= size && !memcmp(there, data, size);
    free(there);
    return same;
}

/* An emulator's save in base/where, last played `ago` seconds ago. */
static void emulator_save(const char *where, int n, unsigned version, long ago)
{
    static unsigned char data[50000];
    char path[PATH_ROOM];
    snprintf(path, sizeof path, "mkdir -p '%s/%s/G00' '%s/%s/E00' && echo extra > '%s/%s/E00/EXT00.BIN'", import_base, where,
             import_base, where, import_base, where);
    assert(!system(path));
    const size_t size = player_file(n, data);
    data[4] = (unsigned char)version;
    data[5] = (unsigned char)(version >> 8);
    snprintf(path, sizeof path, "%s/%s/G00/CMNDAT.BIN", import_base, where);
    FILE *file = fopen(path, "wb");
    assert(file && fwrite(data, 1, size, file) == size && !fclose(file));
    const struct timespec times[2] = {{.tv_sec = time(NULL) - ago}, {.tv_sec = time(NULL) - ago}};
    assert(!utimensat(AT_FDCWD, path, times, 0));
}

static bool has(const char *folder, const char *file)
{
    char path[PATH_ROOM];
    snprintf(path, sizeof path, "%s/%s", folder, file);
    return exists(path);
}

static void imports(const char *root)
{
    static char base[PATH_ROOM];
    HznFoundSave found[HZN_IMPORTS_LISTED], offered;
    char why[200], path[PATH_ROOM];
    snprintf(base, sizeof base, "%s-data", root);
    import_base = base;
    assert(!look_for_saves(found)); /* no emulator */
    /* other games and files beside it, two players, and Eden's layout; the last played first */
    emulator_save("mariachii/save/0400A3A01EE4C000", 11, 600, 300);
    emulator_save("mariachii/profiles/2/save/0400A3A01EE4C000", 12, 381, 200);
    emulator_save("prosperoeden/user/nand/user/save/0000000000000000/00112233445566778899AABBCCDDEEFF/0400A3A01EE4C000", 13, 600, 100);
    snprintf(path, sizeof path, "mkdir -p '%s/mariachii/save/0100000000010000/G00' && echo other > "
             "'%s/mariachii/save/0100000000010000/G00/CMNDAT.BIN' && echo x > '%s/mariachii/save/notes.txt'", base, base, base);
    assert(!system(path));
    assert(look_for_saves(found) == 3);
    assert(!strcmp(found[0].from, "ProsperoEden") && !strcmp(found[1].from, "Mariachii profile 2") &&
           !strcmp(found[2].from, "Mariachii") && found[1].version == 381 && found[2].version == 600);

    /* a first start on 2.0.1: only the 2.0.1 save is offered, once; a newer one is refused */
    hzn_save_import_game("2.0.1 (655360)");
    hzn_save_backup_start(root, USER, stdout);
    idle();
    assert(hzn_save_import_offer(&offered) && !strcmp(offered.from, "Mariachii profile 2") && !hzn_save_import_offer(&offered));
    assert(!hzn_save_import_request(root, &found[0], why, sizeof why) && strstr(why, "3.0.0") && !has(root, "import"));
    /* no: not asked again */
    hzn_save_import_decline();
    hzn_save_backup_start(root, USER, stdout);
    assert(!hzn_save_import_offer(&offered));
    /* requested while the game is not known (the setup screen), then a 2.0.1 start refuses it and changes nothing */
    hzn_save_import_game(NULL);
    assert(hzn_save_import_request(root, &found[0], why, sizeof why) && has(root, "import/save/G00/CMNDAT.BIN"));
    hzn_save_import_game("2.0.1 (655360)");
    hzn_save_backup_start(root, USER, stdout);
    idle();
    assert(hzn_save_import_result(why, sizeof why) && strstr(why, "Update your game files") &&
           !hzn_save_import_result(why, sizeof why) && !has(root, "import") && !has(account, "G00/CMNDAT.BIN"));

    /* into an empty profile, E00 with it; then the player plays on, and another one replaces that save, which stays */
    hzn_save_import_game("3.0.0");
    assert(hzn_save_import_request(root, &found[2], why, sizeof why));
    hzn_save_backup_start(root, USER, stdout);
    idle();
    assert(hzn_save_import_result(why, sizeof why) && !strcmp(why, "Your save from Mariachii is ready."));
    static unsigned char want[50000];
    size_t size = player_file(11, want), got;
    want[4] = 0x58, want[5] = 2;
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", account);
    unsigned char *there = read_file(path, &got);
    assert(there && got == size && !memcmp(there, want, size) && has(account, "E00/EXT00.BIN") && !has(root, "import"));
    free(there);
    save(5);
    sleep(1);
    snprintf(path, sizeof path, "rm -r '%s/%s'", found[1].folder, "E00");
    assert(!system(path));
    assert(hzn_save_import_request(root, &found[1], why, sizeof why));
    hzn_save_backup_start(root, USER, stdout);
    idle();
    char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME];
    assert(hzn_save_backup_list(names) >= 2 && !has(account, "E00/EXT00.BIN")); /* nothing of the old one is left */
    bool kept = false;
    for (unsigned i = 0; i < hzn_save_backup_list(names); ++i) {
        snprintf(path, sizeof path, "%s/backups/%s", root, names[i]);
        kept = kept || holds(path, 5);
    }
    assert(kept);

    /* the save replaced is the same as an old backup that thinning out would remove: it must still be kept */
    snprintf(path, sizeof path, "%s/backups", root);
    remove_folder(path, 0);
    save(21);
    snprintf(path, sizeof path, "mkdir -p '%s/backups/2026-01-01_01-00-00' && cp -r '%s/.' '%s/backups/2026-01-01_01-00-00/' && "
             "for h in 02 03 04; do mkdir '%s/backups/2026-01-01_'$h-00-00; done", root, account, root, root);
    assert(!system(path));
    assert(hzn_save_import_request(root, &found[2], why, sizeof why));
    hzn_save_backup_start(root, USER, stdout);
    idle();
    kept = false;
    for (unsigned i = 0, n = hzn_save_backup_list(names); i < n; ++i) {
        snprintf(path, sizeof path, "%s/backups/%s", root, names[i]);
        kept = kept || holds(path, 21);
    }
    assert(kept);
    /* going back to the backup that is the same as the current save still works */
    save(22);
    snprintf(path, sizeof path, "mkdir -p '%s/backups/2026-01-02_01-00-00' && cp -r '%s/.' '%s/backups/2026-01-02_01-00-00/'", root,
             account, root);
    assert(!system(path) && hzn_save_backup_request("2026-01-02_01-00-00"));
    hzn_save_backup_start(root, USER, stdout);
    idle();
    assert(holds(account, 22));

    /* taken back before the start, and a damaged one */
    assert(hzn_save_import_request(root, &found[0], why, sizeof why));
    hzn_save_import_cancel(root);
    assert(!has(root, "import"));
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", found[0].folder);
    assert(!truncate(path, 0x1a0) && !hzn_save_import_request(root, &found[0], why, sizeof why) && strstr(why, "damaged") &&
           !has(root, "import"));
    /* the emulators' files are as they were */
    assert(has(found[2].folder, "G00/CMNDAT.BIN") && has(found[2].folder, "E00/EXT00.BIN"));
    puts("emulator saves: ok");
}

int main(int argc, char **argv)
{
    if (argc == 3) {
        puts(hzn_save_folder_whole(argv[2]) ? "whole" : "damaged");
        return 0;
    }
    assert(argc == 2);
    char names[HZN_BACKUPS_LISTED][HZN_BACKUP_NAME], path[PATH_ROOM];
    hzn_save_backup_start(argv[1], USER, stdout); /* nothing there yet */
    assert(!hzn_save_ensure_account(argv[1], USER) && !hzn_save_create_directory(argv[1], USER, "/G00"));
    assert(!hzn_save_create_file(argv[1], USER, "/G00/CMNDAT.BIN", 0));
    save(1);
    hzn_save_backup_commit(); /* the first save is due at once */
    idle();
    assert(hzn_save_backup_list(names) == 1);
    save(2);
    hzn_save_backup_commit(); /* not due */
    idle();
    assert(hzn_save_backup_list(names) == 1);

    /* go back to save 1; save 2 becomes a backup */
    sleep(1);
    assert(!hzn_save_backup_request("../../etc") && hzn_save_backup_request(names[0]));
    hzn_save_backup_start(argv[1], USER, stdout);
    idle();
    assert(holds(account, 1) && hzn_save_backup_list(names) == 2);
    snprintf(path, sizeof path, "%s/backups/%s", argv[1], names[0]);
    assert(holds(path, 2));

    /* a damaged save: said, not backed up, and set aside when going back */
    snprintf(path, sizeof path, "%s/G00/CMNDAT.BIN", account);
    int fd = open(path, O_WRONLY);
    assert(pwrite(fd, "damage", 6, 0x1a0) == 6 && !close(fd));
    hzn_save_backup_start(argv[1], USER, stdout);
    idle();
    assert(hzn_save_backup_damaged() && !hzn_save_backup_damaged() && hzn_save_backup_list(names) == 2);
    assert(hzn_save_backup_request(names[0]));
    hzn_save_backup_start(argv[1], USER, stdout);
    idle();
    snprintf(path, sizeof path, "%s/before-restore/G00/CMNDAT.BIN", argv[1]);
    assert(holds(account, 2) && exists(path) && !hzn_save_backup_damaged());
    assert(truncate(path, 0x1a0) == 0);
    snprintf(path, sizeof path, "%s/before-restore", argv[1]);
    assert(!hzn_save_folder_whole(path)); /* cut short */

    /* what is kept: three newest, then one a day for four days */
    static const char *const made[] = {"2020-01-09_10-00-00", "2020-01-09_09-00-00", "2020-01-08_12-00-00",
        "2020-01-08_11-00-00", "2020-01-07_10-00-00", "2020-01-06_10-00-00", "2020-01-05_10-00-00"};
    for (int i = 0; i < 7; ++i) {
        snprintf(path, sizeof path, "%s/backups/%s", argv[1], made[i]);
        assert(!mkdir(path, 0777));
    }
    prune();
    assert(hzn_save_backup_list(names) == 7 && !strcmp(names[2], made[0]) && !strcmp(names[3], made[2]) &&
           !strcmp(names[6], made[6]));
    char label[32];
    setenv("TZ", "UTC", 1);
    tzset();
    hzn_save_backup_label("2026-12-22_21-05-33", label, sizeof label);
    assert(!strcmp(label, "Dec 22, 21:05"));
    puts("save backups: ok");
    snprintf(path, sizeof path, "%s-import", argv[1]);
    assert(!mkdir(path, 0777));
    imports(path);
    return 0;
}
