# lattice-gfx-vulkan

`lattice-gfx-vulkan` is the reusable Vulkan renderer for LatticeDesktop
applications. It consumes scene commands from `lattice-render` and owns Vulkan
device selection, swapchains, frame scheduling, image and text resources,
pipelines, and shaders.

The versioned C API is declared in `<lattice/gfx/vulkan.h>`. A host provides
target enumeration and a callback that creates a `VkSurfaceKHR` for each
target. This leaves display and window-system ownership with the application;
the backend itself has no Wayland dependency. Applications pass target
settings, RGBA images, font paths, and plugin identifiers when creating the
renderer. The API copies those values during creation.

Build and install after `lattice-render`:

```sh
meson setup builddir --pkg-config-path=/usr/local/lib/pkgconfig \
  --prefix=/usr/local
meson compile -C builddir
meson install -C builddir
```

Meson installs the shared library, public headers, pkg-config metadata, and
SPIR-V shaders under `share/lattice-gfx-vulkan/shaders`. Consumers should
depend on `lattice-gfx-vulkan >= 0.1.0` through Meson/pkg-config.
