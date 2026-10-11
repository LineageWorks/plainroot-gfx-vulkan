#include "shape_test_commands.hpp"

#include <plainroot/gfx/vulkan.h>
#include <wayland-client.h>
#include <wayland-client-protocol.h>
#include <vulkan/vulkan_wayland.h>

#include "xdg-shell-client-protocol.h"

#include <array>
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <string>

namespace {

struct WaylandWindow {
  wl_display* display = nullptr;
  wl_registry* registry = nullptr;
  wl_compositor* compositor = nullptr;
  xdg_wm_base* wm_base = nullptr;
  wl_surface* surface = nullptr;
  xdg_surface* xdg_surface_proxy = nullptr;
  xdg_toplevel* toplevel = nullptr;
  std::uint32_t compositor_name = 0;
  std::uint32_t wm_base_name = 0;
  std::uint32_t width = 1280;
  std::uint32_t height = 720;
  bool configured = false;

  ~WaylandWindow() {
    if (toplevel != nullptr) xdg_toplevel_destroy(toplevel);
    if (xdg_surface_proxy != nullptr) xdg_surface_destroy(xdg_surface_proxy);
    if (surface != nullptr) wl_surface_destroy(surface);
    if (wm_base != nullptr) xdg_wm_base_destroy(wm_base);
    if (compositor != nullptr) wl_compositor_destroy(compositor);
    if (registry != nullptr) wl_registry_destroy(registry);
    if (display != nullptr) wl_display_disconnect(display);
  }

  bool initialize() {
    display = wl_display_connect(nullptr);
    if (display == nullptr) return false;
    registry = wl_display_get_registry(display);
    static const wl_registry_listener registry_listener = {
        [](void* data, wl_registry* source, std::uint32_t name,
           const char* interface, std::uint32_t version) {
          auto& self = *static_cast<WaylandWindow*>(data);
          if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
            self.compositor_name = name;
            self.compositor = static_cast<wl_compositor*>(wl_registry_bind(
                source, name, &wl_compositor_interface,
                std::min(version, 4U)));
          } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
            self.wm_base_name = name;
            self.wm_base = static_cast<xdg_wm_base*>(wl_registry_bind(
                source, name, &xdg_wm_base_interface, std::min(version, 1U)));
          }
        },
        [](void*, wl_registry*, std::uint32_t) {}};
    if (wl_registry_add_listener(registry, &registry_listener, this) != 0 ||
        wl_display_roundtrip(display) < 0 || compositor == nullptr ||
        wm_base == nullptr)
      return false;

    static const xdg_wm_base_listener wm_base_listener = {
        [](void* data, xdg_wm_base* source, std::uint32_t serial) {
          (void)data;
          xdg_wm_base_pong(source, serial);
        }};
    if (xdg_wm_base_add_listener(wm_base, &wm_base_listener, this) != 0)
      return false;
    surface = wl_compositor_create_surface(compositor);
    if (surface == nullptr) return false;
    xdg_surface_proxy = xdg_wm_base_get_xdg_surface(wm_base, surface);
    if (xdg_surface_proxy == nullptr) return false;
    static const xdg_surface_listener xdg_surface_listener = {
        [](void* data, xdg_surface* source, std::uint32_t serial) {
          auto& self = *static_cast<WaylandWindow*>(data);
          xdg_surface_ack_configure(source, serial);
          self.configured = true;
        }};
    if (xdg_surface_add_listener(xdg_surface_proxy, &xdg_surface_listener, this) != 0)
      return false;
    toplevel = xdg_surface_get_toplevel(xdg_surface_proxy);
    if (toplevel == nullptr) return false;
    static const xdg_toplevel_listener toplevel_listener = {
        [](void* data, xdg_toplevel*, std::int32_t width, std::int32_t height,
           wl_array*) {
          auto& self = *static_cast<WaylandWindow*>(data);
          if (width > 0) self.width = static_cast<std::uint32_t>(width);
          if (height > 0) self.height = static_cast<std::uint32_t>(height);
        },
        [](void*, xdg_toplevel*) {},
        nullptr,
        nullptr};
    if (xdg_toplevel_add_listener(toplevel, &toplevel_listener, this) != 0)
      return false;
    xdg_toplevel_set_title(toplevel, "PlainrootDE Vulkan shape frame test");
    xdg_toplevel_set_app_id(toplevel, "org.plainroot.GfxVulkanShapeTest");
    wl_surface_commit(surface);
    if (wl_display_flush(display) < 0) return false;
    pollfd descriptor{wl_display_get_fd(display), POLLIN, 0};
    while (!configured) {
      const int ready = poll(&descriptor, 1, 5000);
      if (ready <= 0 || wl_display_dispatch(display) < 0) return false;
    }
    return true;
  }
};

struct RenderTargetContext {
  WaylandWindow* window = nullptr;
};

struct FrameWait {
  bool done = false;
};

bool wait_for_compositor_frame(WaylandWindow& window, FrameWait& wait) {
  if (wl_display_flush(window.display) < 0 && errno != EAGAIN) {
    return false;
  }
  pollfd descriptor{wl_display_get_fd(window.display), POLLIN, 0};
  while (!wait.done) {
    const int ready = poll(&descriptor, 1, 5000);
    if (ready <= 0 || wl_display_dispatch(window.display) < 0) return false;
  }
  return true;
}

int target_count(void*, std::size_t* count) {
  if (count == nullptr) return 0;
  *count = 1;
  return 1;
}

int get_target(void* data, std::size_t index,
               plainroot_gfx_vulkan_target_v1* target) {
  if (index != 0 || data == nullptr || target == nullptr) return 0;
  const auto& window = *static_cast<RenderTargetContext*>(data)->window;
  target->flags = PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED;
  target->target_id = 1;
  target->target_name = "shape-test";
  target->width = window.width;
  target->height = window.height;
  target->generation = 1;
  return 1;
}

int create_surface(void* data, VkInstance instance,
                   const plainroot_gfx_vulkan_target_v1*, VkSurfaceKHR* surface) {
  if (data == nullptr || surface == nullptr) return 0;
  VkWaylandSurfaceCreateInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
  info.display = static_cast<RenderTargetContext*>(data)->window->display;
  info.surface = static_cast<RenderTargetContext*>(data)->window->surface;
  return vkCreateWaylandSurfaceKHR(instance, &info, nullptr, surface) == VK_SUCCESS;
}

int run_render_test() {
  if (std::getenv("WAYLAND_DISPLAY") == nullptr) return 77;
  WaylandWindow window;
  if (!window.initialize()) {
    std::fprintf(stderr, "Wayland compositor is unavailable for Vulkan render test\n");
    return 77;
  }

  RenderTargetContext target_context{&window};
  const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                               VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
  plainroot_gfx_vulkan_options_v1 options{};
  options.struct_size = sizeof(options);
  options.default_settings.struct_size = sizeof(options.default_settings);
  options.default_settings.target_name = "shape-test";
  options.default_settings.clear_color[0] = 0.05F;
  options.default_settings.clear_color[1] = 0.06F;
  options.default_settings.clear_color[2] = 0.08F;
  options.default_settings.clear_color[3] = 1.0F;
  options.instance_extensions = extensions;
  options.instance_extension_count = 2;

  plainroot_gfx_vulkan_surface_provider_v1 provider{};
  provider.struct_size = sizeof(provider);
  provider.user_data = &target_context;
  provider.target_count = target_count;
  provider.get_target = get_target;
  provider.create_surface = create_surface;

  std::array<char, 512> error{};
  auto* renderer = plainroot_gfx_vulkan_renderer_create(
      &options, &provider, error.data(), error.size());
  if (renderer == nullptr) {
    std::fprintf(stderr, "unable to create renderer: %s\n", error.data());
    return 1;
  }
  const auto destroy_renderer = [&] {
    plainroot_gfx_vulkan_renderer_destroy(renderer);
  };
  error.fill('\0');
  if (!plainroot_gfx_vulkan_renderer_initialize(renderer, error.data(),
                                               error.size())) {
    std::fprintf(stderr, "unable to initialize Vulkan renderer: %s\n",
                 error.data());
    destroy_renderer();
    return 1;
  }

  for (std::size_t variation = 0;
       variation < plainroot::graphics::test::kShapeVariationCount; ++variation) {
    FrameWait frame_wait;
    wl_callback* frame_callback = wl_surface_frame(window.surface);
    if (frame_callback == nullptr) {
      destroy_renderer();
      return 1;
    }
    static const wl_callback_listener frame_listener = {
        [](void* data, wl_callback*, std::uint32_t) {
          static_cast<FrameWait*>(data)->done = true;
        }};
    if (wl_callback_add_listener(frame_callback, &frame_listener,
                                 &frame_wait) != 0) {
      wl_callback_destroy(frame_callback);
      destroy_renderer();
      return 1;
    }
    auto* commands = plainroot_render_command_list_v2_create();
    if (commands == nullptr) {
      wl_callback_destroy(frame_callback);
      destroy_renderer();
      return 1;
    }
    const auto command = plainroot::graphics::test::command_for_shape_variation(
        variation, static_cast<float>(window.width),
        static_cast<float>(window.height));
    if (!plainroot_render_command_list_v2_emit(commands, &command)) {
      plainroot_render_command_list_v2_destroy(commands);
      wl_callback_destroy(frame_callback);
      destroy_renderer();
      return 1;
    }
    plainroot_gfx_vulkan_frame_v2 frame{};
    frame.struct_size = sizeof(frame);
    frame.target_id = 1;
    frame.target_generation = 1;
    frame.scale = 1.0F;
    frame.commands = commands;
    error.fill('\0');
    const bool submitted = plainroot_gfx_vulkan_renderer_submit_frame_v2(
        renderer, &frame, error.data(), error.size());
    const bool rendered = submitted && plainroot_gfx_vulkan_renderer_render_frame(
                                           renderer, error.data(), error.size());
    plainroot_render_command_list_v2_destroy(commands);
    if (!rendered) {
      std::fprintf(stderr, "shape frame %zu failed to render: %s\n",
                   variation, error.data());
      wl_callback_destroy(frame_callback);
      destroy_renderer();
      return 1;
    }
    if (!wait_for_compositor_frame(window, frame_wait)) {
      std::fprintf(stderr, "compositor did not complete shape frame %zu\n",
                   variation);
      wl_callback_destroy(frame_callback);
      destroy_renderer();
      return 1;
    }
    wl_callback_destroy(frame_callback);
  }

  plainroot_gfx_vulkan_renderer_destroy(renderer);
  return 0;
}

}  // namespace

int main() { return run_render_test(); }
