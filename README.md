# lattice-gfx-vulkan

`lattice-gfx-vulkan` is the reusable Vulkan renderer for LatticeDesktop
applications. It consumes scene commands from `lattice-render` and owns Vulkan
device selection, swapchains, frame scheduling, image and text resources,
pipelines, and shaders.

The versioned C API is declared in `<lattice/gfx/vulkan.h>`. A host provides
target enumeration and a callback that creates a `VkSurfaceKHR` for each
target. This leaves display and window-system ownership with the application;
the backend itself has no Wayland dependency. Applications pass target
settings, RGBA images, and font paths when creating the renderer. The API
copies those values during creation. The host owns target lifecycle and must
call `reconcile()` after target changes. A successful surface callback transfers
surface ownership to the renderer. Calls that change renderer state return a
status and write an error message when the supplied buffer is non-null. The
renderer must be initialized before setting audio or scene commands and before
rendering; after `shutdown()` it can be initialized again.

`lattice-render` command lists are backend-neutral, but the current Vulkan
adapter is still an early scene renderer rather than the final UI drawing API:

- Commands are replaced as one renderer-wide list. `target_id` and `user_tag`
  route commands to targets, but there is no per-target atomic submission yet.
- RGBA image data is provided at renderer creation and associated with a
  target. There are no runtime image handles or image draw commands yet.
- Text uses the renderer's private glyph atlas. There is no public text metrics,
  shaping, glyph-run, fallback, or accessibility contract for UI consumers.
- Coordinates are surface pixels; scale-factor policy and logical UI units are
  left to the host. Color values are finite normalized RGBA, with backend
  blending behavior owned by this Vulkan implementation.
- Damage is tracked independently for every acquired swapchain image. Each
  scene change is accumulated for all images; an image's pending region is
  consumed after its submission, while other images catch up when acquired.
  New swapchain images begin with full damage.
- The `user_tag` value is borrowed identity metadata. It is never dereferenced
  or owned by the renderer and must remain a stable value while submitted
  commands refer to it.

Before `lattice-ui` depends on this API broadly, the next boundary should add
per-target frame submission, generic image resource create/update/destroy and
draw commands, explicit logical-coordinate/scale and alpha semantics, and a
text layout contract that can later be shared by non-Vulkan consumers. Keep
those contracts in `lattice-render` (or another backend-neutral library), with
Vulkan resource management private to `lattice-gfx-vulkan`. A UI-style
resizable-window consumer should validate the contracts before they are treated
as stable. `lattice-wayland` should remain a separate owner of surfaces, input,
outputs, scale, and native lifecycle.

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
