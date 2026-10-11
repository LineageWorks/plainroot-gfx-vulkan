#include "../src/text_atlas.hpp"

#include <cassert>
#include <algorithm>
#include <iterator>

int main() {
  plainroot::text::TextAtlas atlas;
  assert(atlas.available());
  plainroot::render::Command command{};
  command.type = PLAINROOT_RENDER_COMMAND_TEXT;
  command.text = "PlainrootDE UI";
  command.font_size = 24.0F;
  std::fill(std::begin(command.color), std::end(command.color), 1.0F);
  command.x = 8.0F;
  command.y = 8.0F;
  std::vector<plainroot::text::TextQuad> first;
  std::vector<plainroot::text::TextQuad> second;
  const auto initial_generation = atlas.generation();
  assert(atlas.layout(command, &first));
  assert(!first.empty());
  const auto populated_generation = atlas.generation();
  assert(populated_generation > initial_generation);
  assert(atlas.layout(command, &second));
  assert(second.size() == first.size());
  assert(atlas.generation() == populated_generation);
  command.text = "Agyp";
  command.y = 24.0F;
  std::vector<plainroot::text::TextQuad> descender_quads;
  assert(atlas.layout(command, &descender_quads));
  assert(!descender_quads.empty());
  for (const auto& quad : descender_quads) {
    assert(quad.y <= command.y);
    assert(quad.y + quad.height > command.y - command.font_size);
  }
  return 0;
}
