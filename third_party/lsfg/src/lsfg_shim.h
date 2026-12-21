// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal stand-ins for the yuzu/Eden Vulkan wrapper types that Eden's LSFG passes (lsfg_*.cpp,
// derived from lsfg-vk, GPL-3.0-or-later) use. From PS5_WindWakerHD-Lossless; the Pokopia port calls
// Vulkan directly and builds without C++ exceptions, so a failed call is recorded (LsfgFailed) instead of thrown.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <map>
#include <span>
#include <tuple>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s32 = int32_t;
using f32 = float;

namespace VideoCore::FrameGen::PerformanceShader {
constexpr u32 MIPMAPS = 255;
constexpr u32 GENERATE = 256;
constexpr std::array<u32, 4> ALPHA{290, 291, 292, 293};
constexpr std::array<u32, 5> BETA{298, 299, 300, 301, 302};
constexpr std::array<u32, 5> GAMMA{280, 282, 283, 284, 285};
constexpr std::array<u32, 10> DELTA{280, 286, 287, 288, 289, 281, 294, 295, 296, 297};
constexpr u32 NATIVE_FP16_OFFSET = 49;
}  // namespace VideoCore::FrameGen::PerformanceShader

namespace Vulkan {

enum class MemoryUsage { DeviceLocal, Upload };

// the device the wrappers destroy and allocate with (set once by lsfg_present.cpp)
void LsfgSetDevice(VkDevice device, VkPhysicalDevice physical);
VkDevice LsfgDevice();
// the first failed Vulkan call since LsfgSetDevice (nullptr: none); after one, nothing may be recorded
const char* LsfgFailed();

namespace vk {
#define LSFG_HANDLE(Name, VkT, destroy)                                                          \
  class Name {                                                                                   \
    VkT h{};                                                                                     \
   public:                                                                                       \
    Name() = default;                                                                            \
    explicit Name(VkT x) : h(x) {}                                                               \
    Name(Name&& o) noexcept : h(std::exchange(o.h, VkT{})) {}                                    \
    Name& operator=(Name&& o) noexcept { if (this != &o) { reset(); h = std::exchange(o.h, VkT{}); } return *this; } \
    ~Name() { reset(); }                                                                         \
    void reset() { if (h) { destroy(LsfgDevice(), h, nullptr); h = VkT{}; } }                    \
    VkT operator*() const { return h; }                                                          \
    const VkT* address() const { return &h; }                                                    \
    explicit operator bool() const { return h != VkT{}; }                                        \
  };
LSFG_HANDLE(ImageView, VkImageView, ::vkDestroyImageView)
LSFG_HANDLE(Sampler, VkSampler, ::vkDestroySampler)
LSFG_HANDLE(ShaderModule, VkShaderModule, ::vkDestroyShaderModule)
LSFG_HANDLE(PipelineLayout, VkPipelineLayout, ::vkDestroyPipelineLayout)
LSFG_HANDLE(Pipeline, VkPipeline, ::vkDestroyPipeline)
LSFG_HANDLE(DescriptorSetLayout, VkDescriptorSetLayout, ::vkDestroyDescriptorSetLayout)
LSFG_HANDLE(DescriptorPool, VkDescriptorPool, ::vkDestroyDescriptorPool)
#undef LSFG_HANDLE

class Image {
 public:
  Image() = default;
  Image(VkImage i, VkDeviceMemory m) : image(i), memory(m) {}
  Image(Image&& o) noexcept : image(std::exchange(o.image, VK_NULL_HANDLE)), memory(std::exchange(o.memory, VK_NULL_HANDLE)) {}
  Image& operator=(Image&& o) noexcept { if (this != &o) { reset(); image = std::exchange(o.image, VK_NULL_HANDLE); memory = std::exchange(o.memory, VK_NULL_HANDLE); } return *this; }
  ~Image() { reset(); }
  void reset() {
    if (image) ::vkDestroyImage(LsfgDevice(), image, nullptr);
    if (memory) ::vkFreeMemory(LsfgDevice(), memory, nullptr);
    image = VK_NULL_HANDLE; memory = VK_NULL_HANDLE;
  }
  VkImage operator*() const { return image; }
 private:
  VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE;
};

class Buffer {
 public:
  Buffer() = default;
  Buffer(VkBuffer b, VkDeviceMemory m, void* p, VkDeviceSize s) : buffer(b), memory(m), ptr(p), size(s) {}
  Buffer(Buffer&& o) noexcept : buffer(std::exchange(o.buffer, VK_NULL_HANDLE)), memory(std::exchange(o.memory, VK_NULL_HANDLE)), ptr(std::exchange(o.ptr, nullptr)), size(o.size) {}
  Buffer& operator=(Buffer&& o) noexcept { if (this != &o) { reset(); buffer = std::exchange(o.buffer, VK_NULL_HANDLE); memory = std::exchange(o.memory, VK_NULL_HANDLE); ptr = std::exchange(o.ptr, nullptr); size = o.size; } return *this; }
  ~Buffer() { reset(); }
  void reset() {
    if (ptr) ::vkUnmapMemory(LsfgDevice(), memory);
    if (buffer) ::vkDestroyBuffer(LsfgDevice(), buffer, nullptr);
    if (memory) ::vkFreeMemory(LsfgDevice(), memory, nullptr);
    buffer = VK_NULL_HANDLE; memory = VK_NULL_HANDLE; ptr = nullptr;
  }
  VkBuffer operator*() const { return buffer; }
  std::span<u8> Mapped() const {  // a scratch block when the buffer could not be made (LsfgFailed is set)
    static u8 scratch[256];
    return ptr ? std::span<u8>{static_cast<u8*>(ptr), size_t(size)} : std::span<u8>{scratch, std::min<size_t>(size_t(size), sizeof scratch)};
  }
  void Flush() const {}  // host-coherent memory
 private:
  VkBuffer buffer = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; void* ptr = nullptr; VkDeviceSize size = 0;
};

class DescriptorSets {
 public:
  DescriptorSets() = default;
  explicit DescriptorSets(std::vector<VkDescriptorSet> s) : sets(std::move(s)) {}
  VkDescriptorSet operator[](size_t i) const { return sets[i]; }
  size_t size() const { return sets.size(); }
 private:
  std::vector<VkDescriptorSet> sets;  // freed with their pool
};

class CommandBuffer {
 public:
  CommandBuffer() = default;
  CommandBuffer(VkCommandBuffer c) : cmd(c) {}
  VkCommandBuffer Handle() const { return cmd; }
  void Dispatch(u32 x, u32 y, u32 z) const { ::vkCmdDispatch(cmd, x, y, z); }
  void BindPipeline(VkPipelineBindPoint point, VkPipeline p) const { ::vkCmdBindPipeline(cmd, point, p); }
  void BindDescriptorSets(VkPipelineBindPoint point, VkPipelineLayout layout, u32 first, VkDescriptorSet set, std::span<const u32> dynamic) const {
    ::vkCmdBindDescriptorSets(cmd, point, layout, first, 1, &set, u32(dynamic.size()), dynamic.data());
  }
  void PipelineBarrier(VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags flags,
                       std::span<const VkMemoryBarrier> mem, std::span<const VkBufferMemoryBarrier> buf,
                       std::span<const VkImageMemoryBarrier> img) const {
    ::vkCmdPipelineBarrier(cmd, src, dst, flags, u32(mem.size()), mem.data(), u32(buf.size()), buf.data(), u32(img.size()), img.data());
  }
 private:
  VkCommandBuffer cmd = VK_NULL_HANDLE;
};
}  // namespace vk

class MemoryAllocator {
 public:
  vk::Image CreateImage(const VkImageCreateInfo& info);
  vk::Buffer CreateBuffer(const VkBufferCreateInfo& info, MemoryUsage usage);
};

class Device {
 public:
  struct Logical {
    void UpdateDescriptorSets(std::span<const VkWriteDescriptorSet> writes, std::span<const VkCopyDescriptorSet> copies) const {
      if (LsfgFailed()) return;
      ::vkUpdateDescriptorSets(LsfgDevice(), u32(writes.size()), writes.data(), u32(copies.size()), copies.data());
    }
    vk::Sampler CreateSampler(const VkSamplerCreateInfo& info) const;
  };
  Logical GetLogical() const { return {}; }
};

class LsfgShaders;  // lsfg_shaders.h

vk::ImageView CreateWrappedImageView(const Device& device, vk::Image& image, VkFormat format);
vk::DescriptorPool CreateWrappedDescriptorPool(const Device& device, size_t max_descriptors, size_t max_sets,
                                               std::initializer_list<VkDescriptorType> types);
vk::DescriptorSetLayout CreateWrappedDescriptorSetLayout(const Device& device, std::span<const VkDescriptorType> types,
                                                         VkShaderStageFlags stages);
vk::DescriptorSets CreateWrappedDescriptorSets(vk::DescriptorPool& pool, std::span<const VkDescriptorSetLayout> layouts);
vk::PipelineLayout CreateWrappedPipelineLayout(const Device& device, vk::DescriptorSetLayout& layout);
vk::Pipeline CreateWrappedComputePipeline(const Device& device, vk::PipelineLayout& layout, VkShaderModule shader);

}  // namespace Vulkan
