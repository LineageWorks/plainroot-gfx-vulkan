# plainroot-gfx-vulkan

`plainroot-gfx-vulkan` is the reusable Vulkan renderer for PlainrootDE
applications. It consumes scene commands from `plainroot-render` and owns Vulkan
device selection, swapchains, frame scheduling, image and text resources,
pipelines, and shaders.

The versioned C API is declared in `<plainroot/gfx/vulkan.h>`. A host provides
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

If image acquisition or presentation reports surface loss, the detailed
frame result requests reconciliation and a retry. Before reconciling an
unusable native window, the host should withdraw the old target or supply a
replacement target and generation. Keep native handles alive until the
renderer has retired the old surface.

An opt-in integration check exercises a real native disconnect with two
disposable headless compositor sessions. Build the Wayland test executable,
make its dependent libraries available, and run
`bash tests/run-native-disconnect.sh BUILD_DIR` for Weston or pass `labwc`
as the second argument. Set `PLAINROOT_GFX_VULKAN_SHADER_DIR` to use the
staged shaders when qualifying an installed SDK. The check presents before
disconnect, waits for the WSI to reject the old surface, and presents on the
replacement connection with the same renderer. The Vulkan regression suite
also covers the explicit `VK_ERROR_SURFACE_LOST_KHR` acquisition and present
results.

Wayland renderers with the same enabled Vulkan instance extensions share an
instance in the process. The instance stays alive until the last compatible
renderer releases it. Each renderer keeps its own device and target resources.

Target snapshots must contain unique `(target_id, user_tag)` pairs. Duplicate
identities and failed enumeration are rejected before replacing current
outputs. Initialization with no configured open targets reports a diagnostic.

If a Vulkan call reports `VK_ERROR_DEVICE_LOST`, the renderer latches that
state, rejects later state-changing and rendering calls without issuing more
GPU work, and reports the failing operation. Query
`plainroot_gfx_vulkan_renderer_device_lost()` to distinguish this from other
graphics errors. Shut down and initialize the renderer again before resuming.

`plainroot-render` command lists are backend-neutral. The additive frame API
submits one target scene atomically and carries an explicit content scale.
Frame commands use logical units with a top-left origin and positive Y down;
the scale converts them to physical pixels, while provider target extents stay
in physical pixels. Text Y is the baseline. Legacy `set_commands()` remains a
renderer-wide pixel-space interface and clears any target-local frame
overrides when called.

Both frame submission versions schedule a commit for an identical scene, so
hosts can satisfy an outstanding compositor frame callback. Changing the
content scale invalidates the complete target, including geometry whose
minimum physical size depends on scale.

The renderer remains an early scene renderer rather than the final UI drawing
API:

- The frame API can replace one target's scene per call, validating target
  identity and surface generation. Target identity is the `(target_id,
  user_tag)` pair; `user_tag` remains borrowed host metadata. New hosts should
  use unique nonzero target IDs and leave `user_tag` for host identity data.
- Image pixels can be created, updated, and destroyed at runtime as copied
  straight-alpha RGBA8 resources. Extended image commands draw normalized UV
  rectangles in painter's order; destruction fails while a retained target
  frame still references an image.
  Retired resources remain alive until both their own upload and prior draws
  complete, including images replaced or destroyed before their first draw.
- Extended frame commands support solid fills for convex polygons with 3 to 64
  vertices. The Vulkan backend triangulates each polygon as a triangle fan;
  concave polygons and holes are rejected by the renderer-neutral command
  validator.
- Polyline batches retain distinct vertex-buffer ranges in painter's order.
  The mapped buffer grows to fit the submitted scene after prior draws finish;
  allocation failure is reported before acquiring a swapchain image. Stroke
  joins contribute to damage bounds, and fractional clip coordinates remain
  fractional until conversion to the physical scissor rectangle.
- `plainroot-render/text.h` provides reusable CPU shaping, metrics, positioned
  glyphs, UTF-8 clusters, and exact font bytes. The extended text-layout
  command rasterizes those glyph IDs into the Vulkan atlas without reshaping.
  At the four-page limit, the atlas can reuse a page referenced by neither
  retained commands nor the frame being prepared. Glyphs referenced by either
  remain available until command replacement.
  Paragraph bidi, fallback, wrapping, and caret navigation remain UI policy.
- Command colors are finite normalized RGBA, with blending behavior owned by
  this Vulkan implementation. Runtime images use straight-alpha RGBA8. A
  transparent target requires Vulkan premultiplied composite-alpha support so
  the compositor receives the premultiplied output produced by the blend pass.
- Damage is tracked independently for every acquired swapchain image. Each
  scene change is accumulated for all images; an image's pending region is
  consumed after its submission, while other images catch up when acquired.
  New swapchain images begin with full damage.
- The V1 renderer creation API retains FIFO presentation. The additive V2
  options accept a presentation policy, including a low-latency preference for
  MAILBOX with at least three images when supported; FIFO remains the fallback.
  Toolkit windows retain FIFO by default until a real-window comparison shows
  a benefit. This policy is not itself a measured latency claim.
- The `user_tag` value is borrowed identity metadata. It is never dereferenced
  or owned by the renderer and must remain a stable value while submitted
  commands refer to it.

`plainroot-toolkit` consumes this API for interactive windows and coordinates
rendering with `plainroot-wayland` and `plainroot-ui`. The renderer's regression
and integration suites cover target recreation, fractional scales, image
updates, and text layout. Keep input, accessibility, and paragraph layout
policy in their appropriate shared layers.
`plainroot-wayland` remains the owner of surfaces, input, output scale, and
native lifecycle; `plainroot-toolkit` coordinates those services with UI and
rendering.

Build and install after `plainroot-render`:

```sh
meson setup builddir --pkg-config-path=/usr/local/lib/pkgconfig \
  --prefix=/usr/local
meson compile -C builddir
meson install -C builddir
```

Run the renderer tests with:

```sh
meson test -C builddir --print-errorlogs
```

The renderer regression tests use deterministic Vulkan entry-point doubles to
exercise delayed uploads and draws, failed queue submission, device loss,
identical frames, scale invalidation, target snapshots, and polyline recording.
They run without a GPU or compositor. The context tests cover optional
presentation-fence extension dependencies and unsupported-feature fallback.

The `pixels` suite runs production shaders and renderer code against a ring of
three real RGBA8 Vulkan images, then copies rendered pixels into host memory.
It checks interleaved strokes and painter order, deletion damage across image
reuse, translucent premultiplied composition, glyph coverage and fractional
sampling, partial/full arcs, and linear/radial waves. Its original tiny BDF
fixture avoids dependence on installed fonts. Acquisition and presentation
are modeled with real queue semaphore operations; the image, upload, drawing,
synchronization, and readback operations use the actual driver. Vulkan instance
or device unavailability skips these tests; rendering or pixel failures fail.
This is private test support, not an exported offscreen-rendering API.

The `wayland` suite is built when Wayland client development files,
wayland-protocols, wayland-scanner, and a C compiler are available. It opens a
temporary toplevel, presents every shape variation, then separately exercises
12 resizes and three native surface replacements. It verifies stale generation
rejection and temporary-unavailability/retry results while a target is absent.
Presentation and reconciliation retry under deadlines, with a compositor frame
callback required after each frame. Native surfaces are replaced only after
reconciliation has released their Vulkan surfaces and swapchains. These tests
skip without a Wayland session and run serially to avoid competing test windows.
They do not automate compositor minimization or hardware surface loss.

Run individual integration suites or the optional Mesa software-driver setup:

```sh
meson test -C builddir --suite pixels --print-errorlogs
meson test -C builddir --suite wayland --print-errorlogs
meson test -C builddir --setup lavapipe --print-errorlogs
```

The `lavapipe` setup is registered when its architecture-specific ICD manifest
exists under `/usr/share/vulkan/icd.d`. Elsewhere, select an installed driver
with `VK_DRIVER_FILES`. The ordinary setup retains the system's driver selection.
A passing real-driver suite establishes the tested pixel and lifecycle cases;
it does not establish validation-layer cleanliness. The Khronos validation
layer must be installed separately before making that claim.

Meson installs the shared library, public headers, pkg-config metadata, and
SPIR-V shaders under `share/plainroot-gfx-vulkan/shaders`. Consumers should
depend on `plainroot-gfx-vulkan >= 0.4.0` through Meson/pkg-config.

For development runs that use an uninstalled renderer build, set
`PLAINROOT_GFX_VULKAN_SHADER_DIR` to that build's `shaders` directory. This
overrides the installed shader path so shader edits can be checked without
installing the library or shader files.

For render timing, set `PLAINROOT_PROFILE_RENDER=1` to enable aggregate stage
statistics. `PLAINROOT_PROFILE_RENDER_STAGES=1` also logs the selected Vulkan
device, each renderer-initialization phase, and per-frame preparation, fence
wait, image acquisition, command recording, queue submission, and present-call
durations. Initialization phases include instance and surface creation, device
selection and creation, command-pool setup, text-atlas creation, and output
frame setup. These diagnostics are development-only and are not part of the
public API.

## License

Copyright © 2026 Alexei Nasra. This project is licensed under the GNU Lesser General Public License, version 3 or any later version. See [LICENSE](LICENSE) and [COPYING](COPYING).
