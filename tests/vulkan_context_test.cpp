#include "vulkan_context.hpp"

#include <vulkan/vulkan_wayland.h>

#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>
#include <vector>

namespace {
std::vector<std::string> available_extensions;
std::vector<std::string> enabled_instance_extensions;
std::vector<std::string> enabled_device_extensions;
bool maintenance_feature = true;
bool fail_instance_creation = false;
uintptr_t next_instance = 1;
std::vector<VkInstance> destroyed_instances;

template <typename Handle> Handle handle() {
  return reinterpret_cast<Handle>(1);
}

bool contains(const std::vector<std::string>& names, const char* name) {
  return std::find(names.begin(), names.end(), name) != names.end();
}

void VKAPI_CALL get_features(VkPhysicalDevice, VkPhysicalDeviceFeatures2* features) {
  auto* maintenance = static_cast<VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR*>(
      features->pNext);
  maintenance->swapchainMaintenance1 = maintenance_feature;
}
} // namespace

extern "C" {
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(
    const char*, uint32_t* count, VkExtensionProperties* properties) {
  if (properties != nullptr) {
    assert(*count >= available_extensions.size());
    for (size_t i = 0; i < available_extensions.size(); ++i)
      std::strcpy(properties[i].extensionName, available_extensions[i].c_str());
  }
  *count = static_cast<uint32_t>(available_extensions.size());
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(
    const VkInstanceCreateInfo* info, const VkAllocationCallbacks*, VkInstance* instance) {
  if (fail_instance_creation) return VK_ERROR_INITIALIZATION_FAILED;
  enabled_instance_extensions.assign(info->ppEnabledExtensionNames,
      info->ppEnabledExtensionNames + info->enabledExtensionCount);
  *instance = reinterpret_cast<VkInstance>(next_instance++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks*) {
  destroyed_instances.push_back(instance);
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(
    VkInstance, uint32_t* count, VkPhysicalDevice* devices) {
  *count = 1;
  if (devices) *devices = handle<VkPhysicalDevice>();
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice, const char*, uint32_t* count, VkExtensionProperties* properties) {
  *count = 2;
  if (properties) {
    std::strcpy(properties[0].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    std::strcpy(properties[1].extensionName, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
  }
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(
    VkPhysicalDevice, uint32_t* count, VkQueueFamilyProperties* properties) {
  *count = 1;
  if (properties) {
    properties->queueFlags = VK_QUEUE_GRAPHICS_BIT;
    properties->queueCount = 1;
  }
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceSupportKHR(
    VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32* supported) {
  *supported = VK_TRUE;
  return VK_SUCCESS;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char* name) {
  assert(std::strcmp(name, "vkGetPhysicalDeviceFeatures2KHR") == 0);
  return reinterpret_cast<PFN_vkVoidFunction>(get_features);
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(
    VkPhysicalDevice, const VkDeviceCreateInfo* info,
    const VkAllocationCallbacks*, VkDevice* device) {
  enabled_device_extensions.assign(info->ppEnabledExtensionNames,
      info->ppEnabledExtensionNames + info->enabledExtensionCount);
  const bool maintenance = contains(enabled_device_extensions,
      VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
  if (maintenance) {
    assert(contains(enabled_instance_extensions,
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME));
    assert(contains(enabled_instance_extensions,
        VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME));
    assert(contains(enabled_instance_extensions,
        VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME));
    const auto* feature = static_cast<
        const VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR*>(info->pNext);
    assert(feature && feature->swapchainMaintenance1);
  } else {
    assert(info->pNext == nullptr);
  }
  *device = handle<VkDevice>();
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue* queue) {
  *queue = handle<VkQueue>();
}
VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice) { return VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice, const VkAllocationCallbacks*) {}
} // extern "C"

void check_optional_extensions() {
  const std::vector<std::string> optional = {
      VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
      VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
      VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME};
  // Each missing dependency must disable maintenance; device support alone
  // does not make the extension legal to enable.
  for (size_t missing = 0; missing <= optional.size(); ++missing) {
    available_extensions = optional;
    if (missing < optional.size())
      available_extensions.erase(available_extensions.begin() + missing);
    plainroot::graphics::VulkanContext context;
    std::string error;
    assert(context.create_instance({VK_KHR_SURFACE_EXTENSION_NAME}, &error));
    assert(context.select_device({}, &error));
    assert(context.has_present_fences() == (missing == optional.size()));
    assert(context.create_device(&error));
  }
  available_extensions = optional;
  maintenance_feature = false;
  plainroot::graphics::VulkanContext context;
  std::string error;
  // Dependencies already requested by a host are not added twice.
  assert(context.create_instance({VK_KHR_SURFACE_EXTENSION_NAME,
      VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
      VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME}, &error));
  assert(enabled_instance_extensions.size() == 4);
  assert(context.select_device({}, &error));
  assert(!context.has_present_fences());
  assert(context.create_device(&error));
}

void check_wayland_instance_lifetime() {
  using plainroot::graphics::VulkanContext;
  const auto *surface = VK_KHR_SURFACE_EXTENSION_NAME;
  const auto *wayland = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
  const auto *debug = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
  destroyed_instances.clear();
  std::string error;
  VulkanContext bar;
  VulkanContext popup;
  VulkanContext other_extensions;

  fail_instance_creation = true;
  assert(!bar.create_instance({surface, wayland}, &error));
  assert(bar.instance() == VK_NULL_HANDLE);
  fail_instance_creation = false;
  assert(bar.create_instance({surface, wayland}, &error));
  const auto first = bar.instance();
  assert(popup.create_instance({wayland, surface}, &error));
  assert(popup.instance() == first);
  assert(other_extensions.create_instance({surface, wayland, debug}, &error));
  const auto different = other_extensions.instance();
  assert(different != first);

  popup.shutdown();
  assert(destroyed_instances.empty());
  assert(popup.create_instance({surface, wayland}, &error));
  assert(popup.instance() == first);
  bar.shutdown();
  assert(destroyed_instances.empty());
  popup.shutdown();
  assert(destroyed_instances == std::vector{first});
  other_extensions.shutdown();
  assert((destroyed_instances == std::vector{first, different}));

  assert(bar.create_instance({surface, wayland}, &error));
  assert(bar.instance() != first);
}

int main() {
  check_optional_extensions();
  check_wayland_instance_lifetime();
}
