#include "path_tessellator.hpp"

#include <plainroot/render/commands.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace {

using plainroot::render::PathSegment;
using plainroot::render::PathVerb;

plainroot_render_command_v1 common() {
  plainroot_render_command_v1 command{};
  command.struct_size = sizeof(command);
  command.width = 20.0F;
  command.height = 20.0F;
  command.color[0] = 1.0F;
  command.color[3] = 1.0F;
  return command;
}

bool fill(std::span<const PathSegment> segments,
          plainroot_render_path_fill_rule_v2 rule,
          std::vector<plainroot::graphics::detail::PathVertex>* triangles,
          double* area) {
  plainroot_render_command_v2 command{};
  std::vector<double> packed;
  if (!plainroot::render::make_path_fill(common(), segments,
          static_cast<plainroot::render::PathFillRule>(rule), &command,
          packed) || !plainroot_render_command_v2_validate(&command))
    return false;
  std::string error;
  if (!plainroot::graphics::detail::tessellate_path(command, triangles, &error))
    return false;
  *area = 0.0;
  for (std::size_t index = 0; index < triangles->size(); index += 3) {
    const auto& a = (*triangles)[index];
    const auto& b = (*triangles)[index + 1];
    const auto& c = (*triangles)[index + 2];
    *area += std::abs((b[0] - a[0]) * (c[1] - a[1]) -
                      (b[1] - a[1]) * (c[0] - a[0])) * 0.5;
  }
  return true;
}

bool stroke(std::span<const PathSegment> segments,
            plainroot_render_path_cap_v2 cap,
            std::vector<plainroot::graphics::detail::PathVertex>* triangles,
            double* area, double* minimum_x, double* maximum_x,
            float width = 4.0F) {
  plainroot_render_command_v2 command{};
  std::vector<double> packed;
  if (!plainroot::render::make_path_stroke(common(), segments, width,
          plainroot::render::PathJoin::miter,
          static_cast<plainroot::render::PathCap>(cap), 4.0F, &command,
          packed) || !plainroot_render_command_v2_validate(&command))
    return false;
  std::string error;
  if (!plainroot::graphics::detail::tessellate_path(command, triangles, &error))
    return false;
  *area = 0.0;
  *minimum_x = 1000.0;
  *maximum_x = -1000.0;
  for (const auto& vertex : *triangles) {
    *minimum_x = std::min(*minimum_x, static_cast<double>(vertex[0]));
    *maximum_x = std::max(*maximum_x, static_cast<double>(vertex[0]));
  }
  for (std::size_t index = 0; index < triangles->size(); index += 3) {
    const auto& a = (*triangles)[index];
    const auto& b = (*triangles)[index + 1];
    const auto& c = (*triangles)[index + 2];
    *area += std::abs((b[0] - a[0]) * (c[1] - a[1]) -
                      (b[1] - a[1]) * (c[0] - a[0])) * 0.5;
  }
  return true;
}

bool near(double actual, double expected) {
  return std::abs(actual - expected) < 0.1;
}

}  // namespace

int main() {
  std::vector<plainroot::graphics::detail::PathVertex> triangles;
  double area = 0.0;
  const std::array<PathSegment, 7> concave{{
      {.verb = PathVerb::move_to, .coordinates = {0, 0, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {10, 0, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {10, 4, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {4, 4, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {4, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {0, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::close},
  }};
  if (!fill(concave, PLAINROOT_RENDER_PATH_FILL_NONZERO, &triangles, &area) ||
      triangles.empty() || !near(area, 64.0))
    return 1;

  const std::array<PathSegment, 5> bow_tie{{
      {.verb = PathVerb::move_to, .coordinates = {0, 0, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {10, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {0, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {10, 0, 0, 0, 0, 0}},
      {.verb = PathVerb::close},
  }};
  if (!fill(bow_tie, PLAINROOT_RENDER_PATH_FILL_EVEN_ODD,
            &triangles, &area) || !near(area, 50.0))
    return 2;

  const std::array<PathSegment, 10> hole{{
      {.verb = PathVerb::move_to, .coordinates = {0, 0, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {10, 0, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {10, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {0, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::close},
      {.verb = PathVerb::move_to, .coordinates = {3, 3, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {7, 3, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {7, 7, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {3, 7, 0, 0, 0, 0}},
      {.verb = PathVerb::close},
  }};
  if (!fill(hole, PLAINROOT_RENDER_PATH_FILL_EVEN_ODD,
            &triangles, &area) || !near(area, 84.0))
    return 3;
  if (!fill(hole, PLAINROOT_RENDER_PATH_FILL_NONZERO,
            &triangles, &area) || !near(area, 100.0))
    return 4;

  const std::array<PathSegment, 3> curve{{
      {.verb = PathVerb::move_to, .coordinates = {2, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::cubic_to,
       .coordinates = {2, 0, 18, 0, 18, 10}},
      {.verb = PathVerb::line_to, .coordinates = {2, 10, 0, 0, 0, 0}},
  }};
  if (!fill(curve, PLAINROOT_RENDER_PATH_FILL_NONZERO,
            &triangles, &area) || triangles.size() < 30 ||
      area < 90.0 || area > 100.0) {
    std::fprintf(stderr, "cubic fill produced %zu vertices and area %.3f\n",
                 triangles.size(), area);
    return 5;
  }

  const std::array<PathSegment, 2> open_line{{
      {.verb = PathVerb::move_to, .coordinates = {5, 10, 0, 0, 0, 0}},
      {.verb = PathVerb::line_to, .coordinates = {15, 10, 0, 0, 0, 0}},
  }};
  double butt_area = 0.0;
  double butt_min = 0.0;
  double butt_max = 0.0;
  if (!stroke(open_line, PLAINROOT_RENDER_PATH_CAP_BUTT, &triangles,
              &butt_area, &butt_min, &butt_max) || !near(butt_area, 40.0) ||
      !near(butt_min, 5.0) || !near(butt_max, 15.0))
    return 6;
  double square_area = 0.0;
  double square_min = 0.0;
  double square_max = 0.0;
  if (!stroke(open_line, PLAINROOT_RENDER_PATH_CAP_SQUARE, &triangles,
              &square_area, &square_min, &square_max) ||
      !near(square_area, 56.0) || !near(square_min, 3.0) ||
      !near(square_max, 17.0))
    return 7;
  double round_area = 0.0;
  double round_min = 0.0;
  double round_max = 0.0;
  if (!stroke(open_line, PLAINROOT_RENDER_PATH_CAP_ROUND, &triangles,
              &round_area, &round_min, &round_max) ||
      round_area < 50.0 || round_area > 54.0 || !near(round_min, 3.0) ||
      !near(round_max, 17.0)) {
    std::fprintf(stderr,
                 "round cap area %.3f (square %.3f), bounds %.3f..%.3f\n",
                 round_area, square_area, round_min, round_max);
    return 8;
  }

  // Independent subpaths are common in compound paths. Check their thin stroke
  // bounds and area while the tessellator skips exact intersection work for
  // edge pairs whose bounds cannot overlap.
  std::vector<PathSegment> separate_lines;
  separate_lines.reserve(128);
  constexpr std::size_t line_count = 64;
  for (std::size_t index = 0; index < line_count; ++index) {
    const double y = 1.0 + 18.0 * static_cast<double>(index) /
                               static_cast<double>(line_count - 1);
    separate_lines.push_back(
        {.verb = PathVerb::move_to, .coordinates = {1.0, y, 0, 0, 0, 0}});
    separate_lines.push_back(
        {.verb = PathVerb::line_to, .coordinates = {19.0, y, 0, 0, 0, 0}});
  }
  double separate_area = 0.0;
  double separate_min = 0.0;
  double separate_max = 0.0;
  if (!stroke(separate_lines, PLAINROOT_RENDER_PATH_CAP_BUTT, &triangles,
              &separate_area, &separate_min, &separate_max, 0.1F) ||
      !near(separate_area, 64.0 * 18.0 * 0.1) ||
      !near(separate_min, 1.0) || !near(separate_max, 19.0)) {
    std::fprintf(stderr,
                 "independent strokes produced area %.3f and bounds %.3f..%.3f\n",
                 separate_area, separate_min, separate_max);
    return 9;
  }
  return 0;
}
