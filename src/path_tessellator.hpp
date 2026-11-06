#pragma once

#include <plainroot/render/render.h>

#include <array>
#include <string>
#include <vector>

namespace plainroot::graphics::detail {

using PathVertex = std::array<float, 2>;

// Tessellates a validated, output-scaled render path into pixel-space
// triangles. The path coordinates in the command are local to base.x/base.y.
bool tessellate_path(const plainroot_render_command_v2& command,
                     std::vector<PathVertex>* triangles,
                     std::string* error);

}  // namespace plainroot::graphics::detail
