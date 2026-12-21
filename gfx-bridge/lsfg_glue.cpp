/* SPDX-License-Identifier: GPL-3.0-or-later
 * The port's C interface to Lossless Scaling frame generation (LSFG 3.1): third_party/lsfg holds the passes (Eden
 * Emulator / lsfg-vk, as PS5_WindWakerHD-Lossless runs them on the PS5), and the shaders come from the player's own
 * Lossless Scaling file. live_present.c records a generated frame between two upscaled ones with it, as it does
 * with MihawkGen (framegen_glue.cpp). */
#include "lsfg_glue.h"

#include "../third_party/lsfg/src/lsfg_chain.h"
#include "../third_party/lsfg/src/lsfg_dll.h"
#include "../third_party/lsfg/src/lsfg_shaders.h"
#include "../third_party/lsfg/src/lsfg_shim.h"

#include <memory>
#include <new>
#include <string>

namespace {
using namespace Vulkan;

struct Context {
    MemoryAllocator allocator;
    Device device;
    LsfgShaders shaders;
    std::unique_ptr<LsfgChain> chain;
    vk::Image generated;
    vk::ImageView generated_view;
    VkExtent2D extent{};
    uint64_t count = 0; /* real frames given since the last reset */
};

VkImageMemoryBarrier image_barrier(VkImage image, VkAccessFlags from_access, VkAccessFlags to_access,
                                   VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = from_access;
    barrier.dstAccessMask = to_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return barrier;
}

} // namespace

/* The shaders use 16-bit floats, storage images without a declared format and null descriptors: vk_adapter.c
 * enables them where the GPU has them and names the first it lacks here. */
extern "C" const char *pokopia_vk_lsfg_missing;

extern "C" void *pokopia_lsfg_create(VkDevice device, VkPhysicalDevice physical, uint32_t width, uint32_t height,
                                     VkFormat format, const char *dll_path, float flow, FILE *log)
{
    if (const char *missing = pokopia_vk_lsfg_missing) {
        if (log)
            fprintf(log, "Lossless frame generation: the GPU lacks %s\n", missing);
        return nullptr;
    }
    if (format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB) {
        if (log)
            fprintf(log, "Lossless frame generation: frame format %d\n", (int)format);
        return nullptr;
    }
    lsfg::ShaderModules code;
    std::string error;
    if (!lsfg::load_shaders_from_dll(dll_path, code, error)) {
        if (log)
            fprintf(log, "Lossless frame generation: %s (%s)\n", error.c_str(), dll_path);
        return nullptr;
    }
    LsfgSetDevice(device, physical);
    auto *ctx = new (std::nothrow) Context;
    if (!ctx)
        return nullptr;
    ctx->shaders = LsfgShaders(ctx->device, code);
    if (!ctx->shaders.IsValid()) {
        if (log)
            fprintf(log, "Lossless frame generation: the driver rejected a shader\n");
        delete ctx;
        return nullptr;
    }
    if (flow < 0.25f)
        flow = 0.25f;
    if (flow > 1.0f)
        flow = 1.0f;
    ctx->extent = {width, height};
    /* the chain works on the raw 8-bit values in a UNORM twin (storage images cannot be sRGB; copies are raw) */
    const VkFormat chain_format = VK_FORMAT_R8G8B8A8_UNORM;
    ctx->chain = std::make_unique<LsfgChain>(ctx->device, ctx->allocator, ctx->shaders, ctx->extent, chain_format,
                                             flow);
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = chain_format;
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx->generated = ctx->allocator.CreateImage(info);
    if (!LsfgFailed())
        ctx->generated_view = CreateWrappedImageView(ctx->device, ctx->generated, chain_format);
    if (!LsfgFailed())
        ctx->chain->SetTarget(ctx->device, 1, 0, 0, *ctx->generated_view);
    if (const char *failed = LsfgFailed()) {
        if (log)
            fprintf(log, "Lossless frame generation: setup: %s\n", failed);
        delete ctx;
        return nullptr;
    }
    if (log)
        fprintf(log, "Lossless frame generation: LSFG 3.1, %ux%u, flow %.0f%%, %zu shaders from %s\n", width, height,
                flow * 100.0f, code.size(), dll_path);
    return ctx;
}

extern "C" VkImage pokopia_lsfg_generate(void *opaque, VkCommandBuffer command, VkImage source)
{
    auto *ctx = static_cast<Context *>(opaque);
    const uint64_t count = ctx->count++;
    LsfgImage &input = ctx->chain->Input(count);
    const VkImageMemoryBarrier to_copy = image_barrier(
        input.Handle(), VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        input.Layout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_copy);
    VkImageCopy region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {ctx->extent.width, ctx->extent.height, 1};
    vkCmdCopyImage(command, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, input.Handle(),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    const VkImageMemoryBarrier to_read = image_barrier(input.Handle(), VK_ACCESS_TRANSFER_WRITE_BIT,
                                                       VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                       VK_IMAGE_LAYOUT_GENERAL);
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &to_read);
    input.SetLayout(VK_IMAGE_LAYOUT_GENERAL);
    if (count < 1)
        return VK_NULL_HANDLE;
    ctx->chain->DispatchShared(vk::CommandBuffer(command), count);
    if (count < 2) /* the chain needs two frames of history */
        return VK_NULL_HANDLE;
    ctx->chain->DispatchGeneration(vk::CommandBuffer(command), count, 1, 0, 0, *ctx->generated, ctx->extent);
    const VkImageMemoryBarrier to_present = image_barrier(*ctx->generated, VK_ACCESS_TRANSFER_READ_BIT,
                                                          VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                                                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &to_present);
    return *ctx->generated;
}

extern "C" void pokopia_lsfg_reset(void *ctx)
{
    if (ctx)
        static_cast<Context *>(ctx)->count = 0;
}

extern "C" void pokopia_lsfg_destroy(void *ctx)
{
    delete static_cast<Context *>(ctx);
}

extern "C" bool pokopia_lsfg_check_file(const char *path, char *why, size_t room)
{
    lsfg::ShaderModules code;
    std::string error;
    if (lsfg::load_shaders_from_dll(path, code, error))
        return true;
    snprintf(why, room, "%s", error.c_str());
    return false;
}

#define LSFG_INSTALLED "/data/pokopia/Lossless.dll"
volatile bool pokopia_lsfg_retry;

extern "C" bool pokopia_lsfg_installed(void)
{
    FILE *file = fopen(LSFG_INSTALLED, "rb");
    if (file)
        fclose(file);
    return file != nullptr;
}

namespace {
bool copy_file(const char *from, const char *to)
{
    char temp[160];
    snprintf(temp, sizeof temp, "%s.tmp", to);
    FILE *in = fopen(from, "rb");
    if (!in)
        return false;
    FILE *out = fopen(temp, "wb");
    bool ok = out != nullptr;
    static char buffer[1 << 16];
    size_t n;
    while (ok && (n = fread(buffer, 1, sizeof buffer, in)) > 0)
        ok = fwrite(buffer, 1, n, out) == n;
    ok = ok && !ferror(in);
    fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    if (ok)
        ok = rename(temp, to) == 0;
    if (!ok)
        remove(temp);
    return ok;
}
} // namespace

extern "C" int pokopia_lsfg_import(char *message, size_t room)
{
    /* USB drives (at the top or in a Pokopia folder), the extended storage, then /data for FTP */
    char path[96], why[200] = "";
    const char *found = nullptr;
    static const char *const names[] = {"Lossless.dll", "lossless.dll", "LOSSLESS.DLL"};
    static const char *const folders[] = {"", "Pokopia/", "pokopia/"};
    char roots[12][24];
    unsigned root_count = 0;
    for (int i = 0; i < 8; ++i)
        snprintf(roots[root_count++], sizeof roots[0], "/mnt/usb%d/", i);
    snprintf(roots[root_count++], sizeof roots[0], "/mnt/ext0/");
    snprintf(roots[root_count++], sizeof roots[0], "/mnt/ext1/");
    snprintf(roots[root_count++], sizeof roots[0], "/data/");
    for (unsigned r = 0; r < root_count && !found; ++r)
        for (const char *folder : folders)
            for (const char *name : names) {
                if (found)
                    break;
                snprintf(path, sizeof path, "%s%s%s", roots[r], folder, name);
                FILE *probe = fopen(path, "rb");
                if (!probe)
                    continue;
                fclose(probe);
                if (pokopia_lsfg_check_file(path, why, sizeof why))
                    found = path;
                else
                    break; /* keep looking elsewhere, but remember why this one failed */
            }
    if (!found) {
        if (why[0])
            snprintf(message, room,
                     "The Lossless.dll found has no Vulkan shaders. In Steam, switch Lossless Scaling to the lsfg-vk "
                     "beta branch, then copy its Lossless.dll again.");
        else
            snprintf(message, room,
                     "Copy Lossless.dll (from Lossless Scaling's lsfg-vk beta branch on Steam) to a USB drive or to "
                     "/data by FTP, then choose Import again.");
        return why[0] ? -1 : 0;
    }
    if (!copy_file(found, LSFG_INSTALLED)) {
        snprintf(message, room, "Could not copy %s to the game's data folder.", found);
        return -1;
    }
    pokopia_lsfg_retry = true;
    snprintf(message, room, "Lossless.dll imported from %s. Choose Lossless under Frame generation to use it.", found);
    return 1;
}
