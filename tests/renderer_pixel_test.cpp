// Real Vulkan resources, shaders, draws and readback. Only WSI acquisition and
// presentation are replaced: ordinary images form a three-image ring. The
// separate Wayland integration test exercises actual WSI and surface lifetime.
#include "renderer_resources.hpp"

#ifdef PLAINROOT_GRAPH_PIXEL_TESTS
#include <plainroot/graph/graph.hpp>
#include <plainroot/render/canvas.hpp>
#endif
#include <plainroot/render/commands.hpp>
#include <plainroot/render/text.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
VkQueue test_queue{};
std::uint32_t next_image = 0;
std::uint32_t presented_image = 0;
constexpr std::uint32_t image_count = 3;

void require(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}
void check(VkResult result, const char* operation) {
  require(result == VK_SUCCESS,
          std::string(operation) + ": VkResult " + std::to_string(result));
}
} // namespace

extern "C" {
VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(
    VkDevice, VkSwapchainKHR, std::uint64_t, VkSemaphore semaphore,
    VkFence fence, std::uint32_t* index) {
  *index = next_image++ % image_count;
  VkSubmitInfo signal{};
  signal.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  signal.signalSemaphoreCount = 1;
  signal.pSignalSemaphores = &semaphore;
  return vkQueueSubmit(test_queue, 1, &signal, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(
    VkQueue queue, const VkPresentInfoKHR* info) {
  presented_image = info->pImageIndices[0];
  VkFence fence{};
  for (auto* p = static_cast<const VkBaseInStructure*>(info->pNext);
       p != nullptr; p = p->pNext) {
    if (p->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR)
      fence = reinterpret_cast<const VkSwapchainPresentFenceInfoKHR*>(p)->pFences[0];
  }
  const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  VkSubmitInfo wait{};
  wait.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  wait.waitSemaphoreCount = info->waitSemaphoreCount;
  wait.pWaitSemaphores = info->pWaitSemaphores;
  wait.pWaitDstStageMask = &stage;
  return vkQueueSubmit(queue, 1, &wait, fence);
}
}

namespace plainroot::graphics {
struct RendererPixelTest {
  VulkanRenderer renderer{{}, {}, {}};
  std::vector<VkImage> images;
  std::vector<VkDeviceMemory> image_memory;
  VkBuffer read_buffer{};
  VkDeviceMemory read_memory{};
  VkCommandBuffer copy_command{};
  VkFence copy_fence{};
  std::uint32_t width = 128;
  std::uint32_t height = 128;
  std::uint64_t target_generation = 1;
  std::vector<std::uint8_t> pixels;
  std::string error;

  ~RendererPixelTest() {
    const auto device = renderer.context_.device();
    if (!device) return;
    renderer.context_.wait_idle();
    for (auto& output : renderer.outputs_) renderer.destroy_output_frame(*output);
    renderer.outputs_.clear();
    if (copy_fence) vkDestroyFence(device, copy_fence, nullptr);
    if (copy_command)
      vkFreeCommandBuffers(device, renderer.context_.command_pool(), 1,
                           &copy_command);
    destroy_readback_resources();
    destroy_target_images();
    // The renderer destroys its atlas/uploads before the context and command pool.
  }

  std::uint32_t memory_type(std::uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(renderer.context_.physical_device(), &properties);
    for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i)
      if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags)
        return i;
    throw std::runtime_error("required Vulkan memory type is unavailable");
  }
  void allocate(const VkMemoryRequirements& requirements,
                VkMemoryPropertyFlags flags, VkDeviceMemory* memory) {
    VkMemoryAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.allocationSize = requirements.size;
    info.memoryTypeIndex = memory_type(requirements.memoryTypeBits, flags);
    check(vkAllocateMemory(renderer.context_.device(), &info, nullptr, memory), "allocate");
  }

  VkDeviceSize target_byte_count() const {
    return static_cast<VkDeviceSize>(width) * height * 4;
  }

  void destroy_target_images() {
    const auto device = renderer.context_.device();
    for (std::size_t i = 0; i < images.size(); ++i) {
      if (images[i]) vkDestroyImage(device, images[i], nullptr);
      if (i < image_memory.size() && image_memory[i])
        vkFreeMemory(device, image_memory[i], nullptr);
    }
    images.clear();
    image_memory.clear();
  }

  void destroy_readback_resources() {
    const auto device = renderer.context_.device();
    if (read_buffer) vkDestroyBuffer(device, read_buffer, nullptr);
    if (read_memory) vkFreeMemory(device, read_memory, nullptr);
    read_buffer = VK_NULL_HANDLE;
    read_memory = VK_NULL_HANDLE;
  }

  void create_target_frame(std::uint32_t target_width,
                           std::uint32_t target_height,
                           std::uint64_t generation) {
    auto output = std::make_unique<VulkanRenderer::OutputFrame>();
    renderer.outputs_.push_back(std::move(output));
    auto& target = *renderer.outputs_.back();
    target.global_name = 1;
    target.generation = target.surface_generation = generation;
    target.extent = {target_width, target_height};
    target.target_width = target_width;
    target.target_height = target_height;
    target.format = VK_FORMAT_R8G8B8A8_UNORM;
    target.final_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    target.transparent_target = true;
    target.initialized.assign(image_count, false);
    target.image_damage.resize(image_count);
    target.render_finished.resize(image_count);

    images.assign(image_count, VK_NULL_HANDLE);
    image_memory.assign(image_count, VK_NULL_HANDLE);
    const auto device = renderer.context_.device();
    VkSemaphoreCreateInfo semaphore{};
    semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    check(vkCreateSemaphore(device, &semaphore, nullptr,
                            &target.image_available), "acquire semaphore");
    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    check(vkCreateFence(device, &fence, nullptr, &target.in_flight), "draw fence");

    VkCommandBufferAllocateInfo command{};
    command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command.commandPool = renderer.context_.command_pool();
    command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(device, &command, &target.command_buffer),
          "draw command");

    for (std::size_t i = 0; i < image_count; ++i) {
      VkImageCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      info.imageType = VK_IMAGE_TYPE_2D;
      info.format = target.format;
      info.extent = {target_width, target_height, 1};
      info.mipLevels = info.arrayLayers = 1;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      check(vkCreateImage(device, &info, nullptr, &images[i]), "target image");
      VkMemoryRequirements requirements{};
      vkGetImageMemoryRequirements(device, images[i], &requirements);
      allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
               &image_memory[i]);
      check(vkBindImageMemory(device, images[i], image_memory[i], 0),
            "bind target");
      check(vkCreateSemaphore(device, &semaphore, nullptr,
                              &target.render_finished[i]), "present semaphore");
    }
    target.images = images;
    require(renderer.create_solid_resources(target, &error), error);
    require(renderer.create_text_resources(target, &error), error);
  }

  void create_readback_resources() {
    const auto device = renderer.context_.device();
    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = target_byte_count();
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(device, &buffer, nullptr, &read_buffer), "readback buffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, read_buffer, &requirements);
    allocate(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
             &read_memory);
    check(vkBindBufferMemory(device, read_buffer, read_memory, 0),
          "bind readback");
  }

  void recreate_target(std::uint32_t target_width,
                       std::uint32_t target_height,
                       std::uint64_t generation) {
    check(renderer.context_.wait_idle(), "wait before target recreation");
    for (auto& output : renderer.outputs_) renderer.destroy_output_frame(*output);
    renderer.outputs_.clear();
    destroy_readback_resources();
    destroy_target_images();
    width = target_width;
    height = target_height;
    target_generation = generation;
    create_target_frame(width, height, target_generation);
    create_readback_resources();
    next_image = 0;
    presented_image = 0;
  }

  bool initialize() {
    auto& context = renderer.context_;
    // Capability failures skip the real-GPU tests; failures after device setup fail.
    if (!context.create_instance({VK_KHR_SURFACE_EXTENSION_NAME}, &error) ||
        !context.select_device({}, &error) || !context.create_device(&error)) {
      std::fprintf(stderr, "Vulkan pixel test unavailable: %s\n", error.c_str());
      return false;
    }
    require(context.create_command_pool(&error), error);
    test_queue = context.queue();
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(context.physical_device(), &properties);
    std::printf("Pixel test device: %s; presentation fences: %s\n",
                properties.deviceName, context.has_present_fences() ? "yes" : "no");
    renderer.font_paths_ = {PLAINROOT_TEST_FONT_PATH};
    require(renderer.create_text_atlas(&error), error);
    const auto device = context.device();
    auto output_owner = std::make_unique<VulkanRenderer::OutputFrame>();
    auto& output = *output_owner;
    renderer.outputs_.push_back(std::move(output_owner));
    output.global_name = 1;
    output.generation = output.surface_generation = target_generation;
    output.extent = {width, height};
    output.target_width = width;
    output.target_height = height;
    output.format = VK_FORMAT_R8G8B8A8_UNORM;
    output.final_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    output.transparent_target = true;
    output.initialized.assign(image_count, false);
    output.image_damage.resize(image_count);
    output.render_finished.resize(image_count);
    VkSemaphoreCreateInfo semaphore{};
    semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    check(vkCreateSemaphore(device, &semaphore, nullptr,
                            &output.image_available), "acquire semaphore");
    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    check(vkCreateFence(device, &fence, nullptr, &output.in_flight), "draw fence");
    check(vkCreateFence(device, &fence, nullptr, &copy_fence), "copy fence");
    VkCommandBufferAllocateInfo command{};
    command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command.commandPool = context.command_pool();
    command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command.commandBufferCount = 1;
    check(vkAllocateCommandBuffers(device, &command, &output.command_buffer),
          "draw command");
    check(vkAllocateCommandBuffers(device, &command, &copy_command), "copy command");
    images.assign(image_count, VK_NULL_HANDLE);
    image_memory.assign(image_count, VK_NULL_HANDLE);
    for (std::size_t i = 0; i < image_count; ++i) {
      VkImageCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      info.imageType = VK_IMAGE_TYPE_2D;
      info.format = output.format;
      info.extent = {width, height, 1};
      info.mipLevels = info.arrayLayers = 1;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      check(vkCreateImage(device, &info, nullptr, &images[i]), "target image");
      VkMemoryRequirements requirements{};
      vkGetImageMemoryRequirements(device, images[i], &requirements);
      allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &image_memory[i]);
      check(vkBindImageMemory(device, images[i], image_memory[i], 0), "bind target");
      check(vkCreateSemaphore(device, &semaphore, nullptr, &output.render_finished[i]), "present semaphore");
    }
    output.images.assign(images.begin(), images.end());
    require(renderer.create_solid_resources(output, &error), error);
    require(renderer.create_text_resources(output, &error), error);
    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = target_byte_count();
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(device, &buffer, nullptr, &read_buffer), "readback buffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, read_buffer, &requirements);
    allocate(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &read_memory);
    check(vkBindBufferMemory(device, read_buffer, read_memory, 0), "bind readback");
    renderer.ready_ = true;
    return true;
  }

  void render(std::initializer_list<plainroot_render_command_v2> commands) {
    plainroot::render::CommandListV2 list;
    require(list.valid(), "command list allocation");
    std::size_t command_index = 0;
    for (const auto& command : commands) {
      if (!list.emit(command)) {
        throw std::runtime_error(
            "invalid pixel test command " + std::to_string(command_index) +
            " (type " + std::to_string(command.base.type) + ")");
      }
      ++command_index;
    }
    render_commands(list.native_handle());
  }

  void render_commands(const plainroot_render_command_list_v2* list) {
    require(list != nullptr && plainroot_render_command_list_v2_validate(list),
            "valid command list");
    plainroot_gfx_vulkan_frame_v2 frame{};
    frame.struct_size = sizeof(frame);
    frame.target_id = 1;
    frame.target_generation = target_generation;
    frame.scale = 1;
    frame.commands = list;
    const bool submitted = renderer.submit_frame_v2(frame, &error);
    require(submitted, error);
    bool presented = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      plainroot_gfx_vulkan_frame_result_v1 result{sizeof(result), 0};
      require(renderer.render_frame(&result, &error), error);
      check(renderer.context_.wait_idle(), "finish frame/uploads");
      presented = result.flags & PLAINROOT_GFX_VULKAN_FRAME_RESULT_PRESENTED;
    } while (!presented && std::chrono::steady_clock::now() < deadline);
    require(presented, "pixel frame timed out");
    readback();
  }

  void readback() {
    const auto device = renderer.context_.device();
    check(vkResetCommandBuffer(copy_command, 0), "reset readback");
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(copy_command, &begin), "begin readback");
    VkImageMemoryBarrier image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    image.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    image.oldLayout = image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    image.image = images[presented_image];
    image.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(copy_command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(copy_command, image.image, image.oldLayout, read_buffer, 1, &copy);
    VkBufferMemoryBarrier host{};
    host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.buffer = read_buffer;
    host.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(copy_command, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host, 0, nullptr);
    check(vkEndCommandBuffer(copy_command), "end readback");
    check(vkResetFences(device, 1, &copy_fence), "reset copy fence");
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &copy_command;
    check(vkQueueSubmit(test_queue, 1, &submit, copy_fence), "submit readback");
    check(vkWaitForFences(device, 1, &copy_fence, VK_TRUE, 5'000'000'000), "wait readback");
    void* mapping{};
    check(vkMapMemory(device, read_memory, 0, target_byte_count(), 0, &mapping), "map readback");
    pixels.resize(static_cast<std::size_t>(target_byte_count()));
    std::memcpy(pixels.data(), mapping, pixels.size());
    vkUnmapMemory(device, read_memory);
  }

  void expect(unsigned x, unsigned y, std::array<int, 4> expected, int tolerance = 3) {
    require(x < width && y < height, "pixel sample outside render target");
    for (unsigned channel = 0; channel < 4; ++channel) {
      const int actual = pixels[(y * width + x) * 4 + channel];
      if (std::abs(actual - expected[channel]) > tolerance) {
        throw std::runtime_error("pixel (" + std::to_string(x) + "," + std::to_string(y) +
            ") channel " + std::to_string(channel) + ": expected " +
            std::to_string(expected[channel]) + ", got " + std::to_string(actual));
      }
    }
  }

  void solid_audio_brightness() {
    auto& output = *renderer.outputs_.front();
    output.transparent_target = false;
    output.clear_color = {0.9F, 0.4F, 0.2F, 1.0F};
    output.audio_gain = 2.0F;
    require(renderer.update_audio_level(0.75, &error), error);
    render({});
    expect(64, 64, {230, 102, 51, 255});

    output.audio_reactive = true;
    require(renderer.update_audio_level(0.6, &error), error);
    render({});
    expect(64, 64, {255, 128, 64, 255});

    require(renderer.update_audio_level(0.0, &error), error);
    render({});
    expect(64, 64, {230, 102, 51, 255});
  }
};
} // namespace plainroot::graphics

namespace {
plainroot_render_command_v2 shape(unsigned type, float x, float y, float w, float h,
                                  std::array<float, 4> color) {
  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = type;
  command.base.x = x; command.base.y = y;
  command.base.width = w; command.base.height = h;
  std::copy(color.begin(), color.end(), command.base.color);
  return command;
}
plainroot_render_command_v2 layer_scope(unsigned type, float x = 0.0F,
                                         float y = 0.0F,
                                         float opacity = 0.0F) {
  auto command = shape(type, x, y, 0.0F, 0.0F, {0, 0, 0, opacity});
  return command;
}
void strokes(plainroot::graphics::RendererPixelTest& test) {
  const double red[] = {8, 20, 1, 0, 0, 1, 112, 20, 1, 0, 0, 1};
  const double blue[] = {8, 70, 0, 0, 1, 1, 112, 70, 0, 0, 1, 1};
  auto a = shape(PLAINROOT_RENDER_COMMAND_POLYLINE, 0, 0, 120, 80, {1, 1, 1, 1});
  a.base.corner_radius = 8; a.base.bar_count = 2;
  a.base.spectrum = red; a.base.spectrum_count = std::size(red);
  auto b = a; b.base.spectrum = blue;
  const auto middle = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 48, 10, 24, 80, {0, 1, 0, 1});
  test.render({a, middle, b});
  test.expect(20, 20, {255, 0, 0, 255});
  test.expect(60, 20, {0, 255, 0, 255});
  test.expect(60, 70, {0, 0, 255, 255});
  test.expect(20, 70, {0, 0, 255, 255});
  // Reuse every ring image: deleting strokes must erase the old geometry.
  for (unsigned i = 0; i < image_count + 1; ++i) {
    test.render({middle});
    test.expect(20, 20, {0, 0, 0, 0});
    test.expect(20, 70, {0, 0, 0, 0});
    test.expect(60, 20, {0, 255, 0, 255});
  }
}
void blending(plainroot::graphics::RendererPixelTest& test) {
  const auto red = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 8, 8, 80, 80, {1, 0, 0, .5F});
  const auto blue = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 40, 40, 80, 80, {0, 0, 1, .5F});
  test.render({red, blue});
  test.expect(20, 20, {128, 0, 0, 128});
  test.expect(60, 60, {64, 0, 128, 192});
  test.expect(100, 100, {0, 0, 128, 128});
  test.expect(4, 4, {0, 0, 0, 0});
}
void glyphs(plainroot::graphics::RendererPixelTest& test) {
  auto glyph = shape(PLAINROOT_RENDER_COMMAND_TEXT, 20, 25, 30, 16, {1, .5F, 0, .5F});
  glyph.base.text = "I"; glyph.base.font_size = 8;
  test.render({glyph});
  test.expect(21, 22, {128, 64, 0, 128});
  test.expect(18, 22, {0, 0, 0, 0});
  test.expect(24, 22, {0, 0, 0, 0});
  test.expect(21, 26, {0, 0, 0, 0});
  test.expect(21, 21, {0, 0, 0, 0}); // A hole inside the bitmap, not its bounds.
  glyph.base.x += .5F;
  test.render({glyph});
  // Linear atlas sampling at the edge gives half coverage before alpha blend.
  test.expect(20, 22, {64, 32, 0, 64});
}
void arcs(plainroot::graphics::RendererPixelTest& test) {
  auto arc = shape(PLAINROOT_RENDER_COMMAND_ARC, 16, 16, 96, 96, {1, 0, 0, 1});
  arc.base.corner_radius = 8; arc.uv[0] = .75F; arc.uv[1] = .25F;
  test.render({arc});
  test.expect(95, 33, {255, 0, 0, 255});
  test.expect(33, 33, {0, 0, 0, 0});
  test.expect(64, 64, {0, 0, 0, 0});
  test.expect(95, 95, {0, 0, 0, 0});
  arc.uv[1] = 1;
  test.render({arc});
  test.expect(33, 95, {255, 0, 0, 255});
  test.expect(64, 64, {0, 0, 0, 0});
}
void waves(plainroot::graphics::RendererPixelTest& test) {
  auto wave = shape(PLAINROOT_RENDER_COMMAND_WAVY_LINE, 8, 16, 112, 32, {0, 1, 0, 1});
  wave.base.corner_radius = 4; wave.base.bar_gap = 104;
  wave.uv[0] = 8; wave.uv[3] = 1;
  test.render({wave});
  test.expect(36, 40, {0, 255, 0, 255}, 8);
  test.expect(36, 32, {0, 0, 0, 0});
  test.expect(88, 24, {0, 255, 0, 255}, 8);
  wave.uv[1] = .5F;
  test.render({wave});
  test.expect(36, 24, {0, 255, 0, 255}, 8);
  test.expect(36, 40, {0, 0, 0, 0});
  // A radial wave with integer cycles: cardinal samples lie on the midline.
  auto ring = shape(PLAINROOT_RENDER_COMMAND_ARC, 16, 16, 96, 96, {0, 0, 1, 1});
  ring.base.corner_radius = 6; ring.base.bar_gap = 65;
  ring.uv[1] = 1; ring.uv[2] = 8;
  test.render({ring});
  test.expect(101, 64, {0, 0, 255, 255}, 12);
  test.expect(64, 64, {0, 0, 0, 0});
  test.expect(110, 64, {0, 0, 0, 0});
}
void layers(plainroot::graphics::RendererPixelTest& test) {
  auto group = layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 0, 0, .5F);
  const auto red = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 8, 8, 80, 80,
                         {1, 0, 0, 1});
  const auto blue = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 40, 40, 80, 80,
                          {0, 0, 1, 1});
  const auto pop = layer_scope(PLAINROOT_RENDER_COMMAND_POP_LAYER);
  test.render({group, red, blue, pop});
  test.expect(20, 20, {128, 0, 0, 128});
  // The overlap is first resolved inside the group, then receives opacity once.
  test.expect(60, 60, {0, 0, 128, 128});
  test.expect(100, 100, {0, 0, 128, 128});
  test.expect(4, 4, {0, 0, 0, 0});

  // Shared-axis page transitions emit separate sibling scopes for the
  // outgoing and incoming pages. Reusing a layer surface must preserve both
  // contributions in order instead of clearing or replacing the first page.
  auto outgoing = layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 0, 0, .5F);
  auto incoming = layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 0, 0, .5F);
  const auto outgoing_content = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE,
                                     8, 8, 80, 80, {1, 0, 0, 1});
  const auto incoming_content = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE,
                                     8, 8, 80, 80, {0, 0, 1, 1});
  test.render({outgoing, outgoing_content, pop,
               incoming, incoming_content, pop});
  test.expect(40, 40, {64, 0, 128, 192});
  test.expect(4, 4, {0, 0, 0, 0});

  auto clipped = layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 10, 5, 1);
  clipped.base.has_clip = 1;
  clipped.base.clip_x = 20;
  clipped.base.clip_y = 20;
  clipped.base.clip_width = 40;
  clipped.base.clip_height = 40;
  const auto translated = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0,
                                100, 100, {1, 0, 0, 1});
  test.render({clipped, translated, pop});
  test.expect(25, 25, {255, 0, 0, 255});
  test.expect(15, 25, {0, 0, 0, 0});
  test.expect(65, 25, {0, 0, 0, 0});
  test.expect(25, 15, {0, 0, 0, 0});

  auto outer = layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 3, 4, .5F);
  auto inner = layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 5, 6, .5F);
  const auto green = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0, 80, 80,
                           {0, 1, 0, 1});
  test.render({outer, inner, green, pop, pop});
  test.expect(40, 40, {0, 64, 0, 64});
  test.expect(4, 4, {0, 0, 0, 0});

  auto custom_drawing =
      layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 0, 0, .5F);
  auto arc = shape(PLAINROOT_RENDER_COMMAND_ARC, 16, 16, 96, 96,
                   {1, 0, 0, 1});
  arc.base.corner_radius = 8;
  arc.uv[0] = .75F;
  arc.uv[1] = .25F;
  test.render({custom_drawing, arc, pop});
  test.expect(95, 33, {128, 0, 0, 128});
  test.expect(33, 33, {0, 0, 0, 0});
  test.expect(64, 64, {0, 0, 0, 0});

  auto grouped_text =
      layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 0, 0, .5F);
  auto glyph = shape(PLAINROOT_RENDER_COMMAND_TEXT, 20, 25, 30, 16,
                     {1, .5F, 0, 1});
  glyph.base.text = "I";
  glyph.base.font_size = 8;
  test.render({grouped_text, glyph, pop});
  test.expect(21, 22, {128, 64, 0, 128});
  test.expect(18, 22, {0, 0, 0, 0});

  const std::array<double, 10> gradient_stops = {
      0.0, 0.0, 1.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 1.0};
  auto gradient = shape(PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE,
                        8, 8, 80, 80, {1, 1, 1, 1});
  gradient.base.bar_channel = 1;
  gradient.base.bar_count = 2;
  gradient.base.spectrum = gradient_stops.data();
  gradient.base.spectrum_count = gradient_stops.size();
  gradient.uv[0] = 0.0F;
  gradient.uv[1] = 0.5F;
  gradient.uv[2] = 1.0F;
  gradient.uv[3] = 0.5F;
  test.render({grouped_text, gradient, pop});
  test.expect(48, 48, {0, 128, 0, 128});
  test.expect(4, 48, {0, 0, 0, 0});

  const std::array<double, 12> polyline_points = {
      12, 24, 0, 1, 0, 1, 100, 24, 0, 1, 0, 1};
  auto polyline = shape(PLAINROOT_RENDER_COMMAND_POLYLINE,
                        8, 8, 112, 48, {1, 1, 1, 1});
  polyline.base.corner_radius = 8;
  polyline.base.bar_count = 2;
  polyline.base.spectrum = polyline_points.data();
  polyline.base.spectrum_count = polyline_points.size();
  test.render({grouped_text, polyline, pop});
  test.expect(64, 32, {0, 128, 0, 128}, 10);

  const std::array<std::uint8_t, 16> image_pixels = {
      255, 0, 0, 255, 255, 0, 0, 255,
      255, 0, 0, 255, 255, 0, 0, 255};
  plainroot_gfx_vulkan_image_data_v1 image_data{};
  image_data.struct_size = sizeof(image_data);
  image_data.width = 2;
  image_data.height = 2;
  image_data.rgba = image_pixels.data();
  image_data.byte_count = image_pixels.size();
  plainroot_render_image_id image_id = 0;
  require(test.renderer.create_image(image_data, &image_id, &test.error),
          test.error);
  auto image = shape(PLAINROOT_RENDER_COMMAND_IMAGE, 16, 16, 64, 64,
                     {1, 1, 1, 1});
  image.image_id = image_id;
  image.uv[2] = 1.0F;
  image.uv[3] = 1.0F;
  test.render({grouped_text, image, pop});
  test.expect(48, 48, {128, 0, 0, 128});

  test.recreate_target(160, 96, 2);
  auto resized_group =
      layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 12, 8, .5F);
  resized_group.base.has_clip = 1;
  resized_group.base.clip_x = 24;
  resized_group.base.clip_y = 20;
  resized_group.base.clip_width = 40;
  resized_group.base.clip_height = 32;
  const auto resized_content = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE,
                                     0, 0, 128, 80, {1, 0, 0, 1});
  test.render({resized_group, resized_content, pop});
  test.expect(40, 32, {128, 0, 0, 128});
  test.expect(70, 32, {0, 0, 0, 0});
  test.expect(150, 80, {0, 0, 0, 0});
}

void layer_opacity_damage(plainroot::graphics::RendererPixelTest& test) {
  auto group = layer_scope(PLAINROOT_RENDER_COMMAND_PUSH_LAYER, 0, 0, .25F);
  const auto content = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 10, 10, 80, 80,
                             {1, 0, 0, 1});
  const auto pop = layer_scope(PLAINROOT_RENDER_COMMAND_POP_LAYER);
  auto status = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 108, 108, 12, 12,
                      {0, 0, 1, 1});
  for (unsigned frame = 0; frame < image_count; ++frame)
    test.render({group, content, pop, status});
  test.expect(20, 20, {64, 0, 0, 64});
  test.expect(112, 112, {0, 0, 255, 255});

  group.base.color[3] = .75F;
  for (unsigned frame = 0; frame < image_count; ++frame) {
    // Independent damage must not hide the opacity update on an older image.
    status.base.color[1] = frame % 2 == 0 ? 1.0F : 0.5F;
    status.base.color[2] = 0.0F;
    test.render({group, content, pop, status});
    test.expect(112, 112, {0, frame % 2 == 0 ? 255 : 128, 0, 255});
    test.expect(20, 20, {191, 0, 0, 191});
  }
}

void paths(plainroot::graphics::RendererPixelTest& test) {
  using plainroot::render::PathFillRule;
  using plainroot::render::PathSegment;
  using plainroot::render::PathVerb;

  const std::array<PathSegment, 7> concave{{
      {.verb = PathVerb::move_to, .coordinates = {8, 8}},
      {.verb = PathVerb::line_to, .coordinates = {72, 8}},
      {.verb = PathVerb::line_to, .coordinates = {72, 24}},
      {.verb = PathVerb::line_to, .coordinates = {24, 24}},
      {.verb = PathVerb::line_to, .coordinates = {24, 72}},
      {.verb = PathVerb::line_to, .coordinates = {8, 72}},
      {.verb = PathVerb::close},
  }};
  std::vector<double> packed;
  plainroot_render_command_v2 fill_command{};
  require(plainroot::render::make_path_fill(
              shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0, 128, 128,
                    {1, 0, 0, 1}).base,
              concave, PathFillRule::nonzero, &fill_command, packed),
          "build concave path fill");
  test.render({fill_command});
  test.expect(16, 16, {255, 0, 0, 255});
  test.expect(56, 16, {255, 0, 0, 255});
  test.expect(16, 56, {255, 0, 0, 255});
  test.expect(48, 48, {0, 0, 0, 0});
  test.expect(88, 88, {0, 0, 0, 0});

  const std::array<PathSegment, 10> hole{{
      {.verb = PathVerb::move_to, .coordinates = {12, 12}},
      {.verb = PathVerb::line_to, .coordinates = {100, 12}},
      {.verb = PathVerb::line_to, .coordinates = {100, 100}},
      {.verb = PathVerb::line_to, .coordinates = {12, 100}},
      {.verb = PathVerb::close},
      {.verb = PathVerb::move_to, .coordinates = {36, 36}},
      {.verb = PathVerb::line_to, .coordinates = {76, 36}},
      {.verb = PathVerb::line_to, .coordinates = {76, 76}},
      {.verb = PathVerb::line_to, .coordinates = {36, 76}},
      {.verb = PathVerb::close},
  }};
  require(plainroot::render::make_path_fill(
              shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0, 128, 128,
                    {0, 1, 0, 1}).base,
              hole, PathFillRule::even_odd, &fill_command, packed),
          "build even-odd path fill");
  test.render({fill_command});
  test.expect(20, 20, {0, 255, 0, 255});
  test.expect(56, 56, {0, 0, 0, 0});

  const std::array<PathSegment, 2> line{{
      {.verb = PathVerb::move_to, .coordinates = {24, 112}},
      {.verb = PathVerb::line_to, .coordinates = {88, 112}},
  }};
  plainroot_render_command_v2 stroke_command{};
  require(plainroot::render::make_path_stroke(
              shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0, 128, 128,
                    {0, 0, 1, 1}).base,
              line, 8, plainroot::render::PathJoin::round,
              plainroot::render::PathCap::butt, 4, &stroke_command, packed),
          "build path stroke");
  test.render({stroke_command});
  test.expect(21, 112, {0, 0, 0, 0});
  test.expect(28, 112, {0, 0, 255, 255});
  stroke_command.base.bar_gap =
      static_cast<float>(PLAINROOT_RENDER_PATH_CAP_ROUND);
  test.render({stroke_command});
  test.expect(21, 112, {0, 0, 255, 255});
}

void transforms(plainroot::graphics::RendererPixelTest& test) {
  using plainroot::render::AffineTransform;
  const auto common =
      shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0, 1, 1, {0, 0, 0, 0});
  const auto push = [&](AffineTransform transform) {
    return plainroot::render::make_push_transform(common.base, transform);
  };
  const auto pop = plainroot::render::make_pop_transform(common.base);

  const auto rotate_to_center = push({1, 0, 0, 1, 30, 26});
  const auto rotate = push({0, 1, -1, 0, 0, 0});
  const auto rotate_from_center = push({1, 0, 0, 1, -30, -26});
  const auto rectangle = shape(PLAINROOT_RENDER_COMMAND_RECTANGLE,
                               20, 20, 20, 12, {1, 0, 0, 1});
  test.render({rotate_to_center, rotate, rotate_from_center, rectangle,
               pop, pop, pop});
  test.expect(30, 26, {255, 0, 0, 255});
  test.expect(22, 22, {0, 0, 0, 0});

  const auto scale = push({2, 0, 0, 2, 0, 0});
  auto glyph = shape(PLAINROOT_RENDER_COMMAND_TEXT, 20, 25, 30, 16,
                     {1, .5F, 0, .5F});
  glyph.base.text = "I";
  glyph.base.font_size = 8;
  test.render({scale, glyph, pop});
  test.expect(42, 44, {128, 64, 0, 128}, 30);
  test.expect(21, 22, {0, 0, 0, 0});

  const std::array<std::uint8_t, 16> image_pixels = {
      255, 0, 0, 255, 255, 0, 0, 255,
      255, 0, 0, 255, 255, 0, 0, 255};
  plainroot_gfx_vulkan_image_data_v1 image_data{};
  image_data.struct_size = sizeof(image_data);
  image_data.width = 2;
  image_data.height = 2;
  image_data.rgba = image_pixels.data();
  image_data.byte_count = image_pixels.size();
  plainroot_render_image_id image_id = 0;
  require(test.renderer.create_image(image_data, &image_id, &test.error),
          test.error);
  auto image = shape(PLAINROOT_RENDER_COMMAND_IMAGE, 10, 12, 8, 6,
                     {1, 1, 1, 1});
  image.image_id = image_id;
  image.uv[2] = 1.0F;
  image.uv[3] = 1.0F;
  test.render({scale, image, pop});
  test.expect(28, 30, {255, 0, 0, 255});
  test.expect(14, 15, {0, 0, 0, 0});

  const std::array<double, 8> polygon_points{
      16, 16, 32, 16, 32, 32, 16, 32};
  auto polygon = shape(PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON, 0, 0,
                       128, 128, {0, 1, 0, 1});
  polygon.base.bar_count = 4;
  polygon.base.spectrum = polygon_points.data();
  polygon.base.spectrum_count = polygon_points.size();
  test.render({scale, polygon, pop});
  test.expect(40, 40, {0, 255, 0, 255});
  test.expect(20, 20, {0, 0, 0, 0});

  using plainroot::render::PathFillRule;
  using plainroot::render::PathSegment;
  using plainroot::render::PathVerb;
  const std::array<PathSegment, 5> path_segments{{
      {.verb = PathVerb::move_to, .coordinates = {12, 48}},
      {.verb = PathVerb::line_to, .coordinates = {24, 48}},
      {.verb = PathVerb::line_to, .coordinates = {24, 60}},
      {.verb = PathVerb::line_to, .coordinates = {12, 60}},
      {.verb = PathVerb::close},
  }};
  std::vector<double> path_payload;
  plainroot_render_command_v2 path{};
  require(plainroot::render::make_path_fill(
              shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0, 128, 128,
                    {0, 0, 1, 1}).base,
              path_segments, PathFillRule::nonzero, &path, path_payload),
          "build transformed path fill");
  test.render({scale, path, pop});
  test.expect(32, 104, {0, 0, 255, 255});
  test.expect(16, 52, {0, 0, 0, 0});
}

void host_text_layout_transform(
    plainroot::graphics::RendererPixelTest& test) {
  std::array<std::string, 3> font_paths{
      std::getenv("PLAINROOT_RENDER_TEST_FONT") == nullptr
          ? ""
          : std::getenv("PLAINROOT_RENDER_TEST_FONT"),
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf"};
  std::vector<char> font_bytes;
  for (const auto& path : font_paths) {
    if (path.empty()) continue;
    std::ifstream input(path, std::ios::binary);
    if (!input) continue;
    font_bytes.assign(std::istreambuf_iterator<char>(input),
                      std::istreambuf_iterator<char>());
    if (!font_bytes.empty()) break;
  }
  require(!font_bytes.empty(), "a test OpenType font is required for text layouts");
  plainroot_render_text_context_options_v1 context_options{};
  context_options.struct_size = sizeof(context_options);
  context_options.font_data = font_bytes.data();
  context_options.font_data_size = font_bytes.size();
  auto* text_context =
      plainroot_render_text_context_create_v1(&context_options);
  require(text_context != nullptr, "create host text context");
  static constexpr char text_value[] = "I";
  plainroot_render_text_layout_options_v1 layout_options{};
  layout_options.struct_size = sizeof(layout_options);
  layout_options.utf8 = text_value;
  layout_options.utf8_length = sizeof(text_value) - 1;
  layout_options.font_size = 8.0F;
  layout_options.direction = PLAINROOT_RENDER_TEXT_LTR;
  layout_options.language = "en";
  auto* layout = plainroot_render_text_layout_create_v1(text_context,
                                                        &layout_options);
  plainroot_render_text_context_destroy(text_context);
  require(layout != nullptr, "create host text layout");
  plainroot_render_text_metrics_v1 metrics{};
  metrics.struct_size = sizeof(metrics);
  require(plainroot_render_text_layout_metrics_v1(layout, &metrics) != 0,
          "query host text layout metrics");
  require(plainroot_render_text_layout_glyph_count(layout) == 1,
          "host text layout contains the expected glyph");
  auto host_text = shape(PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT, 20, 42, 0, 0,
                         {1, 0, 0, 1});
  host_text.layout = layout;
  using plainroot::render::AffineTransform;
  const auto common =
      shape(PLAINROOT_RENDER_COMMAND_RECTANGLE, 0, 0, 1, 1, {0, 0, 0, 0});
  const auto scale = plainroot::render::make_push_transform(
      common.base, AffineTransform{2, 0, 0, 2, 0, 0});
  const auto pop = plainroot::render::make_pop_transform(common.base);
  test.render({scale, host_text, pop});
  plainroot_render_text_layout_destroy(layout);

  bool transformed_ink = false;
  bool untransformed_ink = false;
  const auto sample_box = [&](int left, int top, int right, int bottom) {
    left = std::clamp(left, 0, static_cast<int>(test.width));
    right = std::clamp(right, 0, static_cast<int>(test.width));
    top = std::clamp(top, 0, static_cast<int>(test.height));
    bottom = std::clamp(bottom, 0, static_cast<int>(test.height));
    for (int y = top; y < bottom; ++y)
      for (int x = left; x < right; ++x)
        if (test.pixels[(static_cast<std::size_t>(y) * test.width + x) * 4 + 3]
            > 16)
          return true;
    return false;
  };
  transformed_ink = sample_box(
      static_cast<int>(std::floor(2.0F * (20.0F + metrics.ink_x))) - 2,
      static_cast<int>(std::floor(2.0F * (42.0F + metrics.ink_y))) - 2,
      static_cast<int>(std::ceil(2.0F * (20.0F + metrics.ink_x +
                                         metrics.ink_width))) + 2,
      static_cast<int>(std::ceil(2.0F * (42.0F + metrics.ink_y +
                                         metrics.ink_height))) + 2);
  untransformed_ink = sample_box(
      static_cast<int>(20.0F + metrics.ink_x) - 2,
      static_cast<int>(42.0F + metrics.ink_y) - 2,
      static_cast<int>(20.0F + metrics.ink_x + metrics.ink_width) + 2,
      static_cast<int>(42.0F + metrics.ink_y + metrics.ink_height) + 2);
  require(transformed_ink,
          "affine transform draws host text layout at transformed bounds");
  require(!untransformed_ink,
          "transformed host text is absent from its original bounds");
}

#ifdef PLAINROOT_GRAPH_PIXEL_TESTS
void graph_scene(plainroot::graphics::RendererPixelTest& test) {
  using namespace plainroot::graph;
  using namespace plainroot::render;

  const CartesianTransform transform{
      Scale{ScaleType::linear, -1.0, 1.0, 12.0, 68.0},
      Scale{ScaleType::linear, -1.0, 1.0, 68.0, 12.0},
  };
  require(transform.validate() == PLAINROOT_GRAPH_RESULT_OK,
          "validate Graph pixel-test transform");

  const std::array<Sample, 3> samples{{
      {-2.0, 0.6, 101, 1},
      {0.0, 0.6, 102, 1},
      {2.0, 0.6, 103, 1},
  }};
  const Layer line_layer{sizeof(plainroot_graph_layer_v1),
                         PLAINROOT_GRAPH_LAYER_LINE,
                         1,
                         samples.data(),
                         static_cast<std::uint32_t>(samples.size()),
                         0.0,
                         0.0,
                         0.0};
  std::array<Geometry, 8> line_geometry{};
  std::uint32_t line_count = 0;
  require(layout_cartesian(transform, std::span<const Layer>(&line_layer, 1),
                           line_geometry, &line_count) ==
              PLAINROOT_GRAPH_RESULT_OK &&
              line_count == 2,
          "generate Graph line geometry");

  std::array<double, PLAINROOT_GRAPH_MAX_TICKS_V1> x_ticks{};
  std::array<double, PLAINROOT_GRAPH_MAX_TICKS_V1> y_ticks{};
  std::uint32_t x_tick_count = 0;
  std::uint32_t y_tick_count = 0;
  require(transform.x.ticks(3, x_ticks, &x_tick_count) ==
                  PLAINROOT_GRAPH_RESULT_OK &&
              transform.y.ticks(3, y_ticks, &y_tick_count) ==
                  PLAINROOT_GRAPH_RESULT_OK,
          "generate Graph axis ticks");
  std::array<Geometry, 2 * PLAINROOT_GRAPH_MAX_TICKS_V1> grid_geometry{};
  std::uint32_t grid_count = 0;
  require(cartesian_grid(transform,
                         std::span<const double>(x_ticks.data(), x_tick_count),
                         std::span<const double>(y_ticks.data(), y_tick_count),
                         true, true, grid_geometry, &grid_count) ==
              PLAINROOT_GRAPH_RESULT_OK,
          "generate Graph grid geometry");
  std::array<Geometry, 2> axis_geometry{};
  std::uint32_t axis_count = 0;
  require(cartesian_axes(transform, axis_geometry, &axis_count) ==
                  PLAINROOT_GRAPH_RESULT_OK &&
              axis_count == 2,
          "generate Graph axes");

  const std::array<PolarSlice, 2> slices{{{201, 1.0}, {202, 1.0}}};
  std::array<Geometry, 2> sectors{};
  std::uint32_t sector_count = 0;
  require(layout_polar(2, slices, 101.0, 96.0, 8.0, 24.0,
                       -std::numbers::pi / 2.0, sectors,
                       &sector_count) == PLAINROOT_GRAPH_RESULT_OK &&
              sector_count == 2,
          "generate Graph polar sectors");

  std::array<std::string, 3> font_paths{
      std::getenv("PLAINROOT_RENDER_TEST_FONT") == nullptr
          ? ""
          : std::getenv("PLAINROOT_RENDER_TEST_FONT"),
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf"};
  std::vector<char> font_bytes;
  for (const auto& path : font_paths) {
    if (path.empty()) continue;
    std::ifstream input(path, std::ios::binary);
    if (!input) continue;
    font_bytes.assign(std::istreambuf_iterator<char>(input),
                      std::istreambuf_iterator<char>());
    if (!font_bytes.empty()) break;
  }
  require(!font_bytes.empty(), "a test OpenType font is required for Graph labels");
  plainroot_render_text_context_options_v1 text_context_options{};
  text_context_options.struct_size = sizeof(text_context_options);
  text_context_options.font_data = font_bytes.data();
  text_context_options.font_data_size = font_bytes.size();
  auto* text_context =
      plainroot_render_text_context_create_v1(&text_context_options);
  require(text_context != nullptr, "create Graph label text context");
  char label_text[32]{};
  const int label_size = std::snprintf(
      label_text, sizeof(label_text), "%.2g", x_ticks[x_tick_count - 1]);
  require(label_size > 0 &&
              static_cast<std::size_t>(label_size) < sizeof(label_text),
          "format Graph x-axis tick label");
  plainroot_render_text_layout_options_v1 label_options{};
  label_options.struct_size = sizeof(label_options);
  label_options.utf8 = label_text;
  label_options.utf8_length = static_cast<std::uint32_t>(label_size);
  label_options.font_size = 12.0F;
  label_options.direction = PLAINROOT_RENDER_TEXT_LTR;
  label_options.language = "en";
  auto* label =
      plainroot_render_text_layout_create_v1(text_context, &label_options);
  plainroot_render_text_context_destroy(text_context);
  require(label != nullptr, "shape Graph tick label");
  plainroot_render_text_metrics_v1 label_metrics{};
  label_metrics.struct_size = sizeof(label_metrics);
  require(plainroot_render_text_layout_metrics_v1(label, &label_metrics) != 0,
          "measure Graph tick label");

  CommandListV2 commands;
  require(commands.valid(), "allocate Graph render command list");
  Canvas2D canvas(commands, {0.0, 0.0, static_cast<double>(test.width),
                             static_cast<double>(test.height)});
  require(canvas.ok(), "create Graph Canvas2D recorder");
  const Rect plot{8.0, 8.0, 70.0, 70.0};
  auto plot_clip = canvas.push_clip(plot);
  require(static_cast<bool>(plot_clip), "clip Graph scene to plot bounds");
  for (std::uint32_t index = 0; index < grid_count; ++index) {
    const auto& line = grid_geometry[index];
    require(canvas.stroke_line({line.points[0], line.points[1]},
                               {line.points[2], line.points[3]},
                               {0.0F, 0.0F, 1.0F, 0.35F}, 1.0F),
            "record Graph grid line");
  }
  for (std::uint32_t index = 0; index < axis_count; ++index) {
    const auto& axis = axis_geometry[index];
    require(canvas.stroke_line({axis.points[0], axis.points[1]},
                               {axis.points[2], axis.points[3]},
                               {0.0F, 1.0F, 0.0F, 1.0F}, 1.5F),
            "record Graph axis");
  }
  for (std::uint32_t index = 0; index < line_count; ++index) {
    const auto& segment = line_geometry[index];
    require(canvas.stroke_line({segment.points[0], segment.points[1]},
                               {segment.points[2], segment.points[3]},
                               {1.0F, 0.0F, 0.0F, 1.0F}, 2.0F),
            "record Graph series segment");
  }
  require(plot_clip.close(), "close Graph plot clip");

  for (std::uint32_t sector_index = 0; sector_index < sector_count;
       ++sector_index) {
    const auto& sector = sectors[sector_index];
    Path path;
    constexpr std::size_t arc_steps = 20;
    const double sweep = sector.end_angle - sector.start_angle;
    for (std::size_t step = 0; step <= arc_steps; ++step) {
      const double angle = sector.start_angle +
                           sweep * static_cast<double>(step) / arc_steps;
      const plainroot::render::Point point{
          sector.points[0] + std::cos(angle) * sector.radius,
          sector.points[1] + std::sin(angle) * sector.radius};
      if (step == 0)
        path.move_to(point);
      else
        path.line_to(point);
    }
    for (std::size_t step = arc_steps + 1; step-- > 0;) {
      const double angle = sector.start_angle +
                           sweep * static_cast<double>(step) / arc_steps;
      path.line_to({sector.points[0] + std::cos(angle) * sector.inner_radius,
                    sector.points[1] + std::sin(angle) * sector.inner_radius});
    }
    path.close();
    const Color color = sector_index == 0 ? Color{1.0F, 0.7F, 0.0F, 1.0F}
                                          : Color{0.0F, 0.3F, 1.0F, 1.0F};
    require(canvas.fill_path(path, color), "record Graph polar sector path");
  }
  constexpr plainroot::render::Point label_baseline{10.0, 90.0};
  require(canvas.draw_text_layout(label, label_baseline,
                                  {1.0F, 1.0F, 1.0F, 1.0F}),
          "record Graph axis label");
  require(canvas.finish(), "finish Graph Canvas2D commands");

  test.render_commands(commands.native_handle());
  plainroot_render_text_layout_destroy(label);

  test.expect(4, 23, {0, 0, 0, 0});
  test.expect(82, 23, {0, 0, 0, 0});
  test.expect(30, 23, {255, 0, 0, 255}, 8);
  test.expect(40, 40, {0, 255, 0, 255}, 8);
  test.expect(115, 96, {255, 179, 0, 255}, 8);
  test.expect(87, 96, {0, 77, 255, 255}, 8);
  test.expect(101, 96, {0, 0, 0, 0});

  const int label_left = static_cast<int>(std::floor(
      label_baseline.x + label_metrics.ink_x)) - 2;
  const int label_top = static_cast<int>(std::floor(
      label_baseline.y + label_metrics.ink_y)) - 2;
  const int label_right = static_cast<int>(std::ceil(
      label_baseline.x + label_metrics.ink_x + label_metrics.ink_width)) + 2;
  const int label_bottom = static_cast<int>(std::ceil(
      label_baseline.y + label_metrics.ink_y + label_metrics.ink_height)) + 2;
  bool label_ink = false;
  for (int y = std::max(0, label_top);
       y < std::min(static_cast<int>(test.height), label_bottom); ++y) {
    for (int x = std::max(0, label_left);
         x < std::min(static_cast<int>(test.width), label_right); ++x) {
      const auto alpha = test.pixels[
          (static_cast<std::size_t>(y) * test.width +
           static_cast<std::size_t>(x)) * 4 + 3];
      if (alpha > 16) label_ink = true;
    }
  }
  require(label_ink, "Graph axis tick label reaches Vulkan pixels");
}
#endif
} // namespace

int main(int argc, char** argv) {
  try {
    plainroot::graphics::RendererPixelTest test;
    if (!test.initialize()) return 77;
    const std::string_view scenario = argc == 2 ? argv[1] : "";
    if (scenario == "strokes") strokes(test);
    else if (scenario == "blending") blending(test);
    else if (scenario == "glyphs") glyphs(test);
    else if (scenario == "arcs") arcs(test);
    else if (scenario == "waves") waves(test);
    else if (scenario == "layers") layers(test);
    else if (scenario == "layer-opacity-damage") layer_opacity_damage(test);
    else if (scenario == "paths") paths(test);
    else if (scenario == "transforms") transforms(test);
    else if (scenario == "host-text") host_text_layout_transform(test);
    else if (scenario == "solid-audio") test.solid_audio_brightness();
#ifdef PLAINROOT_GRAPH_PIXEL_TESTS
    else if (scenario == "graph-scene") graph_scene(test);
#endif
    else throw std::runtime_error("unknown pixel test scenario");
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "Vulkan pixel test: %s\n", error.what());
    return 1;
  }
}
