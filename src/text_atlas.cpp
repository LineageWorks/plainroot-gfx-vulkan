#include "text_atlas.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb-ft.h>
#include <hb.h>

#include <algorithm>
#include <filesystem>

namespace lattice::text {

TextAtlas::TextAtlas()
    : pixels_(static_cast<std::size_t>(width) * height * 4, 0) {
  FT_Library library = nullptr;
  if (FT_Init_FreeType(&library) != 0) return;
  library_ = library;
  configure({}, nullptr);
}

TextAtlas::~TextAtlas() {
  release_faces();
  if (library_ != nullptr) FT_Done_FreeType(static_cast<FT_Library>(library_));
}

void TextAtlas::release_faces() {
  for (auto& font : faces_) {
    if (font.hb_font != nullptr)
      hb_font_destroy(static_cast<hb_font_t*>(font.hb_font));
    if (font.face != nullptr) FT_Done_Face(static_cast<FT_Face>(font.face));
  }
  faces_.clear();
}

bool TextAtlas::configure(const std::vector<std::string>& font_paths,
                          std::string* error) {
  if (library_ == nullptr) {
    if (error != nullptr) *error = "FreeType is not available";
    return false;
  }
  release_faces();
  glyphs_.clear();
  std::fill(pixels_.begin(), pixels_.end(), 0);
  pack_x_ = 1;
  pack_y_ = 1;
  pack_row_height_ = 0;
  ++generation_;

  std::vector<std::string> candidates = font_paths;
  if (candidates.empty()) {
    candidates = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSerif.ttf",
    };
  }
  for (const auto& path : candidates) {
    FT_Face face = nullptr;
    if (!std::filesystem::exists(path) ||
        FT_New_Face(static_cast<FT_Library>(library_), path.c_str(), 0, &face) != 0)
      continue;
    hb_font_t* hb_font = hb_ft_font_create(face, nullptr);
    if (hb_font == nullptr) {
      FT_Done_Face(face);
      continue;
    }
    faces_.push_back({face, hb_font});
  }
  if (faces_.empty()) {
    if (error != nullptr) *error = "unable to load any configured font";
    return false;
  }
  return true;
}

bool TextAtlas::ensure_glyph(std::uint32_t size, std::uint32_t face_index,
                             std::uint32_t glyph_id,
                             Glyph* result) {
  const auto key = (static_cast<std::uint64_t>(size) << 48) |
                   (static_cast<std::uint64_t>(face_index) << 32) | glyph_id;
  const auto found = glyphs_.find(key);
  if (found != glyphs_.end()) {
    *result = found->second;
    return true;
  }
  if (face_index >= faces_.size()) return false;
  auto* face = static_cast<FT_Face>(faces_[face_index].face);
  if (FT_Set_Pixel_Sizes(face, 0, size) != 0 ||
      FT_Load_Glyph(face, glyph_id, FT_LOAD_RENDER) != 0)
    return false;
  const auto& bitmap = face->glyph->bitmap;
  if (bitmap.width + 2 > width || bitmap.rows + 2 > height) return false;
  if (pack_x_ + bitmap.width + 1 > width) {
    pack_x_ = 1;
    pack_y_ += pack_row_height_ + 1;
    pack_row_height_ = 0;
  }
  if (pack_y_ + bitmap.rows + 1 > height) return false;
  Glyph glyph;
  glyph.left = face->glyph->bitmap_left;
  glyph.top = face->glyph->bitmap_top;
  glyph.width = bitmap.width;
  glyph.rows = bitmap.rows;
  glyph.u0 = static_cast<float>(pack_x_) / width;
  glyph.v0 = static_cast<float>(pack_y_) / height;
  glyph.u1 = static_cast<float>(pack_x_ + bitmap.width) / width;
  glyph.v1 = static_cast<float>(pack_y_ + bitmap.rows) / height;
  for (unsigned int row = 0; row < bitmap.rows; ++row) {
    const auto* source = bitmap.buffer + row * bitmap.pitch;
    auto* target = pixels_.data() +
                   (static_cast<std::size_t>(pack_y_ + row) * width + pack_x_) * 4;
    for (unsigned int column = 0; column < bitmap.width; ++column) {
      target[column * 4 + 0] = 255;
      target[column * 4 + 1] = 255;
      target[column * 4 + 2] = 255;
      target[column * 4 + 3] = source[column];
    }
  }
  pack_x_ += bitmap.width + 1;
  pack_row_height_ = std::max(pack_row_height_, bitmap.rows);
  ++generation_;
  *result = glyph;
  glyphs_.emplace(key, glyph);
  return true;
}

bool TextAtlas::layout(const render::Command& command,
                       std::vector<TextQuad>* quads) {
  const std::string_view text = command.text != nullptr ? command.text : "";
  if (!available() || quads == nullptr || text.empty() ||
      command.font_size < 1.0F || command.font_size > 512.0F)
    return false;
  const auto size = static_cast<std::uint32_t>(command.font_size);
  float pen_x = command.x;
  struct CodepointRun {
    std::size_t byte_start = 0;
    std::size_t byte_end = 0;
    std::uint32_t face_index = 0;
  };
  std::vector<CodepointRun> runs;
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  std::size_t offset = 0;
  while (offset < text.size()) {
    const std::size_t start = offset;
    std::uint32_t codepoint = bytes[offset++];
    if (codepoint >= 0xC0 && codepoint < 0xE0 && offset < text.size()) {
      const auto continuation = bytes[offset++];
      codepoint = ((codepoint & 0x1F) << 6) | (continuation & 0x3F);
    } else if (codepoint >= 0xE0 && codepoint < 0xF0 &&
               offset + 1 < text.size()) {
      const auto continuation_one = bytes[offset++];
      const auto continuation_two = bytes[offset++];
      codepoint = ((codepoint & 0x0F) << 12) |
                  ((continuation_one & 0x3F) << 6) |
                  (continuation_two & 0x3F);
    } else if (codepoint >= 0xF0 && codepoint < 0xF8 &&
               offset + 2 < text.size()) {
      const auto continuation_one = bytes[offset++];
      const auto continuation_two = bytes[offset++];
      const auto continuation_three = bytes[offset++];
      codepoint = ((codepoint & 0x07) << 18) |
                  ((continuation_one & 0x3F) << 12) |
                  ((continuation_two & 0x3F) << 6) |
                  (continuation_three & 0x3F);
    }
    std::uint32_t face_index = 0;
    for (std::uint32_t index = 0; index < faces_.size(); ++index) {
      if (FT_Get_Char_Index(static_cast<FT_Face>(faces_[index].face), codepoint) != 0) {
        face_index = index;
        break;
      }
    }
    if (!runs.empty() && runs.back().face_index == face_index)
      runs.back().byte_end = offset;
    else
      runs.push_back({start, offset, face_index});
  }

  for (const auto& run : runs) {
    auto* hb_font = static_cast<hb_font_t*>(faces_[run.face_index].hb_font);
    hb_font_set_scale(hb_font, static_cast<int>(size * 64),
                      static_cast<int>(size * 64));
    hb_buffer_t* buffer = hb_buffer_create();
    hb_buffer_add_utf8(buffer, text.data(),
                       static_cast<int>(text.size()),
                       static_cast<unsigned int>(run.byte_start),
                       static_cast<int>(run.byte_end - run.byte_start));
    hb_buffer_guess_segment_properties(buffer);
    hb_shape(hb_font, buffer, nullptr, 0);
    const auto* infos = hb_buffer_get_glyph_infos(buffer, nullptr);
    const auto* positions = hb_buffer_get_glyph_positions(buffer, nullptr);
    const auto glyph_count = hb_buffer_get_length(buffer);
    for (unsigned int index = 0; index < glyph_count; ++index) {
      Glyph glyph;
      if (!ensure_glyph(size, run.face_index, infos[index].codepoint, &glyph)) {
        hb_buffer_destroy(buffer);
        quads->clear();
        return false;
      }
      if (glyph.width != 0 && glyph.rows != 0) {
        TextQuad quad;
        quad.x = pen_x + glyph.left + positions[index].x_offset / 64.0F;
        // Text commands place y on the baseline. FreeType's bitmap_top is
        // the distance from that baseline to the top of the glyph bitmap.
        quad.y = command.y - glyph.top + positions[index].y_offset / 64.0F;
        quad.width = static_cast<float>(glyph.width);
        quad.height = static_cast<float>(glyph.rows);
        quad.uv = {glyph.u0, glyph.v0, glyph.u1, glyph.v1};
        std::copy(std::begin(command.color), std::end(command.color),
                  quad.color.begin());
        quad.has_clip = command.has_clip;
        quad.clip_x = command.clip_x;
        quad.clip_y = command.clip_y;
        quad.clip_width = command.clip_width;
        quad.clip_height = command.clip_height;
        quads->push_back(quad);
      }
      pen_x += positions[index].x_advance / 64.0F;
    }
    hb_buffer_destroy(buffer);
  }
  return true;
}

}  // namespace lattice::text
