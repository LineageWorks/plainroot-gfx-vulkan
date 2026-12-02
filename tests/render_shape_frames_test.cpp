#include "shape_test_commands.hpp"
#include "wayland_test_window.hpp"

#include <plainroot/gfx/vulkan.h>
#include <vulkan/vulkan_wayland.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using plainroot::graphics::test::WaylandWindow;
void require(bool ok, const char* error) {
  if (!ok) throw std::runtime_error(error);
}
struct RenderTargetContext {
  WaylandWindow* window = nullptr;
  std::uint32_t width = 320, height = 240;
  std::uint64_t generation = 1;
  bool available = true;
  unsigned surface_count = 0;
};
int target_count(void*, std::size_t* count) {
  *count = 1;
  return 1;
}
int get_target(void* data, std::size_t index, plainroot_gfx_vulkan_target_v1* target) {
  if (index != 0) return 0;
  const auto& context = *static_cast<RenderTargetContext*>(data);
  target->flags = context.available ? PLAINROOT_GFX_VULKAN_TARGET_CONFIGURED : 0;
  target->target_id = 1;
  target->target_name = "shape-test";
  target->width = context.width;
  target->height = context.height;
  target->generation = context.generation;
  return 1;
}
int create_surface(void* data, VkInstance instance,
                   const plainroot_gfx_vulkan_target_v1*, VkSurfaceKHR* surface) {
  auto& context = *static_cast<RenderTargetContext*>(data);
  VkWaylandSurfaceCreateInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
  info.display = context.window->display;
  info.surface = context.window->surface;
  if (vkCreateWaylandSurfaceKHR(instance, &info, nullptr, surface) != VK_SUCCESS)
    return 0;
  ++context.surface_count;
  return 1;
}
struct Fixture {
  WaylandWindow window;
  RenderTargetContext target{&window};
  std::array<char, 512> error{};
  using Renderer = std::unique_ptr<plainroot_gfx_vulkan_renderer,
                                  decltype(&plainroot_gfx_vulkan_renderer_destroy)>;
  Renderer renderer{nullptr, plainroot_gfx_vulkan_renderer_destroy};

  bool initialize() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr) return false;
    if (!window.initialize()) return false;
    target.width = window.width;
    target.height = window.height;
    const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                               VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
    plainroot_gfx_vulkan_options_v1 options{};
    options.struct_size = sizeof(options);
    options.default_settings.struct_size = sizeof(options.default_settings);
    options.default_settings.target_name = "shape-test";
    options.default_settings.clear_color[3] = 1;
    options.instance_extensions = extensions;
    options.instance_extension_count = std::size(extensions);
    plainroot_gfx_vulkan_surface_provider_v1 provider{};
    provider.struct_size = sizeof(provider);
    provider.user_data = &target;
    provider.target_count = target_count;
    provider.get_target = get_target;
    provider.create_surface = create_surface;
    renderer.reset(plainroot_gfx_vulkan_renderer_create(
        &options, &provider, error.data(), error.size()));
    require(renderer != nullptr, error.data());
    require(plainroot_gfx_vulkan_renderer_initialize(renderer.get(), error.data(), error.size()), error.data());
    return true;
  }

  void reconcile(bool display_available = true) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      require(plainroot_gfx_vulkan_renderer_reconcile(renderer.get(), error.data(), error.size()), error.data());
      if (!plainroot_gfx_vulkan_renderer_needs_recreate(renderer.get())) return;
      if (display_available)
        require(window.pump(2), "Wayland dispatch failed during reconciliation");
      else
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("reconciliation deadline exceeded");
  }

  plainroot_gfx_vulkan_frame_result_v1 render_once() {
    plainroot_gfx_vulkan_frame_result_v1 result{sizeof(result), 0};
    require(plainroot_gfx_vulkan_renderer_render_frame_with_result_v1(
        renderer.get(), &result, error.data(), error.size()), error.data());
    return result;
  }

  void present(std::size_t variation, bool check_stale = false) {
    bool callback_done = false;
    using Callback = std::unique_ptr<wl_callback, decltype(&wl_callback_destroy)>;
    Callback callback{wl_surface_frame(window.surface), wl_callback_destroy};
    require(callback != nullptr, "unable to create frame callback");
    static const wl_callback_listener listener = {
        [](void* data, wl_callback*, std::uint32_t) { *static_cast<bool*>(data) = true; }};
    require(wl_callback_add_listener(callback.get(), &listener, &callback_done) == 0,
            "unable to listen to frame callback");
    using Commands = std::unique_ptr<plainroot_render_command_list_v2,
                                    decltype(&plainroot_render_command_list_v2_destroy)>;
    Commands commands{plainroot_render_command_list_v2_create(),
                      plainroot_render_command_list_v2_destroy};
    require(commands != nullptr, "command allocation failed");
    const auto command = plainroot::graphics::test::command_for_shape_variation(
        variation, static_cast<float>(target.width), static_cast<float>(target.height));
    require(plainroot_render_command_list_v2_emit(commands.get(), &command), "command emit failed");
    plainroot_gfx_vulkan_frame_v2 frame{};
    frame.struct_size = sizeof(frame);
    frame.target_id = 1;
    frame.target_generation = target.generation;
    frame.scale = 1;
    frame.commands = commands.get();
    if (check_stale) {
      --frame.target_generation;
      require(!plainroot_gfx_vulkan_renderer_submit_frame_v2(
          renderer.get(), &frame, error.data(), error.size()), "stale generation accepted");
      ++frame.target_generation;
    }
    require(plainroot_gfx_vulkan_renderer_submit_frame_v2(
        renderer.get(), &frame, error.data(), error.size()), error.data());
    bool presented = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((!presented || !callback_done) && std::chrono::steady_clock::now() < deadline) {
      if (!presented) {
        const auto result = render_once();
        if (result.flags & PLAINROOT_GFX_VULKAN_FRAME_RESULT_RECREATE_REQUIRED) reconcile();
        presented = result.flags & PLAINROOT_GFX_VULKAN_FRAME_RESULT_PRESENTED;
      }
      require(window.pump(2), "Wayland dispatch failed during presentation");
    }
    require(presented && callback_done, "presentation/frame callback deadline exceeded");
  }

  void lifecycle() {
    present(0);
    for (unsigned cycle = 0; cycle < 12; ++cycle) {
      const unsigned before = target.surface_count;
      target.width = 160 + cycle * 13;
      target.height = 120 + (cycle % 4) * 23;
      ++target.generation;
      xdg_surface_set_window_geometry(window.xdg_surface_proxy, 0, 0,
                                     target.width, target.height);
      reconcile();
      require(target.surface_count == before + 1, "resize did not replace the target surface");
      present(cycle % plainroot::graphics::test::kShapeVariationCount, true);
    }
    for (unsigned cycle = 0; cycle < 3; ++cycle) {
      // A provider with no configured target must yield a retry, not a fatal error.
      target.available = false;
      reconcile();
      const auto result = render_once();
      constexpr auto unavailable = PLAINROOT_GFX_VULKAN_FRAME_RESULT_TEMPORARILY_UNAVAILABLE |
                                   PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED;
      require((result.flags & unavailable) == unavailable &&
              !(result.flags & PLAINROOT_GFX_VULKAN_FRAME_RESULT_PRESENTED),
              "missing target did not yield temporary unavailability");
      // Detach all Vulkan ownership before replacing the native wl_surface.
      window.destroy_window();
      require(window.create_window(), "native surface recreation failed");
      target.width = window.width;
      target.height = window.height;
      target.available = true;
      ++target.generation;
      const unsigned before = target.surface_count;
      reconcile();
      require(target.surface_count == before + 1, "restoration did not create a Vulkan surface");
      present(cycle, true);
    }
    std::printf("Presented after 12 resizes and 3 native surface replacements\n");
  }

  void native_disconnect(const char* replacement_socket, const char* ready_path) {
    present(0);
    std::puts("SURFACE_PRESENTED_BEFORE_LOSS");
    std::fflush(stdout);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    while (!std::filesystem::exists(ready_path)) {
      require(std::chrono::steady_clock::now() < deadline, "compositor restart deadline exceeded");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    require(wl_display_roundtrip(window.display) < 0 && wl_display_get_error(window.display),
            "expected the original compositor connection to be lost");
    bool needs_replacement = false;
    for (int attempt = 1; attempt <= 12 && !needs_replacement; ++attempt) {
      require(plainroot_gfx_vulkan_renderer_set_audio_level(
          renderer.get(), attempt / 20.0, error.data(), error.size()), error.data());
      const auto result = render_once();
      needs_replacement = result.flags & PLAINROOT_GFX_VULKAN_FRAME_RESULT_RECREATE_REQUIRED;
      if (needs_replacement)
        require((result.flags & PLAINROOT_GFX_VULKAN_FRAME_RESULT_RETRY_REQUIRED) &&
                    !(result.flags & PLAINROOT_GFX_VULKAN_FRAME_RESULT_PRESENTED),
                "surface loss must request a retry without claiming presentation");
    }
    require(needs_replacement, "Vulkan did not reject the lost native surface");
    std::puts("VULKAN_REQUESTED_RECONCILIATION");
    target.available = false;
    reconcile(false);
    window.disconnect();
    require(setenv("WAYLAND_DISPLAY", replacement_socket, 1) == 0,
            "unable to select the replacement compositor");
    require(window.initialize(), "unable to create the replacement native surface");
    target.width = window.width;
    target.height = window.height;
    target.available = true;
    ++target.generation;
    reconcile();
    present(1, true);
    std::puts("SURFACE_PRESENTED_AFTER_REPLACEMENT");
  }
};
} // namespace

int main(int argc, char** argv) {
  try {
    Fixture test;
    if (!test.initialize()) return 77;
    if (argc == 2 && std::string_view(argv[1]) == "lifecycle") test.lifecycle();
    else if (argc == 4 && std::string_view(argv[1]) == "native-disconnect")
      test.native_disconnect(argv[2], argv[3]);
    else for (std::size_t i = 0; i < plainroot::graphics::test::kShapeVariationCount; ++i)
      test.present(i);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "Vulkan Wayland test: %s\n", error.what());
    return 1;
  }
}
