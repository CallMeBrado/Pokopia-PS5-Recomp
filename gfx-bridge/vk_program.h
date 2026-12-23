/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_VK_PROGRAM_H
#define POKOPIA_VK_PROGRAM_H

#include "vk_adapter.h"

typedef struct PokopiaVkProgram PokopiaVkProgram;

typedef struct {
    const char *hash, *resources;
    /* R66: the shader's embedded constant section, which NVN binds as hardware c[1]. */
    const void *constants;
    size_t constants_bytes;
} PokopiaVkProgramStage;

typedef struct {
    VkShaderModule module;
    char entry[256];
    bool cached; /* R67: owned by the program; release only forgets it */
    uint64_t varyings; /* Components of locations 0..15 written (vertex) or read (pixel); 4 bits each. */
} PokopiaVkProgramModule;

PokopiaVkProgram *pokopia_vk_program_create(PokopiaVkAdapter *adapter);
void pokopia_vk_program_destroy(PokopiaVkProgram *program);
/* Registered stages retain their hash. Resources are null on a cache miss. */
bool pokopia_vk_program_stage(const PokopiaVkProgram *program, NvnShaderStage stage,
                             PokopiaVkProgramStage *info);
bool pokopia_vk_program_require_stage(const PokopiaVkProgram *program, NvnShaderStage stage,
                                     PokopiaVkProgramStage *info);
/* provided: for a pixel shader, the varyings of the vertex module it is drawn with; UINT64_MAX otherwise.
 * Inputs outside it read as 0, 0, 0, 1, as on the Switch. */
bool pokopia_vk_program_acquire_module(const PokopiaVkProgram *program, NvnShaderStage stage,
                                      uint64_t provided, PokopiaVkProgramModule *out);
void pokopia_vk_program_release_module(const PokopiaVkProgram *program, PokopiaVkProgramModule *module);
NvnFrontProgramLinkResult pokopia_vk_program_link(PokopiaVkProgram *program, const NvnShaderCache *cache,
    const NvnFrontShaderData *shaders, size_t count, FILE *log);

#endif
