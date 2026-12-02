#pragma once

#include "text_atlas.hpp"
#include "vulkan_context.hpp"

#include <plainroot/gfx/vulkan.h>

#include <vulkan/vulkan.h>

#include <cstdint>
#include <array>
#include <memory>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <unordered_map>
#include <utility>

namespace plainroot::graphics {

struct RendererImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> rgba;
};

struct RendererSettings {
  std::array<float, 4> clear_color{0.025F, 0.035F, 0.06F, 1.0F};
  bool audio_reactive = false;
  float audio_gain = 1.0F;
};

struct FrameAffineTransform {
  float a = 1.0F;
  float b = 0.0F;
  float c = 0.0F;
  float d = 1.0F;
  float tx = 0.0F;
  float ty = 0.0F;
};

struct PreparedCommand {
  plainroot_render_command_v1 command{};
  std::vector<text::TextQuad> text_quads;
  std::vector<std::array<float, 2>> path_triangles;
  std::string owned_text;
  std::vector<double> owned_spectrum;
  plainroot_render_image_id image_id = 0;
  float uv[4]{0.0F, 0.0F, 1.0F, 1.0F};
  FrameAffineTransform transform{};
  bool empty_clip = false;
};

struct RenderTarget {
  std::uint64_t target_id = 0;
  void* user_tag = nullptr;
  std::string target_name;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint64_t generation = 0;
  std::uint32_t flags = 0;
};

class VulkanRenderer final {
 public:
  VulkanRenderer(const plainroot_gfx_vulkan_options_v1& options,
                 const plainroot_gfx_vulkan_surface_provider_v1& provider,
                 std::vector<std::string> instance_extensions,
                 bool prefer_low_latency_presentation = false);
  VulkanRenderer(const VulkanRenderer&) = delete;
  VulkanRenderer& operator=(const VulkanRenderer&) = delete;
  ~VulkanRenderer();

  bool initialize(std::string* error);
  bool initialize_instance(std::string* error);
  bool prepare_surfaces(std::string* error);
  bool prepare(std::string* error);
  bool initialize_prepared(std::string* error);
  bool update_audio_level(double level, std::string* error);
  bool update_commands(const plainroot_render_command_list* commands,
                       std::string* error);
  bool submit_frame(const plainroot_gfx_vulkan_frame_v1& frame,
                    std::string* error);
  bool submit_frame_v2(const plainroot_gfx_vulkan_frame_v2& frame,
                       std::string* error);
  bool create_image(const plainroot_gfx_vulkan_image_data_v1& source,
                    plainroot_render_image_id* image_id, std::string* error);
  bool update_image(plainroot_render_image_id image_id,
                    const plainroot_gfx_vulkan_image_data_v1& source,
                    std::string* error);
  bool destroy_image(plainroot_render_image_id image_id, std::string* error);
  bool reconcile(std::string* error);
  bool needs_recreate() const { return needs_recreate_; }
  bool device_lost() const { return device_lost_; }
  void shutdown();
  bool render_frame(std::string* error);
  bool render_frame(plainroot_gfx_vulkan_frame_result_v1* result,
                    std::string* error);

 private:
  friend struct RendererRegressionTest;
  friend struct RendererPixelTest;
  struct OutputFrame;
  struct RuntimeImage;
  struct UploadJob {
    VkDevice device = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkBuffer staging_buffer = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence completion = VK_NULL_HANDLE;
    VkImage runtime_image = VK_NULL_HANDLE;
    bool text_atlas_upload = false;
    bool replacement_atlas_upload = false;
    std::uint32_t text_atlas_page = 0;
    std::uint64_t text_atlas_revision = 0;

    ~UploadJob();
  };
  bool upload_runtime_image(const RendererImage& source, RuntimeImage& image,
                            std::string* error);
  bool collect_completed_uploads(std::string* error);
  bool output_frames_complete(std::string* error) const;
  bool get_target(std::size_t index, RenderTarget* target) const;
  bool targets(std::vector<RenderTarget>* result, std::string* error) const;
  bool create_surfaces(std::string* error);
  bool create_surfaces(const std::vector<RenderTarget>& targets,
                       std::string* error);
  bool create_surface(const RenderTarget& target, std::string* error);
  bool create_output_frames(std::string* error);
  bool create_output_frame(const RenderTarget& target, VkSurfaceKHR surface,
                           std::string* error);
  bool create_staging_buffer(OutputFrame& output, std::string* error);
  bool create_image_resources(OutputFrame& output, std::string* error);
  bool create_solid_resources(OutputFrame& output, std::string* error);
  bool ensure_layer_surfaces(OutputFrame& output, std::size_t count,
                             std::string* error);
  bool ensure_stroke_vertex_buffer(OutputFrame& output, VkDeviceSize required,
                                    std::string* error);
  bool create_text_resources(OutputFrame& output, std::string* error);
  void begin_text_preparation();
  bool create_text_atlas(std::string* error);
  bool create_text_atlas_image(std::uint32_t page_count, VkImage* image,
                               VkDeviceMemory* memory, VkImageView* view,
                               std::string* error);
  void update_text_atlas_descriptors(VkImageView view);
  void destroy_text_atlas_image(VkImage* image, VkDeviceMemory* memory,
                                VkImageView* view);
  bool upload_text_atlas_page(VkImage image, std::uint32_t page,
                              bool* image_initialized, bool replacement,
                              text::TextAtlas::DirtyRegion region,
                              std::string* error);
  bool upload_text_atlas(std::string* error, bool* deferred);
  bool render_output(OutputFrame& output, std::string* error);
  VkResult present_output(OutputFrame& output, VkSemaphore wait_semaphore,
                          std::uint32_t image_index, std::string* error);
  void destroy_output_frame(OutputFrame& output);
  void fail(std::string* error, const char* operation, VkResult result) const;
  bool reject_device_lost(std::string* error) const;

  plainroot_gfx_vulkan_surface_provider_v1 surface_provider_{};
  RendererSettings default_settings_{};
  std::map<std::string, RendererSettings> output_settings_;
  std::map<std::uint64_t, RendererImage> images_;
  std::map<plainroot_render_image_id, std::unique_ptr<RuntimeImage>> runtime_images_;
  std::vector<std::unique_ptr<RuntimeImage>> retired_runtime_images_;
  std::vector<std::unique_ptr<UploadJob>> upload_jobs_;
  std::vector<std::string> font_paths_;
  std::vector<std::string> instance_extension_storage_;
  std::vector<RenderTarget> initialization_targets_;
  bool prefer_low_latency_presentation_ = false;
  bool prepared_ = false;
  bool needs_recreate_ = false;
  mutable bool device_lost_ = false;
  bool reconcile_waiting_for_present_ = false;
  bool deferred_recreate_ = false;
  mutable bool ready_ = false;
  VulkanContext context_;
  double audio_level_ = 0.0;
  bool scene_clear_color_valid_ = false;
  std::array<float, 4> scene_clear_color_{0.0F, 0.0F, 0.0F, 1.0F};
  std::map<std::uint64_t, std::array<float, 4>> target_clear_colors_;
  std::map<void*, std::array<float, 4>> tagged_target_clear_colors_;
  std::vector<PreparedCommand> scene_commands_;
  std::uint32_t scene_text_pages_ = 0;
  plainroot_render_command_list* scene_command_snapshot_ = nullptr;
  text::TextAtlas text_atlas_;
  VkImage text_atlas_image_ = VK_NULL_HANDLE;
  VkDeviceMemory text_atlas_memory_ = VK_NULL_HANDLE;
  VkImageView text_atlas_view_ = VK_NULL_HANDLE;
  VkSampler text_atlas_sampler_ = VK_NULL_HANDLE;
  std::uint32_t text_atlas_gpu_pages_ = 0;
  bool text_atlas_image_initialized_ = false;
  VkImage pending_text_atlas_image_ = VK_NULL_HANDLE;
  VkDeviceMemory pending_text_atlas_memory_ = VK_NULL_HANDLE;
  VkImageView pending_text_atlas_view_ = VK_NULL_HANDLE;
  std::uint32_t pending_text_atlas_pages_ = 0;
  std::uint32_t pending_text_atlas_next_page_ = 0;
  std::uint32_t pending_text_atlas_uploads_ = 0;
  bool pending_text_atlas_initialized_ = false;
  std::vector<std::uint64_t> pending_text_atlas_revisions_;
  std::vector<std::unique_ptr<OutputFrame>> outputs_;
};

}  // namespace plainroot::graphics
