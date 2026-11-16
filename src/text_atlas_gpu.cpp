#include "renderer.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace plainroot::graphics {
namespace {

std::uint32_t find_text_atlas_memory_type(VkPhysicalDevice physical_device,
                                          std::uint32_t type_bits,
                                          VkMemoryPropertyFlags properties) {
  VkPhysicalDeviceMemoryProperties memory_properties{};
  vkGetPhysicalDeviceMemoryProperties(physical_device, &memory_properties);
  for (std::uint32_t index = 0; index < memory_properties.memoryTypeCount;
       ++index) {
    if ((type_bits & (1u << index)) != 0 &&
        (memory_properties.memoryTypes[index].propertyFlags & properties) ==
            properties)
      return index;
  }
  return std::numeric_limits<std::uint32_t>::max();
}

}  // namespace

bool VulkanRenderer::create_text_atlas(std::string* error) {
  if (!text_atlas_.configure(font_paths_, error)) return false;
  VkResult result = VK_SUCCESS;
  VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sampler_info.magFilter = VK_FILTER_LINEAR;
  sampler_info.minFilter = VK_FILTER_LINEAR;
  sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.maxLod = 1.0F;
  result = vkCreateSampler(context_.device(), &sampler_info, nullptr, &text_atlas_sampler_);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateSampler", result);
    return false;
  }
  if (!create_text_atlas_image(1, &text_atlas_image_, &text_atlas_memory_,
                               &text_atlas_view_, error))
    return false;
  text_atlas_gpu_pages_ = 1;
  text_atlas_image_initialized_ = false;
  return true;
}

bool VulkanRenderer::create_text_atlas_image(
    std::uint32_t page_count, VkImage* image, VkDeviceMemory* memory,
    VkImageView* view, std::string* error) {
  if (page_count == 0 || page_count > text::TextAtlas::max_page_count ||
      image == nullptr || memory == nullptr || view == nullptr) {
    if (error != nullptr) *error = "invalid text atlas image dimensions";
    return false;
  }
  *image = VK_NULL_HANDLE;
  *memory = VK_NULL_HANDLE;
  *view = VK_NULL_HANDLE;
  const auto image_height = page_count * text::TextAtlas::height;
  VkPhysicalDeviceProperties properties{};
  vkGetPhysicalDeviceProperties(context_.physical_device(), &properties);
  if (image_height > properties.limits.maxImageDimension2D) {
    if (error != nullptr) *error = "text atlas exceeds the device image-size limit";
    return false;
  }
  VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  image_info.imageType = VK_IMAGE_TYPE_2D;
  image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
  image_info.extent = {text::TextAtlas::width, image_height, 1};
  image_info.mipLevels = 1;
  image_info.arrayLayers = 1;
  image_info.samples = VK_SAMPLE_COUNT_1_BIT;
  image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
  image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkResult result = vkCreateImage(context_.device(), &image_info, nullptr, image);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateImage(text atlas)", result);
    return false;
  }
  const auto destroy_partial = [&]() {
    destroy_text_atlas_image(image, memory, view);
  };
  VkMemoryRequirements image_requirements{};
  vkGetImageMemoryRequirements(context_.device(), *image, &image_requirements);
  const auto device_memory = find_text_atlas_memory_type(
      context_.physical_device(), image_requirements.memoryTypeBits,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (device_memory == std::numeric_limits<std::uint32_t>::max()) {
    if (error != nullptr) *error = "no device-local memory for text atlas";
    destroy_partial();
    return false;
  }
  VkMemoryAllocateInfo image_allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  image_allocation.allocationSize = image_requirements.size;
  image_allocation.memoryTypeIndex = device_memory;
  result = vkAllocateMemory(context_.device(), &image_allocation, nullptr, memory);
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateMemory(text atlas)", result);
    destroy_partial();
    return false;
  }
  result = vkBindImageMemory(context_.device(), *image, *memory, 0);
  if (result != VK_SUCCESS) {
    fail(error, "vkBindImageMemory(text atlas)", result);
    destroy_partial();
    return false;
  }
  VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view_info.image = *image;
  view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
  view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  view_info.subresourceRange.levelCount = 1;
  view_info.subresourceRange.layerCount = 1;
  result = vkCreateImageView(context_.device(), &view_info, nullptr, view);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateImageView(text atlas)", result);
    destroy_partial();
    return false;
  }
  return true;
}

void VulkanRenderer::destroy_text_atlas_image(VkImage* image,
                                              VkDeviceMemory* memory,
                                              VkImageView* view) {
  if (context_.device() != VK_NULL_HANDLE) {
    if (view != nullptr && *view != VK_NULL_HANDLE)
      vkDestroyImageView(context_.device(), *view, nullptr);
    if (image != nullptr && *image != VK_NULL_HANDLE)
      vkDestroyImage(context_.device(), *image, nullptr);
    if (memory != nullptr && *memory != VK_NULL_HANDLE)
      vkFreeMemory(context_.device(), *memory, nullptr);
  }
  if (view != nullptr) *view = VK_NULL_HANDLE;
  if (image != nullptr) *image = VK_NULL_HANDLE;
  if (memory != nullptr) *memory = VK_NULL_HANDLE;
}

bool VulkanRenderer::upload_text_atlas_page(VkImage image,
                                            std::uint32_t page,
                                            bool* image_initialized,
                                            bool replacement,
                                            text::TextAtlas::DirtyRegion region,
                                            std::string* error) {
  if (image == VK_NULL_HANDLE || image_initialized == nullptr ||
      page >= text_atlas_.page_count()) {
    if (error != nullptr) *error = "invalid text atlas page upload";
    return false;
  }
  const auto& pixels = text_atlas_.page_pixels(page);
  const auto page_size = static_cast<VkDeviceSize>(text::TextAtlas::width) *
                         text::TextAtlas::height * 4;
  if (pixels.size() != page_size) {
    if (error != nullptr) *error = "text atlas page has an invalid pixel buffer";
    return false;
  }
  const auto region_right = static_cast<std::uint64_t>(region.x) + region.width;
  const auto region_bottom = static_cast<std::uint64_t>(region.y) + region.height;
  if (region.empty() || region_right > text::TextAtlas::width ||
      region_bottom > text::TextAtlas::height) {
    if (error != nullptr) *error = "text atlas dirty region is out of range";
    return false;
  }
  auto upload = std::make_unique<UploadJob>();
  upload->device = context_.device();
  upload->pool = context_.command_pool();
  upload->text_atlas_upload = true;
  upload->replacement_atlas_upload = replacement;
  upload->text_atlas_page = page;
  upload->text_atlas_revision = text_atlas_.page_revision(page);
  const auto region_row_size =
      static_cast<VkDeviceSize>(region.width) * sizeof(std::uint32_t);
  const auto staging_size = region_row_size * region.height;
  VkBufferCreateInfo staging_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  staging_info.size = staging_size;
  staging_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  staging_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkResult result = vkCreateBuffer(context_.device(), &staging_info, nullptr,
                                   &upload->staging_buffer);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateBuffer(text atlas staging)", result);
    return false;
  }
  VkMemoryRequirements staging_requirements{};
  vkGetBufferMemoryRequirements(context_.device(), upload->staging_buffer,
                                &staging_requirements);
  const auto host_memory = find_text_atlas_memory_type(
      context_.physical_device(), staging_requirements.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (host_memory == std::numeric_limits<std::uint32_t>::max()) {
    if (error != nullptr) *error = "no host-visible memory for text atlas upload";
    return false;
  }
  VkMemoryAllocateInfo staging_allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  staging_allocation.allocationSize = staging_requirements.size;
  staging_allocation.memoryTypeIndex = host_memory;
  result = vkAllocateMemory(context_.device(), &staging_allocation, nullptr,
                            &upload->staging_memory);
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateMemory(text atlas staging)", result);
    return false;
  }
  result = vkBindBufferMemory(context_.device(), upload->staging_buffer,
                              upload->staging_memory, 0);
  if (result != VK_SUCCESS) {
    fail(error, "vkBindBufferMemory(text atlas staging)", result);
    return false;
  }
  void* mapped = nullptr;
  result = vkMapMemory(context_.device(), upload->staging_memory, 0, staging_size,
                       0, &mapped);
  if (result != VK_SUCCESS) {
    fail(error, "vkMapMemory(text atlas)", result);
    return false;
  }
  auto* staging_pixels = static_cast<std::uint8_t*>(mapped);
  for (std::uint32_t row = 0; row < region.height; ++row) {
    const auto source_offset =
        (static_cast<std::size_t>(region.y + row) * text::TextAtlas::width +
         region.x) * sizeof(std::uint32_t);
    const auto destination_offset =
        static_cast<std::size_t>(row) * static_cast<std::size_t>(region_row_size);
    std::memcpy(staging_pixels + destination_offset,
                pixels.data() + source_offset,
                static_cast<std::size_t>(region_row_size));
  }
  vkUnmapMemory(context_.device(), upload->staging_memory);

  VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  allocation.commandPool = context_.command_pool();
  allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  allocation.commandBufferCount = 1;
  result = vkAllocateCommandBuffers(context_.device(), &allocation,
                                    &upload->command);
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateCommandBuffers(text atlas)", result);
    return false;
  }
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  result = vkBeginCommandBuffer(upload->command, &begin);
  if (result != VK_SUCCESS) {
    fail(error, "vkBeginCommandBuffer(text atlas)", result);
    return false;
  }
  VkImageMemoryBarrier to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  to_transfer.srcAccessMask = *image_initialized ? VK_ACCESS_SHADER_READ_BIT : 0;
  to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  to_transfer.oldLayout = *image_initialized
                              ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                              : VK_IMAGE_LAYOUT_UNDEFINED;
  to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  to_transfer.image = image;
  to_transfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  to_transfer.subresourceRange.levelCount = 1;
  to_transfer.subresourceRange.layerCount = 1;
  vkCmdPipelineBarrier(
      upload->command,
      *image_initialized ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                         : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
      &to_transfer);
  VkBufferImageCopy copy{};
  copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  copy.imageSubresource.layerCount = 1;
  copy.imageOffset = {
      static_cast<std::int32_t>(region.x),
      static_cast<std::int32_t>(page * text::TextAtlas::height + region.y), 0};
  copy.imageExtent = {region.width, region.height, 1};
  vkCmdCopyBufferToImage(upload->command, upload->staging_buffer, image,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  VkImageMemoryBarrier to_shader = to_transfer;
  to_shader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  vkCmdPipelineBarrier(upload->command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                       0, nullptr, 1, &to_shader);
  result = vkEndCommandBuffer(upload->command);
  if (result != VK_SUCCESS) {
    fail(error, "vkEndCommandBuffer(text atlas)", result);
    return false;
  }
  VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  result = vkCreateFence(context_.device(), &fence_info, nullptr,
                         &upload->completion);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateFence(text atlas)", result);
    return false;
  }
  upload_jobs_.push_back(std::move(upload));
  auto& submitted_upload = *upload_jobs_.back();
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &submitted_upload.command;
  result = vkQueueSubmit(context_.queue(), 1, &submit,
                         submitted_upload.completion);
  if (result != VK_SUCCESS) {
    upload_jobs_.pop_back();
    fail(error, "text atlas page upload", result);
    return false;
  }
  *image_initialized = true;
  return true;
}

bool VulkanRenderer::upload_text_atlas(std::string* error, bool* deferred) {
  if (deferred == nullptr) {
    if (error != nullptr) *error = "text atlas upload state is unavailable";
    return false;
  }
  *deferred = false;
  if (pending_text_atlas_image_ != VK_NULL_HANDLE) {
    while (pending_text_atlas_next_page_ < pending_text_atlas_pages_) {
      const auto page = pending_text_atlas_next_page_;
      if (text_atlas_.page_pixels(page).empty() ||
          !upload_text_atlas_page(pending_text_atlas_image_, page,
                                  &pending_text_atlas_initialized_, true,
                                  {0, 0, text::TextAtlas::width,
                                   text::TextAtlas::height},
                                  error))
        return false;
      pending_text_atlas_revisions_[page] = text_atlas_.page_revision(page);
      ++pending_text_atlas_uploads_;
      ++pending_text_atlas_next_page_;
    }
    if (pending_text_atlas_uploads_ != 0) {
      *deferred = true;
      return true;
    }
    std::string wait_error;
    if (!output_frames_complete(&wait_error)) {
      if (!wait_error.empty()) {
        if (error != nullptr) *error = std::move(wait_error);
        return false;
      }
      *deferred = true;
      return true;
    }
    update_text_atlas_descriptors(pending_text_atlas_view_);
    VkImage old_image = text_atlas_image_;
    VkDeviceMemory old_memory = text_atlas_memory_;
    VkImageView old_view = text_atlas_view_;
    text_atlas_image_ = pending_text_atlas_image_;
    text_atlas_memory_ = pending_text_atlas_memory_;
    text_atlas_view_ = pending_text_atlas_view_;
    text_atlas_gpu_pages_ = pending_text_atlas_pages_;
    text_atlas_image_initialized_ = pending_text_atlas_initialized_;
    pending_text_atlas_image_ = VK_NULL_HANDLE;
    pending_text_atlas_memory_ = VK_NULL_HANDLE;
    pending_text_atlas_view_ = VK_NULL_HANDLE;
    for (std::uint32_t page = 0;
         page < pending_text_atlas_revisions_.size(); ++page)
      text_atlas_.mark_page_uploaded(page,
                                    pending_text_atlas_revisions_[page]);
    pending_text_atlas_pages_ = 0;
    pending_text_atlas_next_page_ = 0;
    pending_text_atlas_initialized_ = false;
    pending_text_atlas_revisions_.clear();
    destroy_text_atlas_image(&old_image, &old_memory, &old_view);
  }

  if (text_atlas_.dirty_pages().empty()) return true;
  std::string wait_error;
  if (!output_frames_complete(&wait_error)) {
    if (!wait_error.empty()) {
      if (error != nullptr) *error = std::move(wait_error);
      return false;
    }
    *deferred = true;
    return true;
  }
  const auto required_pages = static_cast<std::uint32_t>(text_atlas_.page_count());
  if (required_pages > text_atlas_gpu_pages_) {
    if (!create_text_atlas_image(required_pages, &pending_text_atlas_image_,
                                 &pending_text_atlas_memory_,
                                 &pending_text_atlas_view_,
                                 error))
      return false;
    pending_text_atlas_pages_ = required_pages;
    pending_text_atlas_next_page_ = 0;
    pending_text_atlas_uploads_ = 0;
    pending_text_atlas_initialized_ = false;
    pending_text_atlas_revisions_.assign(required_pages, 0);
    return upload_text_atlas(error, deferred);
  }

  bool stale_page_upload_pending = false;
  for (const auto page : text_atlas_.dirty_pages()) {
    if (page >= text_atlas_gpu_pages_) {
      if (error != nullptr) *error = "dirty text atlas page is out of range";
      return false;
    }
    const auto revision = text_atlas_.page_revision(page);
    const auto pending = std::find_if(upload_jobs_.begin(), upload_jobs_.end(),
        [page](const auto& upload) {
          return upload->text_atlas_upload &&
                 !upload->replacement_atlas_upload &&
                 upload->text_atlas_page == page;
        });
    if (pending != upload_jobs_.end()) {
      stale_page_upload_pending |=
          (*pending)->text_atlas_revision != revision;
      continue;
    }
    if (!upload_text_atlas_page(text_atlas_image_, page,
                                &text_atlas_image_initialized_, false,
                                text_atlas_.page_dirty_region(page),
                                error))
      return false;
  }
  *deferred = stale_page_upload_pending;
  return true;
}


}  // namespace plainroot::graphics
