#include "../src/polygon_mesh.hpp"
#include "../src/solid_shape.hpp"

#include <lattice/gfx/vulkan.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

constexpr std::size_t kVariationCount = 10;

lattice_render_command_v2 command_for(std::size_t variation) {
  lattice_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.x = 200.0F;
  command.base.y = 100.0F;
  command.base.width = 1200.0F;
  command.base.height = 800.0F;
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
  static constexpr double triangle[] = {800, 140, 1340, 836, 260, 836};
  static constexpr double hexagon[] = {800, 116, 1304, 300, 1304, 676,
                                       800, 884, 296, 676, 296, 300};
  switch (variation) {
    case 0:
      command.base.type = LATTICE_RENDER_COMMAND_RECTANGLE;
      break;
    case 1:
      command.base.type = LATTICE_RENDER_COMMAND_RECTANGLE;
      command.base.corner_radius = 100.0F;
      break;
    case 2:
      command.base.type = LATTICE_RENDER_COMMAND_ELLIPSE;
      break;
    case 3:
    case 4:
    case 5:
    case 6: {
      command.base.type = variation < 5
                              ? LATTICE_RENDER_COMMAND_GRADIENT_RECTANGLE
                              : LATTICE_RENDER_COMMAND_GRADIENT_ELLIPSE;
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
    case 8:
      command.base.type = LATTICE_RENDER_COMMAND_CONVEX_POLYGON;
      command.base.bar_count = variation == 7 ? 3U : 6U;
      command.base.spectrum = variation == 7 ? triangle : hexagon;
      command.base.spectrum_count = command.base.bar_count * 2;
      break;
    case 9:
      command.base.type = LATTICE_RENDER_COMMAND_SPECTRUM_BARS;
      command.base.bar_count = 8;
      command.base.bar_gap = 12.0F;
      command.base.spectrum = levels;
      command.base.spectrum_count = 8;
      break;
    default:
      std::abort();
  }
  return command;
}

void verify_backend_setup(const lattice_render_command_v2& command) {
  if (command.base.type == LATTICE_RENDER_COMMAND_CONVEX_POLYGON) {
    std::vector<double> points(command.base.spectrum,
                               command.base.spectrum + command.base.spectrum_count);
    std::vector<std::array<float, 2>> mesh;
    assert(lattice::graphics::detail::triangulate_convex_polygon(
        points, 1.0F, 1600, 1000, &mesh));
    assert(mesh.size() == (command.base.bar_count - 2) * 3);
  } else if (command.base.type == LATTICE_RENDER_COMMAND_SPECTRUM_BARS) {
    std::vector<lattice_render_command_v1> bars;
    assert(lattice::graphics::detail::make_spectrum_bar_commands(
        command.base, 1.0F, &bars));
    assert(bars.size() == command.base.bar_count);
  } else {
    std::vector<double> stops;
    if (command.base.spectrum != nullptr)
      stops.assign(command.base.spectrum,
                   command.base.spectrum + command.base.spectrum_count);
    const auto push = lattice::graphics::detail::make_solid_shape_push_constants(
        command.base, stops, command.uv, 1600, 1000);
    const bool ellipse = command.base.type == LATTICE_RENDER_COMMAND_ELLIPSE ||
                         command.base.type == LATTICE_RENDER_COMMAND_GRADIENT_ELLIPSE;
    assert(push[6] == (ellipse ? 1.0F : 0.0F));
  }
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  const auto variation = static_cast<std::size_t>(std::strtoul(argv[1], nullptr, 10));
  assert(variation < kVariationCount);

  std::unique_ptr<lattice_render_command_list_v2,
                  decltype(&lattice_render_command_list_v2_destroy)> commands(
      lattice_render_command_list_v2_create(),
      lattice_render_command_list_v2_destroy);
  assert(commands != nullptr);
  const auto source = command_for(variation);
  assert(lattice_render_command_list_v2_emit(commands.get(), &source));

  lattice_gfx_vulkan_frame_v2 frame{};
  frame.struct_size = sizeof(frame);
  frame.target_id = 1;
  frame.target_generation = 1;
  frame.scale = 1.0F;
  frame.commands = commands.get();
  assert(frame.commands == commands.get());
  assert(lattice_render_command_list_v2_count(frame.commands) == 1);

  lattice_render_command_v2 copied{};
  copied.struct_size = sizeof(copied);
  copied.base.struct_size = sizeof(copied.base);
  assert(lattice_render_command_list_v2_get(frame.commands, 0, &copied));
  assert(lattice_render_command_v2_validate(&copied));
  assert(copied.base.type == source.base.type);
  verify_backend_setup(copied);
  return 0;
}
