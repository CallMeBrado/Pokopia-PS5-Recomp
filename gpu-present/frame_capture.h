/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_PS4_FRAME_CAPTURE_H
#define POKOPIA_PS4_FRAME_CAPTURE_H

#include <stdbool.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    VkDevice device;
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *mapped;
    VkExtent2D extent;
    bool bgra, coherent, recorded;
} PokopiaFrameCapture;

/* Start with a zeroed object. The format and extent must match the swapchain.
 * The caller serializes capture with the presenter on its render thread. */
VkResult pokopia_frame_capture_open(PokopiaFrameCapture *capture, VkPhysicalDevice physical,
                                    VkDevice device, VkFormat format, VkExtent2D extent);

/* Call outside a render pass, after drawing and before the usual PRESENT
 * barrier. The current swapchain image needs TRANSFER_SRC usage. This records
 * the copy and transitions the image to PRESENT_SRC_KHR. The stage and access
 * flags describe preceding writes to that image. */
VkResult pokopia_frame_capture_record(PokopiaFrameCapture *capture, VkCommandBuffer command,
                                      VkImage image, VkImageLayout layout,
                                      VkPipelineStageFlags stages, VkAccessFlags access);

/* Pass the fence for the submission containing the recorded copy, after the
 * frame wait and before resetting the fence. VK_NOT_READY permits a retry.
 * Publishes an opaque RGB PNG using an atomic rename. File errors return
 * VK_ERROR_UNKNOWN with errno set. */
VkResult pokopia_frame_capture_save(PokopiaFrameCapture *capture, VkFence fence, const char *path);

/* As save, but no file: a small RGB thumbnail (rgb holds width * height * 3 bytes), each pixel
 * the average of four samples of the frame. Cheap enough for the present thread. */
VkResult pokopia_frame_capture_thumbnail(PokopiaFrameCapture *capture, VkFence fence, unsigned char *rgb,
                                         uint32_t width, uint32_t height);

/* As thumbnail, but no work on the caller's thread: once the copy's fence has signalled, *frame
 * points at the copied frame (extent.width * extent.height * 4 bytes, BGRA when bgra is set). It
 * stays valid until the next capture is recorded. */
VkResult pokopia_frame_capture_map(PokopiaFrameCapture *capture, VkFence fence, const unsigned char **frame);

/* Retire any submitted copy and discard any unsubmitted recording first. */
void pokopia_frame_capture_close(PokopiaFrameCapture *capture);

#ifdef __cplusplus
}
#endif
#endif
