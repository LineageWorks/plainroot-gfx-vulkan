#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace plainroot::graphics {

// Holds the Vulkan instance and owns the logical device, queue, and command
// pool used by the renderer's output targets and passes.
class VulkanContext final {
 public:
  VulkanContext() = default;
  VulkanContext(const VulkanContext&) = delete;
  VulkanContext& operator=(const VulkanContext&) = delete;
  ~VulkanContext();

  bool create_instance(const std::vector<const char*>& extensions,
                       std::string* error);
  bool select_device(std::span<const VkSurfaceKHR> surfaces,
                     std::string* error);
  bool create_device(std::string* error);
  bool create_command_pool(std::string* error);
  VkResult wait_idle() const;
  void shutdown();

  VkInstance instance() const { return instance_; }
  VkPhysicalDevice physical_device() const { return physical_device_; }
  VkDevice device() const { return device_; }
  VkQueue queue() const { return queue_; }
  std::uint32_t queue_family() const { return queue_family_; }
  VkCommandPool command_pool() const { return command_pool_; }
  bool has_present_fences() const { return present_fences_enabled_; }

 private:
  VkInstance instance_ = VK_NULL_HANDLE;
  bool wayland_instance_shared_ = false;
  VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  std::uint32_t queue_family_ = 0;
  VkCommandPool command_pool_ = VK_NULL_HANDLE;
  bool properties2_enabled_ = false;
  bool surface_maintenance_enabled_ = false;
  bool present_fences_enabled_ = false;
};

}  // namespace plainroot::graphics
