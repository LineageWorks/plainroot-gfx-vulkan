/**
 * @file
 * @brief Vulkan devices, surface providers, swapchains, textures, and submission of Render commands.
 *
 * The host supplies native surfaces and retains window ownership.
 * Successfully created Vulkan surfaces transfer to the renderer. Reconcile
 * after target changes, keeping native handles alive until their surfaces
 * retire. Frame coordinates are logical units and the content scale converts
 * them to pixels.
 */

#ifndef PLAINROOT_GFX_VULKAN_H
#define PLAINROOT_GFX_VULKAN_H

#include <plainroot/render/render.h>
#include <vulkan/vulkan.h>

#include <stddef.h>
#include <stdint.h>

#if defined _WIN32 || defined __CYGWIN__
#  ifdef PLAINROOT_GFX_VULKAN_BUILD
#    define PLAINROOT_GFX_VULKAN_API __declspec(dllexport)
#  else
#    define PLAINROOT_GFX_VULKAN_API __declspec(dllimport)
#  endif
#elif defined __GNUC__
#  define PLAINROOT_GFX_VULKAN_API __attribute__((visibility("default")))
#else
#  define PLAINROOT_GFX_VULKAN_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define PLAINROOT_GFX_VULKAN_ABI_VERSION 1u

typedef struct plainroot_gfx_vulkan_renderer plainroot_gfx_vulkan_renderer;

enum {
  PLAINROOT_GFX_VULKAN_TARGET_TRANSPARENT = 1u << 0,
  PLAINROOT_GFX_VULKAN_TARGET_CLOSED = 1u << 1,
  PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED = 1u << 2,
};

typedef struct plainroot_gfx_vulkan_target_v1 {
  uint32_t struct_size;
  uint32_t flags;
  uint64_t target_id;
  void *user_tag;
  const char *target_name;
  uint32_t width;
  uint32_t height;
  uint64_t generation;
} plainroot_gfx_vulkan_target_v1;

/** Count and enumeration form one snapshot with unique (target_id, user_tag)
 * pairs. Return nonzero on success; failed queries or duplicate identities
 * abort reconciliation and leave the current targets intact. */
typedef int (*plainroot_gfx_vulkan_target_count_fn)(void *user_data,
                                                  size_t *count);
typedef int (*plainroot_gfx_vulkan_get_target_fn)(
    void *user_data, size_t index, plainroot_gfx_vulkan_target_v1 *target);
/** The renderer takes ownership of a non-null surface returned on success. */
typedef int (*plainroot_gfx_vulkan_create_surface_fn)(
    void *user_data, VkInstance instance,
    const plainroot_gfx_vulkan_target_v1 *target, VkSurfaceKHR *surface);

typedef struct plainroot_gfx_vulkan_surface_provider_v1 {
  uint32_t struct_size;
  void *user_data;
  plainroot_gfx_vulkan_target_count_fn target_count;
  plainroot_gfx_vulkan_get_target_fn get_target;
  plainroot_gfx_vulkan_create_surface_fn create_surface;
} plainroot_gfx_vulkan_surface_provider_v1;

typedef struct plainroot_gfx_vulkan_settings_v1 {
  uint32_t struct_size;
  const char *target_name;
  float clear_color[4];
  uint32_t audio_reactive;
  float audio_gain;
} plainroot_gfx_vulkan_settings_v1;

typedef struct plainroot_gfx_vulkan_image_v1 {
  uint32_t struct_size;
  uint64_t target_id;
  uint32_t width;
  uint32_t height;
  const uint8_t *rgba;
  size_t byte_count;
} plainroot_gfx_vulkan_image_v1;

/** Tightly packed or row-strided straight-alpha RGBA8 input. Pixel bytes are
 * copied synchronously; the GPU upload is queued and ordered before later
 * frame submissions. A zero row_stride means width * 4; otherwise it must be
 * at least width * 4. byte_count covers through the final row's pixels. */
typedef struct plainroot_gfx_vulkan_image_data_v1 {
  uint32_t struct_size;
  uint32_t width;
  uint32_t height;
  size_t row_stride;
  const uint8_t *rgba;
  size_t byte_count;
} plainroot_gfx_vulkan_image_data_v1;

/** A target-local frame. Coordinates in commands are logical units with a
 * top-left origin and positive Y downward. `scale` converts logical units to
 * physical pixels; target width/height remain physical. The target is
 * identified by the target_id/user_tag pair used by the surface provider. */
typedef struct plainroot_gfx_vulkan_frame_v1 {
  uint32_t struct_size;
  uint64_t target_id;
  uint64_t target_generation;
  void *user_tag;
  float scale;
  const plainroot_render_command_list *commands;
} plainroot_gfx_vulkan_frame_v1;

/** Same target and logical-coordinate contract as frame_v1, with v2 image and
 * immutable text-layout commands from plainroot-render. */
typedef struct plainroot_gfx_vulkan_frame_v2 {
  uint32_t struct_size;
  uint64_t target_id;
  uint64_t target_generation;
  void *user_tag;
  float scale;
  const plainroot_render_command_list_v2 *commands;
} plainroot_gfx_vulkan_frame_v2;

enum {
  PLAINROOT_GFX_VULKAN_FRAME_RESULT_PRESENTED = 1u << 0,
  PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED = 1u << 1,
  PLAINROOT_GFX_VULKAN_FRAME_RESULT_RECREATE_REQUIRED = 1u << 2,
  PLAINROOT_GFX_VULKAN_FRAME_RESULT_TEMPORARILY_UNAVAILABLE = 1u << 3,
};

/** Result of one nonfatal render attempt. Flags may be combined. PRESENTED
 * means at least one output accepted a presentation request; it does not
 * guarantee that the compositor has displayed it yet. RETRY_REQUIRED means
 * retained output content still needs rendering. RECREATE_REQUIRED means
 * reconcile before the next render attempt. TEMPORARILY_UNAVAILABLE means
 * rendering cannot progress right now, for example because there is no
 * available output, swapchain image, or completed resource upload. Retained
 * content remains available for a later retry. A zero flags value means there
 * was no dirty output to render. The function return value still distinguishes
 * fatal errors (zero) from a completed, nonfatal attempt (nonzero). */
typedef struct plainroot_gfx_vulkan_frame_result_v1 {
  uint32_t struct_size;
  uint32_t flags;
} plainroot_gfx_vulkan_frame_result_v1;

typedef struct plainroot_gfx_vulkan_options_v1 {
  uint32_t struct_size;
  plainroot_gfx_vulkan_settings_v1 default_settings;
  const plainroot_gfx_vulkan_settings_v1 *settings;
  size_t settings_count;
  const plainroot_gfx_vulkan_image_v1 *images;
  size_t image_count;
  const char *const *font_paths;
  size_t font_count;
  const char *const *instance_extensions;
  size_t instance_extension_count;
} plainroot_gfx_vulkan_options_v1;

typedef enum plainroot_gfx_vulkan_presentation_policy_v2 {
  /** Preserve the renderer's FIFO presentation behavior. */
  PLAINROOT_GFX_VULKAN_PRESENTATION_POLICY_FIFO = 0,
  /** Prefer MAILBOX when available, with FIFO as the required fallback. */
  PLAINROOT_GFX_VULKAN_PRESENTATION_POLICY_LOW_LATENCY = 1,
} plainroot_gfx_vulkan_presentation_policy_v2;

/** V2 embeds the complete V1 renderer options and adds an explicit
 * presentation policy. V1 creation continues to use FIFO. */
typedef struct plainroot_gfx_vulkan_options_v2 {
  uint32_t struct_size;
  plainroot_gfx_vulkan_options_v1 base;
  uint32_t presentation_policy;
} plainroot_gfx_vulkan_options_v2;

PLAINROOT_GFX_VULKAN_API uint32_t plainroot_gfx_vulkan_abi_version(void);
PLAINROOT_GFX_VULKAN_API plainroot_gfx_vulkan_renderer *
plainroot_gfx_vulkan_renderer_create(
    const plainroot_gfx_vulkan_options_v1 *options,
    const plainroot_gfx_vulkan_surface_provider_v1 *surface_provider,
    char *error_buffer, size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API plainroot_gfx_vulkan_renderer *
plainroot_gfx_vulkan_renderer_create_v2(
    const plainroot_gfx_vulkan_options_v2 *options,
    const plainroot_gfx_vulkan_surface_provider_v1 *surface_provider,
    char *error_buffer, size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API void plainroot_gfx_vulkan_renderer_destroy(
    plainroot_gfx_vulkan_renderer *renderer);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_initialize(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
/** Split initialization for hosts whose surface callbacks have thread
 * affinity. `prepare` creates the Vulkan instance, snapshots the targets, and
 * calls `create_surface` on the calling thread. After it returns, the host
 * may call `initialize_prepared` on a worker thread. Calls for one renderer
 * must be serialized; do not access or destroy the renderer between phases. */
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_prepare_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
/** Optional three-phase initialization for hosts that need Vulkan instance
 * creation on a worker while keeping Wayland callbacks on the owner thread.
 * Call initialize_instance on a worker, prepare_surfaces on the thread that
 * owns the surface callbacks, then initialize_prepared on a worker. Calls for
 * one renderer must be serialized; do not access or destroy it between
 * phases. The existing prepare_v1 API remains the synchronous combination of
 * the first two phases. */
PLAINROOT_GFX_VULKAN_API int
plainroot_gfx_vulkan_renderer_initialize_instance_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int
plainroot_gfx_vulkan_renderer_prepare_surfaces_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int
plainroot_gfx_vulkan_renderer_initialize_prepared_v1(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_set_audio_level(
    plainroot_gfx_vulkan_renderer *renderer, double level, char *error_buffer,
    size_t error_buffer_size);
/** State-changing functions are serialized by the host and must not overlap. Commands
 * and their text/spectrum data are copied during this call. user_tag remains
 * an opaque borrowed identity value and must remain stable while referenced. */
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_set_commands(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_render_command_list *commands, char *error_buffer,
    size_t error_buffer_size);
/** Atomically replaces one target's retained scene. An empty list clears it.
 * Commands are copied and logical coordinates are scaled during preparation.
 * Failed submissions leave the previous scene intact. */
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_submit_frame(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_gfx_vulkan_frame_v1 *frame, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_submit_frame_v2(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_gfx_vulkan_frame_v2 *frame, char *error_buffer,
    size_t error_buffer_size);
/** Runtime images belong to this renderer. Updates copy pixels and redraw
 * referencing target frames. Destroy fails while a retained frame references
 * the image. Creation, update, and destruction require an initialized renderer. */
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_create_image(
    plainroot_gfx_vulkan_renderer *renderer,
    const plainroot_gfx_vulkan_image_data_v1 *image,
    plainroot_render_image_id *image_id, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_update_image(
    plainroot_gfx_vulkan_renderer *renderer, plainroot_render_image_id image_id,
    const plainroot_gfx_vulkan_image_data_v1 *image, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_destroy_image(
    plainroot_gfx_vulkan_renderer *renderer, plainroot_render_image_id image_id,
    char *error_buffer, size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_reconcile(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_needs_recreate(
    const plainroot_gfx_vulkan_renderer *renderer);
/** Nonzero after a Vulkan operation reports VK_ERROR_DEVICE_LOST. The state
 * remains latched until the renderer is shut down and initialized again. */
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_device_lost(
    const plainroot_gfx_vulkan_renderer *renderer);
PLAINROOT_GFX_VULKAN_API int plainroot_gfx_vulkan_renderer_render_frame(
    plainroot_gfx_vulkan_renderer *renderer, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API int
plainroot_gfx_vulkan_renderer_render_frame_with_result_v1(
    plainroot_gfx_vulkan_renderer *renderer,
    plainroot_gfx_vulkan_frame_result_v1 *result, char *error_buffer,
    size_t error_buffer_size);
PLAINROOT_GFX_VULKAN_API void plainroot_gfx_vulkan_renderer_shutdown(
    plainroot_gfx_vulkan_renderer *renderer);

#ifdef __cplusplus
}
#endif

#endif
