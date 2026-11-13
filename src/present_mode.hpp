#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace plainroot::graphics::detail {

struct PresentModeSelection {
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  std::uint32_t image_count = 0;
};

inline std::optional<PresentModeSelection> select_present_mode(
    const std::vector<VkPresentModeKHR>& available,
    std::uint32_t minimum_image_count,
    std::uint32_t maximum_image_count, bool prefer_low_latency) {
  if (minimum_image_count == 0 ||
      (maximum_image_count != 0 &&
       maximum_image_count < minimum_image_count))
    return std::nullopt;

  const auto supports = [&](VkPresentModeKHR mode) {
    return std::find(available.begin(), available.end(), mode) != available.end();
  };
  if (!supports(VK_PRESENT_MODE_FIFO_KHR)) return std::nullopt;

  if (prefer_low_latency && supports(VK_PRESENT_MODE_MAILBOX_KHR) &&
      (maximum_image_count == 0 || maximum_image_count >= 3)) {
    const std::uint32_t image_count =
        std::max(3u, minimum_image_count);
    if (maximum_image_count == 0 || image_count <= maximum_image_count)
      return PresentModeSelection{VK_PRESENT_MODE_MAILBOX_KHR, image_count};
  }

  std::uint32_t image_count = std::max(2u, minimum_image_count);
  if (maximum_image_count != 0)
    image_count = std::min(image_count, maximum_image_count);
  return PresentModeSelection{VK_PRESENT_MODE_FIFO_KHR, image_count};
}

}  // namespace plainroot::graphics::detail
