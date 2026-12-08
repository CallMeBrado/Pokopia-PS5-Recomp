/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Link stub for the system's libSceContentExport (the Media Gallery export, horizon/ngc.c): only names the functions
 * so the title imports them; the console's own library runs. Host-link only: never packaged or executed. */

#include <stddef.h>

int sceContentExportInit(const void *param)
{
    (void)param;
    return -1;
}

int sceContentExportStart(void)
{
    return -1;
}

int sceContentExportFromFile(int id, const void *param, const char *source, char *path, size_t size)
{
    (void)id;
    (void)param;
    (void)source;
    (void)path;
    (void)size;
    return -1;
}

int sceContentExportFinish(int id)
{
    (void)id;
    return -1;
}
