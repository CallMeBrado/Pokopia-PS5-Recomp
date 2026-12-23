/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The SPIR-V rewrites of vk_program.c on small hand-written modules, and the module cache with a stand-in device. No game
 * data, no Vulkan driver:
 *   clang -std=gnu11 -O1 -I <Vulkan headers> test_vk_program.c -o test && ./test */
#undef NDEBUG
#include <assert.h>
#include "vk_program.c"

/* The elected lane of a warp reserves room for all of them; id 10 is the ballot from before its branch. */
static void test_warp_ballots(void)
{
    uint32_t w[] = {
        0x07230203, 0x10300, 0, 48, 0,
        0x50153, 1, 10, 2, 3, 0x50051, 4, 11, 10, 0,
        0x6000c, 4, 12, 5, 75, 11, /* FindUMsb: the last active lane */
        0x500aa, 6, 13, 12, 7, 0x300f7, 30, 0,
        0x400fa, 13, 14, 30, 0x200f8, 14,
        0x50153, 1, 15, 2, 3, 0x50051, 4, 16, 15, 0,
        0x4007c, 8, 17, 16, 0x400cd, 8, 18, 17,
        0x200f9, 30, 0x200f8, 30,
        0x50153, 1, 31, 2, 3, 0x50051, 4, 32, 31, 0,
        0x4007c, 8, 33, 32, 0x400cd, 8, 34, 33,
    };
    const size_t n = sizeof w / sizeof *w;
    unsigned changed = 9;
    uint32_t *copy = spirv_warp_ballots(w, n, &changed);
    assert(copy && changed == 1 && copy[43] == 10 && w[43] == 15 && copy[n - 10] == 31);
    copy[43] = 15;
    assert(!memcmp(copy, w, sizeof w)); /* nothing else */
    free(copy);
    assert(!spirv_warp_ballots(w, 4, &changed) && !changed);
    w[39] = 9; /* another predicate */
    assert(!spirv_warp_ballots(w, n, &changed) && !changed);
    w[39] = 3;
    w[19] = 74; /* not FindUMsb */
    assert(!spirv_warp_ballots(w, n, &changed) && !changed);
}

/* Location 6 as storage `s`; ids deliberately shuffled. */
#define VARYING_HEAD(s) \
        0x07230203, 0x10300, 0, 40, 0, \
        0x40047, 15, 30, 6, 0x40047, 25, 30, 1, 0x40047, 26, 11, 15, /* BuiltIn FragCoord is no varying */ \
        0x30016, 6, 32, 0x40015, 3, 32, 1, 0x40017, 7, 6, 4, \
        0x40020, 8, s, 7, 0x40020, 9, s, 6, \
        0x4003b, 8, 15, s, 0x4003b, 8, 25, s, 0x4003b, 8, 26, s, \
        0x4002b, 3, 10, 0, 0x4002b, 3, 12, 3
/* A vertex shader that writes 6.w, and all of 1. */
static uint32_t vs[] = {VARYING_HEAD(3), 0x50036, 2, 30, 0, 31, 0x200f8, 32,
                        0x50041, 9, 33, 15, 12, 0x3003e, 33, 14, 0x3003e, 25, 16, 0x3003e, 26, 16, 0x100fd, 0x10038};
/* A pixel shader that reads 6.w, 6.x, 1.x and FragCoord.x. */
static uint32_t fs[] = {VARYING_HEAD(1), 0x50036, 2, 30, 0, 31, 0x200f8, 32,
                        0x50041, 9, 33, 15, 12, 0x4003d, 6, 34, 33, 0x50041, 9, 35, 15, 10, 0x4003d, 6, 36, 35,
                        0x50041, 9, 37, 25, 10, 0x4003d, 6, 38, 37, 0x50041, 9, 39, 26, 10, 0x4003d, 6, 20, 39,
                        0x100fd, 0x10038};
enum { VN = sizeof vs / sizeof *vs, FN = sizeof fs / sizeof *fs };
#define W6 (UINT64_C(8) << 24)
#define X6 (UINT64_C(1) << 24)
#define X1 (UINT64_C(1) << 4)
#define ALL1 (UINT64_C(15) << 4)

static void test_varyings(void)
{
    uint32_t w[VN];
    memcpy(w, vs, sizeof vs);
    assert(spirv_varyings(w, VN, VARYING_OUTPUT, 0, NULL) == (W6 | ALL1));
    assert(!spirv_varyings(w, VN, VARYING_INPUT, 0, NULL));
    w[VN - 12] = 34; /* a component known only at run time: any of them */
    assert(spirv_varyings(w, VN, VARYING_OUTPUT, 0, NULL) == (UINT64_C(15) << 24 | ALL1));
    w[5] = 0; /* unreadable: assume it writes everything */
    assert(spirv_varyings(w, VN, VARYING_OUTPUT, 0, NULL) == VARYINGS_ALL);

    const size_t body = FN - 45;
    size_t count = 0;
    assert(spirv_varyings(fs, FN, VARYING_INPUT, VARYINGS_ALL, NULL) == (W6 | X6 | X1));
    assert(!spirv_default_inputs(fs, FN, VARYINGS_ALL, &count));
    assert(!spirv_default_inputs(fs, FN, W6 | X6 | X1, &count));
    uint32_t *out = spirv_default_inputs(fs, FN, X1, &count);
    assert(out && count == FN + 8 && out[3] == 42);
    const uint32_t constants[] = {0x4002b, 6, 40, 0, 0x4002b, 6, 41, 0x3f800000};
    assert(!memcmp(out + 5, fs + 5, (body - 5) * sizeof *fs) && !memcmp(out + body, constants, sizeof constants));
    uint32_t want[FN];
    memcpy(want, fs, sizeof fs);
    want[body + 12] = want[body + 21] = 0x40053; /* OpCopyObject */
    want[body + 15] = 41; /* W is 1 */
    want[body + 24] = 40; /* X is 0 */
    assert(!memcmp(out + body + 8, want + body, (FN - body) * sizeof *fs));
    assert(!spirv_default_inputs(out, count, X1, &count));
    free(out);
    assert(!spirv_default_inputs(fs, body, X1, &count)); /* no function */
}

/* --- a pixel shader drawn with several vertex shaders ------------------------------------------------ */
static unsigned created, destroyed;
static size_t created_words;
static VkResult VKAPI_CALL create_module(VkDevice device, const VkShaderModuleCreateInfo *info, const VkAllocationCallbacks *a,
                                         VkShaderModule *module)
{
    (void)device, (void)a;
    created_words = info->codeSize / 4;
    *module = (VkShaderModule)(uintptr_t)(0x1000 + ++created);
    return VK_SUCCESS;
}
static void VKAPI_CALL destroy_module(VkDevice device, VkShaderModule module, const VkAllocationCallbacks *a)
{
    (void)device, (void)module, (void)a;
    ++destroyed;
}
NvnShaderCacheStatus nvn_shader_cache_lookup_key(const NvnShaderCache *cache, const char *hash, NvnShaderStage stage, NvnCachedShader *out)
{
    (void)cache, (void)hash;
    const uint32_t *words = stage == NVN_SHADER_VERTEX ? vs : fs;
    out->word_count = stage == NVN_SHADER_VERTEX ? VN : FN;
    out->words = malloc(out->word_count * sizeof *words);
    memcpy(out->words, words, out->word_count * sizeof *words);
    strcpy(out->entry, "main");
    return NVN_SHADER_CACHE_OK;
}
NvnShaderCacheStatus nvn_shader_cache_find(const NvnShaderCache *cache, const void *code, size_t bytes, const NvnShaderControl *control,
                                           NvnCachedShader *out)
{
    (void)cache, (void)code, (void)bytes, (void)control, (void)out;
    return NVN_SHADER_CACHE_MISSING;
}
void nvn_cached_shader_release(NvnCachedShader *shader)
{
    free(shader->words);
    *shader = (NvnCachedShader){0};
}

static VkShaderModule pixel(PokopiaVkProgram *program, uint64_t provided)
{
    PokopiaVkProgramModule module = {0};
    assert(pokopia_vk_program_acquire_module(program, NVN_SHADER_FRAGMENT, provided, &module));
    assert(module.module && module.varyings == (W6 | X6 | X1));
    VkShaderModule handle = module.module;
    pokopia_vk_program_release_module(program, &module);
    return handle;
}

static void test_modules(void)
{
    static char resources[] = "";
    PokopiaVkProgram program = {.create = create_module, .destroy = destroy_module, .log = stdout};
    strcpy(program.stages[NVN_SHADER_VERTEX].hash, "00000000000000aa");
    strcpy(program.stages[NVN_SHADER_FRAGMENT].hash, "00000000000000bb");
    program.stages[NVN_SHADER_VERTEX].resources = program.stages[NVN_SHADER_FRAGMENT].resources = resources;
    PokopiaVkProgramModule vertex = {0};
    assert(pokopia_vk_program_acquire_module(&program, NVN_SHADER_VERTEX, UINT64_MAX, &vertex));
    assert(created == 1 && created_words == VN && vertex.varyings == (W6 | ALL1));

    /* Its vertex shader leaves out 6.x: a module with that read replaced, kept for every shader that leaves out the same. */
    const VkShaderModule without_x6 = pixel(&program, vertex.varyings);
    assert(created == 2 && created_words == FN + 8);
    assert(pixel(&program, vertex.varyings) == without_x6 && pixel(&program, W6 | X1) == without_x6 && created == 2);
    /* A vertex shader that writes everything gets the module as it is, and both stay. */
    const VkShaderModule whole = pixel(&program, UINT64_MAX);
    assert(created == 3 && created_words == FN && whole != without_x6);
    assert(pixel(&program, W6 | X6 | X1) == whole && pixel(&program, W6 | X1) == without_x6 && pixel(&program, UINT64_MAX) == whole);
    assert(created == 3 && !destroyed);
}

int main(void)
{
    test_warp_ballots();
    test_varyings();
    test_modules();
    puts("PASS warp ballots, inputs the vertex shader leaves out, one pixel module per set of them");
    return 0;
}
