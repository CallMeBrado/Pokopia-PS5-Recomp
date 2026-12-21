// SPDX-License-Identifier: GPL-3.0-or-later
// (derived from Eden's lsfg_shaders)
#pragma once
#include <map>
#include "lsfg_dll.h"
#include "lsfg_shim.h"
namespace Vulkan {
class LsfgShaders {
 public:
  LsfgShaders() = default;
  LsfgShaders(const Device& device, const lsfg::ShaderModules& code);
  bool IsValid() const { return valid; }
  VkShaderModule Get(u32 shader_id) const;
 private:
  std::map<u32, vk::ShaderModule> modules;
  bool valid = false;
};
}  // namespace Vulkan
