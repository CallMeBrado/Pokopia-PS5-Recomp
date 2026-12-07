/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_FRAMEGEN_GLUE_H
#define POKOPIA_FRAMEGEN_GLUE_H

#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A MihawkGen context for width x height RGBA8 frames with its neural method (weights from weights_path), or NULL
 * (the reason goes to log). The inputs are sampled views in SHADER_READ_ONLY_OPTIMAL; the output a storage view of
 * an R8G8B8A8_UNORM image in GENERAL. A slot must not be reused before the command buffer that last used it has
 * completed. */
void *pokopia_fg_create(VkDevice device, VkPhysicalDevice physical, uint32_t width, uint32_t height, uint32_t slots,
                        const char *weights_path, FILE *log);
void pokopia_fg_generate(void *ctx, VkCommandBuffer command, uint32_t slot, VkImageView prev, VkImageView next,
                         VkImageView output, float t);
void pokopia_fg_destroy(void *ctx);

#ifdef __cplusplus
}
#endif
#endif
