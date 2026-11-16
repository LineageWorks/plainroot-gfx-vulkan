#include "../src/text_atlas.hpp"

#include <cassert>
#include <algorithm>
#include <iterator>
#include <string>

int main() {
  plainroot::text::TextAtlas dirty_atlas;
  assert(dirty_atlas.available());
  auto dirty_region = dirty_atlas.page_dirty_region(0);
  assert(dirty_region.x == 0 && dirty_region.y == 0);
  assert(dirty_region.width == plainroot::text::TextAtlas::width);
  assert(dirty_region.height == plainroot::text::TextAtlas::height);
  const auto initial_revision = dirty_atlas.page_revision(0);
  dirty_atlas.mark_page_uploaded(0, initial_revision);
  assert(dirty_atlas.dirty_pages().empty());
  assert(dirty_atlas.page_dirty_region(0).empty());

  plainroot::render::Command dirty_command{};
  dirty_command.type = PLAINROOT_RENDER_COMMAND_TEXT;
  dirty_command.text = "A";
  dirty_command.font_size = 24.0F;
  std::vector<plainroot::text::TextQuad> dirty_quads;
  assert(dirty_atlas.layout(dirty_command, &dirty_quads));
  assert(!dirty_quads.empty());
  const auto first_glyph_region = dirty_atlas.page_dirty_region(0);
  assert(!first_glyph_region.empty());
  assert(static_cast<std::uint64_t>(first_glyph_region.width) *
             first_glyph_region.height <
         static_cast<std::uint64_t>(plainroot::text::TextAtlas::width) *
             plainroot::text::TextAtlas::height);
  const auto first_glyph_revision = dirty_atlas.page_revision(0);

  dirty_command.text = "B";
  assert(dirty_atlas.layout(dirty_command, &dirty_quads));
  const auto coalesced_region = dirty_atlas.page_dirty_region(0);
  assert(coalesced_region.x <= first_glyph_region.x);
  assert(coalesced_region.y <= first_glyph_region.y);
  assert(static_cast<std::uint64_t>(coalesced_region.x) +
             coalesced_region.width >=
         static_cast<std::uint64_t>(first_glyph_region.x) +
             first_glyph_region.width);
  assert(static_cast<std::uint64_t>(coalesced_region.y) +
             coalesced_region.height >=
         static_cast<std::uint64_t>(first_glyph_region.y) +
             first_glyph_region.height);
  dirty_atlas.mark_page_uploaded(0, first_glyph_revision);
  assert(!dirty_atlas.dirty_pages().empty());
  assert(!dirty_atlas.page_dirty_region(0).empty());
  dirty_atlas.mark_page_uploaded(0, dirty_atlas.page_revision(0));
  assert(dirty_atlas.dirty_pages().empty());
  assert(dirty_atlas.page_dirty_region(0).empty());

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

  plainroot::text::TextAtlas bounded_atlas(48, 48, 2);
  assert(bounded_atlas.available());
  command.font_size = 24.0F;
  std::vector<plainroot::text::TextQuad> original_glyph;
  std::string retained_character;
  std::string exhausted_character;
  bool saw_second_page = false;
  bool rejected_at_capacity = false;
  for (char character = '!'; character <= '~'; ++character) {
    const std::string glyph_text(1, character);
    command.text = glyph_text.c_str();
    std::vector<plainroot::text::TextQuad> glyph_quads;
    if (!bounded_atlas.layout(command, &glyph_quads)) {
      exhausted_character = glyph_text;
      rejected_at_capacity = true;
      break;
    }
    for (const auto& quad : glyph_quads)
      saw_second_page = saw_second_page || quad.atlas_page == 1;
    if (original_glyph.empty()) {
      retained_character = glyph_text;
      original_glyph = glyph_quads;
    }
  }
  assert(bounded_atlas.page_count() == 2);
  assert(saw_second_page);
  assert(rejected_at_capacity);
  assert(!original_glyph.empty());

  const auto generation_after_rejection = bounded_atlas.generation();
  command.text = retained_character.c_str();
  std::vector<plainroot::text::TextQuad> retained_glyph;
  assert(bounded_atlas.layout(command, &retained_glyph));
  assert(retained_glyph.size() == original_glyph.size());
  for (std::size_t index = 0; index < retained_glyph.size(); ++index) {
    assert(retained_glyph[index].atlas_page == original_glyph[index].atlas_page);
    assert(retained_glyph[index].uv == original_glyph[index].uv);
  }
  assert(bounded_atlas.generation() == generation_after_rejection);
  command.text = exhausted_character.c_str();
  std::vector<plainroot::text::TextQuad> rejected_quads;
  assert(!bounded_atlas.layout(command, &rejected_quads));
  assert(rejected_quads.empty());
  assert(bounded_atlas.generation() == generation_after_rejection);
  return 0;
}
