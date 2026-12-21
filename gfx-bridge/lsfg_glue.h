/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_LSFG_GLUE_H
#define POKOPIA_LSFG_GLUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Lossless Scaling frame generation (LSFG 3.1, third_party/lsfg) for width x height frames whose 8-bit RGBA format
 * is format (UNORM or SRGB: the passes work on the raw values). Its shaders come from the player's own Lossless
 * Scaling file at dll_path. flow is the flow scale (0.25..1, lower is faster). NULL when it cannot run (the reason
 * goes to log). One context at a time. */
void *pokopia_lsfg_create(VkDevice device, VkPhysicalDevice physical, uint32_t width, uint32_t height,
                          VkFormat format, const char *dll_path, float flow, FILE *log);
/* Gives the context the next real frame (source, TRANSFER_SRC_OPTIMAL, the size given) and, once it holds three,
 * records the frame between the last two. Returns that frame's image, in TRANSFER_SRC_OPTIMAL until the next call,
 * or VK_NULL_HANDLE when there is none yet. */
VkImage pokopia_lsfg_generate(void *ctx, VkCommandBuffer command, VkImage source);
/* The next frame starts a new sequence (after a pause or a scene the frames do not continue). */
void pokopia_lsfg_reset(void *ctx);
void pokopia_lsfg_destroy(void *ctx);
/* Whether the file at path holds the Vulkan shaders the passes need (Lossless.dll 3.2.2 from Lossless Scaling's
 * "lsfg-vk" beta branch on Steam does; 3.3's does not). On false, why says what is wrong. */
bool pokopia_lsfg_check_file(const char *path, char *why, size_t room);
/* 1.5.0: Port settings > Lossless Scaling file: looks for Lossless.dll on a USB drive or in /data and, when it holds
 * the shaders, copies it to the data folder. Returns 1 when imported, 0 when none was found, -1 when the one found
 * is not usable; message says what happened, for the player. */
int pokopia_lsfg_import(char *message, size_t room);
/* Whether an imported Lossless.dll is in the data folder. */
bool pokopia_lsfg_installed(void);
/* Set by an import: the renderer tries Lossless again (live_present.c). */
extern volatile bool pokopia_lsfg_retry;

#ifdef __cplusplus
}
#endif
#endif
