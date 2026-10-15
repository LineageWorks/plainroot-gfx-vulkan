#pragma once

#include <plainroot/render/render.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace plainroot::graphics::detail {

using SolidShapePushConstants = std::array<float, 32>;

inline SolidShapePushConstants make_solid_shape_push_constants(
    const plainroot_render_command_v1& command,
    const std::vector<double>& gradient_stops, const float command_parameters[4],
    std::uint32_t target_width, std::uint32_t target_height) {
  SolidShapePushConstants values{};
  values[0] = 2.0F * command.x / static_cast<float>(target_width) - 1.0F;
  values[1] = 2.0F * command.y / static_cast<float>(target_height) - 1.0F;
  values[2] = 2.0F * command.width / static_cast<float>(target_width);
  values[3] = 2.0F * command.height / static_cast<float>(target_height);
  const float radius = command.type == PLAINROOT_RENDER_COMMAND_ARC
      ? command.corner_radius
      : std::min(command.corner_radius,
                 0.5F * std::min(command.width, command.height));
  values[4] = command.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE
                  ? (command.height > 0.0F
                         ? command.corner_radius / command.height
                         : 0.0F)
              : command.width > 0.0F ? radius / command.width : 0.0F;
  values[5] = command.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE
                  ? (command.height > 0.0F
                         ? command.width / command.height
                         : 0.0F)
              : command.height > 0.0F ? radius / command.height : 0.0F;
  values[6] = command.type == PLAINROOT_RENDER_COMMAND_ELLIPSE ||
                      command.type == PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE
                  ? 1.0F
              : command.type == PLAINROOT_RENDER_COMMAND_ARC ? 2.0F
              : command.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE ? 4.0F
                                                                    : 0.0F;
  values[7] = command.type == PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE ||
                      command.type == PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE
                  ? static_cast<float>(command.bar_channel)
              : command.type == PLAINROOT_RENDER_COMMAND_ARC &&
                        command.bar_gap > 0.0F
                  ? std::max(
                        1.0F,
                        std::round(
                            6.28318530718F *
                            (1.0F - command.corner_radius / command.width -
                             2.0F * command_parameters[2] / command.width) *
                            (command.width * 0.5F) / command.bar_gap))
              : command.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE
                  ? command_parameters[3]
                  : 0.0F;
  std::copy(command_parameters, command_parameters + 4, values.begin() + 8);
  if (command.type == PLAINROOT_RENDER_COMMAND_ARC &&
      command_parameters[2] > 0.0F) {
    values[10] = 2.0F * command_parameters[2] / command.width;
    values[11] = command_parameters[3];
  } else if (command.type == PLAINROOT_RENDER_COMMAND_WAVY_LINE) {
    values[8] = 2.0F * command_parameters[0] / command.height;
    values[9] = (command.width - command.corner_radius) / command.bar_gap;
    values[10] = command_parameters[1];
    values[11] = command_parameters[2];
  }
  for (std::uint32_t stop = 0; stop < 4; ++stop) {
    values[12 + stop] = stop == 0 ? 0.0F : 1.0F;
    std::copy(std::begin(command.color), std::end(command.color),
              values.begin() + 16 + stop * 4);
  }
  if (values[7] != 0.0F && command.bar_count >= 2 && command.bar_count <= 4 &&
      gradient_stops.size() >= command.bar_count * 5) {
    for (std::uint32_t stop = 0; stop < command.bar_count; ++stop) {
      const auto offset = static_cast<std::size_t>(stop) * 5;
      values[12 + stop] = static_cast<float>(gradient_stops[offset]);
      for (std::uint32_t component = 0; component < 4; ++component)
        values[16 + stop * 4 + component] = static_cast<float>(
            gradient_stops[offset + component + 1]);
    }
    const auto last = command.bar_count - 1;
    for (std::uint32_t stop = command.bar_count; stop < 4; ++stop) {
      values[12 + stop] = 1.0F;
      std::copy(values.begin() + 16 + last * 4,
                values.begin() + 20 + last * 4,
                values.begin() + 16 + stop * 4);
    }
  }
  return values;
}

inline bool make_spectrum_bar_commands(
    const plainroot_render_command_v1& command, float content_scale,
    std::vector<plainroot_render_command_v1>* bars) {
  if (bars == nullptr || command.type != PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS ||
      command.bar_count == 0 || command.spectrum == nullptr ||
      command.spectrum_count < command.bar_count ||
      !std::isfinite(content_scale) || content_scale <= 0.0F)
    return false;
  const float usable_width = command.width - command.bar_gap *
      static_cast<float>(command.bar_count - 1);
  const float bar_width = usable_width / static_cast<float>(command.bar_count);
  if (!std::isfinite(bar_width) || bar_width <= 0.0F) return false;

  std::vector<plainroot_render_command_v1> replacement;
  replacement.reserve(command.bar_count);
  for (std::uint32_t index = 0; index < command.bar_count; ++index) {
    const double value = std::clamp(command.spectrum[index], 0.0, 1.0);
    auto bar = command;
    bar.type = PLAINROOT_RENDER_COMMAND_RECTANGLE;
    bar.bar_count = 0;
    bar.spectrum = nullptr;
    bar.spectrum_count = 0;
    // Modulate the source color from deep blue at silence toward cyan at peak.
    bar.color[0] *= 0.18F + 0.72F * static_cast<float>(value);
    bar.color[1] *= 0.35F + 0.45F * static_cast<float>(value);
    bar.color[2] *= 1.0F - static_cast<float>(value);
    bar.x = command.x + static_cast<float>(index) *
                              (bar_width + command.bar_gap);
    bar.height = std::max(3.0F * content_scale,
                          command.height * static_cast<float>(value));
    bar.y = command.y + command.height - bar.height;
    bar.width = bar_width;
    replacement.push_back(bar);
  }
  bars->swap(replacement);
  return true;
}

}  // namespace plainroot::graphics::detail
