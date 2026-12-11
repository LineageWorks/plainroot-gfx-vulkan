#include "renderer_resources.hpp"
#include "polygon_mesh.hpp"
#include "path_tessellator.hpp"
#include "present_mode.hpp"
#include "solid_shape.hpp"

#include <plainroot/core/filesystem.hpp>

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <sstream>
#include <string_view>

namespace plainroot::graphics {

namespace {
// Keep waits on the toolkit's event thread short. A timeout is a normal
// scheduling outcome; the next event-loop iteration will retry the frame.
constexpr std::uint64_t kGpuWaitTimeoutNs = 2'000'000;
constexpr double kMaximumAudioBrightnessBoost = 0.25;

double audio_brightness_boost(bool enabled, double audio_level,
                              float audio_gain) {
  if (!enabled) return 0.0;
  return kMaximumAudioBrightnessBoost *
         std::clamp(audio_level * audio_gain, 0.0, 1.0);
}

std::array<float, 4> apply_background_brightness(std::array<float, 4> color,
                                                  float brightness) {
  for (std::size_t channel = 0; channel < 3; ++channel)
    color[channel] = std::min(color[channel] * brightness, 1.0F);
  return color;
}

FrameAffineTransform compose_transform(const FrameAffineTransform& parent,
                                       const FrameAffineTransform& local) {
  return {
      parent.a * local.a + parent.c * local.b,
      parent.b * local.a + parent.d * local.b,
      parent.a * local.c + parent.c * local.d,
      parent.b * local.c + parent.d * local.d,
      parent.a * local.tx + parent.c * local.ty + parent.tx,
      parent.b * local.tx + parent.d * local.ty + parent.ty,
  };
}

bool valid_composed_transform(const FrameAffineTransform& transform) {
  const auto within = [](float value, float maximum) {
    return std::isfinite(value) && std::abs(value) <= maximum;
  };
  return within(transform.a,
                PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) &&
         within(transform.b,
                PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) &&
         within(transform.c,
                PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) &&
         within(transform.d,
                PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) &&
         within(transform.tx,
                PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_TRANSLATION_V2) &&
         within(transform.ty,
                PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_TRANSLATION_V2);
}

bool has_linear_transform(const FrameAffineTransform& transform) {
  return transform.a != 1.0F || transform.b != 0.0F ||
         transform.c != 0.0F || transform.d != 1.0F;
}

std::array<float, 2> transform_point(const FrameAffineTransform& transform,
                                    float x, float y) {
  return {transform.a * x + transform.c * y + transform.tx,
          transform.b * x + transform.d * y + transform.ty};
}

std::array<float, 6> transform_to_ndc(const FrameAffineTransform& transform,
                                     std::uint32_t width,
                                     std::uint32_t height) {
  const float width_f = static_cast<float>(width);
  const float height_f = static_cast<float>(height);
  const float aspect_x = height_f / width_f;
  const float aspect_y = width_f / height_f;
  return {transform.a, transform.c * aspect_x,
          transform.a + transform.c * aspect_x + 2.0F * transform.tx / width_f - 1.0F,
          transform.b * aspect_y, transform.d,
          transform.b * aspect_y + transform.d + 2.0F * transform.ty / height_f - 1.0F};
}
}

VulkanRenderer::UploadJob::~UploadJob() {
  if (completion != VK_NULL_HANDLE)
    vkDestroyFence(device, completion, nullptr);
  if (command != VK_NULL_HANDLE)
    vkFreeCommandBuffers(device, pool, 1, &command);
  if (staging_buffer != VK_NULL_HANDLE)
    vkDestroyBuffer(device, staging_buffer, nullptr);
  if (staging_memory != VK_NULL_HANDLE)
    vkFreeMemory(device, staging_memory, nullptr);
}


namespace {

enum class ProfileStage : std::size_t {
  preparation, fence_wait, render_preparation, acquire_image,
  command_recording, queue_submit, present, present_call,
  completed_upload_collection, text_atlas_upload, count
};

bool profile_flag_enabled(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' && value[0] != '0';
}

const char* profile_stage_name(ProfileStage stage) {
  switch (stage) {
    case ProfileStage::preparation: return "preparation";
    case ProfileStage::fence_wait: return "fence_wait";
    case ProfileStage::render_preparation: return "render_preparation";
    case ProfileStage::acquire_image: return "acquire_image";
    case ProfileStage::command_recording: return "command_recording";
    case ProfileStage::queue_submit: return "queue_submit";
    case ProfileStage::present: return "present";
    case ProfileStage::present_call: return "present_call";
    case ProfileStage::completed_upload_collection:
      return "completed_upload_collection";
    case ProfileStage::text_atlas_upload: return "text_atlas_upload";
    case ProfileStage::count: break;
  }
  return "unknown";
}

struct ProfileMetrics {
  bool enabled = [] {
    const char* value = std::getenv("PLAINROOT_PROFILE_RENDER");
    const char* stages = std::getenv("PLAINROOT_PROFILE_RENDER_STAGES");
    const bool regular_enabled =
        value != nullptr && value[0] != '\0' && value[0] != '0';
    const bool stages_enabled =
        stages != nullptr && stages[0] != '\0' && stages[0] != '0';
    return regular_enabled || stages_enabled;
  }();
  std::chrono::steady_clock::time_point started =
      std::chrono::steady_clock::now();
  std::array<double, static_cast<std::size_t>(ProfileStage::count)> milliseconds{};
  std::array<double, static_cast<std::size_t>(ProfileStage::count)> maximum_ms{};
  std::array<std::uint64_t, static_cast<std::size_t>(ProfileStage::count)> counts{};
  std::uint64_t layer_count = 0;
  std::uint64_t peak_layer_count = 0;
  std::uint64_t layer_bytes = 0;
  std::uint64_t peak_layer_bytes = 0;
  std::uint64_t command_count = 0;
};

ProfileMetrics& profile_metrics() {
  static ProfileMetrics metrics;
  return metrics;
}

void record_profile(ProfileStage stage, double milliseconds) {
  auto& metrics = profile_metrics();
  if (!metrics.enabled) return;
  if (profile_flag_enabled("PLAINROOT_PROFILE_RENDER_STAGES")) {
    const auto steady_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr,
        "plainroot-gfx-vulkan-profile event=stage steady_ns=%llu "
        "stage=%s elapsed_ms=%.3f\n",
        static_cast<unsigned long long>(steady_ns), profile_stage_name(stage),
        milliseconds);
  }
  const auto index = static_cast<std::size_t>(stage);
  metrics.milliseconds[index] += milliseconds;
  metrics.maximum_ms[index] = std::max(metrics.maximum_ms[index], milliseconds);
  ++metrics.counts[index];
  const auto now = std::chrono::steady_clock::now();
  const double elapsed = std::chrono::duration<double>(now - metrics.started).count();
  if (elapsed < 1.0) return;
  std::fprintf(stderr,
      "plainroot-gfx-vulkan-profile interval_s=%.2f "
      "prepare_n=%llu prepare_avg_ms=%.3f prepare_max_ms=%.3f "
      "fence_n=%llu fence_avg_ms=%.3f fence_max_ms=%.3f "
      "render_prepare_n=%llu render_prepare_avg_ms=%.3f render_prepare_max_ms=%.3f "
      "acquire_n=%llu acquire_avg_ms=%.3f acquire_max_ms=%.3f "
      "record_n=%llu record_avg_ms=%.3f record_max_ms=%.3f "
      "queue_n=%llu queue_avg_ms=%.3f queue_max_ms=%.3f "
      "present_n=%llu present_avg_ms=%.3f present_max_ms=%.3f "
      "present_call_n=%llu present_call_avg_ms=%.3f present_call_max_ms=%.3f "
      "upload_collection_n=%llu upload_collection_avg_ms=%.3f upload_collection_max_ms=%.3f "
      "atlas_upload_n=%llu atlas_upload_avg_ms=%.3f atlas_upload_max_ms=%.3f "
      "commands=%llu layers=%llu layer_bytes=%llu peak_layers=%llu peak_layer_bytes=%llu\n",
      elapsed,
      static_cast<unsigned long long>(metrics.counts[0]),
      metrics.counts[0] ? metrics.milliseconds[0] / metrics.counts[0] : 0.0,
      metrics.maximum_ms[0],
      static_cast<unsigned long long>(metrics.counts[1]),
      metrics.counts[1] ? metrics.milliseconds[1] / metrics.counts[1] : 0.0,
      metrics.maximum_ms[1],
      static_cast<unsigned long long>(metrics.counts[2]),
      metrics.counts[2] ? metrics.milliseconds[2] / metrics.counts[2] : 0.0,
      metrics.maximum_ms[2],
      static_cast<unsigned long long>(metrics.counts[3]),
      metrics.counts[3] ? metrics.milliseconds[3] / metrics.counts[3] : 0.0,
      metrics.maximum_ms[3],
      static_cast<unsigned long long>(metrics.counts[4]),
      metrics.counts[4] ? metrics.milliseconds[4] / metrics.counts[4] : 0.0,
      metrics.maximum_ms[4],
      static_cast<unsigned long long>(metrics.counts[5]),
      metrics.counts[5] ? metrics.milliseconds[5] / metrics.counts[5] : 0.0,
      metrics.maximum_ms[5],
      static_cast<unsigned long long>(metrics.counts[6]),
      metrics.counts[6] ? metrics.milliseconds[6] / metrics.counts[6] : 0.0,
      metrics.maximum_ms[6],
      static_cast<unsigned long long>(metrics.counts[7]),
      metrics.counts[7] ? metrics.milliseconds[7] / metrics.counts[7] : 0.0,
      metrics.maximum_ms[7],
      static_cast<unsigned long long>(metrics.counts[8]),
      metrics.counts[8] ? metrics.milliseconds[8] / metrics.counts[8] : 0.0,
      metrics.maximum_ms[8],
      static_cast<unsigned long long>(metrics.counts[9]),
      metrics.counts[9] ? metrics.milliseconds[9] / metrics.counts[9] : 0.0,
      metrics.maximum_ms[9],
      static_cast<unsigned long long>(metrics.command_count),
      static_cast<unsigned long long>(metrics.layer_count),
      static_cast<unsigned long long>(metrics.layer_bytes),
      static_cast<unsigned long long>(metrics.peak_layer_count),
      static_cast<unsigned long long>(metrics.peak_layer_bytes));
  metrics.started = now;
  metrics.milliseconds.fill(0.0);
  metrics.maximum_ms.fill(0.0);
  metrics.counts.fill(0);
  metrics.peak_layer_count = metrics.layer_count;
  metrics.peak_layer_bytes = metrics.layer_bytes;
}

void record_profile_resources(std::uint64_t commands, std::uint64_t layers,
                              std::uint64_t layer_bytes) {
  auto& metrics = profile_metrics();
  if (!metrics.enabled) return;
  metrics.command_count = commands;
  metrics.layer_count = layers;
  metrics.layer_bytes = layer_bytes;
  metrics.peak_layer_count = std::max(metrics.peak_layer_count, layers);
  metrics.peak_layer_bytes = std::max(metrics.peak_layer_bytes, layer_bytes);
}

class ProfileTimer final {
 public:
  explicit ProfileTimer(ProfileStage stage) : stage_(stage) {}
  ~ProfileTimer() { finish(); }
  void finish() {
    if (!active_) return;
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started_).count();
    record_profile(stage_, elapsed);
    active_ = false;
  }
 private:
  ProfileStage stage_;
  std::chrono::steady_clock::time_point started_ =
      std::chrono::steady_clock::now();
  bool active_ = true;
};

void trace_profile_event(const char* event, double elapsed_ms,
                         std::uint64_t target = 0) {
  if (!profile_metrics().enabled) return;
  const auto steady_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  std::fprintf(stderr,
      "plainroot-gfx-vulkan-profile event=%s steady_ns=%llu target=%llu "
      "elapsed_ms=%.3f\n",
      event, static_cast<unsigned long long>(steady_ns),
      static_cast<unsigned long long>(target), elapsed_ms);
}

void trace_present_mode(std::uint64_t target, VkPresentModeKHR mode,
                        std::uint32_t image_count) {
  if (!profile_metrics().enabled) return;
  const auto steady_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  const char* name = mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "fifo";
  std::fprintf(stderr,
      "plainroot-gfx-vulkan-profile event=present-mode steady_ns=%llu "
      "target=%llu mode=%s image_count=%u\n",
      static_cast<unsigned long long>(steady_ns),
      static_cast<unsigned long long>(target), name, image_count);
}

void trace_initialize_phase(const char* phase, double elapsed_ms,
                            bool success) {
  if (!profile_metrics().enabled) return;
  const auto steady_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  std::fprintf(stderr,
      "plainroot-gfx-vulkan-profile event=initialize-phase steady_ns=%llu "
      "phase=%s elapsed_ms=%.3f success=%u\n",
      static_cast<unsigned long long>(steady_ns), phase, elapsed_ms,
      success ? 1U : 0U);
}

std::atomic<plainroot_render_image_id> next_runtime_image_id{1};

const char* result_name(VkResult result) {
  switch (result) {
    case VK_SUCCESS: return "success";
    case VK_NOT_READY: return "not ready";
    case VK_TIMEOUT: return "timeout";
    case VK_ERROR_INITIALIZATION_FAILED: return "initialization failed";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "extension not present";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "feature not present";
    case VK_ERROR_DEVICE_LOST: return "device lost";
    case VK_ERROR_SURFACE_LOST_KHR: return "surface lost";
    case VK_ERROR_OUT_OF_DATE_KHR: return "out of date";
    case VK_SUBOPTIMAL_KHR: return "suboptimal";
    default: return "unknown Vulkan error";
  }
}

bool surface_needs_reconciliation(VkResult result) {
  return result == VK_ERROR_OUT_OF_DATE_KHR ||
         result == VK_ERROR_SURFACE_LOST_KHR;
}

VkSurfaceFormatKHR choose_format(const std::vector<VkSurfaceFormatKHR>& formats) {
  for (const auto& format : formats) {
    if (format.format == VK_FORMAT_B8G8R8A8_UNORM &&
        format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
      return format;
  }
  return formats.front();
}

std::uint32_t find_memory_type(VkPhysicalDevice physical_device,
                               std::uint32_t type_bits,
                               VkMemoryPropertyFlags properties) {
  VkPhysicalDeviceMemoryProperties memory_properties{};
  vkGetPhysicalDeviceMemoryProperties(physical_device, &memory_properties);
  for (std::uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
    if ((type_bits & (1u << i)) != 0 &&
        (memory_properties.memoryTypes[i].propertyFlags & properties) ==
            properties)
      return i;
  }
  return std::numeric_limits<std::uint32_t>::max();
}

VkCompositeAlphaFlagBitsKHR choose_composite_alpha(
    VkCompositeAlphaFlagsKHR supported, bool transparent) {
  if (transparent) {
    // The render pass blends straight-alpha sources into a premultiplied
    // framebuffer. Advertising POST_MULTIPLIED would multiply its RGB again.
    return (supported & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0
               ? VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR
               : static_cast<VkCompositeAlphaFlagBitsKHR>(0);
  }
  if ((supported & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) != 0)
    return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  constexpr std::array<VkCompositeAlphaFlagBitsKHR, 3> opaque_fallbacks = {
      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
      VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
      VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
  };
  for (const auto choice : opaque_fallbacks)
    if ((supported & choice) != 0) return choice;
  return static_cast<VkCompositeAlphaFlagBitsKHR>(0);
}

bool read_shader(const char* name, std::vector<std::uint32_t>* code,
                std::string* error) {
  std::vector<std::filesystem::path> candidates;
  if (const char* shader_dir = std::getenv("PLAINROOT_GFX_VULKAN_SHADER_DIR");
      shader_dir != nullptr && shader_dir[0] != '\0') {
    // An explicit shader directory must not silently fall back to another
    // installation's shader binaries.
    candidates.emplace_back(std::filesystem::path(shader_dir) / name);
  } else {
    Dl_info library_info{};
    if (dladdr(reinterpret_cast<const void*>(&read_shader), &library_info) != 0 &&
        library_info.dli_fname != nullptr) {
      const auto library_dir =
          std::filesystem::path(library_info.dli_fname).parent_path();
      candidates.push_back(library_dir / "shaders" / name);
      // Installed libraries live below the prefix's lib directory, while
      // shaders live below the same prefix's share directory.
      candidates.push_back(library_dir.parent_path() / "share" /
                           "plainroot-gfx-vulkan" / "shaders" / name);
      candidates.push_back(library_dir.parent_path().parent_path() / "share" /
                           "plainroot-gfx-vulkan" / "shaders" / name);
    }
    std::error_code filesystem_error;
    const auto executable = std::filesystem::read_symlink(
        "/proc/self/exe", filesystem_error);
    if (!filesystem_error)
      candidates.push_back(executable.parent_path() / "shaders" / name);
    candidates.push_back(std::filesystem::current_path() / "shaders" / name);
    candidates.emplace_back(std::filesystem::path(PLAINROOT_GFX_VULKAN_SHADER_DIR) /
                            name);
  }
  for (const auto& path : candidates) {
    plainroot::core::filesystem::Buffer shader_buffer;
    const auto read_result = plainroot::core::filesystem::read_bytes(
        path.native(), shader_buffer);
    if (read_result != PLAINROOT_CORE_FS_OK) continue;
    const auto bytes = shader_buffer.bytes();
    if (bytes.empty() || bytes.size() % sizeof(std::uint32_t) != 0)
      continue;
    code->resize(bytes.size() / sizeof(std::uint32_t));
    std::memcpy(code->data(), bytes.data(), bytes.size());
    return true;
  }
  if (error != nullptr) *error = "unable to find Vulkan shader: " + std::string(name);
  return false;
}

bool prepared_command_equal(const PreparedCommand& left,
                           const PreparedCommand& right) {
  if (!plainroot_render_command_v1_equal(&left.command, &right.command) ||
      left.image_id != right.image_id ||
      left.empty_clip != right.empty_clip ||
      !std::equal(std::begin(left.uv), std::end(left.uv),
                  std::begin(right.uv)) ||
      left.text_quads.size() != right.text_quads.size())
    return false;
  for (std::size_t index = 0; index < left.text_quads.size(); ++index) {
    const auto& a = left.text_quads[index];
    const auto& b = right.text_quads[index];
    if (a.x != b.x || a.y != b.y || a.width != b.width ||
        a.height != b.height || a.atlas_page != b.atlas_page ||
        a.has_clip != b.has_clip ||
        a.clip_x != b.clip_x || a.clip_y != b.clip_y ||
        a.clip_width != b.clip_width || a.clip_height != b.clip_height ||
        !std::equal(a.uv.begin(), a.uv.end(), b.uv.begin()) ||
        !std::equal(a.color.begin(), a.color.end(), b.color.begin()))
      return false;
  }
  return true;
}

bool render_commands_equal(const plainroot_render_command_list* left,
                           const plainroot_render_command_list* right) {
  const size_t left_count = plainroot_render_command_list_count(left);
  if (left_count != plainroot_render_command_list_count(right)) return false;
  for (size_t index = 0; index < left_count; ++index) {
    plainroot_render_command_v1 left_command{};
    plainroot_render_command_v1 right_command{};
    left_command.struct_size = sizeof(left_command);
    right_command.struct_size = sizeof(right_command);
    if (!plainroot_render_command_list_get(left, index, &left_command) ||
        !plainroot_render_command_list_get(right, index, &right_command) ||
        !plainroot_render_command_v1_equal(&left_command, &right_command))
      return false;
  }
  return true;
}

void union_damage(DamageRegion& damage, float left, float top, float right,
                  float bottom) {
  if (right <= left || bottom <= top) return;
  if (!damage.valid) {
    damage = {true, left, top, right, bottom};
    return;
  }
  damage.left = std::min(damage.left, left);
  damage.top = std::min(damage.top, top);
  damage.right = std::max(damage.right, right);
  damage.bottom = std::max(damage.bottom, bottom);
}

template <typename Output>
void mark_damage(Output& output, float left, float top, float right,
                 float bottom) {
  left = std::clamp(left, 0.0F, static_cast<float>(output.extent.width));
  top = std::clamp(top, 0.0F, static_cast<float>(output.extent.height));
  right = std::clamp(right, left, static_cast<float>(output.extent.width));
  bottom = std::clamp(bottom, top, static_cast<float>(output.extent.height));
  if (right <= left || bottom <= top) return;
  output.dirty = true;
  if (output.image_damage.empty()) {
    union_damage(output.initial_damage, left, top, right, bottom);
    return;
  }
  for (auto& damage : output.image_damage)
    union_damage(damage, left, top, right, bottom);
}

template <typename Output>
void mark_full_damage(Output& output) {
  mark_damage(output, 0.0F, 0.0F, static_cast<float>(output.extent.width),
              static_cast<float>(output.extent.height));
}

template <typename Output>
DamageRegion quantized_clip(const Output& output, float x, float y,
                             float width, float height) {
  if (width <= 0.0F || height <= 0.0F) return {};
  const auto left = std::floor(std::clamp(
      x, 0.0F, static_cast<float>(output.extent.width)));
  const auto top = std::floor(std::clamp(
      y, 0.0F, static_cast<float>(output.extent.height)));
  const auto right = std::ceil(std::clamp(
      x + width, 0.0F, static_cast<float>(output.extent.width)));
  const auto bottom = std::ceil(std::clamp(
      y + height, 0.0F, static_cast<float>(output.extent.height)));
  if (right <= left || bottom <= top) return {};
  return {true, left, top, right, bottom};
}

template <typename Output>
bool command_targets_output(const plainroot_render_command_v1& command,
                            const Output& output) {
  if (command.user_tag != nullptr)
    return output.user_tag == command.user_tag;
  if (output.user_tag != nullptr) return false;
  return command.target_id == 0 || command.target_id == output.global_name;
}

template <typename Output>
void mark_command_damage(const plainroot_render_command_v1& command,
                         const std::vector<text::TextQuad>* text_quads,
                         Output& output) {
  if (command.type == PLAINROOT_RENDER_COMMAND_CLEAR_COLOR) {
    if (output.transparent_target) return;
    if (command.user_tag != nullptr) {
      if (output.user_tag == command.user_tag) mark_full_damage(output);
    } else if (command.target_id == 0 ||
               command.target_id == output.global_name) {
      mark_full_damage(output);
    }
    return;
  }
  if (!command_targets_output(command, output)) return;
  if (command.type == PLAINROOT_RENDER_COMMAND_PUSH_LAYER ||
      command.type == PLAINROOT_RENDER_COMMAND_POP_LAYER) {
    // Layer markers have no drawable bounds. A changed scope can affect
    // every draw it encloses even when those draws have identical arguments.
    mark_full_damage(output);
    return;
  }
  if (command.type == PLAINROOT_RENDER_COMMAND_TEXT) {
    if (text_quads == nullptr) {
      mark_full_damage(output);
      return;
    }
    for (const auto& quad : *text_quads) {
      float left = quad.x;
      float top = quad.y;
      float right = quad.x + quad.width;
      float bottom = quad.y + quad.height;
      if (quad.has_clip) {
        const auto clip = quantized_clip(output, quad.clip_x, quad.clip_y,
                                         quad.clip_width, quad.clip_height);
        if (!clip.valid) continue;
        left = std::max(left, clip.left);
        top = std::max(top, clip.top);
        right = std::min(right, clip.right);
        bottom = std::min(bottom, clip.bottom);
      }
      mark_damage(output, left, top, right, bottom);
    }
    return;
  }

  float left = command.x;
  float top = command.y;
  float right = command.x + command.width;
  float bottom = command.y + command.height;
  if (command.type == PLAINROOT_RENDER_COMMAND_POLYLINE ||
      command.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE) {
    // Points lie within the command bounds, but joins extend up to four
    // half-widths outside them. Include the stroke when erasing old geometry.
    const float outset = command.corner_radius *
        (command.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE ? 5.0F : 2.0F);
    left -= outset;
    top -= outset;
    right += outset;
    bottom += outset;
  }
  if (command.type == PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS) {
    // The minimum bar height is three logical units for target frames and
    // three pixels for the legacy pixel-space scene.
    const float minimum = 3.0F * output.content_scale;
    top = command.y + command.height - std::max(minimum, command.height);
  }
  if (command.has_clip) {
    const auto clip = quantized_clip(output, command.clip_x, command.clip_y,
                                     command.clip_width, command.clip_height);
    if (!clip.valid) return;
    left = std::max(left, clip.left);
    top = std::max(top, clip.top);
    right = std::min(right, clip.right);
    bottom = std::min(bottom, clip.bottom);
  }
  mark_damage(output, left, top, right, bottom);
}

}  // namespace

VulkanRenderer::VulkanRenderer(
    const plainroot_gfx_vulkan_options_v1& options,
    const plainroot_gfx_vulkan_surface_provider_v1& provider,
    std::vector<std::string> instance_extensions,
    bool prefer_low_latency_presentation)
    : surface_provider_(provider),
      instance_extension_storage_(std::move(instance_extensions)),
      prefer_low_latency_presentation_(prefer_low_latency_presentation) {
  std::copy(std::begin(options.default_settings.clear_color),
            std::end(options.default_settings.clear_color),
            default_settings_.clear_color.begin());
  default_settings_.audio_reactive =
      options.default_settings.audio_reactive != 0;
  default_settings_.audio_gain = options.default_settings.audio_gain;
  for (size_t index = 0; index < options.settings_count; ++index) {
    const auto& source = options.settings[index];
    RendererSettings settings;
    std::copy(std::begin(source.clear_color), std::end(source.clear_color),
              settings.clear_color.begin());
    settings.audio_reactive = source.audio_reactive != 0;
    settings.audio_gain = source.audio_gain;
    output_settings_.emplace(source.target_name, settings);
  }
  for (size_t index = 0; index < options.image_count; ++index) {
    const auto& source = options.images[index];
    RendererImage image;
    image.width = source.width;
    image.height = source.height;
    image.rgba.assign(source.rgba, source.rgba + source.byte_count);
    images_.emplace(source.target_id, std::move(image));
  }
  for (size_t index = 0; index < options.font_count; ++index)
    font_paths_.emplace_back(options.font_paths[index]);
  scene_command_snapshot_ = plainroot_render_command_list_create();
}

VulkanRenderer::~VulkanRenderer() {
  shutdown();
  plainroot_render_command_list_destroy(scene_command_snapshot_);
}

bool VulkanRenderer::update_audio_level(double level, std::string* error) {
  if (reject_device_lost(error)) return false;
  if (!ready_ || !std::isfinite(level) || level < 0.0) {
    if (error != nullptr) *error = "audio level requires a ready renderer and a finite nonnegative value";
    return false;
  }
  if (audio_level_ == level) return true;
  audio_level_ = level;
  for (auto& output : outputs_) mark_full_damage(*output);
  return true;
}

void VulkanRenderer::begin_text_preparation() {
  auto retained_pages = scene_text_pages_;
  for (const auto& output : outputs_)
    if (output->has_frame_submission)
      retained_pages |= output->submitted_text_pages;
  text_atlas_.begin_preparation(retained_pages);
}

bool VulkanRenderer::update_commands(
    const plainroot_render_command_list* commands, std::string* error) {
  if (reject_device_lost(error)) return false;
  if (!ready_ || scene_command_snapshot_ == nullptr || commands == nullptr) {
    if (error != nullptr) *error = "commands require a ready renderer and a non-null list";
    return false;
  }
  const bool has_target_overrides = std::any_of(
      outputs_.begin(), outputs_.end(),
      [](const auto& output) { return output->has_frame_submission; });
  if (!has_target_overrides &&
      render_commands_equal(scene_command_snapshot_, commands)) return true;

  plainroot_render_command_list* replacement =
      plainroot_render_command_list_create();
  if (replacement == nullptr) {
    if (error != nullptr) *error = "unable to allocate command snapshot";
    return false;
  }
  std::vector<PreparedCommand> prepared_commands;
  std::map<std::uint64_t, std::array<float, 4>> output_colors;
  std::map<void*, std::array<float, 4>> surface_colors;
  bool clear_color_valid = false;
  std::array<float, 4> clear_color{0.0F, 0.0F, 0.0F, 1.0F};
  const size_t snapshot_count =
      plainroot_render_command_list_count(commands);
  for (size_t index = 0; index < snapshot_count; ++index) {
    plainroot_render_command_v1 command{};
    command.struct_size = sizeof(command);
    if (!plainroot_render_command_list_get(commands, index, &command) ||
        !plainroot_render_command_list_emit(replacement, &command)) {
      plainroot_render_command_list_destroy(replacement);
      if (error != nullptr) *error = "unable to copy render commands";
      return false;
    }
  }
  const size_t copied_count =
      plainroot_render_command_list_count(replacement);
  begin_text_preparation();
  for (size_t index = 0; index < copied_count; ++index) {
    plainroot_render_command_v1 command{};
    command.struct_size = sizeof(command);
    if (!plainroot_render_command_list_get(replacement, index, &command))
      continue;
    PreparedCommand prepared;
    prepared.command = command;
    if (command.type == PLAINROOT_RENDER_COMMAND_TEXT) {
      if (!text_atlas_.layout(command, &prepared.text_quads)) {
        plainroot_render_command_list_destroy(replacement);
        if (error != nullptr) *error = "unable to prepare text command; glyph atlas capacity may be exhausted";
        return false;
      }
    }
    std::array<float, 4> color{};
    std::copy(std::begin(command.color), std::end(command.color), color.begin());
    if (command.type == PLAINROOT_RENDER_COMMAND_CLEAR_COLOR) {
      if (command.user_tag != nullptr) {
        surface_colors[command.user_tag] = color;
      } else if (command.target_id == 0) {
        clear_color = color;
        clear_color_valid = true;
      } else {
        output_colors[command.target_id] = color;
      }
      prepared_commands.push_back(std::move(prepared));
      continue;
    }
    if (command.type != PLAINROOT_RENDER_COMMAND_RECTANGLE &&
        command.type != PLAINROOT_RENDER_COMMAND_ELLIPSE &&
        command.type != PLAINROOT_RENDER_COMMAND_TEXT &&
        command.type != PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS)
      continue;
    prepared_commands.push_back(std::move(prepared));
  }

  for (auto& output : outputs_) {
    if (output->has_frame_submission) {
      for (const auto& old : output->submitted_commands)
        mark_command_damage(old.command, &old.text_quads, *output);
      output->submitted_commands.clear();
      output->has_frame_submission = false;
      output->content_scale = 1.0F;
    }
    const auto changed_count = std::max(scene_commands_.size(),
                                        prepared_commands.size());
    for (std::size_t index = 0; index < changed_count; ++index) {
      const bool has_old = index < scene_commands_.size();
      const bool has_new = index < prepared_commands.size();
      if (has_old && has_new &&
          plainroot_render_command_v1_equal(
              &scene_commands_[index].command,
              &prepared_commands[index].command))
        continue;
      if (has_old)
        mark_command_damage(scene_commands_[index].command,
                            &scene_commands_[index].text_quads, *output);
      if (has_new)
        mark_command_damage(prepared_commands[index].command,
                            &prepared_commands[index].text_quads, *output);
    }
  }

  plainroot_render_command_list_destroy(scene_command_snapshot_);
  scene_command_snapshot_ = replacement;
  scene_commands_.swap(prepared_commands);
  scene_text_pages_ = text_atlas_.prepared_pages();
  target_clear_colors_.swap(output_colors);
  tagged_target_clear_colors_.swap(surface_colors);
  scene_clear_color_valid_ = clear_color_valid;
  scene_clear_color_ = clear_color;
  return true;
}

bool VulkanRenderer::submit_frame(const plainroot_gfx_vulkan_frame_v1& frame,
                                  std::string* error) {
  if (reject_device_lost(error)) return false;
  if (!ready_ || frame.commands == nullptr || frame.target_id == 0 ||
      !std::isfinite(frame.scale) || frame.scale <= 0.0F) {
    if (error != nullptr)
      *error = "frame requires a ready renderer, target, command list, and positive finite scale";
    return false;
  }
  auto output_it = std::find_if(outputs_.begin(), outputs_.end(),
      [&](const auto& output) {
        return output->global_name == frame.target_id &&
               output->user_tag == frame.user_tag;
      });
  if (output_it == outputs_.end() ||
      (*output_it)->surface_generation != frame.target_generation) {
    if (error != nullptr) *error = "frame target is unknown or its generation is stale";
    return false;
  }

  std::vector<PreparedCommand> replacement;
  bool clear_valid = false;
  std::array<float, 4> clear_color{0.0F, 0.0F, 0.0F, 1.0F};
  const auto count = plainroot_render_command_list_count(frame.commands);
  begin_text_preparation();
  try {
    replacement.reserve(count);
    for (size_t index = 0; index < count; ++index) {
      plainroot_render_command_v1 command{};
      command.struct_size = sizeof(command);
      if (!plainroot_render_command_list_get(frame.commands, index, &command)) {
        if (error != nullptr) *error = "unable to read frame command";
        return false;
      }
      if ((command.target_id != 0 && command.target_id != frame.target_id) ||
          (command.user_tag != nullptr && command.user_tag != frame.user_tag)) {
        if (error != nullptr) *error = "frame command routes to a different target";
        return false;
      }
      command.target_id = frame.target_id;
      command.user_tag = frame.user_tag;
      command.x *= frame.scale;
      command.y *= frame.scale;
      command.width *= frame.scale;
      command.height *= frame.scale;
      command.bar_gap *= frame.scale;
      command.corner_radius *= frame.scale;
      command.font_size *= frame.scale;
      if (command.has_clip != 0) {
        command.clip_x *= frame.scale;
        command.clip_y *= frame.scale;
        command.clip_width *= frame.scale;
        command.clip_height *= frame.scale;
      }
      command.struct_size = sizeof(command);
      if (!plainroot_render_command_validate_v1(&command)) {
        if (error != nullptr) *error = "scaled frame command is outside supported coordinate limits";
        return false;
      }
      PreparedCommand prepared;
      prepared.command = command;
      if (command.type == PLAINROOT_RENDER_COMMAND_TEXT)
        prepared.owned_text = command.text;
      if (command.type == PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS)
        prepared.owned_spectrum.assign(command.spectrum,
                                       command.spectrum + command.spectrum_count);
      if (command.type == PLAINROOT_RENDER_COMMAND_TEXT &&
          !text_atlas_.layout(command, &prepared.text_quads)) {
        if (error != nullptr)
          *error = "unable to prepare submitted text; glyph atlas capacity may be exhausted";
        return false;
      }
      if (command.type == PLAINROOT_RENDER_COMMAND_CLEAR_COLOR) {
        std::copy(std::begin(command.color), std::end(command.color),
                  clear_color.begin());
        clear_valid = true;
      }
      if (command.type == PLAINROOT_RENDER_COMMAND_CLEAR_COLOR ||
          command.type == PLAINROOT_RENDER_COMMAND_RECTANGLE ||
          command.type == PLAINROOT_RENDER_COMMAND_ELLIPSE ||
          command.type == PLAINROOT_RENDER_COMMAND_TEXT ||
          command.type == PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS)
        replacement.push_back(std::move(prepared));
    }
  } catch (...) {
    if (error != nullptr) *error = "unable to allocate target frame";
    return false;
  }
  for (auto& prepared : replacement) {
    prepared.command.text = prepared.owned_text.empty()
                                ? nullptr : prepared.owned_text.c_str();
    prepared.command.spectrum = prepared.owned_spectrum.empty()
                                    ? nullptr : prepared.owned_spectrum.data();
  }

  auto& output = **output_it;
  if (output.has_frame_submission) {
    const auto changed = std::max(output.submitted_commands.size(), replacement.size());
    for (std::size_t index = 0; index < changed; ++index) {
      const bool old_exists = index < output.submitted_commands.size();
      const bool new_exists = index < replacement.size();
      if (old_exists && new_exists && plainroot_render_command_v1_equal(
              &output.submitted_commands[index].command,
              &replacement[index].command)) continue;
      if (old_exists) mark_command_damage(
          output.submitted_commands[index].command,
          &output.submitted_commands[index].text_quads, output);
      if (new_exists) mark_command_damage(replacement[index].command,
                                          &replacement[index].text_quads,
                                          output);
    }
  } else {
    mark_full_damage(output);
  }
  // Explicit submissions must commit even if the scene is identical, so a
  // host's compositor frame callback can complete. A scale change also
  // invalidates scale-dependent geometry such as minimum spectrum bar height.
  if (!output.dirty || output.content_scale != frame.scale)
    mark_full_damage(output);
  output.submitted_commands.swap(replacement);
  output.submitted_text_pages = text_atlas_.prepared_pages();
  output.content_scale = frame.scale;
  output.submitted_clear_valid = clear_valid;
  output.submitted_clear_color = clear_color;
  output.has_frame_submission = true;
  return true;
}

bool VulkanRenderer::submit_frame_v2(const plainroot_gfx_vulkan_frame_v2& frame,
                                     std::string* error) {
  if (reject_device_lost(error)) return false;
  ProfileTimer profile_timer(ProfileStage::preparation);
  if (!ready_ || frame.commands == nullptr || frame.target_id == 0 ||
      !std::isfinite(frame.scale) || frame.scale <= 0.0F) {
    if (error != nullptr)
      *error = "frame requires a ready renderer, target, command list, and positive finite scale";
    return false;
  }
  if (!plainroot_render_command_list_v2_validate(frame.commands)) {
    if (error != nullptr) *error = "frame has invalid or unbalanced render-layer scopes";
    return false;
  }
  auto output_it = std::find_if(outputs_.begin(), outputs_.end(),
      [&](const auto& output) {
        return output->global_name == frame.target_id &&
               output->user_tag == frame.user_tag;
      });
  if (output_it == outputs_.end() ||
      (*output_it)->surface_generation != frame.target_generation) {
    if (error != nullptr) *error = "frame target is unknown or its generation is stale";
    return false;
  }

  std::vector<PreparedCommand> replacement;
  bool clear_valid = false;
  std::array<float, 4> clear_color{0.0F, 0.0F, 0.0F, 1.0F};
  struct PresentationLayer {
    float x = 0.0F;
    float y = 0.0F;
    bool has_clip = false;
    bool empty_clip = false;
    float clip_x = 0.0F;
    float clip_y = 0.0F;
    float clip_width = 0.0F;
    float clip_height = 0.0F;
  };
  begin_text_preparation();
  std::vector<PresentationLayer> presentation_layers;
  presentation_layers.reserve(16);
  std::vector<FrameAffineTransform> transform_stack;
  transform_stack.reserve(PLAINROOT_RENDER_MAX_SCOPE_DEPTH_V2);
  FrameAffineTransform current_transform{};
  const auto intersect_clip = [](PresentationLayer* target,
                                 const PresentationLayer& clip) {
    target->empty_clip = target->empty_clip || clip.empty_clip;
    if (target->empty_clip) return;
    if (!clip.has_clip) return;
    if (!target->has_clip) {
      *target = clip;
      return;
    }
    const float right = std::min(target->clip_x + target->clip_width,
                                 clip.clip_x + clip.clip_width);
    const float bottom = std::min(target->clip_y + target->clip_height,
                                  clip.clip_y + clip.clip_height);
    target->clip_x = std::max(target->clip_x, clip.clip_x);
    target->clip_y = std::max(target->clip_y, clip.clip_y);
    target->clip_width = std::max(0.0F, right - target->clip_x);
    target->clip_height = std::max(0.0F, bottom - target->clip_y);
    target->empty_clip = target->clip_width <= 0.0F ||
                         target->clip_height <= 0.0F;
  };
  const auto count = plainroot_render_command_list_v2_count(frame.commands);
  try {
    replacement.reserve(count);
    for (size_t index = 0; index < count; ++index) {
      plainroot_render_command_v2 source{};
      source.struct_size = sizeof(source);
      if (!plainroot_render_command_list_v2_get(frame.commands, index, &source)) {
        if (error != nullptr) *error = "unable to read frame command";
        return false;
      }
      auto command = source.base;
      if ((command.target_id != 0 && command.target_id != frame.target_id) ||
          (command.user_tag != nullptr && command.user_tag != frame.user_tag)) {
        if (error != nullptr) *error = "frame command routes to a different target";
        return false;
      }
      command.target_id = frame.target_id;
      command.user_tag = frame.user_tag;
      command.x *= frame.scale;
      command.y *= frame.scale;
      command.width *= frame.scale;
      command.height *= frame.scale;
      if (source.base.type != PLAINROOT_RENDER_COMMAND_PATH_STROKE)
        command.bar_gap *= frame.scale;
      command.corner_radius *= frame.scale;
      command.font_size *= frame.scale;
      if (command.has_clip != 0) {
        command.clip_x *= frame.scale;
        command.clip_y *= frame.scale;
        command.clip_width *= frame.scale;
        command.clip_height *= frame.scale;
      }
      if (source.base.type == PLAINROOT_RENDER_COMMAND_PUSH_TRANSFORM) {
        const FrameAffineTransform local{
            source.uv[0], source.uv[1], source.uv[2], source.uv[3],
            command.x, command.y};
        const auto composed = compose_transform(current_transform, local);
        if (!valid_composed_transform(composed)) {
          if (error != nullptr)
            *error = "composed transform exceeds the Vulkan renderer limits";
          return false;
        }
        transform_stack.push_back(current_transform);
        current_transform = composed;
        continue;
      }
      if (source.base.type == PLAINROOT_RENDER_COMMAND_POP_TRANSFORM) {
        if (transform_stack.empty()) {
          if (error != nullptr) *error = "transform scope stack is unbalanced";
          return false;
        }
        current_transform = transform_stack.back();
        transform_stack.pop_back();
        continue;
      }
      const auto parent = presentation_layers.empty()
          ? PresentationLayer{} : presentation_layers.back();
      if (source.base.type == PLAINROOT_RENDER_COMMAND_PUSH_LAYER) {
        PresentationLayer fixed_clip{};
        if (command.has_clip != 0) {
          fixed_clip.has_clip = true;
          fixed_clip.clip_x = command.clip_x + parent.x;
          fixed_clip.clip_y = command.clip_y + parent.y;
          fixed_clip.clip_width = command.clip_width;
          fixed_clip.clip_height = command.clip_height;
        }
        intersect_clip(&fixed_clip, parent);
        command.has_clip = fixed_clip.has_clip && !fixed_clip.empty_clip ? 1U : 0U;
        if (fixed_clip.has_clip) {
          command.clip_x = fixed_clip.clip_x;
          command.clip_y = fixed_clip.clip_y;
          command.clip_width = fixed_clip.clip_width;
          command.clip_height = fixed_clip.clip_height;
        }
        auto scaled = source;
        scaled.base = command;
        scaled.base.struct_size = sizeof(scaled.base);
        scaled.struct_size = sizeof(scaled);
        if (!plainroot_render_command_v2_validate(&scaled)) {
          if (error) *error = "scaled layer command is outside supported limits";
          return false;
        }
        PreparedCommand prepared;
        prepared.command = command;
        prepared.empty_clip = fixed_clip.empty_clip;
        replacement.push_back(std::move(prepared));
        fixed_clip.x = parent.x + command.x;
        fixed_clip.y = parent.y + command.y;
        presentation_layers.push_back(fixed_clip);
        continue;
      }
      if (source.base.type == PLAINROOT_RENDER_COMMAND_POP_LAYER) {
        auto scaled = source;
        scaled.base = command;
        scaled.base.struct_size = sizeof(scaled.base);
        scaled.struct_size = sizeof(scaled);
        if (!plainroot_render_command_v2_validate(&scaled)) {
          if (error) *error = "scaled layer command is outside supported limits";
          return false;
        }
        PreparedCommand prepared;
        prepared.command = command;
        replacement.push_back(std::move(prepared));
        presentation_layers.pop_back();
        continue;
      }
      const float translate_x = parent.x;
      const float translate_y = parent.y;
      FrameAffineTransform effective_transform = current_transform;
      effective_transform.tx += translate_x;
      effective_transform.ty += translate_y;
      if (!valid_composed_transform(effective_transform)) {
        if (error != nullptr)
          *error = "layer offset exceeds the composed transform limits";
        return false;
      }
      if (!has_linear_transform(effective_transform)) {
        command.x += effective_transform.tx;
        command.y += effective_transform.ty;
        effective_transform.tx = 0.0F;
        effective_transform.ty = 0.0F;
      }
      PresentationLayer command_clip{};
      if (command.has_clip != 0) {
        command_clip.has_clip = true;
        command_clip.clip_x = command.clip_x + translate_x;
        command_clip.clip_y = command.clip_y + translate_y;
        command_clip.clip_width = command.clip_width;
        command_clip.clip_height = command.clip_height;
      }
      intersect_clip(&command_clip, parent);
      command.has_clip = command_clip.has_clip && !command_clip.empty_clip ? 1U : 0U;
      if (command_clip.has_clip) {
        command.clip_x = command_clip.clip_x;
        command.clip_y = command_clip.clip_y;
        command.clip_width = command_clip.clip_width;
        command.clip_height = command_clip.clip_height;
      }
      plainroot_render_command_v2 scaled = source;
      scaled.base = command;
      scaled.base.struct_size = sizeof(scaled.base);
      scaled.struct_size = sizeof(scaled);
      if (source.base.type == PLAINROOT_RENDER_COMMAND_ARC)
        scaled.uv[2] *= frame.scale;
      else if (source.base.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE)
        scaled.uv[0] *= frame.scale;
      std::vector<double> scaled_polygon;
      if (source.base.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON) {
        scaled_polygon.assign(source.base.spectrum,
                              source.base.spectrum + source.base.spectrum_count);
        for (auto& coordinate : scaled_polygon) coordinate *= frame.scale;
        if (!has_linear_transform(effective_transform)) {
          for (std::size_t point = 0; point < source.base.bar_count; ++point) {
            scaled_polygon[point * 2] += translate_x;
            scaled_polygon[point * 2 + 1] += translate_y;
          }
        }
        scaled.base.spectrum = scaled_polygon.data();
      }
      std::vector<double> scaled_polyline;
      if (source.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE && frame.scale != 1.0F) {
        scaled_polyline.assign(source.base.spectrum,
                               source.base.spectrum + source.base.spectrum_count);
        for (std::size_t point = 0; point < source.base.bar_count; ++point) {
          scaled_polyline[point * 6] *= frame.scale;
          scaled_polyline[point * 6 + 1] *= frame.scale;
        }
        scaled.base.spectrum = scaled_polyline.data();
      }
      std::vector<double> scaled_path;
      if (source.base.type == PLAINROOT_RENDER_COMMAND_PATH_FILL ||
          source.base.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE) {
        scaled_path.assign(source.base.spectrum,
                           source.base.spectrum + source.base.spectrum_count);
        for (std::size_t segment = 0; segment < source.base.bar_count; ++segment) {
          const auto offset = segment * 7;
          for (std::size_t coordinate = 1; coordinate < 7; ++coordinate)
            scaled_path[offset + coordinate] *= frame.scale;
        }
        scaled.base.spectrum = scaled_path.data();
      }
      // Unscaled, unscoped polyline geometry is unchanged from list emission,
      // which has already validated the owned payload.
      const bool unchanged_polyline = source.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE &&
          frame.scale == 1.0F && presentation_layers.empty() && transform_stack.empty();
      if (!unchanged_polyline && !plainroot_render_command_v2_validate(&scaled)) {
        if (error != nullptr) *error = "scaled frame command is outside supported coordinate limits";
        return false;
      }

      PreparedCommand prepared;
      prepared.command = command;
      prepared.transform = effective_transform;
      prepared.empty_clip = command_clip.empty_clip;
      if (source.base.type == PLAINROOT_RENDER_COMMAND_TEXT) {
        prepared.owned_text = source.base.text;
        if (!text_atlas_.layout(command, &prepared.text_quads)) {
          if (error != nullptr) *error = "unable to prepare text command";
          return false;
        }
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS) {
        prepared.owned_spectrum.assign(source.base.spectrum,
                                       source.base.spectrum + source.base.spectrum_count);
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE ||
                 source.base.type == PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE) {
        prepared.owned_spectrum.assign(source.base.spectrum,
                                       source.base.spectrum + source.base.spectrum_count);
        std::copy(std::begin(source.uv), std::end(source.uv),
                  std::begin(prepared.uv));
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_ARC) {
        std::copy(std::begin(scaled.uv), std::end(scaled.uv),
                  std::begin(prepared.uv));
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE) {
        std::copy(std::begin(scaled.uv), std::end(scaled.uv),
                  std::begin(prepared.uv));
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON) {
        prepared.owned_spectrum = scaled_polygon;
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE) {
        if (scaled_polyline.empty())
          prepared.owned_spectrum.assign(source.base.spectrum,
                                         source.base.spectrum + source.base.spectrum_count);
        else
          prepared.owned_spectrum = std::move(scaled_polyline);
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_PATH_FILL ||
                 source.base.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE) {
        prepared.owned_spectrum = scaled_path;
        std::copy(std::begin(scaled.uv), std::end(scaled.uv),
                  std::begin(prepared.uv));
        std::string path_error;
        if (!detail::tessellate_path(scaled, &prepared.path_triangles,
                                     &path_error)) {
          if (error != nullptr)
            *error = path_error.empty() ? "unable to tessellate render path"
                                        : std::move(path_error);
          return false;
        }
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_IMAGE) {
        if (runtime_images_.find(source.image_id) == runtime_images_.end()) {
          if (error != nullptr) *error = "frame references an unknown runtime image";
          return false;
        }
        prepared.image_id = source.image_id;
        std::copy(std::begin(source.uv), std::end(source.uv),
                  std::begin(prepared.uv));
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT) {
        if (!text_atlas_.layout(source.layout, command, frame.scale,
                                &prepared.text_quads)) {
          if (error != nullptr) *error = "unable to prepare supplied text layout";
          return false;
        }
        prepared.command.type = PLAINROOT_RENDER_COMMAND_TEXT;
        prepared.command.font_size = 0.0F;
      } else if (source.base.type == PLAINROOT_RENDER_COMMAND_CLEAR_COLOR) {
        std::copy(std::begin(command.color), std::end(command.color),
                  clear_color.begin());
        clear_valid = true;
      }
      if (source.base.type <= PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT ||
          source.base.type == PLAINROOT_RENDER_COMMAND_PUSH_LAYER ||
          source.base.type == PLAINROOT_RENDER_COMMAND_POP_LAYER ||
          source.base.type == PLAINROOT_RENDER_COMMAND_ELLIPSE ||
          source.base.type == PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE ||
          source.base.type == PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE ||
          source.base.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON ||
          source.base.type == PLAINROOT_RENDER_COMMAND_ARC ||
          source.base.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE ||
          source.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE ||
          source.base.type == PLAINROOT_RENDER_COMMAND_PATH_FILL ||
          source.base.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE)
        replacement.push_back(std::move(prepared));
    }
  } catch (...) {
    if (error != nullptr) *error = "unable to allocate target frame";
    return false;
  }
  for (auto& prepared : replacement) {
    prepared.command.text = prepared.owned_text.empty()
                                ? nullptr : prepared.owned_text.c_str();
    prepared.command.spectrum = prepared.owned_spectrum.empty()
                                    ? nullptr : prepared.owned_spectrum.data();
  }
  auto& output = **output_it;
  if (output.has_frame_submission) {
    const auto changed = std::max(output.submitted_commands.size(), replacement.size());
    for (std::size_t index = 0; index < changed; ++index) {
      const bool old_exists = index < output.submitted_commands.size();
      const bool new_exists = index < replacement.size();
      if (old_exists && new_exists && prepared_command_equal(
              output.submitted_commands[index], replacement[index])) continue;
      if (old_exists) mark_command_damage(
          output.submitted_commands[index].command,
          &output.submitted_commands[index].text_quads, output);
      if (new_exists) mark_command_damage(replacement[index].command,
                                          &replacement[index].text_quads,
                                          output);
    }
  } else {
    mark_full_damage(output);
  }
  // The caller submits a frame to satisfy its compositor frame callback even
  // when the prepared commands are visually identical. A clean output would
  // otherwise skip rendering and never commit the surface, leaving that
  // callback outstanding and stalling the caller's frame loop.
  if (!output.dirty || output.content_scale != frame.scale)
    mark_full_damage(output);
  output.submitted_commands.swap(replacement);
  output.submitted_text_pages = text_atlas_.prepared_pages();
  output.content_scale = frame.scale;
  output.submitted_clear_valid = clear_valid;
  output.submitted_clear_color = clear_color;
  output.has_frame_submission = true;
  return true;
}

namespace {
bool copy_image_data(const plainroot_gfx_vulkan_image_data_v1& source,
                     RendererImage* destination, std::string* error) {
  if (source.struct_size < sizeof(source) || source.width == 0 ||
      source.height == 0 || source.rgba == nullptr || destination == nullptr ||
      source.width > SIZE_MAX / 4) {
    if (error != nullptr) *error = "image dimensions or pixel data are invalid";
    return false;
  }
  const size_t row_bytes = static_cast<size_t>(source.width) * 4;
  const size_t stride = source.row_stride == 0 ? row_bytes : source.row_stride;
  if (stride < row_bytes || source.height - 1 >
                                (SIZE_MAX - row_bytes) / stride) {
    if (error != nullptr) *error = "image row stride overflows its byte buffer";
    return false;
  }
  const size_t required = static_cast<size_t>(source.height - 1) * stride + row_bytes;
  if (source.byte_count < required ||
      source.height > SIZE_MAX / row_bytes) {
    if (error != nullptr) *error = "image byte buffer is too small";
    return false;
  }
  RendererImage replacement;
  replacement.width = source.width;
  replacement.height = source.height;
  replacement.rgba.resize(row_bytes * source.height);
  for (size_t row = 0; row < source.height; ++row)
    std::memcpy(replacement.rgba.data() + row * row_bytes,
                source.rgba + row * stride, row_bytes);
  *destination = std::move(replacement);
  return true;
}
}  // namespace

bool VulkanRenderer::upload_runtime_image(const RendererImage& source,
                                           RuntimeImage& image,
                                           std::string* error) {
  const auto device = context_.device();
  image.device = device;
  VkPhysicalDeviceProperties properties{};
  vkGetPhysicalDeviceProperties(context_.physical_device(), &properties);
  if (source.width > properties.limits.maxImageDimension2D ||
      source.height > properties.limits.maxImageDimension2D) {
    if (error) *error = "runtime image exceeds the device dimension limit";
    return false;
  }
  const auto check = [&](VkResult result, const char* operation) {
    if (result == VK_SUCCESS) return true;
    fail(error, operation, result);
    return false;
  };
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = VK_FORMAT_R8G8B8A8_UNORM;
  info.extent = {source.width, source.height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (!check(vkCreateImage(device, &info, nullptr, &image.image), "vkCreateImage"))
    return false;
  VkMemoryRequirements requirements{};
  vkGetImageMemoryRequirements(device, image.image, &requirements);
  const auto memory_type = find_memory_type(context_.physical_device(),
      requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (memory_type == UINT32_MAX) {
    if (error) *error = "no device memory for runtime image";
    return false;
  }
  VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = memory_type;
  if (!check(vkAllocateMemory(device, &allocation, nullptr, &image.memory), "vkAllocateMemory") ||
      !check(vkBindImageMemory(device, image.image, image.memory, 0), "vkBindImageMemory"))
    return false;
  VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view.image = image.image;
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.format = info.format;
  view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (!check(vkCreateImageView(device, &view, nullptr, &image.view), "vkCreateImageView"))
    return false;
  VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sampler.magFilter = VK_FILTER_LINEAR;
  sampler.minFilter = VK_FILTER_LINEAR;
  sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (!check(vkCreateSampler(device, &sampler, nullptr, &image.sampler), "vkCreateSampler"))
    return false;
  // Identical to the text pipeline's set layout, so either descriptor can be
  // bound at set zero without creating a separate graphics pipeline.
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  layout.bindingCount = 1;
  layout.pBindings = &binding;
  if (!check(vkCreateDescriptorSetLayout(device, &layout, nullptr, &image.layout),
             "vkCreateDescriptorSetLayout")) return false;
  VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
  VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool.maxSets = 1;
  pool.poolSizeCount = 1;
  pool.pPoolSizes = &pool_size;
  if (!check(vkCreateDescriptorPool(device, &pool, nullptr, &image.pool),
             "vkCreateDescriptorPool")) return false;
  VkDescriptorSetAllocateInfo descriptor{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  descriptor.descriptorPool = image.pool;
  descriptor.descriptorSetCount = 1;
  descriptor.pSetLayouts = &image.layout;
  if (!check(vkAllocateDescriptorSets(device, &descriptor, &image.descriptor),
             "vkAllocateDescriptorSets")) return false;
  VkDescriptorImageInfo sampled{image.sampler, image.view,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = image.descriptor;
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &sampled;
  vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

  auto upload = std::make_unique<UploadJob>();
  upload->device = device;
  upload->pool = context_.command_pool();
  upload->runtime_image = image.image;
  VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  buffer.size = source.rgba.size();
  buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (!check(vkCreateBuffer(device, &buffer, nullptr, &upload->staging_buffer), "vkCreateBuffer"))
    return false;
  vkGetBufferMemoryRequirements(device, upload->staging_buffer, &requirements);
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = find_memory_type(context_.physical_device(),
      requirements.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (allocation.memoryTypeIndex == UINT32_MAX) {
    if (error) *error = "no host-visible memory for runtime image upload";
    return false;
  }
  if (!check(vkAllocateMemory(device, &allocation, nullptr, &upload->staging_memory), "vkAllocateMemory") ||
      !check(vkBindBufferMemory(device, upload->staging_buffer, upload->staging_memory, 0), "vkBindBufferMemory"))
    return false;
  void* pixels = nullptr;
  if (!check(vkMapMemory(device, upload->staging_memory, 0, source.rgba.size(), 0, &pixels), "vkMapMemory"))
    return false;
  std::memcpy(pixels, source.rgba.data(), source.rgba.size());
  vkUnmapMemory(device, upload->staging_memory);
  VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  command.commandPool = upload->pool;
  command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  command.commandBufferCount = 1;
  if (!check(vkAllocateCommandBuffers(device, &command, &upload->command), "vkAllocateCommandBuffers"))
    return false;
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (!check(vkBeginCommandBuffer(upload->command, &begin), "vkBeginCommandBuffer"))
    return false;
  VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image.image;
  barrier.subresourceRange = view.subresourceRange;
  vkCmdPipelineBarrier(upload->command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = info.extent;
  vkCmdCopyBufferToImage(upload->command, upload->staging_buffer, image.image,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  vkCmdPipelineBarrier(upload->command, VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  if (!check(vkEndCommandBuffer(upload->command), "vkEndCommandBuffer")) return false;
  VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (!check(vkCreateFence(device, &fence_info, nullptr, &upload->completion),
             "vkCreateFence(runtime image upload)"))
    return false;
  // Retain the staging memory and command until the GPU signals completion.
  // Queue order makes later frame submissions observe the uploaded image.
  upload_jobs_.push_back(std::move(upload));
  auto& submitted_upload = *upload_jobs_.back();
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &submitted_upload.command;
  const VkResult submit_result = vkQueueSubmit(context_.queue(), 1, &submit,
                                               submitted_upload.completion);
  if (submit_result != VK_SUCCESS) {
    upload_jobs_.pop_back();
    return check(submit_result, "vkQueueSubmit");
  }
  return true;
}

bool VulkanRenderer::collect_completed_uploads(std::string* error) {
  for (auto it = upload_jobs_.begin(); it != upload_jobs_.end();) {
    const VkResult result = vkGetFenceStatus(context_.device(),
                                              (*it)->completion);
    if (result == VK_NOT_READY) {
      ++it;
      continue;
    }
    if (result != VK_SUCCESS) {
      fail(error, "vkGetFenceStatus(upload)", result);
      return false;
    }
    if ((*it)->text_atlas_upload) {
      if ((*it)->replacement_atlas_upload) {
        if (pending_text_atlas_uploads_ != 0)
          --pending_text_atlas_uploads_;
      } else {
        text_atlas_.mark_page_uploaded((*it)->text_atlas_page,
                                       (*it)->text_atlas_revision);
      }
    }
    it = upload_jobs_.erase(it);
  }
  std::string output_error;
  if (output_frames_complete(&output_error)) {
    // An image can be retired before its first draw. Its upload fence is an
    // independent lifetime requirement even when every output is idle.
    std::erase_if(retired_runtime_images_, [&](const auto& image) {
      return std::none_of(upload_jobs_.begin(), upload_jobs_.end(),
          [&](const auto& upload) { return upload->runtime_image == image->image; });
    });
  }
  if (!output_error.empty()) {
    if (error != nullptr) *error = std::move(output_error);
    return false;
  }
  return true;
}

bool VulkanRenderer::output_frames_complete(std::string* error) const {
  for (const auto& output : outputs_) {
    if (output->in_flight == VK_NULL_HANDLE || !output->submission_pending) continue;
    const VkResult result = vkGetFenceStatus(context_.device(),
                                              output->in_flight);
    if (result == VK_NOT_READY) return false;
    if (result != VK_SUCCESS) {
      fail(error, "vkGetFenceStatus(output)", result);
      return false;
    }
  }
  return true;
}

bool VulkanRenderer::create_image(
    const plainroot_gfx_vulkan_image_data_v1& source,
    plainroot_render_image_id* image_id, std::string* error) {
  if (reject_device_lost(error)) return false;
  if (!ready_ || image_id == nullptr) {
    if (error) *error = "an initialized renderer and image output handle are required";
    return false;
  }
  RendererImage pixels;
  if (!copy_image_data(source, &pixels, error)) return false;
  auto id = next_runtime_image_id.load(std::memory_order_relaxed);
  do {
    if (id == UINT64_MAX) {
      if (error) *error = "runtime image handle space is exhausted";
      return false;
    }
  } while (!next_runtime_image_id.compare_exchange_weak(id, id + 1,
                                                       std::memory_order_relaxed));
  auto [image_it, inserted] = runtime_images_.emplace(
      id, std::make_unique<RuntimeImage>());
  if (!inserted) {
    if (error) *error = "runtime image handle is already in use";
    return false;
  }
  if (!upload_runtime_image(pixels, *image_it->second, error)) {
    runtime_images_.erase(image_it);
    return false;
  }
  *image_id = id;
  return true;
}

bool VulkanRenderer::update_image(
    plainroot_render_image_id image_id,
    const plainroot_gfx_vulkan_image_data_v1& source, std::string* error) {
  if (reject_device_lost(error)) return false;
  auto found = runtime_images_.find(image_id);
  if (!ready_ || image_id == 0 || found == runtime_images_.end()) {
    if (error) *error = "runtime image handle is unknown or renderer is not initialized";
    return false;
  }
  RendererImage pixels;
  if (!copy_image_data(source, &pixels, error)) return false;
  retired_runtime_images_.reserve(retired_runtime_images_.size() + 1);
  auto replacement = std::make_unique<RuntimeImage>();
  if (!upload_runtime_image(pixels, *replacement, error)) return false;
  // Queue submission order puts the replacement upload after prior draws. Keep
  // the old image alive until their output fences have completed.
  retired_runtime_images_.push_back(std::move(found->second));
  found->second = std::move(replacement);
  for (auto& output : outputs_) {
    for (const auto& prepared : output->submitted_commands) {
      if (prepared.image_id == image_id) {
        mark_full_damage(*output);
        break;
      }
    }
  }
  return true;
}

bool VulkanRenderer::destroy_image(plainroot_render_image_id image_id,
                                   std::string* error) {
  if (reject_device_lost(error)) return false;
  if (!ready_ || image_id == 0 || !runtime_images_.contains(image_id)) {
    if (error) *error = "runtime image handle is unknown or renderer is not initialized";
    return false;
  }
  for (const auto& output : outputs_) {
    for (const auto& prepared : output->submitted_commands) {
      if (prepared.image_id == image_id) {
        if (error) *error = "runtime image is still referenced by a retained target frame";
        return false;
      }
    }
  }
  if (!collect_completed_uploads(error)) return false;
  std::string frame_error;
  const bool frames_complete = output_frames_complete(&frame_error);
  if (!frame_error.empty()) {
    if (error) *error = std::move(frame_error);
    return false;
  }
  const auto found = runtime_images_.find(image_id);
  const bool upload_pending = std::ranges::any_of(upload_jobs_, [&](const auto& upload) {
    return upload->runtime_image == found->second->image;
  });
  // A quiet surface may not submit another frame to collect retired textures.
  if (!frames_complete || upload_pending) {
    retired_runtime_images_.reserve(retired_runtime_images_.size() + 1);
    retired_runtime_images_.push_back(std::move(found->second));
  }
  runtime_images_.erase(found);
  return true;
}

void VulkanRenderer::shutdown() {
  ready_ = false;
  prepared_ = false;
  if (context_.wait_idle() == VK_ERROR_DEVICE_LOST) device_lost_ = true;
  for (auto& output : outputs_) destroy_output_frame(*output);
  outputs_.clear();
  initialization_targets_.clear();
  upload_jobs_.clear();
  runtime_images_.clear();
  retired_runtime_images_.clear();
  destroy_text_atlas_image(&pending_text_atlas_image_,
                           &pending_text_atlas_memory_,
                           &pending_text_atlas_view_);
  pending_text_atlas_pages_ = 0;
  pending_text_atlas_next_page_ = 0;
  pending_text_atlas_uploads_ = 0;
  pending_text_atlas_initialized_ = false;
  pending_text_atlas_revisions_.clear();
  if (text_atlas_sampler_ != VK_NULL_HANDLE)
    vkDestroySampler(context_.device(), text_atlas_sampler_, nullptr);
  destroy_text_atlas_image(&text_atlas_image_, &text_atlas_memory_,
                           &text_atlas_view_);
  text_atlas_sampler_ = VK_NULL_HANDLE;
  text_atlas_view_ = VK_NULL_HANDLE;
  text_atlas_image_ = VK_NULL_HANDLE;
  text_atlas_memory_ = VK_NULL_HANDLE;
  text_atlas_gpu_pages_ = 0;
  text_atlas_image_initialized_ = false;
  scene_commands_.clear();
  scene_text_pages_ = 0;
  scene_clear_color_valid_ = false;
  target_clear_colors_.clear();
  tagged_target_clear_colors_.clear();
  if (scene_command_snapshot_ != nullptr)
    plainroot_render_command_list_clear(scene_command_snapshot_);
  context_.shutdown();
}

void VulkanRenderer::fail(std::string* error, const char* operation,
                          VkResult result) const {
  if (result == VK_ERROR_DEVICE_LOST) {
    device_lost_ = true;
    ready_ = false;
    if (error != nullptr)
      *error = std::string("Vulkan device lost during ") + operation;
    return;
  }
  if (error == nullptr) return;
  *error = std::string(operation) + " failed: " + result_name(result);
}

bool VulkanRenderer::reject_device_lost(std::string* error) const {
  if (!device_lost_) return false;
  if (error != nullptr)
    *error = "Vulkan device is lost; shut down and recreate the renderer";
  return true;
}

bool VulkanRenderer::initialize(std::string* error) {
  if (!prepared_ && !prepare(error))
    return false;
  return initialize_prepared(error);
}

bool VulkanRenderer::initialize_instance(std::string* error) {
  if (ready_ || prepared_ || context_.instance() != VK_NULL_HANDLE) {
    if (error != nullptr) *error = "renderer is already initialized";
    return false;
  }
  device_lost_ = false;
  needs_recreate_ = false;
  reconcile_waiting_for_present_ = false;
  deferred_recreate_ = false;
  std::vector<const char*> extensions;
  extensions.reserve(instance_extension_storage_.size());
  for (const auto& extension : instance_extension_storage_)
    extensions.push_back(extension.c_str());

  const auto run_phase = [](const char* name, const auto& operation) {
    const auto started = std::chrono::steady_clock::now();
    const bool success = operation();
    trace_initialize_phase(name,
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count(),
        success);
    return success;
  };
  if (!run_phase("create-instance", [&] {
        return context_.create_instance(extensions, error);
      })) {
    shutdown();
    return false;
  }
  return true;
}

bool VulkanRenderer::prepare_surfaces(std::string* error) {
  if (ready_ || prepared_ || context_.instance() == VK_NULL_HANDLE) {
    if (error != nullptr)
      *error = "renderer instance must be initialized before preparing surfaces";
    return false;
  }
  const auto run_phase = [](const char* name, const auto& operation) {
    const auto started = std::chrono::steady_clock::now();
    const bool success = operation();
    trace_initialize_phase(name,
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count(),
        success);
    return success;
  };
  if (!run_phase("snapshot-targets", [&] {
        return targets(&initialization_targets_, error);
      }) ||
      !run_phase("create-surfaces", [&] {
        return create_surfaces(initialization_targets_, error);
      })) {
    shutdown();
    return false;
  }
  prepared_ = true;
  return true;
}

bool VulkanRenderer::prepare(std::string* error) {
  return initialize_instance(error) && prepare_surfaces(error);
}

bool VulkanRenderer::initialize_prepared(std::string* error) {
  if (ready_ || !prepared_ || context_.instance() == VK_NULL_HANDLE) {
    if (error != nullptr)
      *error = "renderer must be prepared before device initialization";
    return false;
  }
  device_lost_ = false;
  needs_recreate_ = false;
  reconcile_waiting_for_present_ = false;
  deferred_recreate_ = false;

  const auto run_phase = [](const char* name, const auto& operation) {
    const auto started = std::chrono::steady_clock::now();
    const bool success = operation();
    trace_initialize_phase(name,
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count(),
        success);
    return success;
  };
  std::vector<VkSurfaceKHR> presentation_surfaces;
  presentation_surfaces.reserve(outputs_.size());
  for (const auto& output : outputs_)
    presentation_surfaces.push_back(output->surface);
  if (!run_phase("select-device", [&] {
        return context_.select_device(presentation_surfaces, error);
      }) ||
      !run_phase("create-device", [&] {
        return context_.create_device(error);
      }) ||
      !run_phase("create-command-pool", [&] {
        return context_.create_command_pool(error);
      }) ||
      !run_phase("create-text-atlas", [&] {
        return create_text_atlas(error);
      }) ||
      !run_phase("create-output-frames", [&] {
        return create_output_frames(error);
      })) {
    shutdown();
    return false;
  }
  ready_ = true;
  return true;
}

bool VulkanRenderer::reconcile(std::string* error) {
  if (reject_device_lost(error)) return false;
  if (!ready_ || context_.device() == VK_NULL_HANDLE) {
    if (error != nullptr) *error = "cannot reconcile an uninitialized renderer";
    return false;
  }
  if (!context_.has_present_fences()) {
    const auto wait_started = std::chrono::steady_clock::now();
    const VkResult idle_result = vkDeviceWaitIdle(context_.device());
    trace_profile_event("reconcile-device-wait-idle",
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - wait_started).count());
    if (idle_result != VK_SUCCESS) {
      fail(error, "vkDeviceWaitIdle(before output update)", idle_result);
      return false;
    }
  } else {
    const auto wait_started = std::chrono::steady_clock::now();
    bool pending = false;
    for (const auto& output : outputs_) {
      if (output->in_flight != VK_NULL_HANDLE && output->submission_pending) {
        const VkResult result = vkGetFenceStatus(context_.device(), output->in_flight);
        if (result == VK_NOT_READY) pending = true;
        else if (result != VK_SUCCESS) {
          fail(error, "vkGetFenceStatus(output before reconcile)", result);
          return false;
        }
      }
      for (const auto fence : output->present_fences) {
        const VkResult result = vkGetFenceStatus(context_.device(), fence);
        if (result == VK_NOT_READY) pending = true;
        else if (result != VK_SUCCESS) {
          fail(error, "vkGetFenceStatus(present before reconcile)", result);
          return false;
        }
      }
    }
    if (pending) {
      if (!reconcile_waiting_for_present_)
        deferred_recreate_ = needs_recreate_;
      needs_recreate_ = true;
      reconcile_waiting_for_present_ = true;
      trace_profile_event("reconcile-present-pending",
          std::chrono::duration<double, std::milli>(
              std::chrono::steady_clock::now() - wait_started).count());
      return true;
    }
    trace_profile_event("reconcile-present-fence-check",
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - wait_started).count());
  }
  std::vector<RenderTarget> current_targets;
  const auto target_query_started = std::chrono::steady_clock::now();
  if (!targets(&current_targets, error)) return false;
  trace_profile_event("reconcile-target-query",
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - target_query_started).count());
  const bool force_recreate = needs_recreate_ &&
      (!reconcile_waiting_for_present_ || deferred_recreate_);
  reconcile_waiting_for_present_ = false;
  deferred_recreate_ = false;
  struct RetainedFrame {
    std::uint64_t target_id = 0;
    std::uint64_t generation = 0;
    void* user_tag = nullptr;
    float scale = 1.0F;
    bool clear_valid = false;
    std::array<float, 4> clear_color{};
    std::vector<PreparedCommand> commands;
    std::uint32_t text_pages = 0;
  };
  std::vector<RetainedFrame> retained_frames;
  if (force_recreate) {
    for (auto& output : outputs_) {
      const auto target = std::find_if(current_targets.begin(), current_targets.end(),
          [&](const auto& value) {
            return value.target_id == output->global_name &&
                   value.user_tag == output->user_tag &&
                   value.generation == output->surface_generation &&
                   (value.flags & PLAINROOT_GFX_VULKAN_TARGET_CLOSED) == 0 &&
                   (value.flags & PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED) != 0;
          });
      if (target != current_targets.end() && output->has_frame_submission) {
        RetainedFrame retained;
        retained.target_id = output->global_name;
        retained.user_tag = output->user_tag;
        retained.generation = output->surface_generation;
        retained.scale = output->content_scale;
        retained.clear_valid = output->submitted_clear_valid;
        retained.clear_color = output->submitted_clear_color;
        retained.commands = std::move(output->submitted_commands);
        retained.text_pages = output->submitted_text_pages;
        retained_frames.push_back(std::move(retained));
      }
      destroy_output_frame(*output);
    }
    outputs_.clear();
  }
  for (auto it = outputs_.begin(); it != outputs_.end();) {
    const auto target = std::find_if(
        current_targets.begin(), current_targets.end(), [&](const auto& value) {
          return value.target_id == (*it)->global_name &&
                 value.user_tag == (*it)->user_tag &&
                 (value.flags & PLAINROOT_GFX_VULKAN_TARGET_CLOSED) == 0 &&
                 (value.flags & PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED) != 0 &&
                 value.generation == (*it)->surface_generation;
        });
    const bool stale = target == current_targets.end();
    if (!stale) {
      ++it;
      continue;
    }
    const auto destroy_started = std::chrono::steady_clock::now();
    const auto stale_target_id = (*it)->global_name;
    destroy_output_frame(*(*it));
    trace_profile_event("reconcile-destroy-stale-output",
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - destroy_started).count(),
        stale_target_id);
    it = outputs_.erase(it);
  }

  for (const auto& target : current_targets) {
    if ((target.flags & (PLAINROOT_GFX_VULKAN_TARGET_CLOSED |
                         PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED)) !=
        PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED)
      continue;
    const auto existing = std::find_if(
        outputs_.begin(), outputs_.end(),
        [&target](const auto& output) {
          return output->global_name == target.target_id &&
                 output->user_tag == target.user_tag;
        });
    if (existing != outputs_.end()) continue;
    const auto surface_started = std::chrono::steady_clock::now();
    if (!create_surface(target, error)) return false;
    trace_profile_event("reconcile-create-surface",
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - surface_started).count(),
        target.target_id);
    const auto frame_started = std::chrono::steady_clock::now();
    if (!create_output_frame(target, outputs_.back()->surface, error)) {
      destroy_output_frame(*outputs_.back());
      outputs_.pop_back();
      return false;
    }
    trace_profile_event("reconcile-create-output-frame",
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - frame_started).count(),
        target.target_id);
    if (force_recreate) {
      const auto retained = std::find_if(retained_frames.begin(), retained_frames.end(),
          [&](const auto& value) {
            return value.target_id == target.target_id &&
                   value.user_tag == target.user_tag &&
                   value.generation == target.generation;
          });
      if (retained != retained_frames.end()) {
        auto& output = *outputs_.back();
        output.submitted_commands = std::move(retained->commands);
        output.submitted_text_pages = retained->text_pages;
        for (auto& command : output.submitted_commands) {
          command.command.text = command.owned_text.empty()
                                     ? nullptr : command.owned_text.c_str();
          command.command.spectrum = command.owned_spectrum.empty()
                                         ? nullptr : command.owned_spectrum.data();
        }
        output.content_scale = retained->scale;
        output.submitted_clear_valid = retained->clear_valid;
        output.submitted_clear_color = retained->clear_color;
        output.has_frame_submission = true;
        mark_full_damage(output);
      }
    }
  }
  needs_recreate_ = false;
  return true;
}

bool VulkanRenderer::get_target(std::size_t index, RenderTarget* target) const {
  if (target == nullptr || surface_provider_.get_target == nullptr) return false;
  plainroot_gfx_vulkan_target_v1 source{};
  source.struct_size = sizeof(source);
  if (!surface_provider_.get_target(surface_provider_.user_data, index, &source) ||
      source.struct_size < sizeof(source))
    return false;
  target->target_id = source.target_id;
  target->user_tag = source.user_tag;
  target->target_name = source.target_name != nullptr ? source.target_name : "";
  target->width = source.width;
  target->height = source.height;
  target->generation = source.generation;
  target->flags = source.flags;
  return true;
}

bool VulkanRenderer::targets(std::vector<RenderTarget>* result,
                             std::string* error) const {
  if (result == nullptr || surface_provider_.target_count == nullptr) {
    if (error != nullptr) *error = "target provider is unavailable";
    return false;
  }
  std::size_t count = 0;
  if (!surface_provider_.target_count(surface_provider_.user_data, &count)) {
    if (error != nullptr) *error = "target provider failed to report target count";
    return false;
  }
  result->clear();
  result->reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    RenderTarget target;
    if (!get_target(index, &target)) {
      if (error != nullptr) *error = "target provider failed to enumerate its target snapshot";
      return false;
    }
    if (std::any_of(result->begin(), result->end(), [&](const auto& other) {
          return other.target_id == target.target_id && other.user_tag == target.user_tag;
        })) {
      if (error != nullptr) *error = "target provider returned a duplicate target identity";
      return false;
    }
    result->push_back(std::move(target));
  }
  return true;
}

bool VulkanRenderer::create_surfaces(std::string* error) {
  std::vector<RenderTarget> current_targets;
  if (!targets(&current_targets, error)) return false;
  return create_surfaces(current_targets, error);
}

bool VulkanRenderer::create_surfaces(
    const std::vector<RenderTarget>& current_targets, std::string* error) {
  for (const auto& target : current_targets) {
    if ((target.flags & (PLAINROOT_GFX_VULKAN_TARGET_CLOSED |
                         PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED)) !=
        PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED)
      continue;
    if (!create_surface(target, error)) return false;
  }
  if (outputs_.empty()) {
    if (error != nullptr) *error = "target provider has no configured open rendering targets";
    return false;
  }
  return true;
}

bool VulkanRenderer::create_surface(const RenderTarget& target,
                                    std::string* error) {
  if (surface_provider_.create_surface == nullptr) {
    if (error != nullptr) *error = "surface provider cannot create Vulkan surfaces";
    return false;
  }
  plainroot_gfx_vulkan_target_v1 target_view{};
  target_view.struct_size = sizeof(target_view);
  target_view.target_id = target.target_id;
  target_view.user_tag = target.user_tag;
  target_view.target_name = target.target_name.c_str();
  target_view.width = target.width;
  target_view.height = target.height;
  target_view.generation = target.generation;
  target_view.flags = target.flags;
  // Finish all potentially throwing allocations before a successful callback
  // transfers ownership of the Vulkan surface to us.
  auto frame = std::make_unique<OutputFrame>();
  frame->global_name = target.target_id;
  frame->user_tag = target.user_tag;
  frame->target_name = target.target_name;
  frame->target_width = target.width;
  frame->target_height = target.height;
  frame->surface_generation = target.generation;
  frame->transparent_target =
      (target.flags & PLAINROOT_GFX_VULKAN_TARGET_TRANSPARENT) != 0;
  outputs_.reserve(outputs_.size() + 1);
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  if (!surface_provider_.create_surface(surface_provider_.user_data,
                                        context_.instance(), &target_view,
                                        &surface) ||
      surface == VK_NULL_HANDLE) {
    if (error != nullptr) *error = "surface provider failed to create a Vulkan surface";
    return false;
  }
  frame->surface = surface;
  outputs_.push_back(std::move(frame));
  return true;
}

void VulkanRenderer::update_text_atlas_descriptors(VkImageView view) {
  for (const auto& output : outputs_) {
    if (output->text_descriptor_set == VK_NULL_HANDLE) continue;
    VkDescriptorImageInfo image_info{text_atlas_sampler_, view,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = output->text_descriptor_set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image_info;
    vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
  }
}

bool VulkanRenderer::create_output_frames(std::string* error) {
  for (auto& output : outputs_) {
    const auto target = std::find_if(
        initialization_targets_.begin(), initialization_targets_.end(),
        [&](const auto& value) {
          return value.target_id == output->global_name &&
                 value.user_tag == output->user_tag;
        });
    if (target == initialization_targets_.end() ||
        !create_output_frame(*target, output->surface, error))
      return false;
  }
  return true;
}

bool VulkanRenderer::create_output_frame(const RenderTarget& target,
                                         VkSurfaceKHR surface,
                                         std::string* error) {
  const auto create_started = std::chrono::steady_clock::now();
  OutputFrame* output = nullptr;
  for (auto& candidate : outputs_)
    if (candidate->surface == surface &&
        candidate->global_name == target.target_id &&
        candidate->user_tag == target.user_tag)
      output = candidate.get();
  if (output == nullptr) return false;
  const auto settings_it = output_settings_.find(target.target_name);
  const RendererSettings& settings = settings_it == output_settings_.end()
                                        ? default_settings_
                                        : settings_it->second;
  const auto surface_setup_started = std::chrono::steady_clock::now();
  output->clear_color = settings.clear_color;
  output->audio_reactive = settings.audio_reactive;
  output->audio_gain = settings.audio_gain;
  if (!output->transparent_target) {
    const auto image = images_.find(target.target_id);
    output->image = image == images_.end() ? nullptr : &image->second;
  }

  VkSurfaceCapabilitiesKHR capabilities{};
  VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      context_.physical_device(), surface, &capabilities);
  if (result != VK_SUCCESS) {
    fail(error, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", result);
    return false;
  }

  std::uint32_t present_mode_count = 0;
  result = vkGetPhysicalDeviceSurfacePresentModesKHR(
      context_.physical_device(), surface, &present_mode_count, nullptr);
  if (result != VK_SUCCESS || present_mode_count == 0) {
    if (result != VK_SUCCESS)
      fail(error, "vkGetPhysicalDeviceSurfacePresentModesKHR", result);
    else if (error != nullptr)
      *error = "target surface has no Vulkan presentation modes";
    return false;
  }
  std::vector<VkPresentModeKHR> present_modes(present_mode_count);
  result = vkGetPhysicalDeviceSurfacePresentModesKHR(
      context_.physical_device(), surface, &present_mode_count,
      present_modes.data());
  if (result != VK_SUCCESS) {
    fail(error, "vkGetPhysicalDeviceSurfacePresentModesKHR", result);
    return false;
  }
  const auto present_selection = detail::select_present_mode(
      present_modes, capabilities.minImageCount, capabilities.maxImageCount,
      prefer_low_latency_presentation_);
  if (!present_selection) {
    if (error != nullptr)
      *error = "target surface does not provide the required FIFO presentation mode";
    return false;
  }
  trace_present_mode(target.target_id, present_selection->mode,
                     present_selection->image_count);

  constexpr VkImageUsageFlags required_usage =
      VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if ((capabilities.supportedUsageFlags & required_usage) != required_usage) {
    if (error != nullptr)
      *error = "target surface does not support Vulkan rendering";
    return false;
  }

  std::uint32_t format_count = 0;
  result = vkGetPhysicalDeviceSurfaceFormatsKHR(context_.physical_device(), surface,
                                                &format_count, nullptr);
  if (result != VK_SUCCESS || format_count == 0) {
    if (result != VK_SUCCESS) fail(error, "vkGetPhysicalDeviceSurfaceFormatsKHR", result);
    else if (error != nullptr) *error = "target surface has no Vulkan formats";
    return false;
  }
  std::vector<VkSurfaceFormatKHR> formats(format_count);
  result = vkGetPhysicalDeviceSurfaceFormatsKHR(context_.physical_device(), surface,
                                                &format_count, formats.data());
  if (result != VK_SUCCESS) {
    fail(error, "vkGetPhysicalDeviceSurfaceFormatsKHR", result);
    return false;
  }
  const VkSurfaceFormatKHR format = choose_format(formats);
  output->format = format.format;
  output->extent = capabilities.currentExtent;
  if (output->extent.width == std::numeric_limits<std::uint32_t>::max()) {
    output->extent.width = std::clamp(target.width, capabilities.minImageExtent.width,
                                      capabilities.maxImageExtent.width);
    output->extent.height = std::clamp(target.height, capabilities.minImageExtent.height,
                                       capabilities.maxImageExtent.height);
  }
  if (output->image != nullptr) {
    const double source_aspect = static_cast<double>(output->image->width) /
                                 static_cast<double>(output->image->height);
    const double target_aspect = static_cast<double>(output->extent.width) /
                                 static_cast<double>(output->extent.height);
    if (source_aspect > target_aspect)
      output->scene_parameters[0] = static_cast<float>(target_aspect / source_aspect);
    else if (source_aspect < target_aspect)
      output->scene_parameters[1] = static_cast<float>(source_aspect / target_aspect);
  }
  mark_full_damage(*output);

  VkSwapchainCreateInfoKHR swapchain_info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  swapchain_info.surface = surface;
  swapchain_info.minImageCount = present_selection->image_count;
  swapchain_info.imageFormat = format.format;
  swapchain_info.imageColorSpace = format.colorSpace;
  swapchain_info.imageExtent = output->extent;
  swapchain_info.imageArrayLayers = 1;
  swapchain_info.imageUsage = required_usage;
  swapchain_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  swapchain_info.preTransform = capabilities.currentTransform;
  swapchain_info.compositeAlpha = choose_composite_alpha(
      capabilities.supportedCompositeAlpha, output->transparent_target);
  if (swapchain_info.compositeAlpha == 0) {
    if (error != nullptr)
      *error = output->transparent_target
          ? "transparent target requires premultiplied composite alpha support"
          : "opaque target requires opaque composite alpha support";
    return false;
  }
  swapchain_info.presentMode = present_selection->mode;
  // Retained per-image damage requires every swapchain pixel to remain valid
  // even when the surface is obscured.
  swapchain_info.clipped = VK_FALSE;
  trace_profile_event("create-frame-surface-setup",
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - surface_setup_started).count(),
      target.target_id);
  const auto swapchain_started = std::chrono::steady_clock::now();
  result = vkCreateSwapchainKHR(context_.device(), &swapchain_info, nullptr,
                                &output->swapchain);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateSwapchainKHR", result);
    return false;
  }
  trace_profile_event("create-frame-swapchain",
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - swapchain_started).count(),
      target.target_id);
  std::uint32_t swapchain_image_count = 0;
  result = vkGetSwapchainImagesKHR(context_.device(), output->swapchain,
                                   &swapchain_image_count, nullptr);
  if (result != VK_SUCCESS || swapchain_image_count == 0) {
    if (result != VK_SUCCESS) fail(error, "vkGetSwapchainImagesKHR", result);
    else if (error != nullptr) *error = "Vulkan swapchain has no images";
    return false;
  }
  output->images.resize(swapchain_image_count);
  result = vkGetSwapchainImagesKHR(context_.device(), output->swapchain,
                                   &swapchain_image_count, output->images.data());
  if (result != VK_SUCCESS) {
    fail(error, "vkGetSwapchainImagesKHR", result);
    return false;
  }
  output->initialized.assign(output->images.size(), false);
  const DamageRegion initial_damage = output->initial_damage.valid
                                          ? output->initial_damage
                                          : DamageRegion{true, 0.0F, 0.0F,
                                                         static_cast<float>(output->extent.width),
                                                         static_cast<float>(output->extent.height)};
  output->image_damage.assign(output->images.size(), initial_damage);
  output->initial_damage = {};
  output->render_finished.resize(output->images.size(), VK_NULL_HANDLE);
  VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  for (auto& semaphore : output->render_finished) {
    result = vkCreateSemaphore(context_.device(), &semaphore_info, nullptr,
                               &semaphore);
    if (result != VK_SUCCESS) {
      fail(error, "vkCreateSemaphore", result);
      return false;
    }
  }

  VkCommandBufferAllocateInfo command_info{
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  command_info.commandPool = context_.command_pool();
  command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  command_info.commandBufferCount = 1;
  result = vkAllocateCommandBuffers(context_.device(), &command_info, &output->command_buffer);
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateCommandBuffers", result);
    return false;
  }
  result = vkCreateSemaphore(context_.device(), &semaphore_info, nullptr,
                             &output->image_available);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateSemaphore", result);
    return false;
  }
  VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
  result = vkCreateFence(context_.device(), &fence_info, nullptr, &output->in_flight);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateFence", result);
    return false;
  }
  if (output->image) {
    if (!create_staging_buffer(*output, error))
      return false;
  }
  const auto solid_resources_started = std::chrono::steady_clock::now();
  if (!create_solid_resources(*output, error)) {
    return false;
  }
  trace_profile_event("create-frame-solid-resources",
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - solid_resources_started).count(),
      target.target_id);
  if (output->image) {
    const auto image_resources_started = std::chrono::steady_clock::now();
    if (!create_image_resources(*output, error)) return false;
    trace_profile_event("create-frame-image-resources",
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - image_resources_started).count(),
        target.target_id);
  }
  const auto text_resources_started = std::chrono::steady_clock::now();
  if (!create_text_resources(*output, error)) return false;
  trace_profile_event("create-frame-text-resources",
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - text_resources_started).count(),
      target.target_id);
  trace_profile_event("create-frame-total",
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - create_started).count(),
      target.target_id);
  return true;
}

bool VulkanRenderer::create_staging_buffer(OutputFrame& output,
                                           std::string* error) {
  const std::size_t size = output.image->rgba.size();

  VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  buffer_info.size = size;
  buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkResult result = vkCreateBuffer(context_.device(), &buffer_info, nullptr,
                                   &output.staging_buffer);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateBuffer", result);
    return false;
  }
  VkMemoryRequirements requirements{};
  vkGetBufferMemoryRequirements(context_.device(), output.staging_buffer, &requirements);
  const std::uint32_t memory_type = find_memory_type(
      context_.physical_device(), requirements.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (memory_type == std::numeric_limits<std::uint32_t>::max()) {
    if (error != nullptr) *error = "no host-visible Vulkan memory for image upload";
    return false;
  }
  VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = memory_type;
  result = vkAllocateMemory(context_.device(), &allocation, nullptr, &output.staging_memory);
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateMemory", result);
    return false;
  }
  result = vkBindBufferMemory(context_.device(), output.staging_buffer,
                              output.staging_memory, 0);
  if (result != VK_SUCCESS) {
    fail(error, "vkBindBufferMemory", result);
    return false;
  }
  void* mapped = nullptr;
  result = vkMapMemory(context_.device(), output.staging_memory, 0, size, 0, &mapped);
  if (result != VK_SUCCESS) {
    fail(error, "vkMapMemory", result);
    return false;
  }
  std::memcpy(mapped, output.image->rgba.data(), size);
  vkUnmapMemory(context_.device(), output.staging_memory);
  return true;
}

bool VulkanRenderer::create_solid_resources(OutputFrame& output,
                                            std::string* error) {
  output.swapchain_views.resize(output.images.size());
  for (std::size_t i = 0; i < output.images.size(); ++i) {
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = output.images[i];
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = output.format;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.levelCount = 1;
    view_info.subresourceRange.layerCount = 1;
    const VkResult result = vkCreateImageView(context_.device(), &view_info, nullptr,
                                              &output.swapchain_views[i]);
    if (result != VK_SUCCESS) {
      fail(error, "vkCreateImageView", result);
      return false;
    }
  }

  VkAttachmentDescription attachment{};
  attachment.format = output.format;
  attachment.samples = VK_SAMPLE_COUNT_1_BIT;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.finalLayout = output.final_layout;
  VkAttachmentReference color_reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount = 1;
  subpass.pColorAttachments = &color_reference;
  VkRenderPassCreateInfo render_pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  render_pass_info.attachmentCount = 1;
  render_pass_info.pAttachments = &attachment;
  render_pass_info.subpassCount = 1;
  render_pass_info.pSubpasses = &subpass;
  VkResult result = vkCreateRenderPass(context_.device(), &render_pass_info, nullptr,
                                       &output.render_pass);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateRenderPass", result);
    return false;
  }
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  attachment.initialLayout = output.final_layout;
  result = vkCreateRenderPass(context_.device(), &render_pass_info, nullptr,
                              &output.load_render_pass);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateRenderPass(load)", result);
    return false;
  }
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  result = vkCreateRenderPass(context_.device(), &render_pass_info, nullptr,
                              &output.layer_render_pass);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateRenderPass(layer)", result);
    return false;
  }
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  result = vkCreateRenderPass(context_.device(), &render_pass_info, nullptr,
                              &output.layer_load_render_pass);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateRenderPass(layer load)", result);
    return false;
  }
  output.framebuffers.resize(output.swapchain_views.size());
  for (std::size_t i = 0; i < output.swapchain_views.size(); ++i) {
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = output.render_pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &output.swapchain_views[i];
    framebuffer_info.width = output.extent.width;
    framebuffer_info.height = output.extent.height;
    framebuffer_info.layers = 1;
    result = vkCreateFramebuffer(context_.device(), &framebuffer_info, nullptr,
                                 &output.framebuffers[i]);
    if (result != VK_SUCCESS) {
      fail(error, "vkCreateFramebuffer", result);
      return false;
    }
  }

  std::vector<std::uint32_t> vertex_code;
  std::vector<std::uint32_t> fragment_code;
  if (!read_shader("solid.vert.spv", &vertex_code, error) ||
      !read_shader("solid.frag.spv", &fragment_code, error))
    return false;
  VkShaderModuleCreateInfo vertex_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  vertex_info.codeSize = vertex_code.size() * sizeof(std::uint32_t);
  vertex_info.pCode = vertex_code.data();
  VkShaderModule vertex_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &vertex_info, nullptr, &vertex_module);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkShaderModuleCreateInfo fragment_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  fragment_info.codeSize = fragment_code.size() * sizeof(std::uint32_t);
  fragment_info.pCode = fragment_code.data();
  VkShaderModule fragment_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &fragment_info, nullptr, &fragment_module);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  VkPushConstantRange push_constants{};
  push_constants.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  push_constants.size = sizeof(float) * 32;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &push_constants;
  result = vkCreatePipelineLayout(context_.device(), &layout_info, nullptr,
                                  &output.solid_pipeline_layout);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreatePipelineLayout", result);
    return false;
  }
  VkPipelineShaderStageCreateInfo stages[2] = {
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_VERTEX_BIT, vertex_module, "main", nullptr},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_FRAGMENT_BIT, fragment_module, "main", nullptr}};
  VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo input_assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport viewport{0, 0, static_cast<float>(output.extent.width),
                      static_cast<float>(output.extent.height), 0, 1};
  VkRect2D scissor{{0, 0}, output.extent};
  VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport_state.viewportCount = 1;
  viewport_state.pViewports = &viewport;
  viewport_state.scissorCount = 1;
  viewport_state.pScissors = &scissor;
  VkPipelineRasterizationStateCreateInfo rasterization{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rasterization.lineWidth = 1.0F;
  rasterization.polygonMode = VK_POLYGON_MODE_FILL;
  rasterization.cullMode = VK_CULL_MODE_NONE;
  rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend_attachment{};
  blend_attachment.blendEnable = VK_TRUE;
  blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
  blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
  blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = 1;
  blend.pAttachments = &blend_attachment;
  VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;
  VkGraphicsPipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  pipeline_info.stageCount = 2;
  pipeline_info.pStages = stages;
  pipeline_info.pVertexInputState = &vertex_input;
  pipeline_info.pInputAssemblyState = &input_assembly;
  pipeline_info.pViewportState = &viewport_state;
  pipeline_info.pRasterizationState = &rasterization;
  pipeline_info.pMultisampleState = &multisample;
  pipeline_info.pColorBlendState = &blend;
  pipeline_info.pDynamicState = &dynamic;
  pipeline_info.layout = output.solid_pipeline_layout;
  pipeline_info.renderPass = output.render_pass;
  result = vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1, &pipeline_info,
                                      nullptr, &output.solid_pipeline);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateGraphicsPipelines", result);
    return false;
  }

  std::vector<std::uint32_t> mesh_vertex_code;
  if (!read_shader("solid_mesh.vert.spv", &mesh_vertex_code, error)) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    return false;
  }
  VkShaderModuleCreateInfo mesh_vertex_info{
      VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  mesh_vertex_info.codeSize = mesh_vertex_code.size() * sizeof(std::uint32_t);
  mesh_vertex_info.pCode = mesh_vertex_code.data();
  VkShaderModule mesh_vertex_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &mesh_vertex_info, nullptr,
                                &mesh_vertex_module);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateShaderModule(solid mesh)", result);
    return false;
  }
  VkPipelineShaderStageCreateInfo mesh_stages[2] = {stages[0], stages[1]};
  mesh_stages[0].module = mesh_vertex_module;
  VkVertexInputBindingDescription mesh_binding{
      0, sizeof(StrokeVertex), VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription mesh_attributes[2] = {
      {0, 0, VK_FORMAT_R32G32_SFLOAT,
       static_cast<std::uint32_t>(offsetof(StrokeVertex, position))},
      {1, 0, VK_FORMAT_R32G32_SFLOAT,
       static_cast<std::uint32_t>(offsetof(StrokeVertex, color))}};
  VkPipelineVertexInputStateCreateInfo mesh_vertex_input{
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  mesh_vertex_input.vertexBindingDescriptionCount = 1;
  mesh_vertex_input.pVertexBindingDescriptions = &mesh_binding;
  mesh_vertex_input.vertexAttributeDescriptionCount = 2;
  mesh_vertex_input.pVertexAttributeDescriptions = mesh_attributes;
  VkPipelineInputAssemblyStateCreateInfo mesh_assembly{
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  mesh_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkGraphicsPipelineCreateInfo mesh_pipeline_info = pipeline_info;
  mesh_pipeline_info.pStages = mesh_stages;
  mesh_pipeline_info.pVertexInputState = &mesh_vertex_input;
  mesh_pipeline_info.pInputAssemblyState = &mesh_assembly;
  result = vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1,
                                      &mesh_pipeline_info, nullptr,
                                      &output.solid_mesh_pipeline);
  vkDestroyShaderModule(context_.device(), mesh_vertex_module, nullptr);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateGraphicsPipelines(solid mesh)", result);
    return false;
  }

  std::vector<std::uint32_t> stroke_vertex_code;
  std::vector<std::uint32_t> stroke_fragment_code;
  if (!read_shader("stroke.vert.spv", &stroke_vertex_code, error) ||
      !read_shader("stroke.frag.spv", &stroke_fragment_code, error)) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    return false;
  }
  VkShaderModuleCreateInfo stroke_vertex_info{
      VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  stroke_vertex_info.codeSize = stroke_vertex_code.size() * sizeof(std::uint32_t);
  stroke_vertex_info.pCode = stroke_vertex_code.data();
  VkShaderModule stroke_vertex_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &stroke_vertex_info, nullptr,
                                &stroke_vertex_module);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkShaderModuleCreateInfo stroke_fragment_info{
      VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  stroke_fragment_info.codeSize =
      stroke_fragment_code.size() * sizeof(std::uint32_t);
  stroke_fragment_info.pCode = stroke_fragment_code.data();
  VkShaderModule stroke_fragment_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &stroke_fragment_info, nullptr,
                                &stroke_fragment_module);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), stroke_vertex_module, nullptr);
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkPipelineLayoutCreateInfo stroke_layout_info{
      VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  result = vkCreatePipelineLayout(context_.device(), &stroke_layout_info, nullptr,
                                  &output.stroke_pipeline_layout);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), stroke_fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), stroke_vertex_module, nullptr);
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreatePipelineLayout", result);
    return false;
  }
  VkPipelineShaderStageCreateInfo stroke_stages[2] = {
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_VERTEX_BIT, stroke_vertex_module, "main", nullptr},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_FRAGMENT_BIT, stroke_fragment_module, "main", nullptr}};
  VkVertexInputBindingDescription stroke_binding{
      0, sizeof(StrokeVertex), VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription stroke_attributes[2] = {
      {0, 0, VK_FORMAT_R32G32_SFLOAT,
       static_cast<std::uint32_t>(offsetof(StrokeVertex, position))},
      {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT,
       static_cast<std::uint32_t>(offsetof(StrokeVertex, color))}};
  VkPipelineVertexInputStateCreateInfo stroke_vertex_input{
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  stroke_vertex_input.vertexBindingDescriptionCount = 1;
  stroke_vertex_input.pVertexBindingDescriptions = &stroke_binding;
  stroke_vertex_input.vertexAttributeDescriptionCount = 2;
  stroke_vertex_input.pVertexAttributeDescriptions = stroke_attributes;
  VkPipelineInputAssemblyStateCreateInfo stroke_assembly{
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  stroke_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  VkGraphicsPipelineCreateInfo stroke_pipeline_info{
      VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  stroke_pipeline_info.stageCount = 2;
  stroke_pipeline_info.pStages = stroke_stages;
  stroke_pipeline_info.pVertexInputState = &stroke_vertex_input;
  stroke_pipeline_info.pInputAssemblyState = &stroke_assembly;
  stroke_pipeline_info.pViewportState = &viewport_state;
  stroke_pipeline_info.pRasterizationState = &rasterization;
  stroke_pipeline_info.pMultisampleState = &multisample;
  stroke_pipeline_info.pColorBlendState = &blend;
  stroke_pipeline_info.pDynamicState = &dynamic;
  stroke_pipeline_info.layout = output.stroke_pipeline_layout;
  stroke_pipeline_info.renderPass = output.render_pass;
  result = vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1,
                                      &stroke_pipeline_info, nullptr,
                                      &output.stroke_pipeline);
  vkDestroyShaderModule(context_.device(), stroke_fragment_module, nullptr);
  vkDestroyShaderModule(context_.device(), stroke_vertex_module, nullptr);
  vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
  vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateGraphicsPipelines", result);
    return false;
  }
  return ensure_stroke_vertex_buffer(output, 1024 * 1024, error);
}

bool VulkanRenderer::ensure_layer_surfaces(OutputFrame& output,
                                           std::size_t count,
                                           std::string* error) {
  constexpr std::size_t kMaximumLayerDepth = 16;
  constexpr VkDeviceSize kMaximumLayerBytes = 128ULL * 1024ULL * 1024ULL;
  if (count > kMaximumLayerDepth || count > output.layer_descriptors.size()) {
    if (error) *error = "render layer nesting exceeds the Vulkan backend limit";
    return false;
  }
  if (count <= output.layer_surfaces.size()) return true;
  try {
    output.layer_surfaces.reserve(count);
  } catch (const std::bad_alloc&) {
    if (error) *error = "unable to allocate render layer bookkeeping";
    return false;
  }
  for (std::size_t index = output.layer_surfaces.size(); index < count; ++index) {
    OutputFrame::LayerSurface layer{};
    layer.descriptor = output.layer_descriptors[index];
    const auto release_layer = [&] {
      if (layer.framebuffer)
        vkDestroyFramebuffer(context_.device(), layer.framebuffer, nullptr);
      if (layer.view) vkDestroyImageView(context_.device(), layer.view, nullptr);
      if (layer.image) vkDestroyImage(context_.device(), layer.image, nullptr);
      if (layer.memory) vkFreeMemory(context_.device(), layer.memory, nullptr);
    };
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = output.format;
    image_info.extent = {output.extent.width, output.extent.height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                       VK_IMAGE_USAGE_SAMPLED_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = vkCreateImage(context_.device(), &image_info, nullptr,
                                    &layer.image);
    if (result != VK_SUCCESS) {
      fail(error, "vkCreateImage(layer)", result);
      release_layer();
      return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(context_.device(), layer.image, &requirements);
    if (requirements.size > kMaximumLayerBytes - output.layer_memory_bytes) {
      if (error) *error = "render layers exceed the 128 MiB intermediate memory budget";
      release_layer();
      return false;
    }
    const auto memory_type = find_memory_type(context_.physical_device(),
        requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memory_type == std::numeric_limits<std::uint32_t>::max()) {
      if (error) *error = "no device-local memory for render layer";
      release_layer();
      return false;
    }
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type;
    result = vkAllocateMemory(context_.device(), &allocation, nullptr,
                              &layer.memory);
    if (result == VK_SUCCESS)
      result = vkBindImageMemory(context_.device(), layer.image, layer.memory, 0);
    if (result != VK_SUCCESS) {
      fail(error, "allocating render layer image", result);
      release_layer();
      return false;
    }
    layer.allocation_size = requirements.size;
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = layer.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = output.format;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.levelCount = 1;
    view_info.subresourceRange.layerCount = 1;
    result = vkCreateImageView(context_.device(), &view_info, nullptr,
                               &layer.view);
    if (result != VK_SUCCESS) {
      fail(error, "vkCreateImageView(layer)", result);
      release_layer();
      return false;
    }
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = output.layer_render_pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &layer.view;
    framebuffer.width = output.extent.width;
    framebuffer.height = output.extent.height;
    framebuffer.layers = 1;
    result = vkCreateFramebuffer(context_.device(), &framebuffer, nullptr,
                                 &layer.framebuffer);
    if (result != VK_SUCCESS) {
      fail(error, "vkCreateFramebuffer(layer)", result);
      release_layer();
      return false;
    }
    const VkDescriptorImageInfo descriptor{
        text_atlas_sampler_, layer.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = layer.descriptor;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &descriptor;
    vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    output.layer_memory_bytes += requirements.size;
    output.layer_surfaces.push_back(layer);
  }
  return true;
}

bool VulkanRenderer::ensure_stroke_vertex_buffer(
    OutputFrame& output, VkDeviceSize required, std::string* error) {
  if (required == 0 || (output.stroke_vertex_mapping != nullptr &&
                       output.stroke_vertex_capacity >= required))
    return true;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* mapping = nullptr;
  const auto cleanup = [&] {
    if (mapping != nullptr) vkUnmapMemory(context_.device(), memory);
    if (buffer != VK_NULL_HANDLE) vkDestroyBuffer(context_.device(), buffer, nullptr);
    if (memory != VK_NULL_HANDLE) vkFreeMemory(context_.device(), memory, nullptr);
  };
  const auto check = [&](VkResult result, const char* operation) {
    if (result == VK_SUCCESS) return true;
    fail(error, operation, result);
    cleanup();
    return false;
  };
  VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = std::max<VkDeviceSize>(1024 * 1024, required);
  info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (!check(vkCreateBuffer(context_.device(), &info, nullptr, &buffer),
             "vkCreateBuffer(strokes)"))
    return false;
  VkMemoryRequirements requirements{};
  vkGetBufferMemoryRequirements(context_.device(), buffer, &requirements);
  VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = find_memory_type(
      context_.physical_device(), requirements.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (allocation.memoryTypeIndex == UINT32_MAX) {
    if (error != nullptr) *error = "no host-visible coherent memory for strokes";
    cleanup();
    return false;
  }
  if (!check(vkAllocateMemory(context_.device(), &allocation, nullptr, &memory),
             "vkAllocateMemory(strokes)") ||
      !check(vkBindBufferMemory(context_.device(), buffer, memory, 0),
             "vkBindBufferMemory(strokes)") ||
      !check(vkMapMemory(context_.device(), memory, 0, info.size, 0, &mapping),
             "vkMapMemory(strokes)"))
    return false;
  // The caller has waited for this output's draw fence. Keep the previous
  // allocation intact if any replacement step fails.
  if (output.stroke_vertex_mapping != nullptr && output.stroke_vertex_memory != VK_NULL_HANDLE)
    vkUnmapMemory(context_.device(), output.stroke_vertex_memory);
  if (output.stroke_vertex_buffer != VK_NULL_HANDLE)
    vkDestroyBuffer(context_.device(), output.stroke_vertex_buffer, nullptr);
  if (output.stroke_vertex_memory != VK_NULL_HANDLE)
    vkFreeMemory(context_.device(), output.stroke_vertex_memory, nullptr);
  output.stroke_vertex_buffer = buffer;
  output.stroke_vertex_memory = memory;
  output.stroke_vertex_mapping = mapping;
  // The VkBuffer's declared size is the usable range, not the allocator's
  // possibly larger memory requirement.
  output.stroke_vertex_capacity = info.size;
  return true;
}

bool VulkanRenderer::create_text_resources(OutputFrame& output,
                                           std::string* error) {
  std::vector<std::uint32_t> vertex_code;
  std::vector<std::uint32_t> fragment_code;
  if (!read_shader("text.vert.spv", &vertex_code, error) ||
      !read_shader("text.frag.spv", &fragment_code, error))
    return false;
  VkShaderModuleCreateInfo vertex_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  vertex_info.codeSize = vertex_code.size() * sizeof(std::uint32_t);
  vertex_info.pCode = vertex_code.data();
  VkShaderModule vertex_module = VK_NULL_HANDLE;
  VkResult result = vkCreateShaderModule(context_.device(), &vertex_info, nullptr,
                                         &vertex_module);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkShaderModuleCreateInfo fragment_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  fragment_info.codeSize = fragment_code.size() * sizeof(std::uint32_t);
  fragment_info.pCode = fragment_code.data();
  VkShaderModule fragment_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &fragment_info, nullptr, &fragment_module);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  VkDescriptorSetLayoutCreateInfo descriptor_info{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  descriptor_info.bindingCount = 1;
  descriptor_info.pBindings = &binding;
  result = vkCreateDescriptorSetLayout(context_.device(), &descriptor_info, nullptr,
                                       &output.text_descriptor_set_layout);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateDescriptorSetLayout", result);
    return false;
  }
  constexpr std::uint32_t kMaximumLayerDepth = 16;
  VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                  1 + kMaximumLayerDepth};
  VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool_info.maxSets = 1 + kMaximumLayerDepth;
  pool_info.poolSizeCount = 1;
  pool_info.pPoolSizes = &pool_size;
  result = vkCreateDescriptorPool(context_.device(), &pool_info, nullptr,
                                  &output.text_descriptor_pool);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateDescriptorPool", result);
    return false;
  }
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  allocate.descriptorPool = output.text_descriptor_pool;
  allocate.descriptorSetCount = 1;
  allocate.pSetLayouts = &output.text_descriptor_set_layout;
  result = vkAllocateDescriptorSets(context_.device(), &allocate,
                                    &output.text_descriptor_set);
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateDescriptorSets", result);
    return false;
  }
  std::array<VkDescriptorSetLayout, kMaximumLayerDepth> layer_layouts{};
  layer_layouts.fill(output.text_descriptor_set_layout);
  try {
    output.layer_descriptors.resize(kMaximumLayerDepth);
  } catch (const std::bad_alloc&) {
    if (error) *error = "unable to allocate render layer descriptor handles";
    return false;
  }
  VkDescriptorSetAllocateInfo layer_allocate{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  layer_allocate.descriptorPool = output.text_descriptor_pool;
  layer_allocate.descriptorSetCount = kMaximumLayerDepth;
  layer_allocate.pSetLayouts = layer_layouts.data();
  result = vkAllocateDescriptorSets(context_.device(), &layer_allocate,
                                    output.layer_descriptors.data());
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateDescriptorSets(layer)", result);
    return false;
  }
  VkDescriptorImageInfo image_info{text_atlas_sampler_, text_atlas_view_,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = output.text_descriptor_set;
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &image_info;
  vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
  VkPushConstantRange push_constants{};
  push_constants.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  push_constants.size = sizeof(float) * 22;
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &output.text_descriptor_set_layout;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &push_constants;
  result = vkCreatePipelineLayout(context_.device(), &layout_info, nullptr,
                                  &output.text_pipeline_layout);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreatePipelineLayout", result);
    return false;
  }
  VkPipelineShaderStageCreateInfo stages[2] = {
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_VERTEX_BIT, vertex_module, "main", nullptr},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_FRAGMENT_BIT, fragment_module, "main", nullptr}};
  VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo input_assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport viewport{0, 0, static_cast<float>(output.extent.width),
                      static_cast<float>(output.extent.height), 0, 1};
  VkRect2D scissor{{0, 0}, output.extent};
  VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport_state.viewportCount = 1;
  viewport_state.pViewports = &viewport;
  viewport_state.scissorCount = 1;
  viewport_state.pScissors = &scissor;
  VkPipelineRasterizationStateCreateInfo rasterization{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rasterization.lineWidth = 1.0F;
  rasterization.polygonMode = VK_POLYGON_MODE_FILL;
  rasterization.cullMode = VK_CULL_MODE_NONE;
  rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend_attachment{};
  blend_attachment.blendEnable = VK_TRUE;
  blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
  blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
  blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = 1;
  blend.pAttachments = &blend_attachment;
  VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;
  VkGraphicsPipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  pipeline_info.stageCount = 2;
  pipeline_info.pStages = stages;
  pipeline_info.pVertexInputState = &vertex_input;
  pipeline_info.pInputAssemblyState = &input_assembly;
  pipeline_info.pViewportState = &viewport_state;
  pipeline_info.pRasterizationState = &rasterization;
  pipeline_info.pMultisampleState = &multisample;
  pipeline_info.pColorBlendState = &blend;
  pipeline_info.pDynamicState = &dynamic;
  pipeline_info.layout = output.text_pipeline_layout;
  pipeline_info.renderPass = output.render_pass;
  result = vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1, &pipeline_info,
                                      nullptr, &output.text_pipeline);
  vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
  vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateGraphicsPipelines", result);
    return false;
  }
  return true;
}

bool VulkanRenderer::create_image_resources(OutputFrame& output,
                                            std::string* error) {
  const VkExtent3D image_extent{output.image->width, output.image->height, 1};
  VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  image_info.imageType = VK_IMAGE_TYPE_2D;
  image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
  image_info.extent = image_extent;
  image_info.mipLevels = 1;
  image_info.arrayLayers = 1;
  image_info.samples = VK_SAMPLE_COUNT_1_BIT;
  image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
  image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkResult result = vkCreateImage(context_.device(), &image_info, nullptr, &output.texture);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateImage", result);
    return false;
  }
  VkMemoryRequirements image_requirements{};
  vkGetImageMemoryRequirements(context_.device(), output.texture, &image_requirements);
  const std::uint32_t memory_type = find_memory_type(
      context_.physical_device(), image_requirements.memoryTypeBits,
      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (memory_type == std::numeric_limits<std::uint32_t>::max()) {
    if (error != nullptr) *error = "no device-local Vulkan memory for image";
    return false;
  }
  VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocation.allocationSize = image_requirements.size;
  allocation.memoryTypeIndex = memory_type;
  result = vkAllocateMemory(context_.device(), &allocation, nullptr, &output.texture_memory);
  if (result != VK_SUCCESS) {
    fail(error, "vkAllocateMemory", result);
    return false;
  }
  result = vkBindImageMemory(context_.device(), output.texture, output.texture_memory, 0);
  if (result != VK_SUCCESS) {
    fail(error, "vkBindImageMemory", result);
    return false;
  }

  VkImageViewCreateInfo texture_view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  texture_view_info.image = output.texture;
  texture_view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  texture_view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
  texture_view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  texture_view_info.subresourceRange.levelCount = 1;
  texture_view_info.subresourceRange.layerCount = 1;
  result = vkCreateImageView(context_.device(), &texture_view_info, nullptr,
                             &output.texture_view);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateImageView", result);
    return false;
  }
  VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sampler_info.magFilter = VK_FILTER_LINEAR;
  sampler_info.minFilter = VK_FILTER_LINEAR;
  sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sampler_info.maxLod = 1.0F;
  result = vkCreateSampler(context_.device(), &sampler_info, nullptr, &output.texture_sampler);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateSampler", result);
    return false;
  }

  std::vector<std::uint32_t> vertex_code;
  std::vector<std::uint32_t> fragment_code;
  if (!read_shader("image.vert.spv", &vertex_code, error) ||
      !read_shader("image.frag.spv", &fragment_code, error))
    return false;
  VkShaderModuleCreateInfo vertex_module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  vertex_module_info.codeSize = vertex_code.size() * sizeof(std::uint32_t);
  vertex_module_info.pCode = vertex_code.data();
  VkShaderModule vertex_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &vertex_module_info, nullptr, &vertex_module);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkShaderModuleCreateInfo fragment_module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  fragment_module_info.codeSize = fragment_code.size() * sizeof(std::uint32_t);
  fragment_module_info.pCode = fragment_code.data();
  VkShaderModule fragment_module = VK_NULL_HANDLE;
  result = vkCreateShaderModule(context_.device(), &fragment_module_info, nullptr, &fragment_module);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateShaderModule", result);
    return false;
  }
  VkDescriptorSetLayoutBinding sampler_binding{};
  sampler_binding.binding = 0;
  sampler_binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  sampler_binding.descriptorCount = 1;
  sampler_binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  VkDescriptorSetLayoutCreateInfo descriptor_layout_info{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  descriptor_layout_info.bindingCount = 1;
  descriptor_layout_info.pBindings = &sampler_binding;
  result = vkCreateDescriptorSetLayout(context_.device(), &descriptor_layout_info, nullptr,
                                       &output.descriptor_set_layout);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateDescriptorSetLayout", result);
    return false;
  }
  VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
  VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool_info.maxSets = 1;
  pool_info.poolSizeCount = 1;
  pool_info.pPoolSizes = &pool_size;
  result = vkCreateDescriptorPool(context_.device(), &pool_info, nullptr, &output.descriptor_pool);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreateDescriptorPool", result);
    return false;
  }
  VkDescriptorSetAllocateInfo descriptor_allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  descriptor_allocate.descriptorPool = output.descriptor_pool;
  descriptor_allocate.descriptorSetCount = 1;
  descriptor_allocate.pSetLayouts = &output.descriptor_set_layout;
  result = vkAllocateDescriptorSets(context_.device(), &descriptor_allocate, &output.descriptor_set);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkAllocateDescriptorSets", result);
    return false;
  }
  VkDescriptorImageInfo descriptor_image{output.texture_sampler, output.texture_view,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet descriptor_write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  descriptor_write.dstSet = output.descriptor_set;
  descriptor_write.dstBinding = 0;
  descriptor_write.descriptorCount = 1;
  descriptor_write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  descriptor_write.pImageInfo = &descriptor_image;
  vkUpdateDescriptorSets(context_.device(), 1, &descriptor_write, 0, nullptr);
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &output.descriptor_set_layout;
  VkPushConstantRange push_constants{};
  push_constants.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  push_constants.size = sizeof(output.scene_parameters);
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &push_constants;
  result = vkCreatePipelineLayout(context_.device(), &layout_info, nullptr, &output.pipeline_layout);
  if (result != VK_SUCCESS) {
    vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
    vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    fail(error, "vkCreatePipelineLayout", result);
    return false;
  }
  VkPipelineShaderStageCreateInfo stages[2] = {
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_VERTEX_BIT, vertex_module, "main", nullptr},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
       VK_SHADER_STAGE_FRAGMENT_BIT, fragment_module, "main", nullptr}};
  VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo input_assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport viewport{0, 0, static_cast<float>(output.extent.width),
                      static_cast<float>(output.extent.height), 0, 1};
  VkRect2D scissor{{0, 0}, output.extent};
  VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport_state.viewportCount = 1;
  viewport_state.pViewports = &viewport;
  viewport_state.scissorCount = 1;
  viewport_state.pScissors = &scissor;
  VkPipelineRasterizationStateCreateInfo rasterization{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rasterization.lineWidth = 1.0F;
  rasterization.polygonMode = VK_POLYGON_MODE_FILL;
  rasterization.cullMode = VK_CULL_MODE_NONE;
  rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend_attachment{};
  blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = 1;
  blend.pAttachments = &blend_attachment;
  VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;
  VkGraphicsPipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  pipeline_info.stageCount = 2;
  pipeline_info.pStages = stages;
  pipeline_info.pVertexInputState = &vertex_input;
  pipeline_info.pInputAssemblyState = &input_assembly;
  pipeline_info.pViewportState = &viewport_state;
  pipeline_info.pRasterizationState = &rasterization;
  pipeline_info.pMultisampleState = &multisample;
  pipeline_info.pColorBlendState = &blend;
  pipeline_info.pDynamicState = &dynamic;
  pipeline_info.layout = output.pipeline_layout;
  pipeline_info.renderPass = output.render_pass;
  result = vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1, &pipeline_info,
                                      nullptr, &output.pipeline);
  vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
  vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
  if (result != VK_SUCCESS) {
    fail(error, "vkCreateGraphicsPipelines", result);
    return false;
  }
  return true;
}

bool VulkanRenderer::render_output(OutputFrame& output, std::string* error) {
  output.frame_presented = false;
  const auto fence_wait_started = std::chrono::steady_clock::now();
  VkResult result = output.submission_pending
      ? vkWaitForFences(context_.device(), 1, &output.in_flight,
                        VK_TRUE, kGpuWaitTimeoutNs)
      : VK_SUCCESS;
  record_profile(ProfileStage::fence_wait,
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - fence_wait_started).count());
  if (result == VK_TIMEOUT) return true;
  if (result != VK_SUCCESS) {
    fail(error, "vkWaitForFences", result);
    return false;
  }
  output.submission_pending = false;
  ProfileTimer render_preparation(ProfileStage::render_preparation);
  // Reserve space for every stroke before acquiring a swapchain image. Once
  // acquired, allocation failure would also require retiring that acquisition.
  const auto& active_commands = output.has_frame_submission
      ? output.submitted_commands : scene_commands_;
  std::size_t stroke_vertices = 0;
  std::size_t layer_depth = 0;
  std::size_t maximum_layer_depth = 0;
  for (const auto& prepared : active_commands) {
    if (!command_targets_output(prepared.command, output)) continue;
    if (prepared.command.type == PLAINROOT_RENDER_COMMAND_PUSH_LAYER) {
      maximum_layer_depth = std::max(maximum_layer_depth, ++layer_depth);
    } else if (prepared.command.type == PLAINROOT_RENDER_COMMAND_POP_LAYER &&
               layer_depth != 0) {
      --layer_depth;
    }
    std::size_t vertices = 0;
    if (prepared.command.type == PLAINROOT_RENDER_COMMAND_POLYLINE) {
      vertices = static_cast<std::size_t>(prepared.command.bar_count) * 2;
    } else if (prepared.command.type == PLAINROOT_RENDER_COMMAND_PATH_FILL ||
               prepared.command.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE) {
      const std::size_t triangle_count = prepared.path_triangles.size() / 3;
      if (triangle_count != 0) {
        if (triangle_count > (UINT32_MAX - 3U) / 5U) {
          if (error != nullptr) *error = "path vertex count exceeds the draw limit";
          return false;
        }
        vertices = 3U + (triangle_count - 1U) * 5U;
      }
    } else if (has_linear_transform(prepared.transform)) {
      if (prepared.command.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON) {
        if (prepared.command.bar_count < 3 ||
            prepared.command.bar_count - 2 > UINT32_MAX / 3U) {
          if (error != nullptr) *error = "transformed polygon vertex count exceeds the draw limit";
          return false;
        }
        vertices = static_cast<std::size_t>(prepared.command.bar_count - 2) * 3U;
      } else if (prepared.command.type == PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS) {
        if (prepared.command.bar_count > UINT32_MAX / 6U) {
          if (error != nullptr) *error = "transformed spectrum vertex count exceeds the draw limit";
          return false;
        }
        vertices = static_cast<std::size_t>(prepared.command.bar_count) * 6U;
      } else if (prepared.command.type == PLAINROOT_RENDER_COMMAND_RECTANGLE ||
                 prepared.command.type == PLAINROOT_RENDER_COMMAND_ELLIPSE ||
                 prepared.command.type == PLAINROOT_RENDER_COMMAND_ARC ||
                 prepared.command.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE ||
                 prepared.command.type == PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE ||
                 prepared.command.type == PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE) {
        vertices = 6;
      }
    } else {
      continue;
    }
    if (vertices > UINT32_MAX - stroke_vertices) {
      if (error != nullptr) *error = "stroke vertex count exceeds the draw limit";
      return false;
    }
    stroke_vertices += vertices;
  }
  if (stroke_vertices > SIZE_MAX / sizeof(StrokeVertex)) {
    if (error != nullptr) *error = "stroke vertex buffer size overflows";
    return false;
  }
  if (!ensure_stroke_vertex_buffer(output,
                                   stroke_vertices * sizeof(StrokeVertex), error))
    return false;
  if (!ensure_layer_surfaces(output, maximum_layer_depth, error)) return false;
  for (auto it = output.present_fences.begin(); it != output.present_fences.end();) {
    result = vkGetFenceStatus(context_.device(), *it);
    if (result == VK_NOT_READY) {
      ++it;
      continue;
    }
    if (result != VK_SUCCESS) {
      fail(error, "vkGetFenceStatus(present)", result);
      return false;
    }
    vkDestroyFence(context_.device(), *it, nullptr);
    it = output.present_fences.erase(it);
  }
  if (context_.has_present_fences())
    output.present_fences.reserve(output.present_fences.size() + 1);
  render_preparation.finish();
  std::uint32_t image_index = 0;
  ProfileTimer acquire_image(ProfileStage::acquire_image);
  result = vkAcquireNextImageKHR(context_.device(), output.swapchain,
                                 kGpuWaitTimeoutNs,
                                 output.image_available, VK_NULL_HANDLE,
                                 &image_index);
  acquire_image.finish();
  if (result == VK_TIMEOUT) return true;
  if (surface_needs_reconciliation(result)) {
    needs_recreate_ = true;
    return true;
  }
  if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
    fail(error, "vkAcquireNextImageKHR", result);
    needs_recreate_ = true;
    return false;
  }
  if (result == VK_SUBOPTIMAL_KHR) needs_recreate_ = true;
  const auto retire_acquired_image = [&] {
    needs_recreate_ = true;
    if (device_lost_) return;
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkSubmitInfo wait_acquire{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    wait_acquire.waitSemaphoreCount = 1;
    wait_acquire.pWaitSemaphores = &output.image_available;
    wait_acquire.pWaitDstStageMask = &wait_stage;
    VkResult retire_result = vkQueueSubmit(context_.queue(), 1, &wait_acquire, VK_NULL_HANDLE);
    if (retire_result == VK_SUCCESS) retire_result = vkQueueWaitIdle(context_.queue());
    if (retire_result == VK_ERROR_DEVICE_LOST)
      fail(error, "retiring acquired image", retire_result);
  };
  if (image_index >= output.image_damage.size() ||
      image_index >= output.initialized.size() ||
      image_index >= output.render_finished.size()) {
    if (error != nullptr) *error = "acquired swapchain image state is unavailable";
    retire_acquired_image();
    return false;
  }
  DamageRegion image_damage = output.image_damage[image_index];
  if (!image_damage.valid || !output.initialized[image_index])
    image_damage = {true, 0.0F, 0.0F, static_cast<float>(output.extent.width),
                    static_cast<float>(output.extent.height)};
  const auto damage_left = static_cast<std::int32_t>(std::floor(std::clamp(
      image_damage.left, 0.0F, static_cast<float>(output.extent.width))));
  const auto damage_top = static_cast<std::int32_t>(std::floor(std::clamp(
      image_damage.top, 0.0F, static_cast<float>(output.extent.height))));
  const auto damage_right = static_cast<std::int32_t>(std::ceil(std::clamp(
      image_damage.right, static_cast<float>(damage_left),
      static_cast<float>(output.extent.width))));
  const auto damage_bottom = static_cast<std::int32_t>(std::ceil(std::clamp(
      image_damage.bottom, static_cast<float>(damage_top),
      static_cast<float>(output.extent.height))));
  if (damage_right <= damage_left || damage_bottom <= damage_top) {
    if (error != nullptr) *error = "acquired swapchain image has empty damage";
    retire_acquired_image();
    return false;
  }
  const VkRect2D damage_scissor{
      {damage_left, damage_top},
      {static_cast<std::uint32_t>(damage_right - damage_left),
       static_cast<std::uint32_t>(damage_bottom - damage_top)}};
  result = vkResetCommandBuffer(output.command_buffer, 0);
  if (result != VK_SUCCESS) {
    fail(error, "vkResetCommandBuffer", result);
    retire_acquired_image();
    return false;
  }
  VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  result = vkBeginCommandBuffer(output.command_buffer, &begin_info);
  if (result != VK_SUCCESS) {
    fail(error, "vkBeginCommandBuffer", result);
    retire_acquired_image();
    return false;
  }
  ProfileTimer command_recording(ProfileStage::command_recording);
  bool texture_upload_recorded = false;
  if (output.image != nullptr || output.solid_pipeline != VK_NULL_HANDLE) {
    if (output.image != nullptr && !output.texture_uploaded) {
      VkImageMemoryBarrier texture_to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      texture_to_transfer.srcAccessMask = 0;
      texture_to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      texture_to_transfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      texture_to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      texture_to_transfer.image = output.texture;
      texture_to_transfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      texture_to_transfer.subresourceRange.levelCount = 1;
      texture_to_transfer.subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier(output.command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &texture_to_transfer);
      VkBufferImageCopy copy{};
      copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      copy.imageSubresource.layerCount = 1;
      copy.imageExtent = {output.image->width, output.image->height, 1};
      vkCmdCopyBufferToImage(output.command_buffer, output.staging_buffer,
                             output.texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             1, &copy);
      VkImageMemoryBarrier texture_to_shader = texture_to_transfer;
      texture_to_shader.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      texture_to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      texture_to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      texture_to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      vkCmdPipelineBarrier(output.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &texture_to_shader);
      texture_upload_recorded = true;
    }
    if (!output.initialized[image_index]) {
      VkImageMemoryBarrier to_clear{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      to_clear.srcAccessMask = 0;
      to_clear.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      to_clear.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      to_clear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      to_clear.image = output.images[image_index];
      to_clear.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      to_clear.subresourceRange.levelCount = 1;
      to_clear.subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier(output.command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &to_clear);
      const VkClearColorValue clear_color = {{0.0F, 0.0F, 0.0F, 0.0F}};
      const VkImageSubresourceRange range = {
          VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdClearColorImage(output.command_buffer, output.images[image_index],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear_color,
                           1, &range);
      to_clear.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      to_clear.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      to_clear.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      to_clear.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      vkCmdPipelineBarrier(output.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                           nullptr, 0, nullptr, 1, &to_clear);
    } else {
      VkImageMemoryBarrier to_color{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      to_color.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      to_color.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      to_color.oldLayout = output.final_layout;
      to_color.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      to_color.image = output.images[image_index];
      to_color.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      to_color.subresourceRange.levelCount = 1;
      to_color.subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier(output.command_buffer,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                           nullptr, 0, nullptr, 1, &to_color);
    }
    VkRenderPassBeginInfo render_pass_begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render_pass_begin.renderPass = output.render_pass;
    render_pass_begin.framebuffer = output.framebuffers[image_index];
    VkClearValue render_clear{};
    render_clear.color = {{0.0F, 0.0F, 0.0F, 0.0F}};
    render_pass_begin.clearValueCount = 1;
    render_pass_begin.pClearValues = &render_clear;
    render_pass_begin.renderArea = damage_scissor;
    vkCmdBeginRenderPass(output.command_buffer, &render_pass_begin,
                         VK_SUBPASS_CONTENTS_INLINE);
    VkViewport viewport{0, 0, static_cast<float>(output.extent.width),
                        static_cast<float>(output.extent.height), 0, 1};
    VkRect2D scissor = damage_scissor;
    vkCmdSetViewport(output.command_buffer, 0, 1, &viewport);
    vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
    const auto set_draw_scissor = [&](bool has_clip, float x, float y,
                                      float width, float height) {
      if (!has_clip) {
        vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
        return false;
      }
      const auto clip = quantized_clip(output, x, y, width, height);
      if (!clip.valid) {
        VkRect2D empty{scissor.offset, {0, 0}};
        vkCmdSetScissor(output.command_buffer, 0, 1, &empty);
        return true;
      }
      const auto clip_left = static_cast<std::int32_t>(clip.left);
      const auto clip_top = static_cast<std::int32_t>(clip.top);
      const auto clip_right = static_cast<std::int32_t>(clip.right);
      const auto clip_bottom = static_cast<std::int32_t>(clip.bottom);
      const auto left = std::max(scissor.offset.x, clip_left);
      const auto top = std::max(scissor.offset.y, clip_top);
      const auto right = std::min(
          scissor.offset.x + static_cast<std::int32_t>(scissor.extent.width),
          clip_right);
      const auto bottom = std::min(
          scissor.offset.y + static_cast<std::int32_t>(scissor.extent.height),
          clip_bottom);
      VkRect2D clipped{
          {left, top},
          {right > left ? static_cast<std::uint32_t>(right - left) : 0,
           bottom > top ? static_cast<std::uint32_t>(bottom - top) : 0}};
      vkCmdSetScissor(output.command_buffer, 0, 1, &clipped);
      return clipped.extent.width == 0 || clipped.extent.height == 0;
    };
    const auto draw_text_quads = [&](const std::vector<text::TextQuad>& quads,
                                     const FrameAffineTransform& transform) {
      if (output.text_pipeline == VK_NULL_HANDLE || quads.empty()) return;
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.text_pipeline);
      vkCmdBindDescriptorSets(output.command_buffer,
                              VK_PIPELINE_BIND_POINT_GRAPHICS,
                              output.text_pipeline_layout, 0, 1,
                              &output.text_descriptor_set, 0, nullptr);
      for (const auto& quad : quads) {
        if (quad.atlas_page >= text_atlas_gpu_pages_) continue;
        if (set_draw_scissor(quad.has_clip, quad.clip_x, quad.clip_y,
                             quad.clip_width, quad.clip_height))
          continue;
        const float atlas_page_count =
            static_cast<float>(text_atlas_gpu_pages_);
        const float uv_top =
            (static_cast<float>(quad.atlas_page) + quad.uv[1]) /
            atlas_page_count;
        const float uv_bottom =
            (static_cast<float>(quad.atlas_page) + quad.uv[3]) /
            atlas_page_count;
        float rectangle[22]{};
        const auto text_transform = transform_to_ndc(
            transform, output.extent.width, output.extent.height);
        const float glyph_constants[13] = {
            2.0F * quad.x / static_cast<float>(output.extent.width) - 1.0F,
            2.0F * quad.y / static_cast<float>(output.extent.height) - 1.0F,
            2.0F * quad.width / static_cast<float>(output.extent.width),
            2.0F * quad.height / static_cast<float>(output.extent.height),
            quad.uv[0], uv_top, quad.uv[2], uv_bottom,
            quad.color[0], quad.color[1], quad.color[2], quad.color[3], 0.0F};
        std::copy(std::begin(glyph_constants), std::end(glyph_constants),
                  rectangle);
        std::copy(text_transform.begin(), text_transform.end(), rectangle + 16);
        vkCmdPushConstants(
            output.command_buffer, output.text_pipeline_layout,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
            sizeof(rectangle), rectangle);
        vkCmdDraw(output.command_buffer, 6, 1, 0, 0);
      }
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
    };
    const auto draw_image = [&](const PreparedCommand& prepared) {
      const auto image = runtime_images_.find(prepared.image_id);
      if (image == runtime_images_.end() || output.text_pipeline == VK_NULL_HANDLE)
        return;
      const auto& command = prepared.command;
      if (set_draw_scissor(command.has_clip, command.clip_x, command.clip_y,
                           command.clip_width, command.clip_height)) return;
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.text_pipeline);
      vkCmdBindDescriptorSets(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
          output.text_pipeline_layout, 0, 1, &image->second->descriptor, 0, nullptr);
      float rectangle[22]{};
      const float image_constants[13] = {
          2.0F * command.x / static_cast<float>(output.extent.width) - 1.0F,
          2.0F * command.y / static_cast<float>(output.extent.height) - 1.0F,
          2.0F * command.width / static_cast<float>(output.extent.width),
          2.0F * command.height / static_cast<float>(output.extent.height),
          prepared.uv[0], prepared.uv[1], prepared.uv[2], prepared.uv[3],
          command.color[0], command.color[1], command.color[2], command.color[3],
          1.0F};
      std::copy(std::begin(image_constants), std::end(image_constants),
                rectangle);
      const auto image_transform = transform_to_ndc(
          prepared.transform, output.extent.width, output.extent.height);
      std::copy(image_transform.begin(), image_transform.end(), rectangle + 16);
      vkCmdPushConstants(output.command_buffer, output.text_pipeline_layout,
          VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
          0, sizeof(rectangle), rectangle);
      vkCmdDraw(output.command_buffer, 6, 1, 0, 0);
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
    };
    std::size_t recorded_stroke_vertices = 0;
    const auto draw_rectangle = [&](const PreparedCommand& prepared) {
      const auto& command = prepared.command;
      if (set_draw_scissor(command.has_clip, command.clip_x, command.clip_y,
                           command.clip_width, command.clip_height))
        return;
      const auto rectangle = detail::make_solid_shape_push_constants(
          command, prepared.owned_spectrum, prepared.uv,
          output.extent.width, output.extent.height);
      if (has_linear_transform(prepared.transform)) {
        if (output.stroke_vertex_mapping == nullptr ||
            output.solid_mesh_pipeline == VK_NULL_HANDLE ||
            recorded_stroke_vertices + 6 >
                output.stroke_vertex_capacity / sizeof(StrokeVertex))
          return;
        const std::array<std::array<float, 4>, 6> corners{{
            {command.x, command.y, 0.0F, 0.0F},
            {command.x + command.width, command.y, 1.0F, 0.0F},
            {command.x + command.width, command.y + command.height, 1.0F, 1.0F},
            {command.x, command.y, 0.0F, 0.0F},
            {command.x + command.width, command.y + command.height, 1.0F, 1.0F},
            {command.x, command.y + command.height, 0.0F, 1.0F}}};
        auto* destination =
            static_cast<StrokeVertex*>(output.stroke_vertex_mapping) +
            recorded_stroke_vertices;
        for (std::size_t index = 0; index < corners.size(); ++index) {
          const auto point = transform_point(prepared.transform,
                                             corners[index][0],
                                             corners[index][1]);
          destination[index].position[0] =
              2.0F * point[0] / static_cast<float>(output.extent.width) - 1.0F;
          destination[index].position[1] =
              2.0F * point[1] / static_cast<float>(output.extent.height) - 1.0F;
          destination[index].color[0] = corners[index][2];
          destination[index].color[1] = corners[index][3];
          destination[index].color[2] = 0.0F;
          destination[index].color[3] = 0.0F;
        }
        vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          output.solid_mesh_pipeline);
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(output.command_buffer, 0, 1,
                               &output.stroke_vertex_buffer, &offset);
        vkCmdPushConstants(output.command_buffer, output.solid_pipeline_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(rectangle), rectangle.data());
        vkCmdDraw(output.command_buffer, 6, 1,
                  static_cast<std::uint32_t>(recorded_stroke_vertices), 0);
        recorded_stroke_vertices += 6;
        vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
        return;
      }
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.solid_pipeline);
      vkCmdPushConstants(output.command_buffer, output.solid_pipeline_layout,
                         VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(rectangle), rectangle.data());
      vkCmdDraw(output.command_buffer, 6, 1, 0, 0);
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
    };
    struct PolylineDraw {
      std::uint32_t first_vertex{};
      std::uint32_t vertex_count{};
      bool has_clip{};
      float clip_x{};
      float clip_y{};
      float clip_width{};
      float clip_height{};
    };
    std::vector<StrokeVertex> polyline_vertices;
    std::vector<PolylineDraw> polyline_draws;
    polyline_vertices.reserve(1024);
    polyline_draws.reserve(8);
    const auto append_polyline = [&](const PreparedCommand& prepared) {
      const auto& command = prepared.command;
      const std::size_t point_count = command.bar_count;
      if (point_count < 2 ||
          prepared.owned_spectrum.size() != point_count * 6 ||
          output.stroke_vertex_mapping == nullptr ||
          output.stroke_pipeline == VK_NULL_HANDLE)
        return;
      const auto first_vertex = polyline_vertices.size();
      polyline_vertices.reserve(first_vertex + point_count * 2);
      const float half_width = command.corner_radius * 0.5F;
      const auto point_xy = [&](std::size_t index) {
        const auto offset = index * 6;
        return std::array<float, 2>{
            command.x + static_cast<float>(prepared.owned_spectrum[offset]),
            command.y + static_cast<float>(prepared.owned_spectrum[offset + 1])};
      };
      const auto segment_normal = [](const std::array<float, 2>& start,
                                     const std::array<float, 2>& end) {
        const float dx = end[0] - start[0];
        const float dy = end[1] - start[1];
        const float length = std::max(0.001F, std::hypot(dx, dy));
        return std::array<float, 2>{-dy / length, dx / length};
      };
      auto point = point_xy(0);
      auto next = point_xy(1);
      auto outgoing = segment_normal(point, next);
      auto incoming = outgoing;
      for (std::size_t index = 0; index < point_count; ++index) {
        std::array<float, 2> offset_normal{};
        if (index == 0 || index + 1 == point_count) {
          offset_normal = {incoming[0] * half_width, incoming[1] * half_width};
        } else {
          float mx = incoming[0] + outgoing[0];
          float my = incoming[1] + outgoing[1];
          // The two unit normals bound both components to [-2, 2].
          const float miter_length = std::max(0.001F, std::sqrt(mx * mx + my * my));
          mx /= miter_length;
          my /= miter_length;
          const float denominator = std::max(
              0.25F, std::abs(mx * outgoing[0] + my * outgoing[1]));
          const float miter = std::min(half_width / denominator,
                                       half_width * 4.0F);
          offset_normal = {mx * miter, my * miter};
        }
        const auto color_offset = index * 6 + 2;
        for (int side = 0; side < 2; ++side) {
          const float direction = side == 0 ? 1.0F : -1.0F;
          StrokeVertex vertex{};
          const float px = point[0] + offset_normal[0] * direction;
          const float py = point[1] + offset_normal[1] * direction;
          const auto transformed = transform_point(prepared.transform, px, py);
          vertex.position[0] = 2.0F * transformed[0] /
                               static_cast<float>(output.extent.width) - 1.0F;
          vertex.position[1] = 2.0F * transformed[1] /
                               static_cast<float>(output.extent.height) - 1.0F;
          for (std::size_t component = 0; component < 4; ++component)
            vertex.color[component] = static_cast<float>(
                prepared.owned_spectrum[color_offset + component]);
          polyline_vertices.push_back(vertex);
        }
        point = next;
        incoming = outgoing;
        if (index + 2 < point_count) {
          next = point_xy(index + 2);
          outgoing = segment_normal(point, next);
        }
      }
      const auto vertex_count = polyline_vertices.size() - first_vertex;
      polyline_draws.push_back({static_cast<std::uint32_t>(
                                   recorded_stroke_vertices + first_vertex),
          static_cast<std::uint32_t>(vertex_count), command.has_clip,
          command.clip_x, command.clip_y, command.clip_width,
          command.clip_height});
    };
    const auto flush_polylines = [&]() {
      if (polyline_vertices.empty()) return;
      // Draw calls read mapped memory when the GPU executes, not when the
      // calls are recorded. Each painter-order batch needs its own range.
      auto* destination = static_cast<StrokeVertex*>(output.stroke_vertex_mapping) +
                          recorded_stroke_vertices;
      std::memcpy(destination, polyline_vertices.data(),
                  polyline_vertices.size() * sizeof(StrokeVertex));
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.stroke_pipeline);
      const VkDeviceSize offset = 0;
      vkCmdBindVertexBuffers(output.command_buffer, 0, 1,
                             &output.stroke_vertex_buffer, &offset);
      for (const auto& draw : polyline_draws) {
        if (set_draw_scissor(draw.has_clip, draw.clip_x, draw.clip_y,
                             draw.clip_width, draw.clip_height))
          continue;
        vkCmdDraw(output.command_buffer, draw.vertex_count, 1,
                  draw.first_vertex, 0);
      }
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
      recorded_stroke_vertices += polyline_vertices.size();
      polyline_vertices.clear();
      polyline_draws.clear();
    };
    const auto draw_polygon = [&](const PreparedCommand& prepared) {
      const auto& command = prepared.command;
      std::vector<std::array<float, 2>> mesh;
      if (command.bar_count < 3 ||
          prepared.owned_spectrum.size() != command.bar_count * 2 ||
          !detail::triangulate_convex_polygon(
              prepared.owned_spectrum, 1.0F, output.extent.width,
              output.extent.height, &mesh))
        return;
      if (has_linear_transform(prepared.transform)) {
        const auto stroke_capacity =
            output.stroke_vertex_capacity / sizeof(StrokeVertex);
        if (output.stroke_vertex_mapping == nullptr ||
            output.solid_mesh_pipeline == VK_NULL_HANDLE ||
            recorded_stroke_vertices > stroke_capacity ||
            mesh.size() > stroke_capacity - recorded_stroke_vertices)
          return;
        auto* destination =
            static_cast<StrokeVertex*>(output.stroke_vertex_mapping) +
            recorded_stroke_vertices;
        for (std::size_t index = 0; index < mesh.size(); ++index) {
          const float x = (mesh[index][0] + 1.0F) *
                          static_cast<float>(output.extent.width) * 0.5F;
          const float y = (mesh[index][1] + 1.0F) *
                          static_cast<float>(output.extent.height) * 0.5F;
          const auto point = transform_point(prepared.transform, x, y);
          destination[index].position[0] =
              2.0F * point[0] / static_cast<float>(output.extent.width) - 1.0F;
          destination[index].position[1] =
              2.0F * point[1] / static_cast<float>(output.extent.height) - 1.0F;
          destination[index].color[0] = 0.0F;
          destination[index].color[1] = 0.0F;
          destination[index].color[2] = 0.0F;
          destination[index].color[3] = 0.0F;
        }
        vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          output.solid_mesh_pipeline);
        if (set_draw_scissor(command.has_clip, command.clip_x, command.clip_y,
                             command.clip_width, command.clip_height))
          return;
        const auto push = detail::make_solid_shape_push_constants(
            command, prepared.owned_spectrum, prepared.uv,
            output.extent.width, output.extent.height);
        vkCmdPushConstants(output.command_buffer, output.solid_pipeline_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(push), push.data());
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(output.command_buffer, 0, 1,
                               &output.stroke_vertex_buffer, &offset);
        vkCmdDraw(output.command_buffer,
                  static_cast<std::uint32_t>(mesh.size()), 1,
                  static_cast<std::uint32_t>(recorded_stroke_vertices), 0);
        recorded_stroke_vertices += mesh.size();
        vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
        return;
      }
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.solid_pipeline);
      if (set_draw_scissor(command.has_clip, command.clip_x, command.clip_y,
                           command.clip_width, command.clip_height))
        return;
      for (std::size_t index = 0; index < mesh.size(); index += 3) {
        float triangle[32]{};
        triangle[6] = 3.0F;
        std::copy(std::begin(command.color), std::end(command.color),
                  triangle + 16);
        for (std::uint32_t vertex = 0; vertex < 3; ++vertex) {
          triangle[8 + vertex * 2] = mesh[index + vertex][0];
          triangle[9 + vertex * 2] = mesh[index + vertex][1];
        }
        vkCmdPushConstants(output.command_buffer, output.solid_pipeline_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(triangle), triangle);
        vkCmdDraw(output.command_buffer, 3, 1, 0, 0);
      }
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
    };
    const auto draw_path = [&](const PreparedCommand& prepared) {
      const auto& command = prepared.command;
      const std::size_t triangle_count = prepared.path_triangles.size() / 3;
      if (triangle_count == 0 || output.stroke_vertex_mapping == nullptr ||
          output.stroke_pipeline == VK_NULL_HANDLE ||
          set_draw_scissor(command.has_clip, command.clip_x, command.clip_y,
                           command.clip_width, command.clip_height))
        return;
      const std::size_t stream_count = 3U + (triangle_count - 1U) * 5U;
      auto* destination = static_cast<StrokeVertex*>(output.stroke_vertex_mapping) +
                          recorded_stroke_vertices;
      std::size_t cursor = 0;
      const auto write_vertex = [&](const std::array<float, 2>& point) {
        auto& vertex = destination[cursor++];
        const auto transformed = transform_point(prepared.transform,
                                                 point[0], point[1]);
        vertex.position[0] = 2.0F * transformed[0] /
                             static_cast<float>(output.extent.width) - 1.0F;
        vertex.position[1] = 2.0F * transformed[1] /
                             static_cast<float>(output.extent.height) - 1.0F;
        std::copy(std::begin(command.color), std::end(command.color),
                  std::begin(vertex.color));
      };
      write_vertex(prepared.path_triangles[0]);
      write_vertex(prepared.path_triangles[1]);
      write_vertex(prepared.path_triangles[2]);
      for (std::size_t triangle = 1; triangle < triangle_count; ++triangle) {
        const auto offset = triangle * 3;
        const auto& a = prepared.path_triangles[offset];
        const auto& b = prepared.path_triangles[offset + 1];
        const auto& c = prepared.path_triangles[offset + 2];
        write_vertex(prepared.path_triangles[offset - 1]);
        write_vertex(a);
        write_vertex(a);
        write_vertex(b);
        write_vertex(c);
      }
      if (cursor != stream_count) return;
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.stroke_pipeline);
      const VkDeviceSize offset = 0;
      vkCmdBindVertexBuffers(output.command_buffer, 0, 1,
                             &output.stroke_vertex_buffer, &offset);
      vkCmdDraw(output.command_buffer, static_cast<std::uint32_t>(stream_count),
                1, static_cast<std::uint32_t>(recorded_stroke_vertices), 0);
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
      recorded_stroke_vertices += stream_count;
    };
    const auto draw_spectrum_bars = [&](const PreparedCommand& prepared) {
      std::vector<render::Command> bars;
      if (!detail::make_spectrum_bar_commands(prepared.command, output.content_scale,
                                               &bars))
        return;
      for (const auto& bar : bars) {
        PreparedCommand prepared_bar;
        prepared_bar.command = bar;
        prepared_bar.transform = prepared.transform;
        draw_rectangle(prepared_bar);
      }
    };
    std::vector<std::size_t> active_layers;
    active_layers.reserve(16);
    std::vector<PreparedCommand> active_layer_scopes;
    active_layer_scopes.reserve(16);
    const auto begin_pass = [&](VkRenderPass render_pass,
                                VkFramebuffer framebuffer,
                                bool clear) {
      VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
      pass.renderPass = render_pass;
      pass.framebuffer = framebuffer;
      VkClearValue transparent{};
      pass.clearValueCount = clear ? 1U : 0U;
      pass.pClearValues = clear ? &transparent : nullptr;
      pass.renderArea = damage_scissor;
      vkCmdBeginRenderPass(output.command_buffer, &pass,
                           VK_SUBPASS_CONTENTS_INLINE);
      vkCmdSetViewport(output.command_buffer, 0, 1, &viewport);
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
    };
    const auto transition_layer = [&](OutputFrame::LayerSurface& layer,
                                      VkImageLayout next_layout) {
      VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      barrier.oldLayout = layer.layout;
      barrier.newLayout = next_layout;
      barrier.image = layer.image;
      barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      barrier.subresourceRange.levelCount = 1;
      barrier.subresourceRange.layerCount = 1;
      VkPipelineStageFlags source_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
      VkPipelineStageFlags destination_stage =
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      if (layer.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        source_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      } else if (layer.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        source_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      }
      if (next_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      } else {
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        destination_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      }
      vkCmdPipelineBarrier(output.command_buffer, source_stage,
                           destination_stage, 0, 0, nullptr, 0, nullptr,
                           1, &barrier);
      layer.layout = next_layout;
    };
    const auto composite_layer = [&](std::size_t layer_index,
                                     const PreparedCommand& scope) {
      const auto& layer = output.layer_surfaces[layer_index];
      if (scope.empty_clip) return;
      if (output.text_pipeline == VK_NULL_HANDLE) return;
      if (set_draw_scissor(scope.command.has_clip, scope.command.clip_x,
                           scope.command.clip_y, scope.command.clip_width,
                           scope.command.clip_height)) return;
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.text_pipeline);
      vkCmdBindDescriptorSets(output.command_buffer,
          VK_PIPELINE_BIND_POINT_GRAPHICS, output.text_pipeline_layout, 0, 1,
          &layer.descriptor, 0, nullptr);
      const float rectangle[22] = {
          -1.0F, -1.0F, 2.0F, 2.0F,
          0.0F, 0.0F, 1.0F, 1.0F,
          1.0F, 1.0F, 1.0F, scope.command.color[3], 2.0F,
          0.0F, 0.0F, 0.0F,
          1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
      vkCmdPushConstants(output.command_buffer, output.text_pipeline_layout,
          VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
          sizeof(rectangle), rectangle);
      vkCmdDraw(output.command_buffer, 6, 1, 0, 0);
      vkCmdSetScissor(output.command_buffer, 0, 1, &scissor);
    };
    const auto draw_target_commands = [&](bool draw_rectangles) {
      const auto& active_commands = output.has_frame_submission
                                        ? output.submitted_commands
                                        : scene_commands_;
      for (const auto& prepared : active_commands) {
        const auto& command = prepared.command;
        if (!command_targets_output(command, output) ||
            command.type == PLAINROOT_RENDER_COMMAND_CLEAR_COLOR)
          continue;
        if (command.type == PLAINROOT_RENDER_COMMAND_PUSH_LAYER) {
          flush_polylines();
          vkCmdEndRenderPass(output.command_buffer);
          const auto layer_index = active_layers.size();
          if (layer_index >= output.layer_surfaces.size()) break;
          auto& layer = output.layer_surfaces[layer_index];
          transition_layer(layer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
          begin_pass(output.layer_render_pass, layer.framebuffer, true);
          active_layers.push_back(layer_index);
          active_layer_scopes.push_back(prepared);
          continue;
        }
        if (command.type == PLAINROOT_RENDER_COMMAND_POP_LAYER) {
          flush_polylines();
          if (active_layers.empty()) continue;
          const auto layer_index = active_layers.back();
          const auto scope = active_layer_scopes.back();
          vkCmdEndRenderPass(output.command_buffer);
          auto& layer = output.layer_surfaces[layer_index];
          transition_layer(layer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
          active_layers.pop_back();
          active_layer_scopes.pop_back();
          if (active_layers.empty())
            begin_pass(output.load_render_pass,
                       output.framebuffers[image_index], false);
          else
            begin_pass(output.layer_load_render_pass,
                       output.layer_surfaces[active_layers.back()].framebuffer,
                       false);
          composite_layer(layer_index, scope);
          continue;
        }
        if (prepared.empty_clip) continue;
        if (command.type != PLAINROOT_RENDER_COMMAND_POLYLINE)
          flush_polylines();
        if (command.type == PLAINROOT_RENDER_COMMAND_IMAGE) {
          draw_image(prepared);
        } else if (command.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON) {
          if (draw_rectangles) draw_polygon(prepared);
        } else if (command.type == PLAINROOT_RENDER_COMMAND_PATH_FILL ||
                   command.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE) {
          if (draw_rectangles) draw_path(prepared);
        } else if (command.type == PLAINROOT_RENDER_COMMAND_POLYLINE) {
          if (draw_rectangles) append_polyline(prepared);
        } else if (command.type == PLAINROOT_RENDER_COMMAND_RECTANGLE ||
                   command.type == PLAINROOT_RENDER_COMMAND_ELLIPSE ||
                   command.type == PLAINROOT_RENDER_COMMAND_ARC ||
                   command.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE ||
                   command.type == PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE ||
                   command.type == PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE) {
          if (draw_rectangles) draw_rectangle(prepared);
        } else if (command.type == PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS) {
          if (draw_rectangles) draw_spectrum_bars(prepared);
        } else if (command.type == PLAINROOT_RENDER_COMMAND_TEXT) {
          draw_text_quads(prepared.text_quads, prepared.transform);
        }
      }
      flush_polylines();
    };
    if (output.image != nullptr) {
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.pipeline);
      vkCmdBindDescriptorSets(output.command_buffer,
                              VK_PIPELINE_BIND_POINT_GRAPHICS,
                              output.pipeline_layout, 0, 1,
                              &output.descriptor_set, 0, nullptr);
      const double boost = audio_brightness_boost(
          output.audio_reactive, audio_level_, output.audio_gain);
      output.scene_parameters[2] = static_cast<float>(1.0 + boost);
      vkCmdPushConstants(output.command_buffer, output.pipeline_layout,
                         VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                         sizeof(output.scene_parameters),
                         output.scene_parameters.data());
      vkCmdDraw(output.command_buffer, 3, 1, 0, 0);
      draw_target_commands(true);
    } else {
      vkCmdBindPipeline(output.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        output.solid_pipeline);
      if (!output.transparent_target) {
        const auto surface_color = tagged_target_clear_colors_.find(output.user_tag);
        const auto output_color = target_clear_colors_.find(output.global_name);
        const std::array<float, 4>* base_color = &output.clear_color;
        if (scene_clear_color_valid_) base_color = &scene_clear_color_;
        if (output_color != target_clear_colors_.end())
          base_color = &output_color->second;
        if (surface_color != tagged_target_clear_colors_.end())
          base_color = &surface_color->second;
        if (output.has_frame_submission && output.submitted_clear_valid)
          base_color = &output.submitted_clear_color;
        float base_rect[32]{};
        base_rect[0] = -1.0F;
        base_rect[1] = -1.0F;
        base_rect[2] = 2.0F;
        base_rect[3] = 2.0F;
        base_rect[12] = 0.0F;
        base_rect[13] = 1.0F;
        base_rect[14] = 1.0F;
        base_rect[15] = 1.0F;
        const double boost = audio_brightness_boost(
            output.audio_reactive, audio_level_, output.audio_gain);
        const auto color = apply_background_brightness(
            *base_color, static_cast<float>(1.0 + boost));
        std::copy(color.begin(), color.end(), base_rect + 16);
        for (std::size_t stop = 1; stop < 4; ++stop)
          std::copy(base_rect + 16, base_rect + 20,
                    base_rect + 16 + stop * 4);
        vkCmdPushConstants(output.command_buffer, output.solid_pipeline_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(base_rect), base_rect);
        vkCmdDraw(output.command_buffer, 6, 1, 0, 0);
      }
      draw_target_commands(true);
    }
    vkCmdEndRenderPass(output.command_buffer);
    result = vkEndCommandBuffer(output.command_buffer);
    command_recording.finish();
    if (result != VK_SUCCESS) {
      fail(error, "vkEndCommandBuffer", result);
      retire_acquired_image();
      return false;
    }
    result = vkResetFences(context_.device(), 1, &output.in_flight);
    if (result != VK_SUCCESS) {
      fail(error, "vkResetFences", result);
      retire_acquired_image();
      return false;
    }
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &output.image_available;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &output.command_buffer;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &output.render_finished[image_index];
    auto queue_started = std::chrono::steady_clock::now();
    result = vkQueueSubmit(context_.queue(), 1, &submit, output.in_flight);
    record_profile(ProfileStage::queue_submit,
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - queue_started).count());
    if (result != VK_SUCCESS) {
      fail(error, "vkQueueSubmit", result);
      retire_acquired_image();
      return false;
    }
    output.submission_pending = true;
    output.initialized[image_index] = true;
    output.image_damage[image_index] = {};
    if (texture_upload_recorded) output.texture_uploaded = true;
    queue_started = std::chrono::steady_clock::now();
    result = present_output(output, output.render_finished[image_index],
                            image_index, error);
    record_profile(ProfileStage::present,
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - queue_started).count());
    const bool stale_surface = surface_needs_reconciliation(result);
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR && !stale_surface) {
      fail(error, "vkQueuePresentKHR", result);
      needs_recreate_ = true;
      return false;
    }
    if (result == VK_SUBOPTIMAL_KHR || stale_surface)
      needs_recreate_ = true;
    output.frame_presented = !stale_surface;
    return true;
  }
  VkImageMemoryBarrier to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  to_transfer.srcAccessMask = 0;
  to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  to_transfer.oldLayout = output.initialized[image_index]
                              ? output.final_layout
                              : VK_IMAGE_LAYOUT_UNDEFINED;
  to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  to_transfer.image = output.images[image_index];
  to_transfer.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  to_transfer.subresourceRange.levelCount = 1;
  to_transfer.subresourceRange.layerCount = 1;
  vkCmdPipelineBarrier(output.command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &to_transfer);
  if (output.staging_buffer != VK_NULL_HANDLE) {
    VkBufferImageCopy copy{};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent = {output.extent.width, output.extent.height, 1};
    vkCmdCopyBufferToImage(output.command_buffer, output.staging_buffer,
                           output.images[image_index],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  } else {
    const double boost = audio_brightness_boost(
        output.audio_reactive, audio_level_, output.audio_gain);
    const float brightness = static_cast<float>(1.0 + boost);
    const auto surface_color = tagged_target_clear_colors_.find(output.user_tag);
    const auto output_color = target_clear_colors_.find(output.global_name);
    const auto& base_color = surface_color != tagged_target_clear_colors_.end()
                                 ? surface_color->second
                                 : output_color != target_clear_colors_.end()
                                       ? output_color->second
                                       : scene_clear_color_valid_ ? scene_clear_color_
                                                              : output.clear_color;
    const auto adjusted = apply_background_brightness(base_color, brightness);
    const VkClearColorValue color = {{
        adjusted[0], adjusted[1], adjusted[2], adjusted[3]}};
    const VkImageSubresourceRange range = {
        VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(output.command_buffer, output.images[image_index],
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
  }
  VkImageMemoryBarrier to_present = to_transfer;
  to_present.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  to_present.dstAccessMask = 0;
  to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  to_present.newLayout = output.final_layout;
  vkCmdPipelineBarrier(output.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &to_present);
  result = vkEndCommandBuffer(output.command_buffer);
  command_recording.finish();
  if (result != VK_SUCCESS) {
    fail(error, "vkEndCommandBuffer", result);
    retire_acquired_image();
    return false;
  }
  result = vkResetFences(context_.device(), 1, &output.in_flight);
  if (result != VK_SUCCESS) {
    fail(error, "vkResetFences", result);
    retire_acquired_image();
    return false;
  }
  VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.waitSemaphoreCount = 1;
  submit.pWaitSemaphores = &output.image_available;
  submit.pWaitDstStageMask = &wait_stage;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &output.command_buffer;
  submit.signalSemaphoreCount = 1;
  submit.pSignalSemaphores = &output.render_finished[image_index];
  auto queue_started = std::chrono::steady_clock::now();
  result = vkQueueSubmit(context_.queue(), 1, &submit, output.in_flight);
  record_profile(ProfileStage::queue_submit,
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - queue_started).count());
  if (result != VK_SUCCESS) {
    fail(error, "vkQueueSubmit", result);
    retire_acquired_image();
    return false;
  }
  output.submission_pending = true;
  output.initialized[image_index] = true;
  output.image_damage[image_index] = {};
  queue_started = std::chrono::steady_clock::now();
  result = present_output(output, output.render_finished[image_index],
                          image_index, error);
  record_profile(ProfileStage::present,
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - queue_started).count());
  const bool stale_surface = surface_needs_reconciliation(result);
  if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR && !stale_surface) {
    fail(error, "vkQueuePresentKHR", result);
    needs_recreate_ = true;
    return false;
  }
  if (result == VK_SUBOPTIMAL_KHR || stale_surface)
    needs_recreate_ = true;
  output.frame_presented = !stale_surface;
  return true;
}

VkResult VulkanRenderer::present_output(OutputFrame& output,
                                        VkSemaphore wait_semaphore,
                                        std::uint32_t image_index,
                                        std::string* error) {
  VkFence present_fence = VK_NULL_HANDLE;
  if (context_.has_present_fences()) {
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const VkResult create_result = vkCreateFence(
        context_.device(), &fence_info, nullptr, &present_fence);
    if (create_result != VK_SUCCESS) {
      fail(error, "vkCreateFence(present)", create_result);
      if (!device_lost_) {
        const auto idle_result = vkQueueWaitIdle(context_.queue());
        if (idle_result == VK_ERROR_DEVICE_LOST) {
          fail(error, "vkQueueWaitIdle(after present fence failure)", idle_result);
          return idle_result;
        }
      }
      return create_result;
    }
  }
  VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  present.waitSemaphoreCount = 1;
  present.pWaitSemaphores = &wait_semaphore;
  present.swapchainCount = 1;
  present.pSwapchains = &output.swapchain;
  present.pImageIndices = &image_index;
  VkSwapchainPresentFenceInfoKHR fence_info{
      VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR};
  if (present_fence != VK_NULL_HANDLE) {
    fence_info.swapchainCount = 1;
    fence_info.pFences = &present_fence;
    present.pNext = &fence_info;
  }
  ProfileTimer present_call(ProfileStage::present_call);
  const VkResult result = vkQueuePresentKHR(context_.queue(), &present);
  present_call.finish();
  if (result == VK_ERROR_DEVICE_LOST) {
    fail(error, "vkQueuePresentKHR", result);
    if (present_fence != VK_NULL_HANDLE)
      output.present_fences.push_back(present_fence);
    return result;
  }
  if (present_fence != VK_NULL_HANDLE) {
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
      output.present_fences.push_back(present_fence);
    } else {
      // For an unsuccessful present, wait for the queue to consume the call
      // before releasing its optional fence. This is an exceptional recovery
      // path; normal resize and replacement paths stay nonblocking.
      const VkResult idle_result = vkQueueWaitIdle(context_.queue());
      if (idle_result != VK_SUCCESS) {
        fail(error, "vkQueueWaitIdle(after failed present)", idle_result);
        output.present_fences.push_back(present_fence);
        return idle_result;
      }
      vkDestroyFence(context_.device(), present_fence, nullptr);
    }
  }
  return result;
}

bool VulkanRenderer::render_frame(std::string* error) {
  if (reject_device_lost(error)) return false;
  if (needs_recreate_) {
    if (error != nullptr) *error = "renderer outputs require reconciliation";
    return false;
  }
  plainroot_gfx_vulkan_frame_result_v1 result{};
  result.struct_size = sizeof(result);
  return render_frame(&result, error);
}

bool VulkanRenderer::render_frame(
    plainroot_gfx_vulkan_frame_result_v1* frame_result,
    std::string* error) {
  if (reject_device_lost(error)) return false;
  if (frame_result == nullptr || frame_result->struct_size < sizeof(*frame_result)) {
    if (error != nullptr) *error = "invalid frame result storage";
    return false;
  }
  frame_result->flags = 0;
  if (!ready_ || context_.device() == VK_NULL_HANDLE) {
    if (error != nullptr) *error = "cannot render with an uninitialized renderer";
    return false;
  }
  std::uint64_t command_count = 0;
  std::uint64_t layer_count = 0;
  std::uint64_t layer_bytes = 0;
  for (const auto& output : outputs_) {
    command_count += static_cast<std::uint64_t>(
        output->submitted_commands.size());
    layer_count += static_cast<std::uint64_t>(output->layer_surfaces.size());
    layer_bytes += static_cast<std::uint64_t>(output->layer_memory_bytes);
  }
  record_profile_resources(command_count, layer_count, layer_bytes);
  if (needs_recreate_) {
    frame_result->flags = PLAINROOT_GFX_VULKAN_FRAME_RESULT_RECREATE_REQUIRED |
                          PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED;
    return true;
  }
  {
    ProfileTimer upload_collection(
        ProfileStage::completed_upload_collection);
    if (!collect_completed_uploads(error)) return false;
  }
  if (outputs_.empty()) {
    frame_result->flags =
        PLAINROOT_GFX_VULKAN_FRAME_RESULT_TEMPORARILY_UNAVAILABLE |
        PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED;
    return true;
  }
  bool atlas_deferred = false;
  {
    ProfileTimer atlas_upload(ProfileStage::text_atlas_upload);
    if (!upload_text_atlas(error, &atlas_deferred)) return false;
  }
  if (atlas_deferred) {
    frame_result->flags =
        PLAINROOT_GFX_VULKAN_FRAME_RESULT_TEMPORARILY_UNAVAILABLE |
        PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED;
    return true;
  }
  for (auto& output : outputs_) {
    if (!output->dirty) continue;
    if (!render_output(*output, error)) return false;
    if (output->frame_presented) {
      output->dirty = false;
      frame_result->flags |= PLAINROOT_GFX_VULKAN_FRAME_RESULT_PRESENTED;
    }
    if (needs_recreate_) {
      frame_result->flags |=
          PLAINROOT_GFX_VULKAN_FRAME_RESULT_RECREATE_REQUIRED |
          PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED;
      break;
    }
    if (!output->frame_presented) {
      frame_result->flags |=
          PLAINROOT_GFX_VULKAN_FRAME_RESULT_TEMPORARILY_UNAVAILABLE |
          PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED;
      break;
    }
  }
  return true;
}

void VulkanRenderer::destroy_output_frame(OutputFrame& output) {
  if (context_.device() == VK_NULL_HANDLE) {
    if (context_.instance() != VK_NULL_HANDLE && output.surface != VK_NULL_HANDLE)
      vkDestroySurfaceKHR(context_.instance(), output.surface, nullptr);
    output = {};
    return;
  }
  for (const auto framebuffer : output.framebuffers)
    if (framebuffer != VK_NULL_HANDLE)
      vkDestroyFramebuffer(context_.device(), framebuffer, nullptr);
  for (const auto& layer : output.layer_surfaces)
    if (layer.framebuffer != VK_NULL_HANDLE)
      vkDestroyFramebuffer(context_.device(), layer.framebuffer, nullptr);
  // Descriptor sets must stop referring to layer views before those views are
  // destroyed. Output teardown only runs after the owning frame is idle.
  if (output.text_descriptor_pool != VK_NULL_HANDLE) {
    vkDestroyDescriptorPool(context_.device(), output.text_descriptor_pool, nullptr);
    output.text_descriptor_pool = VK_NULL_HANDLE;
  }
  for (const auto& layer : output.layer_surfaces) {
    if (layer.view != VK_NULL_HANDLE)
      vkDestroyImageView(context_.device(), layer.view, nullptr);
    if (layer.image != VK_NULL_HANDLE)
      vkDestroyImage(context_.device(), layer.image, nullptr);
    if (layer.memory != VK_NULL_HANDLE)
      vkFreeMemory(context_.device(), layer.memory, nullptr);
  }
  for (const auto view : output.swapchain_views)
    if (view != VK_NULL_HANDLE) vkDestroyImageView(context_.device(), view, nullptr);
  if (output.stroke_vertex_mapping != nullptr &&
      output.stroke_vertex_memory != VK_NULL_HANDLE)
    vkUnmapMemory(context_.device(), output.stroke_vertex_memory);
  if (output.stroke_vertex_buffer != VK_NULL_HANDLE)
    vkDestroyBuffer(context_.device(), output.stroke_vertex_buffer, nullptr);
  if (output.stroke_vertex_memory != VK_NULL_HANDLE)
    vkFreeMemory(context_.device(), output.stroke_vertex_memory, nullptr);
  if (output.stroke_pipeline != VK_NULL_HANDLE)
    vkDestroyPipeline(context_.device(), output.stroke_pipeline, nullptr);
  if (output.stroke_pipeline_layout != VK_NULL_HANDLE)
    vkDestroyPipelineLayout(context_.device(), output.stroke_pipeline_layout,
                            nullptr);
  if (output.pipeline != VK_NULL_HANDLE)
    vkDestroyPipeline(context_.device(), output.pipeline, nullptr);
  if (output.solid_pipeline != VK_NULL_HANDLE)
    vkDestroyPipeline(context_.device(), output.solid_pipeline, nullptr);
  if (output.solid_mesh_pipeline != VK_NULL_HANDLE)
    vkDestroyPipeline(context_.device(), output.solid_mesh_pipeline, nullptr);
  if (output.text_pipeline != VK_NULL_HANDLE)
    vkDestroyPipeline(context_.device(), output.text_pipeline, nullptr);
  if (output.pipeline_layout != VK_NULL_HANDLE)
    vkDestroyPipelineLayout(context_.device(), output.pipeline_layout, nullptr);
  if (output.solid_pipeline_layout != VK_NULL_HANDLE)
    vkDestroyPipelineLayout(context_.device(), output.solid_pipeline_layout, nullptr);
  if (output.text_pipeline_layout != VK_NULL_HANDLE)
    vkDestroyPipelineLayout(context_.device(), output.text_pipeline_layout, nullptr);
  if (output.text_descriptor_set_layout != VK_NULL_HANDLE)
    vkDestroyDescriptorSetLayout(context_.device(), output.text_descriptor_set_layout, nullptr);
  if (output.descriptor_pool != VK_NULL_HANDLE)
    vkDestroyDescriptorPool(context_.device(), output.descriptor_pool, nullptr);
  if (output.descriptor_set_layout != VK_NULL_HANDLE)
    vkDestroyDescriptorSetLayout(context_.device(), output.descriptor_set_layout, nullptr);
  if (output.render_pass != VK_NULL_HANDLE)
    vkDestroyRenderPass(context_.device(), output.render_pass, nullptr);
  if (output.load_render_pass != VK_NULL_HANDLE)
    vkDestroyRenderPass(context_.device(), output.load_render_pass, nullptr);
  if (output.layer_render_pass != VK_NULL_HANDLE)
    vkDestroyRenderPass(context_.device(), output.layer_render_pass, nullptr);
  if (output.layer_load_render_pass != VK_NULL_HANDLE)
    vkDestroyRenderPass(context_.device(), output.layer_load_render_pass, nullptr);
  if (output.texture_sampler != VK_NULL_HANDLE)
    vkDestroySampler(context_.device(), output.texture_sampler, nullptr);
  if (output.texture_view != VK_NULL_HANDLE)
    vkDestroyImageView(context_.device(), output.texture_view, nullptr);
  if (output.texture != VK_NULL_HANDLE)
    vkDestroyImage(context_.device(), output.texture, nullptr);
  if (output.texture_memory != VK_NULL_HANDLE)
    vkFreeMemory(context_.device(), output.texture_memory, nullptr);
  if (output.in_flight != VK_NULL_HANDLE)
    vkDestroyFence(context_.device(), output.in_flight, nullptr);
  for (const auto fence : output.present_fences)
    if (fence != VK_NULL_HANDLE)
      vkDestroyFence(context_.device(), fence, nullptr);
  for (const auto semaphore : output.render_finished)
    if (semaphore != VK_NULL_HANDLE)
      vkDestroySemaphore(context_.device(), semaphore, nullptr);
  if (output.image_available != VK_NULL_HANDLE)
    vkDestroySemaphore(context_.device(), output.image_available, nullptr);
  if (output.command_buffer != VK_NULL_HANDLE)
    vkFreeCommandBuffers(context_.device(), context_.command_pool(), 1, &output.command_buffer);
  if (output.swapchain != VK_NULL_HANDLE)
    vkDestroySwapchainKHR(context_.device(), output.swapchain, nullptr);
  if (output.staging_buffer != VK_NULL_HANDLE)
    vkDestroyBuffer(context_.device(), output.staging_buffer, nullptr);
  if (output.staging_memory != VK_NULL_HANDLE)
    vkFreeMemory(context_.device(), output.staging_memory, nullptr);
  if (output.surface != VK_NULL_HANDLE)
    vkDestroySurfaceKHR(context_.instance(), output.surface, nullptr);
  output = {};
}

}  // namespace plainroot::graphics
