#include "vulkan_context.hpp"

#include <vulkan/vulkan_wayland.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace plainroot::graphics {

namespace {

// Some NVIDIA Wayland drivers clear process-wide WSI state when any Wayland
// instance is destroyed. Keep one instance alive across compatible renderers.
// Surfaces, devices, and the resources attached to them remain renderer-owned.
struct WaylandInstances {
  struct Instance {
    VkInstance handle = VK_NULL_HANDLE;
    std::size_t users = 0;
  };

  std::mutex mutex;
  std::map<std::vector<std::string>, Instance> by_extensions;
} wayland_instances;

VkResult retain_wayland_instance(const VkInstanceCreateInfo& info,
                                 VkInstance* instance) {
  std::vector<std::string> extensions(info.ppEnabledExtensionNames,
      info.ppEnabledExtensionNames + info.enabledExtensionCount);
  std::ranges::sort(extensions);

  std::lock_guard lock(wayland_instances.mutex);
  auto& instances = wayland_instances.by_extensions;
  auto [entry, inserted] = instances.try_emplace(std::move(extensions));
  if (inserted) {
    const auto result = vkCreateInstance(&info, nullptr, &entry->second.handle);
    if (result != VK_SUCCESS) {
      instances.erase(entry);
      return result;
    }
  }
  ++entry->second.users;
  *instance = entry->second.handle;
  return VK_SUCCESS;
}

void release_wayland_instance(VkInstance instance) {
  std::lock_guard lock(wayland_instances.mutex);
  auto& instances = wayland_instances.by_extensions;
  auto entry = std::ranges::find_if(instances, [instance](const auto& value) {
    return value.second.handle == instance;
  });
  if (entry != instances.end() && --entry->second.users == 0) {
    vkDestroyInstance(instance, nullptr);
    instances.erase(entry);
  }
}

const char* result_name(VkResult result) {
  switch (result) {
    case VK_SUCCESS: return "success";
    case VK_ERROR_INITIALIZATION_FAILED: return "initialization failed";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "extension not present";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "feature not present";
    case VK_ERROR_DEVICE_LOST: return "device lost";
    default: return "unknown Vulkan error";
  }
}

void set_error(std::string* error, const char* operation, VkResult result) {
  if (error != nullptr)
    *error = std::string(operation) + " failed: " + result_name(result);
}

bool has_device_extension(VkPhysicalDevice device, const char* wanted) {
  std::uint32_t count = 0;
  if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) !=
      VK_SUCCESS)
    return false;
  std::vector<VkExtensionProperties> extensions(count);
  if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count,
                                           extensions.data()) != VK_SUCCESS)
    return false;
  return std::any_of(extensions.begin(), extensions.end(),
                     [wanted](const VkExtensionProperties& extension) {
                       return std::strcmp(extension.extensionName, wanted) == 0;
                     });
}

bool render_stage_profile_enabled() {
  const char* value = std::getenv("PLAINROOT_PROFILE_RENDER_STAGES");
  return value != nullptr && value[0] != '\0' && value[0] != '0';
}

bool has_instance_extension(const char* wanted) {
  std::uint32_t count = 0;
  if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS)
    return false;
  std::vector<VkExtensionProperties> extensions(count);
  if (vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()) !=
      VK_SUCCESS)
    return false;
  return std::any_of(extensions.begin(), extensions.end(),
                     [wanted](const VkExtensionProperties& extension) {
                       return std::strcmp(extension.extensionName, wanted) == 0;
                     });
}

bool supports_present_fences(VkInstance instance, VkPhysicalDevice device) {
  if (!has_device_extension(device, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
    return false;
  VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR feature{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
  VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  features.pNext = &feature;
  const auto get_features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
      vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2KHR"));
  if (get_features2 == nullptr) return false;
  get_features2(device, &features);
  return feature.swapchainMaintenance1 == VK_TRUE;
}

}  // namespace

VulkanContext::~VulkanContext() { shutdown(); }

bool VulkanContext::create_instance(
    const std::vector<const char*>& extensions, std::string* error) {
  if (extensions.empty()) {
    if (error != nullptr) *error = "at least one Vulkan instance extension is required";
    return false;
  }
  VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  application.pApplicationName = "PlainrootDE application";
  application.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
  application.pEngineName = "plainroot";
  application.engineVersion = VK_MAKE_VERSION(0, 1, 0);
  application.apiVersion = VK_API_VERSION_1_0;

  std::vector<const char*> enabled_extensions = extensions;
  properties2_enabled_ = has_instance_extension(
      VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
  if (properties2_enabled_ &&
      std::none_of(enabled_extensions.begin(), enabled_extensions.end(),
                   [](const char* extension) {
                     return std::strcmp(
                         extension,
                         VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0;
                   }))
    enabled_extensions.push_back(
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
  // The device maintenance extension depends on these instance extensions,
  // including when we only use its presentation fences. Keep the ordinary
  // swapchain path available when any optional dependency is missing.
  const auto enabled = [&](const char* name) {
    return std::any_of(enabled_extensions.begin(), enabled_extensions.end(),
        [name](const char* extension) { return std::strcmp(extension, name) == 0; });
  };
  surface_maintenance_enabled_ = properties2_enabled_ &&
      enabled(VK_KHR_SURFACE_EXTENSION_NAME) &&
      has_instance_extension(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) &&
      has_instance_extension(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
  if (surface_maintenance_enabled_) {
    if (!enabled(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME))
      enabled_extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    if (!enabled(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME))
      enabled_extensions.push_back(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
  }
  VkInstanceCreateInfo create_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  create_info.pApplicationInfo = &application;
  create_info.enabledExtensionCount = static_cast<std::uint32_t>(enabled_extensions.size());
  create_info.ppEnabledExtensionNames = enabled_extensions.data();
  wayland_instance_shared_ = enabled(VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
  const VkResult result = wayland_instance_shared_
      ? retain_wayland_instance(create_info, &instance_)
      : vkCreateInstance(&create_info, nullptr, &instance_);
  if (result != VK_SUCCESS) set_error(error, "vkCreateInstance", result);
  return result == VK_SUCCESS;
}

bool VulkanContext::select_device(std::span<const VkSurfaceKHR> surfaces,
                                  std::string* error) {
  std::uint32_t count = 0;
  VkResult result = vkEnumeratePhysicalDevices(instance_, &count, nullptr);
  if (result != VK_SUCCESS || count == 0) {
    if (result != VK_SUCCESS) set_error(error, "vkEnumeratePhysicalDevices", result);
    else if (error != nullptr) *error = "no Vulkan physical device is available";
    return false;
  }
  std::vector<VkPhysicalDevice> devices(count);
  result = vkEnumeratePhysicalDevices(instance_, &count, devices.data());
  if (result != VK_SUCCESS) {
    set_error(error, "vkEnumeratePhysicalDevices", result);
    return false;
  }

  for (const auto device : devices) {
    if (!has_device_extension(device, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
    std::uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> families(family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count,
                                              families.data());
    for (std::uint32_t family = 0; family < family_count; ++family) {
      if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) continue;
      bool presents_everywhere = true;
      for (const auto surface : surfaces) {
        VkBool32 supports_present = VK_FALSE;
        result = vkGetPhysicalDeviceSurfaceSupportKHR(device, family, surface,
                                                       &supports_present);
        if (result != VK_SUCCESS || supports_present == VK_FALSE) {
          presents_everywhere = false;
          break;
        }
      }
      if (presents_everywhere) {
        physical_device_ = device;
        queue_family_ = family;
        present_fences_enabled_ = surface_maintenance_enabled_ &&
                                  supports_present_fences(instance_, device);
        if (render_stage_profile_enabled()) {
          VkPhysicalDeviceProperties properties{};
          vkGetPhysicalDeviceProperties(device, &properties);
          std::fprintf(
              stderr,
              "plainroot-gfx-vulkan-profile event=device vendor_id=0x%04x "
              "device_id=0x%04x type=%u queue_family=%u present_fences=%u "
              "name=%s\n",
              properties.vendorID, properties.deviceID,
              static_cast<unsigned>(properties.deviceType), family,
              present_fences_enabled_ ? 1U : 0U, properties.deviceName);
        }
        return true;
      }
    }
  }
  if (error != nullptr)
    *error = "no Vulkan graphics queue can present to every target";
  return false;
}

bool VulkanContext::create_device(std::string* error) {
  constexpr float priority = 1.0F;
  VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue_info.queueFamilyIndex = queue_family_;
  queue_info.queueCount = 1;
  queue_info.pQueuePriorities = &priority;
  std::vector<const char*> extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR maintenance_feature{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
  if (present_fences_enabled_) {
    extensions.push_back(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    maintenance_feature.swapchainMaintenance1 = VK_TRUE;
  }
  VkDeviceCreateInfo create_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  create_info.queueCreateInfoCount = 1;
  create_info.pQueueCreateInfos = &queue_info;
  create_info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
  create_info.ppEnabledExtensionNames = extensions.data();
  if (present_fences_enabled_) create_info.pNext = &maintenance_feature;
  const VkResult result =
      vkCreateDevice(physical_device_, &create_info, nullptr, &device_);
  if (result != VK_SUCCESS) {
    set_error(error, "vkCreateDevice", result);
    return false;
  }
  vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
  return true;
}

bool VulkanContext::create_command_pool(std::string* error) {
  VkCommandPoolCreateInfo create_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  create_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  create_info.queueFamilyIndex = queue_family_;
  const VkResult result =
      vkCreateCommandPool(device_, &create_info, nullptr, &command_pool_);
  if (result != VK_SUCCESS) set_error(error, "vkCreateCommandPool", result);
  return result == VK_SUCCESS;
}

VkResult VulkanContext::wait_idle() const {
  return device_ == VK_NULL_HANDLE ? VK_SUCCESS : vkDeviceWaitIdle(device_);
}

void VulkanContext::shutdown() {
  if (device_ != VK_NULL_HANDLE) {
    (void)vkDeviceWaitIdle(device_);
    if (command_pool_ != VK_NULL_HANDLE)
      vkDestroyCommandPool(device_, command_pool_, nullptr);
    vkDestroyDevice(device_, nullptr);
  }
  if (instance_ != VK_NULL_HANDLE) {
    if (wayland_instance_shared_)
      release_wayland_instance(instance_);
    else
      vkDestroyInstance(instance_, nullptr);
  }
  command_pool_ = VK_NULL_HANDLE;
  device_ = VK_NULL_HANDLE;
  instance_ = VK_NULL_HANDLE;
  wayland_instance_shared_ = false;
  physical_device_ = VK_NULL_HANDLE;
  queue_ = VK_NULL_HANDLE;
  queue_family_ = 0;
  properties2_enabled_ = false;
  surface_maintenance_enabled_ = false;
  present_fences_enabled_ = false;
}

}  // namespace plainroot::graphics
