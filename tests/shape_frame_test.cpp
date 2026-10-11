#include "../src/polygon_mesh.hpp"
#include "../src/solid_shape.hpp"
#include "shape_test_commands.hpp"

#include <plainroot/gfx/vulkan.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

void verify_backend_setup(const plainroot_render_command_v2& command) {
  if (command.base.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON) {
    std::vector<double> points(command.base.spectrum,
                               command.base.spectrum + command.base.spectrum_count);
    std::vector<std::array<float, 2>> mesh;
    assert(plainroot::graphics::detail::triangulate_convex_polygon(
        points, 1.0F, 1600, 1000, &mesh));
    assert(mesh.size() == (command.base.bar_count - 2) * 3);
  } else if (command.base.type == PLAINROOT_RENDER_COMMAND_SPECTRUM_BARS) {
    std::vector<plainroot_render_command_v1> bars;
    assert(plainroot::graphics::detail::make_spectrum_bar_commands(
        command.base, 1.0F, &bars));
    assert(bars.size() == command.base.bar_count);
  } else {
    std::vector<double> stops;
    if (command.base.spectrum != nullptr)
      stops.assign(command.base.spectrum,
                   command.base.spectrum + command.base.spectrum_count);
    const auto push = plainroot::graphics::detail::make_solid_shape_push_constants(
        command.base, stops, command.uv, 1600, 1000);
    const bool ellipse = command.base.type == PLAINROOT_RENDER_COMMAND_ELLIPSE ||
                         command.base.type == PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE;
    assert(push[6] == (ellipse ? 1.0F : 0.0F));
  }
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  const auto variation = static_cast<std::size_t>(std::strtoul(argv[1], nullptr, 10));
  assert(variation < plainroot::graphics::test::kShapeVariationCount);

  std::unique_ptr<plainroot_render_command_list_v2,
                  decltype(&plainroot_render_command_list_v2_destroy)> commands(
      plainroot_render_command_list_v2_create(),
      plainroot_render_command_list_v2_destroy);
  assert(commands != nullptr);
  const auto source =
      plainroot::graphics::test::command_for_shape_variation(variation);
  assert(plainroot_render_command_list_v2_emit(commands.get(), &source));

  plainroot_gfx_vulkan_frame_v2 frame{};
  frame.struct_size = sizeof(frame);
  frame.target_id = 1;
  frame.target_generation = 1;
  frame.scale = 1.0F;
  frame.commands = commands.get();
  assert(frame.commands == commands.get());
  assert(plainroot_render_command_list_v2_count(frame.commands) == 1);

  plainroot_render_command_v2 copied{};
  copied.struct_size = sizeof(copied);
  copied.base.struct_size = sizeof(copied.base);
  assert(plainroot_render_command_list_v2_get(frame.commands, 0, &copied));
  assert(plainroot_render_command_v2_validate(&copied));
  assert(copied.base.type == source.base.type);
  verify_backend_setup(copied);
  return 0;
}
