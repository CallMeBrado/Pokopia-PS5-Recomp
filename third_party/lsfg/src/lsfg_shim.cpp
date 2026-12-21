// SPDX-License-Identifier: GPL-3.0-or-later
// See lsfg_shim.h (with the lsfg-vk derived passes).
#include <cstdio>
#include "lsfg_shim.h"
namespace Vulkan {
namespace {
VkDevice g_device = VK_NULL_HANDLE;
VkPhysicalDevice g_physical = VK_NULL_HANDLE;
char g_error[160];
bool g_failed = false;
void fail(const char* what, int code) {
  if (g_failed) return;
  g_failed = true;
  std::snprintf(g_error, sizeof g_error, "%s failed (%d)", what, code);
}
bool check(VkResult r, const char* what) {
  if (r != VK_SUCCESS) fail(what, int(r));
  return r == VK_SUCCESS;
}
u32 memory_type(u32 bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties p;
  ::vkGetPhysicalDeviceMemoryProperties(g_physical, &p);
  for (u32 i = 0; i < p.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (p.memoryTypes[i].propertyFlags & want) == want) return i;
  fail("finding a memory type", 0);
  return 0;
}
}  // namespace
void LsfgSetDevice(VkDevice d, VkPhysicalDevice p) { g_device = d; g_physical = p; g_failed = false; }
const char* LsfgFailed() { return g_failed ? g_error : nullptr; }
VkDevice LsfgDevice() { return g_device; }

vk::Image MemoryAllocator::CreateImage(const VkImageCreateInfo& info) {
  VkImage image = VK_NULL_HANDLE;
  if (g_failed || !check(::vkCreateImage(g_device, &info, nullptr, &image), "vkCreateImage")) return {};
  VkMemoryRequirements req;
  ::vkGetImageMemoryRequirements(g_device, image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkDeviceMemory mem = VK_NULL_HANDLE;
  if (VkResult r = ::vkAllocateMemory(g_device, &ai, nullptr, &mem); r != VK_SUCCESS) {
    ::vkDestroyImage(g_device, image, nullptr);
    check(r, "vkAllocateMemory (image)");
    return {};
  }
  check(::vkBindImageMemory(g_device, image, mem, 0), "vkBindImageMemory");
  return vk::Image(image, mem);
}

vk::Buffer MemoryAllocator::CreateBuffer(const VkBufferCreateInfo& info, MemoryUsage) {
  VkBuffer buffer = VK_NULL_HANDLE;
  if (g_failed || !check(::vkCreateBuffer(g_device, &info, nullptr, &buffer), "vkCreateBuffer")) return {};
  VkMemoryRequirements req;
  ::vkGetBufferMemoryRequirements(g_device, buffer, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkDeviceMemory mem = VK_NULL_HANDLE;
  if (VkResult r = ::vkAllocateMemory(g_device, &ai, nullptr, &mem); r != VK_SUCCESS) {
    ::vkDestroyBuffer(g_device, buffer, nullptr);
    check(r, "vkAllocateMemory (buffer)");
    return {};
  }
  check(::vkBindBufferMemory(g_device, buffer, mem, 0), "vkBindBufferMemory");
  void* ptr = nullptr;
  if (!check(::vkMapMemory(g_device, mem, 0, VK_WHOLE_SIZE, 0, &ptr), "vkMapMemory")) ptr = nullptr;
  return vk::Buffer(buffer, mem, ptr, info.size);
}

vk::Sampler Device::Logical::CreateSampler(const VkSamplerCreateInfo& info) const {
  VkSampler s = VK_NULL_HANDLE;
  check(::vkCreateSampler(g_device, &info, nullptr, &s), "vkCreateSampler");
  return vk::Sampler(s);
}

vk::ImageView CreateWrappedImageView(const Device&, vk::Image& image, VkFormat format) {
  VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  ci.image = *image; ci.viewType = VK_IMAGE_VIEW_TYPE_2D; ci.format = format;
  ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageView v = VK_NULL_HANDLE;
  check(::vkCreateImageView(g_device, &ci, nullptr, &v), "vkCreateImageView");
  return vk::ImageView(v);
}

vk::DescriptorPool CreateWrappedDescriptorPool(const Device&, size_t max_descriptors, size_t max_sets,
                                               std::initializer_list<VkDescriptorType> types) {
  std::vector<VkDescriptorPoolSize> sizes;
  for (VkDescriptorType t : types) sizes.push_back({t, u32(max_descriptors)});
  VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  ci.maxSets = u32(max_sets); ci.poolSizeCount = u32(sizes.size()); ci.pPoolSizes = sizes.data();
  VkDescriptorPool p = VK_NULL_HANDLE;
  check(::vkCreateDescriptorPool(g_device, &ci, nullptr, &p), "vkCreateDescriptorPool");
  return vk::DescriptorPool(p);
}

vk::DescriptorSetLayout CreateWrappedDescriptorSetLayout(const Device&, std::span<const VkDescriptorType> types,
                                                         VkShaderStageFlags stages) {
  std::vector<VkDescriptorSetLayoutBinding> b(types.size());
  for (size_t i = 0; i < types.size(); ++i) b[i] = {u32(i), types[i], 1, stages, nullptr};
  VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  ci.bindingCount = u32(b.size()); ci.pBindings = b.data();
  VkDescriptorSetLayout l = VK_NULL_HANDLE;
  check(::vkCreateDescriptorSetLayout(g_device, &ci, nullptr, &l), "vkCreateDescriptorSetLayout");
  return vk::DescriptorSetLayout(l);
}

vk::DescriptorSets CreateWrappedDescriptorSets(vk::DescriptorPool& pool, std::span<const VkDescriptorSetLayout> layouts) {
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = *pool; ai.descriptorSetCount = u32(layouts.size()); ai.pSetLayouts = layouts.data();
  std::vector<VkDescriptorSet> sets(layouts.size());
  if (!g_failed) check(::vkAllocateDescriptorSets(g_device, &ai, sets.data()), "vkAllocateDescriptorSets");
  return vk::DescriptorSets(std::move(sets));
}

vk::PipelineLayout CreateWrappedPipelineLayout(const Device&, vk::DescriptorSetLayout& layout) {
  VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  ci.setLayoutCount = 1; ci.pSetLayouts = layout.address();
  VkPipelineLayout l = VK_NULL_HANDLE;
  check(::vkCreatePipelineLayout(g_device, &ci, nullptr, &l), "vkCreatePipelineLayout");
  return vk::PipelineLayout(l);
}

vk::Pipeline CreateWrappedComputePipeline(const Device&, vk::PipelineLayout& layout, VkShaderModule shader) {
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr};
  ci.layout = *layout;
  VkPipeline p = VK_NULL_HANDLE;
  check(::vkCreateComputePipelines(g_device, VK_NULL_HANDLE, 1, &ci, nullptr, &p), "vkCreateComputePipelines");
  return vk::Pipeline(p);
}
}  // namespace Vulkan
