#pragma once

#include <plainroot/render/render.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace plainroot::graphics::test {

inline constexpr std::size_t kShapeVariationCount = 10;

inline plainroot_render_command_v2 command_for_shape_variation(
    std::size_t variation, float width = 1600.0F,
    float height = 1000.0F) {
  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.x = width * 0.125F;
  command.base.y = height * 0.1F;
  command.base.width = width * 0.75F;
  command.base.height = height * 0.8F;
  command.base.color[0] = 0.24F;
  command.base.color[1] = 0.68F;
  command.base.color[2] = 0.92F;
  command.base.color[3] = 1.0F;

  static constexpr double linear_stops[] = {
      0.0, 0.95, 0.15, 0.12, 1.0, 1.0, 0.08, 0.25, 0.95, 1.0};
  static constexpr double radial_stops[] = {
      0.0, 1.0, 0.86, 0.15, 1.0, 1.0, 0.85, 0.08, 0.48, 1.0};
  static constexpr double levels[] = {0.08, 0.25, 0.58, 0.9,
                                      0.65, 0.34, 0.78, 0.48};
  static constexpr double triangle[] = {0.5, 0.05, 0.95, 0.92, 0.05, 0.92};
  static constexpr double hexagon[] = {0.5, 0.02, 0.92, 0.25, 0.92, 0.72,
                                       0.5, 0.98, 0.08, 0.72, 0.08, 0.25};
  switch (variation) {
    case 0:
      command.base.type = PLAINROOT_RENDER_COMMAND_RECTANGLE;
      break;
    case 1:
      command.base.type = PLAINROOT_RENDER_COMMAND_RECTANGLE;
      command.base.corner_radius = 100.0F;
      break;
    case 2:
      command.base.type = PLAINROOT_RENDER_COMMAND_ELLIPSE;
      break;
    case 3:
    case 4:
    case 5:
    case 6: {
      command.base.type = variation < 5
                              ? PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE
                              : PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE;
      const bool radial = variation == 4 || variation == 6;
      command.base.bar_channel = radial ? 2U : 1U;
      command.base.bar_count = 2;
      command.base.spectrum = radial ? radial_stops : linear_stops;
      command.base.spectrum_count = 10;
      command.uv[0] = radial ? 0.5F : 0.0F;
      command.uv[1] = radial ? 0.5F : 0.0F;
      command.uv[2] = 1.0F;
      command.uv[3] = radial ? 0.5F : 1.0F;
      break;
    }
    case 7:
    case 8: {
      command.base.type = PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON;
      command.base.bar_count = variation == 7 ? 3U : 6U;
      command.base.spectrum_count = command.base.bar_count * 2;
      const double* normalized = variation == 7 ? triangle : hexagon;
      static thread_local double points[12];
      for (std::uint32_t index = 0; index < command.base.bar_count; ++index) {
        points[index * 2] = command.base.x +
            normalized[index * 2] * command.base.width;
        points[index * 2 + 1] = command.base.y +
            normalized[index * 2 + 1] * command.base.height;
      }
      command.base.spectrum = points;
      break;
    }
    case 9:
      command.base.type = PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS;
      command.base.x = width * 0.12F;
      command.base.y = height * 0.24F;
      command.base.width = width * 0.76F;
      command.base.height = height * 0.52F;
      command.base.bar_count = 8;
      command.base.bar_gap = width * 0.0075F;
      command.base.spectrum = levels;
      command.base.spectrum_count = 8;
      break;
    default:
      std::abort();
  }
  return command;
}

}  // namespace plainroot::graphics::test
