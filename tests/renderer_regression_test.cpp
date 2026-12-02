// GPU entry points below model delayed completion and command recording. The
// renderer and its resource ownership code are the same sources as the library.
#include "renderer_resources.hpp"
#include "present_mode.hpp"

#include <cassert>
#include <cstring>
#include <map>
#include <string_view>

namespace {
template <typename T> T handle(uintptr_t id) { return reinterpret_cast<T>(id); }
std::map<VkFence, VkResult> fences;
std::vector<VkImage> destroyed_images;
struct Draw { uint32_t first; uint32_t count; VkRect2D clip; };
std::vector<Draw> draws;
VkPipeline bound_pipeline{};
VkRect2D draw_clip{};
VkDeviceSize allocation_size{};
VkResult mapping_result = VK_SUCCESS;
unsigned acquisition_count = 0;
unsigned submission_count = 0;
unsigned queue_idle_count = 0;
VkResult first_submission_result = VK_SUCCESS;
VkResult acquisition_result = VK_SUCCESS;
VkResult presentation_result = VK_SUCCESS;
enum class SurfaceLoss { none, acquire, present };
std::vector<VkBuffer> destroyed_buffers;
std::vector<plainroot::graphics::StrokeVertex> allocated_vertices;

void reset_recording() {
  draws.clear();
  bound_pipeline = VK_NULL_HANDLE;
  draw_clip = {};
  allocated_vertices.clear();
  mapping_result = VK_SUCCESS;
  acquisition_count = 0;
  submission_count = queue_idle_count = 0;
  first_submission_result = VK_SUCCESS;
  acquisition_result = presentation_result = VK_SUCCESS;
  destroyed_buffers.clear();
}
} // namespace

extern "C" {
VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice, VkFence fence) {
  const auto found = fences.find(fence);
  return found == fences.end() ? VK_SUCCESS : found->second;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice, VkFence fence, const VkAllocationCallbacks*) {
  fences.erase(fence);
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice, VkImage image, const VkAllocationCallbacks*) {
  destroyed_images.push_back(image);
}
VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice, uint32_t, const VkFence* fence, VkBool32, uint64_t) {
  return vkGetFenceStatus(VK_NULL_HANDLE, *fence) == VK_NOT_READY ? VK_TIMEOUT : VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice, VkSwapchainKHR, uint64_t,
    VkSemaphore, VkFence, uint32_t* index) {
  ++acquisition_count;
  *index = 0;
  return acquisition_result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags) {
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) {
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(VkDevice, uint32_t, const VkFence*) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence fence) {
  const auto result = submission_count++ == 0 ? first_submission_result : VK_SUCCESS;
  if (result == VK_SUCCESS && fence != VK_NULL_HANDLE) fences[fence] = VK_NOT_READY;
  return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue) { ++queue_idle_count; return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR*) {
  return presentation_result;
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline pipeline) {
  bound_pipeline = pipeline;
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D* clip) {
  draw_clip = *clip;
}
VKAPI_ATTR void VKAPI_CALL vkCmdDraw(VkCommandBuffer, uint32_t count, uint32_t,
    uint32_t first, uint32_t) {
  if (bound_pipeline == handle<VkPipeline>(2)) draws.push_back({first, count, draw_clip});
}
#define NOOP(name, args) VKAPI_ATTR void VKAPI_CALL name args {}
NOOP(vkCmdPipelineBarrier, (VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags,
    VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
    const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*))
NOOP(vkCmdBeginRenderPass, (VkCommandBuffer, const VkRenderPassBeginInfo*, VkSubpassContents))
NOOP(vkCmdEndRenderPass, (VkCommandBuffer))
NOOP(vkCmdSetViewport, (VkCommandBuffer, uint32_t, uint32_t, const VkViewport*))
NOOP(vkCmdBindDescriptorSets, (VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout,
    uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*))
NOOP(vkCmdPushConstants, (VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags,
    uint32_t, uint32_t, const void*))
NOOP(vkCmdBindVertexBuffers, (VkCommandBuffer, uint32_t, uint32_t, const VkBuffer*, const VkDeviceSize*))
NOOP(vkCmdCopyBufferToImage, (VkCommandBuffer, VkBuffer, VkImage, VkImageLayout,
    uint32_t, const VkBufferImageCopy*))
NOOP(vkCmdClearColorImage, (VkCommandBuffer, VkImage, VkImageLayout,
    const VkClearColorValue*, uint32_t, const VkImageSubresourceRange*))
NOOP(vkFreeMemory, (VkDevice, VkDeviceMemory, const VkAllocationCallbacks*))
NOOP(vkUnmapMemory, (VkDevice, VkDeviceMemory))
#undef NOOP
VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice, VkBuffer buffer, const VkAllocationCallbacks*) {
  destroyed_buffers.push_back(buffer);
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice, const VkBufferCreateInfo* info,
    const VkAllocationCallbacks*, VkBuffer* buffer) {
  allocation_size = info->size;
  *buffer = handle<VkBuffer>(7);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice, VkBuffer, VkMemoryRequirements* info) {
  *info = {allocation_size, 1, 1};
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice,
    VkPhysicalDeviceMemoryProperties* info) {
  *info = {};
  info->memoryTypeCount = 1;
  info->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks*, VkDeviceMemory* memory) {
  allocated_vertices.resize((info->allocationSize + sizeof(plainroot::graphics::StrokeVertex) - 1) /
                            sizeof(plainroot::graphics::StrokeVertex));
  *memory = handle<VkDeviceMemory>(7);
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) {
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice, VkDeviceMemory, VkDeviceSize,
    VkDeviceSize, VkMemoryMapFlags, void** mapping) {
  if (mapping_result != VK_SUCCESS) return mapping_result;
  *mapping = allocated_vertices.data();
  return VK_SUCCESS;
}
} // extern "C"

namespace plainroot::graphics {
struct RendererRegressionTest {
  static void present_modes() {
    using plainroot::graphics::detail::select_present_mode;
    const std::vector<VkPresentModeKHR> with_mailbox = {
        VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR};
    auto selection = select_present_mode(with_mailbox, 2, 0, true);
    assert(selection.has_value());
    assert(selection->mode == VK_PRESENT_MODE_MAILBOX_KHR);
    assert(selection->image_count == 3);

    selection = select_present_mode(with_mailbox, 2, 0, false);
    assert(selection.has_value());
    assert(selection->mode == VK_PRESENT_MODE_FIFO_KHR);
    assert(selection->image_count == 2);

    selection = select_present_mode(with_mailbox, 2, 2, true);
    assert(selection.has_value());
    assert(selection->mode == VK_PRESENT_MODE_FIFO_KHR);
    assert(selection->image_count == 2);

    selection = select_present_mode(with_mailbox, 3, 4, true);
    assert(selection.has_value());
    assert(selection->mode == VK_PRESENT_MODE_MAILBOX_KHR);
    assert(selection->image_count == 3);

    selection = select_present_mode(
        std::vector<VkPresentModeKHR>{VK_PRESENT_MODE_FIFO_KHR}, 1, 2, true);
    assert(selection.has_value());
    assert(selection->mode == VK_PRESENT_MODE_FIFO_KHR);
    assert(selection->image_count == 2);

    assert(!select_present_mode(
        std::vector<VkPresentModeKHR>{VK_PRESENT_MODE_IMMEDIATE_KHR}, 2, 0,
        true));
    assert(!select_present_mode(with_mailbox, 0, 0, true));
    assert(!select_present_mode(with_mailbox, 3, 2, true));
  }

  static std::unique_ptr<VulkanRenderer> renderer() {
    auto result = std::make_unique<VulkanRenderer>(
        plainroot_gfx_vulkan_options_v1{}, plainroot_gfx_vulkan_surface_provider_v1{},
        std::vector<std::string>{});
    result->ready_ = true;
    return result;
  }
  static VulkanRenderer::OutputFrame& output(VulkanRenderer& renderer) {
    auto out = std::make_unique<VulkanRenderer::OutputFrame>();
    out->global_name = 1;
    out->surface_generation = 1;
    out->extent = {64, 64};
    out->image_damage.assign(1, DamageRegion{true, 0, 0, 64, 64});
    renderer.outputs_.push_back(std::move(out));
    return *renderer.outputs_.back();
  }
  static void lifetime(bool drawing) {
    auto instance = renderer();
    auto image = std::make_unique<VulkanRenderer::RuntimeImage>();
    image->image = handle<VkImage>(11);
    instance->retired_runtime_images_.push_back(std::move(image));
    auto upload = std::make_unique<VulkanRenderer::UploadJob>();
    upload->runtime_image = handle<VkImage>(11);
    upload->completion = handle<VkFence>(12);
    fences[upload->completion] = VK_NOT_READY;
    instance->upload_jobs_.push_back(std::move(upload));
    // Unrelated pending transfers must not keep this image alive after its
    // own upload and all earlier draws complete.
    auto unrelated = std::make_unique<VulkanRenderer::UploadJob>();
    unrelated->runtime_image = handle<VkImage>(15);
    unrelated->completion = handle<VkFence>(14);
    fences[unrelated->completion] = VK_NOT_READY;
    instance->upload_jobs_.push_back(std::move(unrelated));
    if (drawing) {
      auto& out = output(*instance);
      out.in_flight = handle<VkFence>(13);
      out.submission_pending = true;
      fences[out.in_flight] = VK_NOT_READY;
    }
    std::string error;
    assert(instance->collect_completed_uploads(&error));
    assert(destroyed_images.empty());
    fences[handle<VkFence>(12)] = VK_SUCCESS;
    assert(instance->collect_completed_uploads(&error));
    if (drawing) {
      assert(destroyed_images.empty());
      fences[handle<VkFence>(13)] = VK_SUCCESS;
      assert(instance->collect_completed_uploads(&error));
    }
    assert(destroyed_images == std::vector{handle<VkImage>(11)});
  }
  static void destroy_idle_image() {
    auto instance = renderer();
    auto& target = output(*instance);
    target.in_flight = handle<VkFence>(21);
    target.submission_pending = true;
    fences[target.in_flight] = VK_SUCCESS;
    auto image = std::make_unique<VulkanRenderer::RuntimeImage>();
    image->image = handle<VkImage>(22);
    instance->runtime_images_.emplace(1, std::move(image));
    auto upload = std::make_unique<VulkanRenderer::UploadJob>();
    upload->runtime_image = handle<VkImage>(22);
    upload->completion = handle<VkFence>(23);
    fences[upload->completion] = VK_SUCCESS;
    instance->upload_jobs_.push_back(std::move(upload));
    std::string error;
    assert(instance->destroy_image(1, &error));
    assert(destroyed_images == std::vector{handle<VkImage>(22)});
    assert(instance->retired_runtime_images_.empty());
  }
  static void submission(bool v2, bool scale_change, bool stroke_damage) {
    auto instance = renderer();
    auto& out = output(*instance);
    std::string error;
    auto* commands = plainroot_render_command_list_create();
    auto* commands2 = plainroot_render_command_list_v2_create();
    plainroot_gfx_vulkan_frame_v1 frame{sizeof(frame), 1, 1, nullptr, 1, commands};
    plainroot_gfx_vulkan_frame_v2 frame2{sizeof(frame2), 1, 1, nullptr, 1, commands2};
    assert(v2 ? instance->submit_frame_v2(frame2, &error) : instance->submit_frame(frame, &error));
    out.dirty = false;
    out.image_damage.assign(1, DamageRegion{});
    if (stroke_damage) {
      const double points[] = {0, 0, 1, 0, 0, 1, 20, 20, 1, 0, 0, 1};
      plainroot_render_command_v2 command{};
      command.struct_size = sizeof(command);
      command.base.struct_size = sizeof(command.base);
      command.base.type = PLAINROOT_RENDER_COMMAND_POLYLINE;
      command.base.x = command.base.y = 10;
      command.base.width = command.base.height = 20;
      command.base.corner_radius = 4;
      command.base.spectrum = points;
      command.base.spectrum_count = std::size(points);
      command.base.bar_count = 2;
      assert(plainroot_render_command_list_v2_emit(commands2, &command));
    } else if (scale_change) {
      frame.scale = frame2.scale = 2;
      plainroot_render_command_v2 command{};
      command.struct_size = sizeof(command);
      command.base.struct_size = sizeof(command.base);
      command.base.type = PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS;
      command.base.y = 4;
      command.base.width = 10;
      command.base.height = 1;
      command.base.bar_count = 1;
      const double sample = 0;
      command.base.spectrum = &sample;
      command.base.spectrum_count = 1;
      assert(v2 ? plainroot_render_command_list_v2_emit(commands2, &command) :
                  plainroot_render_command_list_emit(commands, &command.base));
    }
    assert(v2 ? instance->submit_frame_v2(frame2, &error) : instance->submit_frame(frame, &error));
    assert(out.dirty);
    assert(out.image_damage[0].valid);
    if (stroke_damage) {
      assert(out.image_damage[0].left <= 2 && out.image_damage[0].right >= 38);
    }
    if (scale_change) assert(out.image_damage[0].top <= 4);
    plainroot_render_command_list_destroy(commands);
    plainroot_render_command_list_v2_destroy(commands2);
  }
  static PreparedCommand polyline(size_t points, bool blue) {
    PreparedCommand prepared;
    prepared.command.type = PLAINROOT_RENDER_COMMAND_POLYLINE;
    prepared.command.bar_count = points;
    prepared.command.corner_radius = 2;
    prepared.command.x = blue ? 30 : 5;
    prepared.command.y = 8;
    for (size_t i = 0; i < points; ++i) {
      const double x = double(i) / (points - 1) * 24;
      prepared.owned_spectrum.insert(prepared.owned_spectrum.end(),
          {x, 0, blue ? 0.0 : 1.0, 0, blue ? 1.0 : 0.0, 1});
    }
    return prepared;
  }
  static void recording(bool capacity, bool clipping, bool fail_mapping = false,
                         VkResult submit_failure = VK_SUCCESS,
                         SurfaceLoss surface_loss = SurfaceLoss::none) {
    reset_recording();
    auto instance = renderer();
    auto& out = output(*instance);
    std::vector<StrokeVertex> initial_vertices(1024 * 1024 / sizeof(StrokeVertex));
    out.stroke_vertex_mapping = initial_vertices.data();
    out.stroke_vertex_capacity = initial_vertices.size() * sizeof(StrokeVertex);
    out.stroke_vertex_buffer = handle<VkBuffer>(2);
    out.render_pass = handle<VkRenderPass>(1);
    out.solid_pipeline = handle<VkPipeline>(1);
    out.stroke_pipeline = handle<VkPipeline>(2);
    out.images.assign(1, handle<VkImage>(1));
    out.initialized.assign(1, true);
    out.framebuffers.assign(1, handle<VkFramebuffer>(1));
    out.render_finished.assign(1, handle<VkSemaphore>(1));
    out.in_flight = handle<VkFence>(4);
    fences[out.in_flight] = VK_SUCCESS;
    out.has_frame_submission = true;
    const size_t count = capacity ? 6 : 2;
    const size_t points = capacity ? 4096 : 2;
    for (size_t i = 0; i < count; ++i) {
      auto command = polyline(points, i % 2 != 0);
      if (clipping) {
        command.command.has_clip = true;
        command.command.clip_x = 4.5F;
        command.command.clip_y = 2.25F;
        command.command.clip_width = 5.2F;
        command.command.clip_height = 8.5F;
      }
      out.submitted_commands.push_back(std::move(command));
      if (!capacity) {
        PreparedCommand rectangle;
        rectangle.command.type = PLAINROOT_RENDER_COMMAND_RECTANGLE;
        rectangle.command.width = rectangle.command.height = 4;
        out.submitted_commands.push_back(std::move(rectangle));
      }
    }
    std::string error;
    if (fail_mapping) {
      mapping_result = VK_ERROR_MEMORY_MAP_FAILED;
      assert(!instance->render_output(out, &error));
      assert(!error.empty());
      assert(out.stroke_vertex_mapping == initial_vertices.data());
      assert(out.stroke_vertex_buffer == handle<VkBuffer>(2));
      assert(acquisition_count == 0);
      assert(destroyed_buffers == std::vector{handle<VkBuffer>(7)});
      return;
    }
    if (submit_failure != VK_SUCCESS) {
      first_submission_result = submit_failure;
      assert(!instance->render_output(out, &error));
      assert(!error.empty());
      assert(!out.submission_pending);
      // Model the fence reset: failed submissions cannot signal it.
      fences[out.in_flight] = VK_NOT_READY;
      assert(instance->output_frames_complete(nullptr));
      if (submit_failure == VK_ERROR_DEVICE_LOST) {
        assert(instance->device_lost());
        assert(submission_count == 1 && queue_idle_count == 0);
      } else {
        assert(!instance->device_lost());
        assert(submission_count == 2 && queue_idle_count == 1);
        // A later attempt must not wait for the unsignaled abandoned fence.
        assert(instance->render_output(out, &error));
        assert(out.submission_pending);
      }
      return;
    }
    if (surface_loss != SurfaceLoss::none) {
      if (surface_loss == SurfaceLoss::acquire)
        acquisition_result = VK_ERROR_SURFACE_LOST_KHR;
      else
        presentation_result = VK_ERROR_SURFACE_LOST_KHR;
      assert(instance->render_output(out, &error));
      assert(instance->needs_recreate() && !out.frame_presented);
      assert(error.empty() && !instance->device_lost());
      assert(acquisition_count == 1);
      assert(submission_count == (surface_loss == SurfaceLoss::acquire ? 0 : 1));
      return;
    }
    assert(instance->render_output(out, &error));
    assert(draws.size() == count);
    for (size_t i = 0; i < count; ++i) {
      assert(draws[i].first == i * points * 2);
      assert(draws[i].count == points * 2);
      const auto* mapped = static_cast<const StrokeVertex*>(out.stroke_vertex_mapping);
      assert(mapped[draws[i].first].color[i % 2 ? 2 : 0] == 1);
      assert(mapped[draws[i].first].color[i % 2 ? 0 : 2] == 0);
      if (clipping) {
        assert(draws[i].clip.offset.x == 4 && draws[i].clip.extent.width == 6);
        assert(draws[i].clip.offset.y == 2 && draws[i].clip.extent.height == 9);
      }
    }
    if (capacity) assert(out.stroke_vertex_capacity >= count * points * 2 * sizeof(StrokeVertex));
  }
  static void provider_snapshot() {
    auto instance = renderer();
    std::vector<plainroot_gfx_vulkan_target_v1> snapshot(2);
    for (auto& target : snapshot) {
      target.struct_size = sizeof(target);
      target.target_id = 1;
    }
    auto& provider = instance->surface_provider_;
    provider.user_data = &snapshot;
    provider.target_count = [](void* data, size_t* count) {
      *count = static_cast<decltype(snapshot)*>(data)->size();
      return 1;
    };
    provider.get_target = [](void* data, size_t index,
                              plainroot_gfx_vulkan_target_v1* target) {
      *target = static_cast<decltype(snapshot)*>(data)->at(index);
      return 1;
    };
    std::vector<RenderTarget> targets;
    std::string error;
    assert(!instance->targets(&targets, &error));
    assert(error.find("duplicate") != std::string::npos);
    snapshot[1].user_tag = handle<void*>(1);
    assert(instance->targets(&targets, &error));
    assert(targets.size() == 2);
    snapshot.clear();
    error.clear();
    assert(!instance->create_surfaces(&error));
    assert(!error.empty());
  }
};
} // namespace plainroot::graphics

int main(int argc, char** argv) {
  assert(argc == 2);
  using Test = plainroot::graphics::RendererRegressionTest;
  const std::string_view name = argv[1];
  if (name == "uploads") Test::lifetime(false);
  else if (name == "present-modes") Test::present_modes();
  else if (name == "draws") Test::lifetime(true);
  else if (name == "idle-image") Test::destroy_idle_image();
  else if (name == "legacy-redraw") Test::submission(false, false, false);
  else if (name == "extended-redraw") Test::submission(true, false, false);
  else if (name == "legacy-scale") Test::submission(false, true, false);
  else if (name == "extended-scale") Test::submission(true, true, false);
  else if (name == "stroke-damage") Test::submission(true, false, true);
  else if (name == "stroke-batches") Test::recording(false, false);
  else if (name == "stroke-clip") Test::recording(false, true);
  else if (name == "stroke-capacity") Test::recording(true, false);
  else if (name == "stroke-allocation-failure") Test::recording(true, false, true);
  else if (name == "provider-snapshot") Test::provider_snapshot();
  else if (name == "submit-failure") Test::recording(false, false, false, VK_ERROR_OUT_OF_HOST_MEMORY);
  else if (name == "device-loss") Test::recording(false, false, false, VK_ERROR_DEVICE_LOST);
  else if (name == "surface-loss") {
    Test::recording(false, false, false, VK_SUCCESS, SurfaceLoss::acquire);
    Test::recording(false, false, false, VK_SUCCESS, SurfaceLoss::present);
  }
  else assert(false);
}
