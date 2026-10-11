#include "../src/polygon_mesh.hpp"

#include <cmath>
#include <limits>
#include <vector>

namespace {

bool near(float actual, float expected) {
  return std::abs(actual - expected) < 0.0001F;
}

}  // namespace

int main() {
  std::vector<std::array<float, 2>> mesh;
  const std::vector<double> square = {0, 0, 10, 0, 10, 10, 0, 10};
  if (!plainroot::graphics::detail::triangulate_convex_polygon(
          square, 2.0F, 40, 40, &mesh) || mesh.size() != 6)
    return 1;
  const std::array<std::array<float, 2>, 6> expected = {{
      {-1.0F, -1.0F}, {0.0F, -1.0F}, {0.0F, 0.0F},
      {-1.0F, -1.0F}, {0.0F, 0.0F}, {-1.0F, 0.0F}}};
  for (std::size_t index = 0; index < expected.size(); ++index)
    if (!near(mesh[index][0], expected[index][0]) ||
        !near(mesh[index][1], expected[index][1]))
      return 2;

  const std::vector<double> triangle = {5, 4, 17, 8, 9, 20};
  if (!plainroot::graphics::detail::triangulate_convex_polygon(
          triangle, 1.0F, 100, 100, &mesh) || mesh.size() != 3)
    return 3;

  const std::vector<double> malformed = {0, 0, 1, 1, 2};
  if (plainroot::graphics::detail::triangulate_convex_polygon(
          malformed, 1.0F, 100, 100, &mesh))
    return 4;
  const std::vector<double> non_finite = {
      0, 0, std::numeric_limits<double>::infinity(), 0, 1, 1};
  if (plainroot::graphics::detail::triangulate_convex_polygon(
          non_finite, 1.0F, 100, 100, &mesh))
    return 5;
  return 0;
}
