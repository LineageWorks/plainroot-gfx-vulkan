#include "../src/solid_shape.hpp"

#include <array>
#include <cmath>
#include <vector>

namespace {

bool near(float actual, float expected) {
  return std::abs(actual - expected) < 0.0001F;
}

plainroot_render_command_v1 command_for(uint32_t type) {
  plainroot_render_command_v1 command{};
  command.struct_size = sizeof(command);
  command.type = type;
  command.x = 10.0F;
  command.y = 20.0F;
  command.width = 30.0F;
  command.height = 40.0F;
  command.corner_radius = 8.0F;
  command.color[0] = 0.1F;
  command.color[1] = 0.2F;
  command.color[2] = 0.3F;
  command.color[3] = 0.4F;
  return command;
}

bool color_is(const plainroot::graphics::detail::SolidShapePushConstants& push) {
  return near(push[16], 0.1F) && near(push[17], 0.2F) &&
         near(push[18], 0.3F) && near(push[19], 0.4F);
}

}  // namespace

int main() {
  const float no_gradient[4] = {};
  const std::vector<double> no_stops;
  auto rectangle = command_for(PLAINROOT_RENDER_COMMAND_RECTANGLE);
  auto push = plainroot::graphics::detail::make_solid_shape_push_constants(
      rectangle, no_stops, no_gradient, 100, 200);
  if (!near(push[0], -0.8F) || !near(push[1], -0.8F) ||
      !near(push[2], 0.6F) || !near(push[3], 0.4F) ||
      !near(push[4], 8.0F / 30.0F) || !near(push[5], 0.2F) ||
      !near(push[6], 0.0F) || !near(push[7], 0.0F) || !color_is(push))
    return 1;

  auto ellipse = command_for(PLAINROOT_RENDER_COMMAND_ELLIPSE);
  push = plainroot::graphics::detail::make_solid_shape_push_constants(
      ellipse, no_stops, no_gradient, 100, 200);
  if (!near(push[6], 1.0F) || !near(push[7], 0.0F) || !color_is(push))
    return 2;

  const float linear_points[] = {0.1F, 0.2F, 0.9F, 0.8F};
  const float radial_points[] = {0.5F, 0.5F, 0.75F, 0.5F};
  const std::vector<double> stops = {
      0.0, 1.0, 0.0, 0.0, 1.0,
      1.0, 0.0, 0.0, 1.0, 0.5};
  auto gradient_rectangle =
      command_for(PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE);
  gradient_rectangle.bar_channel = 1;
  gradient_rectangle.bar_count = 2;
  push = plainroot::graphics::detail::make_solid_shape_push_constants(
      gradient_rectangle, stops, linear_points, 100, 200);
  if (!near(push[6], 0.0F) || !near(push[7], 1.0F) ||
      !near(push[8], 0.1F) || !near(push[11], 0.8F) ||
      !near(push[12], 0.0F) || !near(push[13], 1.0F) ||
      !near(push[16], 1.0F) || !near(push[18], 0.0F) ||
      !near(push[20], 0.0F) || !near(push[22], 1.0F) ||
      !near(push[23], 0.5F))
    return 3;

  auto gradient_ellipse =
      command_for(PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE);
  gradient_ellipse.bar_channel = 2;
  gradient_ellipse.bar_count = 2;
  push = plainroot::graphics::detail::make_solid_shape_push_constants(
      gradient_ellipse, stops, radial_points, 100, 200);
  if (!near(push[6], 1.0F) || !near(push[7], 2.0F) ||
      !near(push[8], 0.5F) || !near(push[10], 0.75F) ||
      !near(push[12], 0.0F) || !near(push[13], 1.0F))
    return 4;

  const double levels[] = {0.0, 0.5, 1.0};
  auto spectrum = command_for(PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS);
  spectrum.x = 5.0F;
  spectrum.y = 10.0F;
  spectrum.width = 100.0F;
  spectrum.height = 20.0F;
  spectrum.bar_count = 3;
  spectrum.bar_gap = 5.0F;
  spectrum.spectrum = levels;
  spectrum.spectrum_count = 3;
  std::vector<plainroot_render_command_v1> bars;
  if (!plainroot::graphics::detail::make_spectrum_bar_commands(
          spectrum, 2.0F, &bars) || bars.size() != 3)
    return 5;
  if (!near(bars[0].x, 5.0F) || !near(bars[1].x, 40.0F) ||
      !near(bars[2].x, 75.0F) || !near(bars[0].height, 6.0F) ||
      !near(bars[1].height, 10.0F) || !near(bars[2].height, 20.0F) ||
      !near(bars[0].y, 24.0F) || !near(bars[1].y, 20.0F) ||
      !near(bars[2].y, 10.0F) || bars[0].type != PLAINROOT_RENDER_COMMAND_RECTANGLE ||
      !near(bars[0].color[0], 0.018F) || !near(bars[2].color[0], 0.09F))
    return 6;
  const auto retained_bars = bars;
  if (plainroot::graphics::detail::make_spectrum_bar_commands(
          spectrum, 0.0F, &bars) || bars.size() != retained_bars.size() ||
      bars[0].x != retained_bars[0].x ||
      plainroot::graphics::detail::make_spectrum_bar_commands(
          rectangle, 1.0F, &bars) || bars.size() != retained_bars.size())
    return 7;
  const double clamped_levels[] = {-3.0, 0.5, 4.0};
  spectrum.spectrum = clamped_levels;
  if (!plainroot::graphics::detail::make_spectrum_bar_commands(
          spectrum, 1.0F, &bars) || bars.size() != 3 ||
      !near(bars.front().height, 3.0F) ||
      !near(bars.back().height, spectrum.height))
    return 8;
  return 0;
}
