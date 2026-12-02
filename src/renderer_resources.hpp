#pragma once

#include "renderer.hpp"

namespace plainroot::graphics {

struct DamageRegion {
  bool valid = false;
  float left = 0.0F;
  float top = 0.0F;
  float right = 0.0F;
  float bottom = 0.0F;
};

struct StrokeVertex {
  float position[2];
  float color[4];
};

struct VulkanRenderer::RuntimeImage {
  VkDevice device = VK_NULL_HANDLE;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkSampler sampler = VK_NULL_HANDLE;
  VkDescriptorSetLayout layout = VK_NULL_HANDLE;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  VkDescriptorSet descriptor = VK_NULL_HANDLE;

  ~RuntimeImage() {
    if (pool) vkDestroyDescriptorPool(device, pool, nullptr);
    if (layout) vkDestroyDescriptorSetLayout(device, layout, nullptr);
    if (sampler) vkDestroySampler(device, sampler, nullptr);
    if (view) vkDestroyImageView(device, view, nullptr);
    if (image) vkDestroyImage(device, image, nullptr);
    if (memory) vkFreeMemory(device, memory, nullptr);
  }
};

struct VulkanRenderer::OutputFrame {
  struct LayerSurface {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkDescriptorSet descriptor = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkDeviceSize allocation_size = 0;
  };
  std::uint64_t global_name = 0;
  std::uint64_t generation = 0;
  void* user_tag = nullptr;
  std::string target_name;
  std::uint32_t target_width = 0;
  std::uint32_t target_height = 0;
  bool transparent_target = false;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  // Private offscreen fixtures use a transfer layout; real targets present.
  VkImageLayout final_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  VkExtent2D extent{};
  std::vector<VkImage> images;
  std::vector<bool> initialized;
  std::vector<DamageRegion> image_damage;
  VkCommandBuffer command_buffer = VK_NULL_HANDLE;
  VkSemaphore image_available = VK_NULL_HANDLE;
  std::vector<VkSemaphore> render_finished;
  VkFence in_flight = VK_NULL_HANDLE;
  bool submission_pending = false;
  std::vector<VkFence> present_fences;
  VkBuffer staging_buffer = VK_NULL_HANDLE;
  VkDeviceMemory staging_memory = VK_NULL_HANDLE;
  std::uint64_t surface_generation = 0;
  VkImage texture = VK_NULL_HANDLE;
  VkDeviceMemory texture_memory = VK_NULL_HANDLE;
  VkImageView texture_view = VK_NULL_HANDLE;
  VkSampler texture_sampler = VK_NULL_HANDLE;
  VkRenderPass render_pass = VK_NULL_HANDLE;
  VkRenderPass load_render_pass = VK_NULL_HANDLE;
  VkRenderPass layer_render_pass = VK_NULL_HANDLE;
  VkRenderPass layer_load_render_pass = VK_NULL_HANDLE;
  VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkPipelineLayout solid_pipeline_layout = VK_NULL_HANDLE;
  VkPipeline solid_pipeline = VK_NULL_HANDLE;
  VkPipeline solid_mesh_pipeline = VK_NULL_HANDLE;
  VkPipelineLayout stroke_pipeline_layout = VK_NULL_HANDLE;
  VkPipeline stroke_pipeline = VK_NULL_HANDLE;
  VkBuffer stroke_vertex_buffer = VK_NULL_HANDLE;
  VkDeviceMemory stroke_vertex_memory = VK_NULL_HANDLE;
  void* stroke_vertex_mapping = nullptr;
  VkDeviceSize stroke_vertex_capacity = 0;
  VkPipelineLayout text_pipeline_layout = VK_NULL_HANDLE;
  VkPipeline text_pipeline = VK_NULL_HANDLE;
  VkDescriptorSetLayout text_descriptor_set_layout = VK_NULL_HANDLE;
  VkDescriptorPool text_descriptor_pool = VK_NULL_HANDLE;
  VkDescriptorSet text_descriptor_set = VK_NULL_HANDLE;
  std::vector<VkDescriptorSet> layer_descriptors;
  VkDescriptorSetLayout descriptor_set_layout = VK_NULL_HANDLE;
  VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
  VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
  std::vector<VkImageView> swapchain_views;
  std::vector<VkFramebuffer> framebuffers;
  std::vector<LayerSurface> layer_surfaces;
  VkDeviceSize layer_memory_bytes = 0;
  // xy: center-crop scale, z: scene brightness, w: reserved.
  std::array<float, 4> scene_parameters{1.0F, 1.0F, 1.0F, 0.0F};
  bool texture_uploaded = false;
  bool dirty = true;
  bool frame_presented = false;
  bool has_frame_submission = false;
  float content_scale = 1.0F;
  std::vector<PreparedCommand> submitted_commands;
  std::uint32_t submitted_text_pages = 0;
  bool submitted_clear_valid = false;
  std::array<float, 4> submitted_clear_color{0.0F, 0.0F, 0.0F, 1.0F};
  DamageRegion initial_damage{};
  std::array<float, 4> clear_color{0.025F, 0.035F, 0.06F, 1.0F};
  bool audio_reactive = false;
  float audio_gain = 1.0F;
  const RendererImage* image = nullptr;
};


} // namespace plainroot::graphics
