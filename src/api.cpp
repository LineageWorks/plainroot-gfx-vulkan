#include <plainroot/gfx/vulkan.h>

#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {

void write_error(char *buffer, size_t size, const std::string& error) {
  if (buffer == nullptr || size == 0) return;
  const size_t count = std::min(size - 1, error.size());
  std::memcpy(buffer, error.data(), count);
  buffer[count] = '\0';
}

bool valid_settings(const plainroot_gfx_vulkan_settings_v1& settings) {
  return settings.struct_size >= sizeof(settings) &&
         std::all_of(std::begin(settings.clear_color),
                     std::end(settings.clear_color), [](float value) {
                       return std::isfinite(value) && value >= 0.0F &&
                              value <= 1.0F;
                     }) &&
         std::isfinite(settings.audio_gain) && settings.audio_gain >= 0.0F;
}

bool valid_options(const plainroot_gfx_vulkan_options_v1 *options,
                   const plainroot_gfx_vulkan_surface_provider_v1 *provider,
                   std::string *error) {
  if (options == nullptr || provider == nullptr ||
      options->struct_size < sizeof(*options) ||
      provider->struct_size < sizeof(*provider) ||
      provider->target_count == nullptr || provider->get_target == nullptr ||
      provider->create_surface == nullptr) {
    *error = "renderer options and complete surface callbacks are required";
    return false;
  }
  if (!valid_settings(options->default_settings)) {
    *error = "default rendering settings are invalid";
    return false;
  }
  if ((options->settings_count != 0 && options->settings == nullptr) ||
      (options->image_count != 0 && options->images == nullptr) ||
      (options->font_count != 0 && options->font_paths == nullptr) ||
      options->instance_extension_count == 0 ||
      options->instance_extensions == nullptr) {
    *error = "renderer option arrays are incomplete";
    return false;
  }
  for (size_t index = 0; index < options->settings_count; ++index) {
    const auto& settings = options->settings[index];
    if (!valid_settings(settings) || settings.target_name == nullptr) {
      *error = "per-target rendering settings are invalid";
      return false;
    }
  }
  for (size_t index = 0; index < options->image_count; ++index) {
    const auto& image = options->images[index];
    if (image.struct_size < sizeof(image) || image.width == 0 ||
        image.height == 0 || image.rgba == nullptr ||
        image.width > SIZE_MAX / 4 / image.height ||
        image.byte_count != static_cast<size_t>(image.width) * image.height * 4) {
      *error = "image data must contain width * height RGBA pixels";
      return false;
    }
  }
  for (size_t index = 0; index < options->font_count; ++index) {
    if (options->font_paths[index] == nullptr) {
      *error = "font path is null";
      return false;
    }
  }
  for (size_t index = 0; index < options->instance_extension_count; ++index) {
    if (options->instance_extensions[index] == nullptr) {
      *error = "Vulkan instance extension name is null";
      return false;
    }
  }
  return true;
}

}  // namespace

struct plainroot_gfx_vulkan_renderer {
  std::unique_ptr<plainroot::graphics::VulkanRenderer> implementation;
};

namespace {

plainroot_gfx_vulkan_renderer *create_renderer(
    const plainroot_gfx_vulkan_options_v1 *options,
    const plainroot_gfx_vulkan_surface_provider_v1 *surface_provider,
    bool prefer_low_latency_presentation, char *error_buffer,
    size_t error_buffer_size) {
  std::string error;
  try {
    if (!valid_options(options, surface_provider, &error)) {
      write_error(error_buffer, error_buffer_size, error);
      return nullptr;
    }
    std::vector<std::string> extensions;
    extensions.reserve(options->instance_extension_count);
    for (size_t index = 0; index < options->instance_extension_count; ++index)
      extensions.emplace_back(options->instance_extensions[index]);
    auto result = std::make_unique<plainroot_gfx_vulkan_renderer>();
    result->implementation = std::make_unique<plainroot::graphics::VulkanRenderer>(
        *options, *surface_provider, std::move(extensions),
        prefer_low_latency_presentation);
    return result.release();
  } catch (const std::exception& exception) {
    write_error(error_buffer, error_buffer_size, exception.what());
    return nullptr;
  } catch (...) {
    write_error(error_buffer, error_buffer_size,
                "unable to allocate Vulkan renderer");
    return nullptr;
  }
}

}  // namespace

extern "C" {

uint32_t plainroot_gfx_vulkan_abi_version(void) {
  return PLAINROOT_GFX_VULKAN_ABI_VERSION;
}

plainroot_gfx_vulkan_renderer *plainroot_gfx_vulkan_renderer_create(
    const plainroot_gfx_vulkan_options_v1 *options,
    const plainroot_gfx_vulkan_surface_provider_v1 *surface_provider,
    char *error_buffer, size_t error_buffer_size) {
  return create_renderer(options, surface_provider, false, error_buffer,
                         error_buffer_size);
}

plainroot_gfx_vulkan_renderer *plainroot_gfx_vulkan_renderer_create_v2(
    const plainroot_gfx_vulkan_options_v2 *options,
    const plainroot_gfx_vulkan_surface_provider_v1 *surface_provider,
    char *error_buffer, size_t error_buffer_size) {
  if (options == nullptr || options->struct_size < sizeof(*options)) {
    write_error(error_buffer, error_buffer_size,
                "version 2 renderer options are required");
    return nullptr;
  }
  if (options->presentation_policy !=
          PLAINROOT_GFX_VULKAN_PRESENTATION_POLICY_FIFO &&
      options->presentation_policy !=
          PLAINROOT_GFX_VULKAN_PRESENTATION_POLICY_LOW_LATENCY) {
    write_error(error_buffer, error_buffer_size,
                "renderer presentation policy is invalid");
    return nullptr;
  }
  return create_renderer(
      &options->base, surface_provider,
      options->presentation_policy ==
          PLAINROOT_GFX_VULKAN_PRESENTATION_POLICY_LOW_LATENCY,
      error_buffer, error_buffer_size);
}

void plainroot_gfx_vulkan_renderer_destroy(plainroot_gfx_vulkan_renderer *renderer) {
  delete renderer;
}

int plainroot_gfx_vulkan_renderer_initialize(plainroot_gfx_vulkan_renderer *renderer,
                                            char *error_buffer,
                                            size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->initialize(&error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while initializing renderer";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

int plainroot_gfx_vulkan_renderer_prepare_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->prepare(&error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while preparing renderer surfaces";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

int plainroot_gfx_vulkan_renderer_initialize_instance_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->initialize_instance(&error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while initializing Vulkan instance";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

int plainroot_gfx_vulkan_renderer_prepare_surfaces_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->prepare_surfaces(&error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while preparing renderer surfaces";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

int plainroot_gfx_vulkan_renderer_initialize_prepared_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->initialize_prepared(&error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while completing renderer initialization";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

int plainroot_gfx_vulkan_renderer_set_audio_level(
    plainroot_gfx_vulkan_renderer *renderer, double level, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  try {
    if (renderer->implementation->update_audio_level(level, &error)) return 1;
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while updating audio level";
  }
  write_error(error_buffer, error_buffer_size, error);
  return 0;
}

int plainroot_gfx_vulkan_renderer_set_commands(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_render_command_list *commands, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  try {
    if (renderer->implementation->update_commands(commands, &error))
      return 1;
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while copying render commands";
  }
  write_error(error_buffer, error_buffer_size, error);
  return 0;
}

int plainroot_gfx_vulkan_renderer_submit_frame(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_gfx_vulkan_frame_v1 *frame, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr ||
      frame == nullptr || frame->struct_size < sizeof(*frame)) return 0;
  std::string error;
  try {
    if (renderer->implementation->submit_frame(*frame, &error)) return 1;
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while submitting target frame";
  }
  write_error(error_buffer, error_buffer_size, error);
  return 0;
}

int plainroot_gfx_vulkan_renderer_submit_frame_v2(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_gfx_vulkan_frame_v2 *frame, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr ||
      frame == nullptr || frame->struct_size < sizeof(*frame)) return 0;
  std::string error;
  try {
    if (renderer->implementation->submit_frame_v2(*frame, &error)) return 1;
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while submitting extended target frame";
  }
  write_error(error_buffer, error_buffer_size, error);
  return 0;
}

int plainroot_gfx_vulkan_renderer_create_image(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_gfx_vulkan_image_data_v1 *image,
    plainroot_render_image_id *image_id, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr ||
      image == nullptr || image_id == nullptr) return 0;
  std::string error;
  try {
    if (renderer->implementation->create_image(*image, image_id, &error))
      return 1;
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while creating runtime image";
  }
  write_error(error_buffer, error_buffer_size, error);
  return 0;
}

int plainroot_gfx_vulkan_renderer_update_image(
    plainroot_gfx_vulkan_renderer *renderer, plainroot_render_image_id image_id,
    const plainroot_gfx_vulkan_image_data_v1 *image, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr ||
      image == nullptr) return 0;
  std::string error;
  try {
    if (renderer->implementation->update_image(image_id, *image, &error))
      return 1;
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while updating runtime image";
  }
  write_error(error_buffer, error_buffer_size, error);
  return 0;
}

int plainroot_gfx_vulkan_renderer_destroy_image(
    plainroot_gfx_vulkan_renderer *renderer, plainroot_render_image_id image_id,
    char *error_buffer, size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  try {
    if (renderer->implementation->destroy_image(image_id, &error)) return 1;
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while destroying runtime image";
  }
  write_error(error_buffer, error_buffer_size, error);
  return 0;
}

int plainroot_gfx_vulkan_renderer_reconcile(plainroot_gfx_vulkan_renderer *renderer,
                                          char *error_buffer,
                                          size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->reconcile(&error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while reconciling renderer targets";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

int plainroot_gfx_vulkan_renderer_needs_recreate(
    const plainroot_gfx_vulkan_renderer *renderer) {
  return renderer != nullptr && renderer->implementation != nullptr &&
                 renderer->implementation->needs_recreate()
             ? 1
             : 0;
}

int plainroot_gfx_vulkan_renderer_device_lost(
    const plainroot_gfx_vulkan_renderer *renderer) {
  return renderer != nullptr && renderer->implementation != nullptr &&
                 renderer->implementation->device_lost()
             ? 1
             : 0;
}

int plainroot_gfx_vulkan_renderer_render_frame(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr) return 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->render_frame(&error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while rendering frame";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

int plainroot_gfx_vulkan_renderer_render_frame_with_result_v1(
    plainroot_gfx_vulkan_renderer *renderer,
    plainroot_gfx_vulkan_frame_result_v1 *frame_result, char *error_buffer,
    size_t error_buffer_size) {
  if (renderer == nullptr || renderer->implementation == nullptr ||
      frame_result == nullptr || frame_result->struct_size < sizeof(*frame_result))
    return 0;
  frame_result->flags = 0;
  std::string error;
  bool result = false;
  try {
    result = renderer->implementation->render_frame(frame_result, &error);
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unexpected exception while rendering frame";
  }
  if (!result) write_error(error_buffer, error_buffer_size, error);
  return result ? 1 : 0;
}

void plainroot_gfx_vulkan_renderer_shutdown(plainroot_gfx_vulkan_renderer *renderer) {
  if (renderer != nullptr && renderer->implementation != nullptr)
    renderer->implementation->shutdown();
}

}  // extern "C"
