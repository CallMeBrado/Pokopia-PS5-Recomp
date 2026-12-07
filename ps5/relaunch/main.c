/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * pokopia-relaunch: a one-shot PS5 payload that restarts the game. The setup screen writes the title id
 * to /data/pokopia/relaunch.req and sends this payload to the ELF loader (127.0.0.1:9021) when the player
 * presses "Restart game"; the payload closes the title, waits for it to be gone, and opens it again.
 * A game cannot open itself after it has closed, so this runs as a payload, apart from the game.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define REQUEST "/data/pokopia/relaunch.req"

int sceUserServiceInitialize(void *params);
int sceUserServiceGetForegroundUser(int *user_id);
int sceLncUtilGetAppId(const char *title_id);
int sceLncUtilKillApp(uint32_t app_id);

typedef struct {
    uint32_t size;
    uint32_t user_id;
    uint32_t app_opt;
    uint64_t crash_report;
    uint32_t check_flag;
} LncAppParam;
int sceLncUtilLaunchApp(const char *title_id, const char **argv, LncAppParam *param);
int sceSystemServiceLaunchApp(const char *title_id, const char **argv, void *param);

static int valid_title(const char *title)
{
    if (strlen(title) != 9)
        return 0;
    for (const char *c = title; *c; ++c)
        if (!((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')))
            return 0;
    return 1;
}

int main(void)
{
    char title[16] = {0};
    FILE *request = fopen(REQUEST, "r");
    if (!request)
        return 1;
    const int read = fscanf(request, "%15s", title);
    fclose(request);
    remove(REQUEST);
    if (read != 1 || !valid_title(title))
        return 1;
    sceUserServiceInitialize(NULL);

    /* close the game, and wait (up to 10 s) until it is gone */
    const int id = sceLncUtilGetAppId(title);
    if (id >= 0) {
        sceLncUtilKillApp((uint32_t)id);
        for (int i = 0; i < 40 && sceLncUtilGetAppId(title) >= 0; ++i)
            usleep(250000);
    }
    usleep(1000000);

    /* open it again (a few tries: the system may still be tidying up after the close) */
    for (int attempt = 0; attempt < 5; ++attempt) {
        int user = -1;
        sceUserServiceGetForegroundUser(&user);
        LncAppParam param = {.size = sizeof param, .user_id = (uint32_t)user};
        if (sceLncUtilLaunchApp(title, NULL, &param) >= 0 || sceSystemServiceLaunchApp(title, NULL, NULL) >= 0)
            return 0;
        usleep(1000000);
    }
    return 1;
}
