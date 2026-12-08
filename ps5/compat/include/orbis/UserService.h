/* PS5 stand-in for OpenOrbis <orbis/UserService.h>. */
#ifndef POKOPIA_PS5_ORBIS_USERSERVICE_H
#define POKOPIA_PS5_ORBIS_USERSERVICE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int32_t sceUserServiceInitialize(void *);
int32_t sceUserServiceGetInitialUser(int32_t *);
int32_t sceUserServiceGetForegroundUser(int32_t *user_id);
int32_t sceUserServiceGetUserName(int32_t user_id, char *name, size_t size);

#ifdef __cplusplus
}
#endif
#endif
