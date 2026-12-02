#pragma once

#include <wayland-client.h>
#include <wayland-client-protocol.h>
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <poll.h>

namespace plainroot::graphics::test {

struct WaylandWindow {
  WaylandWindow() = default;
  WaylandWindow(const WaylandWindow&) = delete;
  WaylandWindow& operator=(const WaylandWindow&) = delete;
  wl_display* display = nullptr;
  wl_registry* registry = nullptr;
  wl_compositor* compositor = nullptr;
  xdg_wm_base* wm_base = nullptr;
  wl_surface* surface = nullptr;
  xdg_surface* xdg_surface_proxy = nullptr;
  xdg_toplevel* toplevel = nullptr;
  std::uint32_t compositor_name = 0;
  std::uint32_t wm_base_name = 0;
  std::uint32_t width = 320;
  std::uint32_t height = 240;
  bool configured = false;

  void destroy_window() {
    if (toplevel != nullptr) xdg_toplevel_destroy(toplevel);
    if (xdg_surface_proxy != nullptr) xdg_surface_destroy(xdg_surface_proxy);
    if (surface != nullptr) wl_surface_destroy(surface);
    toplevel = nullptr;
    xdg_surface_proxy = nullptr;
    surface = nullptr;
    configured = false;
  }

  void disconnect() {
    destroy_window();
    if (wm_base != nullptr) xdg_wm_base_destroy(wm_base);
    if (compositor != nullptr) wl_compositor_destroy(compositor);
    if (registry != nullptr) wl_registry_destroy(registry);
    if (display != nullptr) wl_display_disconnect(display);
    wm_base = nullptr;
    compositor = nullptr;
    registry = nullptr;
    display = nullptr;
  }

  ~WaylandWindow() { disconnect(); }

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
    return create_window();
  }

  bool create_window() {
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
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!configured && std::chrono::steady_clock::now() < deadline)
      if (!pump(20)) return false;
    return configured;
  }

  // Honor Wayland's prepare/read contract, including events already queued.
  // Every caller supplies a deadline; an event stream cannot extend it forever.
  bool pump(int timeout_ms) {
    while (wl_display_prepare_read(display) != 0)
      if (wl_display_dispatch_pending(display) < 0) return false;
    const int flushed = wl_display_flush(display);
    if (flushed < 0 && errno != EAGAIN) {
      wl_display_cancel_read(display);
      return false;
    }
    pollfd fd{wl_display_get_fd(display),
              static_cast<short>(POLLIN | (flushed < 0 ? POLLOUT : 0)), 0};
    const int ready = poll(&fd, 1, timeout_ms);
    if (ready < 0 || (fd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
      wl_display_cancel_read(display);
      return ready < 0 && errno == EINTR;
    }
    if (ready > 0 && (fd.revents & POLLIN)) {
      if (wl_display_read_events(display) < 0) return false;
    } else {
      wl_display_cancel_read(display);
    }
    if (wl_display_dispatch_pending(display) < 0) return false;
    return true;
  }
};

} // namespace plainroot::graphics::test
