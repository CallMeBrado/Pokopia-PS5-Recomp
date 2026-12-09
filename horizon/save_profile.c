/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "save_profile.h"

#include <orbis/UserService.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static char root[160];
static char note[240];

static bool is_dir(const char *path)
{
    struct stat info;
    return !stat(path, &info) && S_ISDIR(info.st_mode);
}

const char *pokopia_save_root(void)
{
    if (root[0])
        return root;
    (void)sceUserServiceInitialize(NULL);
    int32_t user = -1;
    int result = sceUserServiceGetForegroundUser(&user);
    if (result < 0)
        result = sceUserServiceGetInitialUser(&user);
    mkdir(POKOPIA_SAVE_TOP, 0777);
    if (result < 0 || user < 0) {
        snprintf(root, sizeof root, "%s", POKOPIA_SAVE_TOP);
        snprintf(note, sizeof note, "no PS5 user (%#x): the shared save in %s", (unsigned)result, root);
        return root;
    }
    mkdir(POKOPIA_SAVE_TOP "/profiles", 0777);
    snprintf(root, sizeof root, POKOPIA_SAVE_TOP "/profiles/%08x", (unsigned)user);
    mkdir(root, 0777);
    /* the profile's name next to its save, to tell the folders apart over FTP */
    char name[64] = {0};
    if (sceUserServiceGetUserName(user, name, sizeof name - 1) >= 0 && name[0]) {
        char path[200];
        snprintf(path, sizeof path, "%s/profile.txt", root);
        FILE *file = fopen(path, "w");
        if (file) {
            fprintf(file, "%s\n", name);
            fclose(file);
        }
    }
    char legacy[200], mine[200];
    snprintf(legacy, sizeof legacy, POKOPIA_SAVE_TOP "/account");
    snprintf(mine, sizeof mine, "%s/account", root);
    const char *moved = "";
    if (is_dir(legacy))
        moved = is_dir(mine) ? "; a save in " POKOPIA_SAVE_TOP "/account was left there (this profile has one)"
              : !rename(legacy, mine) ? "; moved the save from " POKOPIA_SAVE_TOP "/account here"
                                      : "; could not move the save from " POKOPIA_SAVE_TOP "/account";
    /* 1.3.9: not the profile's name: the log goes out with the anonymous reports (docs/TELEMETRY.md) */
    snprintf(note, sizeof note, "%s%s", root, moved);
    return root;
}

const char *pokopia_save_profile_note(void)
{
    return note;
}
