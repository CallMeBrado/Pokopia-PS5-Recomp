/* SPDX-License-Identifier: GPL-3.0-or-later
 * The port's C interface to MihawkGen (third_party/mihawkgen): one context for the present's 4K frames, its neural
 * method only. live_present.c records a generated frame between two upscaled ones with it. */
#include "framegen_glue.h"

#include "../third_party/mihawkgen/include/framegen.h"

#include <cstdio>
#include <cstdlib>

extern "C" void *pokopia_fg_create(VkDevice device, VkPhysicalDevice physical, uint32_t width, uint32_t height,
                                   uint32_t slots, const char *weights_path, FILE *log)
{
    FILE *file = fopen(weights_path, "rb");
    if (!file) {
        if (log)
            fprintf(log, "Frame generation: no weights at %s\n", weights_path);
        return nullptr;
    }
    void *blob = nullptr;
    long size = 0;
    if (fseek(file, 0, SEEK_END) == 0 && (size = ftell(file)) > 0 && fseek(file, 0, SEEK_SET) == 0) {
        blob = malloc((size_t)size);
        if (blob && fread(blob, 1, (size_t)size, file) != (size_t)size) {
            free(blob);
            blob = nullptr;
        }
    }
    fclose(file);
    if (!blob) {
        if (log)
            fprintf(log, "Frame generation: could not read %s\n", weights_path);
        return nullptr;
    }
    fg_create_info info = {};
    info.device = device;
    info.physical_device = physical;
    info.width = width;
    info.height = height;
    info.slots = slots;
    info.output_format = VK_FORMAT_R8G8B8A8_UNORM;
    char error[256] = "";
    fg_context *ctx = nullptr;
    VkResult result = fg_context_create(&info, &ctx, error, sizeof error);
    if (result == VK_SUCCESS)
        result = fg_context_load_network(ctx, blob, (size_t)size, error, sizeof error);
    free(blob);
    if (result != VK_SUCCESS || !fg_method_available(ctx, FG_METHOD_NEURAL)) {
        if (log)
            fprintf(log, "Frame generation: unavailable (%d) %s\n", (int)result, error);
        if (ctx)
            fg_context_destroy(ctx);
        return nullptr;
    }
    if (log)
        fprintf(log, "Frame generation: MihawkGen neural, %ux%u, %u slots, %ld bytes of weights\n", width, height,
                slots, size);
    return ctx;
}

extern "C" void pokopia_fg_generate(void *ctx, VkCommandBuffer command, uint32_t slot, VkImageView prev,
                                    VkImageView next, VkImageView output, float t)
{
    fg_frame_pair pair = {};
    pair.prev_color = prev;
    pair.next_color = next;
    pair.t = t;
    fg_record_generate(static_cast<fg_context *>(ctx), command, slot, FG_METHOD_NEURAL, &pair, output);
}

extern "C" void pokopia_fg_destroy(void *ctx)
{
    if (ctx)
        fg_context_destroy(static_cast<fg_context *>(ctx));
}
