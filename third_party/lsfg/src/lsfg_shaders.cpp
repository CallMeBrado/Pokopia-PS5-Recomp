// SPDX-License-Identifier: GPL-3.0-or-later
#include "lsfg_shaders.h"
namespace Vulkan {
LsfgShaders::LsfgShaders(const Device&, const lsfg::ShaderModules& code) {
  for (const auto& [id, words] : code) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = words.size() * 4; ci.pCode = words.data();
    VkShaderModule m = VK_NULL_HANDLE;
    if (::vkCreateShaderModule(LsfgDevice(), &ci, nullptr, &m) != VK_SUCCESS) { modules.clear(); return; }
    modules.emplace(id, vk::ShaderModule(m));
  }
  valid = true;
}
VkShaderModule LsfgShaders::Get(u32 id) const {
  auto h = modules.find(id);
  return h == modules.end() ? VK_NULL_HANDLE : *h->second;
}
}  // namespace Vulkan
