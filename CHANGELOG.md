# Changelog

## Unreleased

- Render fixed-strike bitmap font fallbacks at the requested text size.

- Redraw the target when a compositing layer changes so opacity updates
  reach all affected pixels even when another part of the frame also changes.

- Apply audio brightness to solid wallpaper backgrounds drawn through a
  Vulkan render pass.

- Run the native surface-loss recovery test on either Weston or Labwc.
  Qualify staged renderer builds using their installed shaders.
