#ifndef LATTICE_GFX_VULKAN_H
#define LATTICE_GFX_VULKAN_H

#include <lattice/render/render.h>
#include <vulkan/vulkan.h>

#include <stddef.h>
#include <stdint.h>

#if defined _WIN32 || defined __CYGWIN__
#  ifdef LATTICE_GFX_VULKAN_BUILD
#    define LATTICE_GFX_VULKAN_API __declspec(dllexport)
#  else
#    define LATTICE_GFX_VULKAN_API __declspec(dllimport)
#  endif
#elif defined __GNUC__
#  define LATTICE_GFX_VULKAN_API __attribute__((visibility("default")))
#else
#  define LATTICE_GFX_VULKAN_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define LATTICE_GFX_VULKAN_ABI_VERSION 1u

typedef struct lattice_gfx_vulkan_renderer lattice_gfx_vulkan_renderer;

enum {
  LATTICE_GFX_VULKAN_TARGET_TRANSPARENT = 1u << 0,
  LATTICE_GFX_VULKAN_TARGET_CLOSED = 1u << 1,
  LATTICE_GFX_VULKAN_TARGET_CONFIGURED = 1u << 2,
};

typedef struct lattice_gfx_vulkan_target_v1 {
  uint32_t struct_size;
  uint32_t flags;
  uint64_t target_id;
  void *user_tag;
  const char *target_name;
  uint32_t width;
  uint32_t height;
  uint64_t generation;
} lattice_gfx_vulkan_target_v1;

/* Count and enumeration form one snapshot. Return nonzero on success; failed
 * queries abort reconciliation and leave the current targets intact. */
typedef int (*lattice_gfx_vulkan_target_count_fn)(void *user_data,
                                                  size_t *count);
typedef int (*lattice_gfx_vulkan_get_target_fn)(
    void *user_data, size_t index, lattice_gfx_vulkan_target_v1 *target);
/* The renderer takes ownership of a non-null surface returned on success. */
typedef int (*lattice_gfx_vulkan_create_surface_fn)(
    void *user_data, VkInstance instance,
    const lattice_gfx_vulkan_target_v1 *target, VkSurfaceKHR *surface);

typedef struct lattice_gfx_vulkan_surface_provider_v1 {
  uint32_t struct_size;
  void *user_data;
  lattice_gfx_vulkan_target_count_fn target_count;
  lattice_gfx_vulkan_get_target_fn get_target;
  lattice_gfx_vulkan_create_surface_fn create_surface;
} lattice_gfx_vulkan_surface_provider_v1;

typedef struct lattice_gfx_vulkan_settings_v1 {
  uint32_t struct_size;
  const char *target_name;
  float clear_color[4];
  uint32_t audio_reactive;
  float audio_gain;
} lattice_gfx_vulkan_settings_v1;

typedef struct lattice_gfx_vulkan_image_v1 {
  uint32_t struct_size;
  uint64_t target_id;
  uint32_t width;
  uint32_t height;
  const uint8_t *rgba;
  size_t byte_count;
} lattice_gfx_vulkan_image_v1;

/* Tightly packed or row-strided straight-alpha RGBA8 input. Pixel bytes are
 * copied synchronously. A zero row_stride means width * 4; otherwise it must
 * be at least width * 4. byte_count covers through the final row's pixels. */
typedef struct lattice_gfx_vulkan_image_data_v1 {
  uint32_t struct_size;
  uint32_t width;
  uint32_t height;
  size_t row_stride;
  const uint8_t *rgba;
  size_t byte_count;
} lattice_gfx_vulkan_image_data_v1;

/* A target-local frame. Coordinates in commands are logical units with a
 * top-left origin and positive Y downward. `scale` converts logical units to
 * physical pixels; target width/height remain physical. The target is
 * identified by the target_id/user_tag pair used by the surface provider. */
typedef struct lattice_gfx_vulkan_frame_v1 {
  uint32_t struct_size;
  uint64_t target_id;
  uint64_t target_generation;
  void *user_tag;
  float scale;
  const lattice_render_command_list *commands;
} lattice_gfx_vulkan_frame_v1;

/* Same target and logical-coordinate contract as frame_v1, with v2 image and
 * immutable text-layout commands from lattice-render. */
typedef struct lattice_gfx_vulkan_frame_v2 {
  uint32_t struct_size;
  uint64_t target_id;
  uint64_t target_generation;
  void *user_tag;
  float scale;
  const lattice_render_command_list_v2 *commands;
} lattice_gfx_vulkan_frame_v2;

typedef struct lattice_gfx_vulkan_options_v1 {
  uint32_t struct_size;
  lattice_gfx_vulkan_settings_v1 default_settings;
  const lattice_gfx_vulkan_settings_v1 *settings;
  size_t settings_count;
  const lattice_gfx_vulkan_image_v1 *images;
  size_t image_count;
  const char *const *font_paths;
  size_t font_count;
  const char *const *instance_extensions;
  size_t instance_extension_count;
} lattice_gfx_vulkan_options_v1;

LATTICE_GFX_VULKAN_API uint32_t lattice_gfx_vulkan_abi_version(void);
LATTICE_GFX_VULKAN_API lattice_gfx_vulkan_renderer *
lattice_gfx_vulkan_renderer_create(
    const lattice_gfx_vulkan_options_v1 *options,
    const lattice_gfx_vulkan_surface_provider_v1 *surface_provider,
    char *error_buffer, size_t error_buffer_size);
LATTICE_GFX_VULKAN_API void lattice_gfx_vulkan_renderer_destroy(
    lattice_gfx_vulkan_renderer *renderer);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_initialize(
    lattice_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_set_audio_level(
    lattice_gfx_vulkan_renderer *renderer, double level, char *error_buffer,
    size_t error_buffer_size);
/* State-changing functions are serialized by the host on one thread. Commands
 * and their text/spectrum data are copied during this call. user_tag remains
 * an opaque borrowed identity value and must remain stable while referenced. */
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_set_commands(
    lattice_gfx_vulkan_renderer *renderer,
    const lattice_render_command_list *commands, char *error_buffer,
    size_t error_buffer_size);
/* Atomically replaces one target's retained scene. An empty list clears it.
 * Commands are copied and logical coordinates are scaled during preparation.
 * Failed submissions leave the previous scene intact. */
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_submit_frame(
    lattice_gfx_vulkan_renderer *renderer,
    const lattice_gfx_vulkan_frame_v1 *frame, char *error_buffer,
    size_t error_buffer_size);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_submit_frame_v2(
    lattice_gfx_vulkan_renderer *renderer,
    const lattice_gfx_vulkan_frame_v2 *frame, char *error_buffer,
    size_t error_buffer_size);
/* Runtime images belong to this renderer. Updates copy pixels and redraw
 * referencing target frames. Destroy fails while a retained frame references
 * the image. Creation, update, and destruction require an initialized renderer. */
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_create_image(
    lattice_gfx_vulkan_renderer *renderer,
    const lattice_gfx_vulkan_image_data_v1 *image,
    lattice_render_image_id *image_id, char *error_buffer,
    size_t error_buffer_size);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_update_image(
    lattice_gfx_vulkan_renderer *renderer, lattice_render_image_id image_id,
    const lattice_gfx_vulkan_image_data_v1 *image, char *error_buffer,
    size_t error_buffer_size);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_destroy_image(
    lattice_gfx_vulkan_renderer *renderer, lattice_render_image_id image_id,
    char *error_buffer, size_t error_buffer_size);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_reconcile(
    lattice_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_needs_recreate(
    const lattice_gfx_vulkan_renderer *renderer);
LATTICE_GFX_VULKAN_API int lattice_gfx_vulkan_renderer_render_frame(
    lattice_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
LATTICE_GFX_VULKAN_API void lattice_gfx_vulkan_renderer_shutdown(
    lattice_gfx_vulkan_renderer *renderer);

#ifdef __cplusplus
}
#endif

#endif
