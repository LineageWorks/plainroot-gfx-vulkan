#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace plainroot::graphics::detail {

inline bool triangulate_convex_polygon(const std::vector<double>& points,
                                       float scale, std::uint32_t width,
                                       std::uint32_t height,
                                       std::vector<std::array<float, 2>>* mesh) {
  if (mesh == nullptr || points.size() < 6 || points.size() % 2 != 0 ||
      points.size() > 128 || width == 0 || height == 0 ||
      !std::isfinite(scale) || scale <= 0.0F)
    return false;
  for (const auto coordinate : points)
    if (!std::isfinite(coordinate)) return false;

  std::vector<std::array<float, 2>> replacement;
  replacement.reserve((points.size() / 2 - 2) * 3);
  const auto append_vertex = [&](std::size_t point) {
    replacement.push_back({
        2.0F * static_cast<float>(points[point * 2] * scale) /
                static_cast<float>(width) - 1.0F,
        2.0F * static_cast<float>(points[point * 2 + 1] * scale) /
                static_cast<float>(height) - 1.0F});
  };
  for (std::size_t index = 1; index + 1 < points.size() / 2; ++index) {
    append_vertex(0);
    append_vertex(index);
    append_vertex(index + 1);
  }
  mesh->swap(replacement);
  return true;
}

}  // namespace plainroot::graphics::detail
