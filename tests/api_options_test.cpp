#include <plainroot/gfx/vulkan.h>

#include <cassert>
#include <cstddef>
#include <cstring>

namespace {

int target_count(void *, size_t *count) {
  if (count == nullptr) return 0;
  *count = 0;
  return 1;
}

int get_target(void *, size_t, plainroot_gfx_vulkan_target_v1 *) {
  return 0;
}

int create_surface(void *, VkInstance,
                   const plainroot_gfx_vulkan_target_v1 *, VkSurfaceKHR *) {
  return 0;
}

plainroot_gfx_vulkan_surface_provider_v1 surface_provider() {
  plainroot_gfx_vulkan_surface_provider_v1 provider{};
  provider.struct_size = sizeof(provider);
  provider.target_count = target_count;
  provider.get_target = get_target;
  provider.create_surface = create_surface;
  return provider;
}

void set_base_options(plainroot_gfx_vulkan_options_v1 *options,
                      const char *const *extensions) {
  options->struct_size = sizeof(*options);
  options->default_settings.struct_size =
      sizeof(options->default_settings);
  options->instance_extensions = extensions;
  options->instance_extension_count = 1;
}

}  // namespace

int main() {
  const char *const extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME};
  const auto provider = surface_provider();
  char error[256]{};

  plainroot_gfx_vulkan_options_v1 legacy{};
  set_base_options(&legacy, extensions);
  auto *renderer = plainroot_gfx_vulkan_renderer_create(
      &legacy, &provider, error, sizeof(error));
  assert(renderer != nullptr);
  plainroot_gfx_vulkan_renderer_destroy(renderer);

  plainroot_gfx_vulkan_options_v2 extended{};
  extended.struct_size = sizeof(extended);
  set_base_options(&extended.base, extensions);
  extended.presentation_policy =
      PLAINROOT_GFX_VULKAN_PRESENTATION_POLICY_LOW_LATENCY;
  renderer = plainroot_gfx_vulkan_renderer_create_v2(
      &extended, &provider, error, sizeof(error));
  assert(renderer != nullptr);
  plainroot_gfx_vulkan_renderer_destroy(renderer);

  extended.presentation_policy = 99;
  std::memset(error, 0, sizeof(error));
  renderer = plainroot_gfx_vulkan_renderer_create_v2(
      &extended, &provider, error, sizeof(error));
  assert(renderer == nullptr);
  assert(std::strcmp(error, "renderer presentation policy is invalid") == 0);
  return 0;
}
