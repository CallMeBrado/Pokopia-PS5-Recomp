/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_LIVE_PRESENT_H
#define POKOPIA_LIVE_PRESENT_H

#include "game_capture.h"
#include "debug_overlay_pixels.h"

typedef struct {
    VkImage image;
    VkFormat format;
    VkExtent2D extent;
    VkImageLayout layout;
    VkPipelineStageFlags stages;
    VkAccessFlags access;
    VkRect2D crop;
    bool flip_y;
    uint64_t render_serial, completed_render_serial;
} PokopiaLiveFrame;

typedef struct {
    uint64_t presented_render_serial;

    VkPhysicalDevice physical;
    PokopiaPresent *present;
    PokopiaGameCapture *capture;
    VkCommandBuffer command;
    VkCommandBuffer active_command; /* R81: the open frame's command buffer */
    VkImage conversion;
    VkDeviceMemory conversion_memory;
    VkExtent2D conversion_extent;
    VkFormat conversion_format;
    VkBuffer overlay_buffer;
    VkDeviceMemory overlay_memory;
    void *overlay_pixels;
    bool overlay_coherent, overlay_ready;
    /* R75: frame-rate panel in the top-right corner. */
    VkBuffer fps_buffer;
    VkDeviceMemory fps_memory;
    void *fps_pixels;
    bool fps_coherent, fps_ready;
    uint32_t fps_width; /* 1.3.3: POKOPIA_FPS_WIDTH, or POKOPIA_FPS_WIDE for a longer text */
    /* R84: AMD FSR 1 (EASU upscale, then RCAS sharpen; compute) in place of the
     * linear blit to the scanout size. Built on first use; the blit remains the
     * fallback. One descriptor-set pair per frame in flight. */
    bool fsr_tried, fsr_ready;
    VkSampler fsr_sampler;
    VkDescriptorSetLayout fsr_set_layout;
    VkPipelineLayout fsr_layouts[2];
    VkPipeline fsr_pipelines[2];
    VkDescriptorPool fsr_pool;
    VkDescriptorSet fsr_sets[3][2];
    VkImage fsr_images[2];
    VkDeviceMemory fsr_memory[2];
    VkImageView fsr_sample_view, fsr_storage_views[2];
    VkFormat fsr_out_format;
    struct { VkImage image; VkFormat format; VkImageView view; } fsr_inputs[8];
    unsigned fsr_input_count;
    /* R86: the on-screen keyboard's two panels (a band across the top and the
     * keyboard across the bottom), one buffer, composited while visible. */
    VkBuffer keyboard_buffer;
    VkDeviceMemory keyboard_memory;
    void *keyboard_pixels;
    bool keyboard_coherent, keyboard_visible;
    uint32_t keyboard_width, keyboard_top, keyboard_bottom;
    /* R92: the port settings menu, one panel centred on the screen while
     * visible; and switches that hide the FPS counter and the debug panel. */
    VkBuffer menu_buffer;
    VkDeviceMemory menu_memory;
    void *menu_pixels;
    bool menu_coherent, menu_visible;
    uint32_t menu_width, menu_height;
    bool fps_hidden, overlay_hidden;
    /* A notice band from the reports' server (gfx-bridge/telemetry.c), top centre while visible. */
    VkBuffer notice_buffer;
    VkDeviceMemory notice_memory;
    void *notice_pixels;
    bool notice_coherent, notice_visible;
    uint32_t notice_width, notice_height;
    /* 1.3.9: the save request's Yes/No prompt, centred (loader_native.c). */
    VkBuffer prompt_buffer;
    VkDeviceMemory prompt_memory;
    void *prompt_pixels;
    bool prompt_coherent, prompt_visible;
    uint32_t prompt_width, prompt_height;
    /* R96: the title screen's "PlayStation Edition" banner (ps_banner.h),
     * blended into the FSR output at (banner_x, banner_y) while banner_alpha
     * is above zero. Built on first use. */
    bool banner_tried, banner_ready;
    /* 1.5.0: Modtopia mods' shapes and colour matrix (gfx-bridge/mods_draw.c), blended into the FSR output: a 1920x1080
     * layer per present slot and the pipeline of gfx-bridge/shaders/mods_overlay.comp, made on first use */
    bool mods_tried, mods_ready;
    VkBuffer mods_buffers[3];
    VkDeviceMemory mods_memory[3];
    uint32_t *mods_layers[3];
    bool mods_coherent[3];
    VkDescriptorSetLayout mods_set_layout;
    VkPipelineLayout mods_layout;
    VkPipeline mods_pipeline;
    VkDescriptorPool mods_pool;
    VkDescriptorSet mods_sets[3];
    VkBuffer banner_buffer;
    VkDeviceMemory banner_memory;
    VkDescriptorSetLayout banner_set_layout;
    VkPipelineLayout banner_layout;
    VkPipeline banner_pipeline;
    VkDescriptorPool banner_pool;
    VkDescriptorSet banner_set;
    float banner_alpha;
    int32_t banner_x, banner_y;
    /* The launch splash (gfx-bridge/splash.c): a whole-display panel, kept until the game's first frame. */
    VkBuffer splash_buffer;
    VkDeviceMemory splash_memory;
    void *splash_pixels;
    /* 1.3.3: frame generation (MihawkGen, gfx-bridge/framegen_glue.cpp). While fg_wanted (set by the caller each
     * frame: the setting is on, FSR is in use and the cap is 60 or off), each upscaled frame is kept in fg_hist and
     * the frame between it and the previous one is generated into fg_out and shown first, one refresh before the
     * real frame. fg_generated counts generated frames shown. */
    bool fg_wanted, fg_tried, fg_ready, fg_have_prev;
    void *fg_ctx;
    /* 1.5.0: which generator fg_wanted asks for (POKOPIA_FRAMEGEN_MIHAWK or _LOSSLESS, set by the caller with it).
     * Lossless (gfx-bridge/lsfg_glue.cpp) is made on first use, once; fg_shown is the image the generated frame is
     * shown from (fg_out, or the Lossless context's own). */
    unsigned fg_kind, fg_kind_last;
    bool fg_images_tried, fg_images_ready, lsfg_tried;
    void *lsfg_ctx;
    VkImage fg_shown;
    VkImage fg_hist[2], fg_out;
    VkDeviceMemory fg_hist_memory[2], fg_out_memory;
    VkImageView fg_hist_views[2], fg_out_view;
    VkImageLayout fg_hist_layout[2];
    uint32_t fg_cur;
    uint64_t fg_generated;
    /* 1.3.4: refreshes each generated frame is shown for (set by the caller with fg_wanted): half of a real
     * frame's refreshes, so the two halves are even (2 at a 30 cap on a 120 Hz display, else 1). */
    uint32_t fg_repeat;
} PokopiaLivePresent;

/* Start with a zeroed object. Borrow an open native swapchain and a dedicated
 * resettable primary command buffer on its graphics queue. The swapchain needs
 * TRANSFER_DST usage and, with capture, TRANSFER_SRC usage. The caller retains
 * both objects and serializes their use with the live game's render queue. */
VkResult pokopia_live_present_init(PokopiaLivePresent *live, VkPhysicalDevice physical,
    PokopiaPresent *present, VkCommandBuffer command, PokopiaGameCapture *capture);

/* Update the optional panel between submissions, then composite it on every
 * game flip. Show it over a blank image before the first game flip. */
VkResult pokopia_live_present_overlay_update(PokopiaLivePresent *live,
    const char *const lines[POKOPIA_OVERLAY_LINES]);
VkResult pokopia_live_present_show_overlay(PokopiaLivePresent *live, uint64_t timeout_ns);
/* R75: one line of text composited at the top-right of every game flip.
 * Same update rules as the panel above. */
VkResult pokopia_live_present_fps_update(PokopiaLivePresent *live, const char *text);

/* R86: the keyboard panels' pixels (4 bytes each; B,G,R,A when *bgra), made on
 * first use at the scanout width: top rows, then bottom rows. Flush after
 * drawing; set keyboard_visible to composite them on every frame. */
VkResult pokopia_live_present_keyboard_pixels(PokopiaLivePresent *live, uint32_t top, uint32_t bottom,
    uint8_t **pixels, uint32_t *width, bool *bgra);
VkResult pokopia_live_present_keyboard_flush(PokopiaLivePresent *live);

/* R92: the menu panel's pixels (width x height, 4 bytes each; B,G,R,A when
 * *bgra), made on first use. Flush after drawing; set menu_visible to show it. */
VkResult pokopia_live_present_menu_pixels(PokopiaLivePresent *live, uint32_t width, uint32_t height,
    uint8_t **pixels, bool *bgra);
VkResult pokopia_live_present_menu_flush(PokopiaLivePresent *live);
/* The setup screen, before any game frame: the menu panel alone on a cleared frame. */
/* The launch splash: an RGBA picture (width x height) scaled to the whole display into a panel of its own; then
 * presented as often as wanted (the TV may not show the first frames), and closed once the game draws. */
VkResult pokopia_live_present_splash_open(PokopiaLivePresent *live, const uint8_t *rgba, uint32_t width, uint32_t height);
VkResult pokopia_live_present_splash_show(PokopiaLivePresent *live, uint64_t timeout_ns);
void pokopia_live_present_splash_close(PokopiaLivePresent *live);
VkResult pokopia_live_present_show_menu(PokopiaLivePresent *live, uint64_t timeout_ns);
/* The notice band's pixels, as the menu's (sized once). */
VkResult pokopia_live_present_notice_pixels(PokopiaLivePresent *live, uint32_t width, uint32_t height,
    uint8_t **pixels, bool *bgra);
VkResult pokopia_live_present_notice_flush(PokopiaLivePresent *live);
/* The same for the save request prompt (shown centred while prompt_visible). */
VkResult pokopia_live_present_prompt_pixels(PokopiaLivePresent *live, uint32_t width, uint32_t height,
    uint8_t **pixels, bool *bgra);
VkResult pokopia_live_present_prompt_flush(PokopiaLivePresent *live);

/* The caller supplies a completed render serial belonging to this image, an
 * exclusive single-sample 2D color image with TRANSFER_SRC usage. The stages
 * and access describe its current layout and last access. The layout is
 * restored before presentation completes. A zero crop selects the full image.
 * Capture errors are reported independently of successful WSI presentation. */
VkResult pokopia_live_present_frame(PokopiaLivePresent *live, const PokopiaLiveFrame *frame,
    uint64_t timeout_ns, VkResult *capture_result);

/* Retire any pending queue work before close, including when a submission
 * failed. The caller then closes the borrowed capture, command and swapchain. */
void pokopia_live_present_close(PokopiaLivePresent *live);

#endif
