/* The setup screen's graphics session, then the game's, in one process: a function first called in the second one
 * must be looked up with the instance that is alive.
 *   cc -I<Vulkan headers> test_vkloader.c vkloader.c vkthunks.c -o test_vkloader && ./test_vkloader */
#include "vkloader.h"

#include <stdio.h>
#include <string.h>

static struct FakeInstance { int alive; } fakes[2];
static unsigned created, unmapped, waited;

static VKAPI_ATTR VkResult VKAPI_CALL create(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *allocator,
                                             VkInstance *instance)
{
    (void)info, (void)allocator;
    fakes[created].alive = 1;
    *instance = (VkInstance)&fakes[created++];
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL unmap(VkDevice device, VkDeviceMemory memory) { (void)device, (void)memory; ++unmapped; }
static VKAPI_ATTR VkResult VKAPI_CALL wait_idle(VkQueue queue) { (void)queue; ++waited; return VK_SUCCESS; }

/* Like Mesa: the instance's own fields decide what it answers, so a freed one answers nothing. */
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (!strcmp(name, "vkCreateInstance"))
        return (PFN_vkVoidFunction)create;
    if (!instance || !((struct FakeInstance *)instance)->alive)
        return NULL;
    return !strcmp(name, "vkUnmapMemory") ? (PFN_vkVoidFunction)unmap
         : !strcmp(name, "vkQueueWaitIdle") ? (PFN_vkVoidFunction)wait_idle : NULL;
}

int main(void)
{
    VkInstance setup, game;
    vkCreateInstance(NULL, NULL, &setup);
    vkQueueWaitIdle(VK_NULL_HANDLE);
    ((struct FakeInstance *)setup)->alive = 0; /* the setup screen closes */
    vkCreateInstance(NULL, NULL, &game);
    vkQueueWaitIdle(VK_NULL_HANDLE);                 /* looked up before */
    vkUnmapMemory(VK_NULL_HANDLE, VK_NULL_HANDLE);   /* not looked up before */
    const int ok = created == 2 && waited == 2 && unmapped == 1;
    puts(ok ? "PASS vkloader: second instance" : "FAIL vkloader: second instance");
    return !ok;
}
