#include "text_atlas.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include <hb-ft.h>
#include <hb.h>

#include <plainroot/core/filesystem.hpp>

#include <algorithm>
#include <cmath>
#include <climits>
#include <limits>
#include <new>
#include <utility>

namespace plainroot::text {

namespace {

double set_bitmap_size(FT_Face face, std::uint32_t pixels) {
  if (FT_Set_Pixel_Sizes(face, 0, pixels) == 0) return 1.0;
  if (FT_IS_SCALABLE(face)) return 0.0;
  FT_Int nearest = -1;
  double distance = std::numeric_limits<double>::infinity();
  const double requested = static_cast<double>(pixels) * 64.0;
  for (FT_Int index = 0; index < face->num_fixed_sizes; ++index) {
    const FT_Pos available = face->available_sizes[index].y_ppem;
    if (available <= 0) continue;
    const double difference = std::abs(requested - static_cast<double>(available));
    if (difference < distance) {
      nearest = index;
      distance = difference;
    }
  }
  if (nearest < 0 || FT_Select_Size(face, nearest) != 0) return 0.0;
  return requested / static_cast<double>(face->available_sizes[nearest].y_ppem);
}

const std::uint8_t* bitmap_row(const FT_Bitmap& bitmap, std::size_t pitch,
                                unsigned int row) {
  const auto source_row = bitmap.pitch < 0 ? bitmap.rows - 1U - row : row;
  return bitmap.buffer + source_row * pitch;
}

std::uint8_t bitmap_coverage(const FT_Bitmap& bitmap, const std::uint8_t* row,
                              unsigned int column) {
  switch (bitmap.pixel_mode) {
    case FT_PIXEL_MODE_GRAY:
      return bitmap.num_grays > 1
          ? static_cast<std::uint8_t>(
                static_cast<unsigned int>(row[column]) * 255U /
                (bitmap.num_grays - 1U))
          : row[column];
    case FT_PIXEL_MODE_MONO:
      return (row[column / 8U] & (0x80U >> (column % 8U))) ? 255 : 0;
    case FT_PIXEL_MODE_GRAY2:
      return static_cast<std::uint8_t>(
          ((row[column / 4U] >> (6U - 2U * (column % 4U))) & 0x3U) * 85U);
    case FT_PIXEL_MODE_GRAY4:
      return static_cast<std::uint8_t>(
          ((row[column / 2U] >> (column % 2U == 0 ? 4U : 0U)) & 0x0fU) * 17U);
    case FT_PIXEL_MODE_BGRA:
      return row[static_cast<std::size_t>(column) * 4U + 3U];
  }
  return 0;
}

std::uint8_t resampled_coverage(const FT_Bitmap& bitmap, std::size_t pitch,
                                unsigned int x, unsigned int y,
                                unsigned int width, unsigned int height) {
  const auto source_x = static_cast<unsigned int>(
      static_cast<std::uint64_t>(x) * bitmap.width / width);
  const auto source_y = static_cast<unsigned int>(
      static_cast<std::uint64_t>(y) * bitmap.rows / height);
  const auto end_x = std::max(source_x + 1, static_cast<unsigned int>(
      static_cast<std::uint64_t>(x + 1) * bitmap.width / width));
  const auto end_y = std::max(source_y + 1, static_cast<unsigned int>(
      static_cast<std::uint64_t>(y + 1) * bitmap.rows / height));

  std::uint64_t sum = 0;
  for (auto row = source_y; row < end_y; ++row) {
    const auto* source = bitmap_row(bitmap, pitch, row);
    for (auto column = source_x; column < end_x; ++column)
      sum += bitmap_coverage(bitmap, source, column);
  }
  const auto area = static_cast<std::uint64_t>(end_x - source_x) * (end_y - source_y);
  return static_cast<std::uint8_t>((sum + area / 2) / area);
}

}  // namespace

TextAtlas::TextAtlas() : TextAtlas(width, height, max_page_count) {}

TextAtlas::TextAtlas(std::uint32_t page_width, std::uint32_t page_height,
                     std::uint32_t max_pages)
    : page_width_(page_width), page_height_(page_height), max_pages_(max_pages) {
  if (page_width_ < 4 || page_height_ < 4 || max_pages_ == 0 ||
      max_pages_ > max_page_count ||
      page_height_ > std::numeric_limits<std::uint32_t>::max() / max_pages_)
    return;
  pages_.reserve(max_pages_);
  dirty_pages_.reserve(max_pages_);
  if (!create_page()) return;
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
  layout_faces_.clear();
  layout_font_bytes_.clear();
}

bool TextAtlas::configure(const std::vector<std::string>& font_paths,
                          std::string* error) {
  if (library_ == nullptr) {
    if (error != nullptr) *error = "FreeType is not available";
    return false;
  }
  if (pages_.empty()) {
    if (error != nullptr) *error = "text atlas page capacity is unavailable";
    return false;
  }
  release_faces();
  glyphs_.clear();
  pages_.resize(1);
  packing_page_ = 0;
  begin_preparation(0);
  std::fill(pages_.front().pixels.begin(), pages_.front().pixels.end(), 0);
  pages_.front().pack_x = 1;
  pages_.front().pack_y = 1;
  pages_.front().pack_row_height = 0;
  ++pages_.front().revision;
  pages_.front().dirty = true;
  pages_.front().dirty_region = {0, 0, page_width_, page_height_};
  dirty_pages_.assign(1, 0);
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
    plainroot::core::filesystem::Metadata metadata;
    const auto stat_result =
        plainroot::core::filesystem::stat(path, metadata, true);
    FT_Face face = nullptr;
    if (stat_result != PLAINROOT_CORE_FS_OK ||
        metadata.kind != PLAINROOT_CORE_FS_ENTRY_REGULAR_FILE ||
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
    // Runtime plainroot-render text layouts carry their own exact font bytes.
    // Keep renderer initialization independent of machine-installed fonts;
    // legacy string commands report a preparation failure if none are loaded.
    return true;
  }
  return true;
}

const std::vector<std::uint8_t>& TextAtlas::page_pixels(
    std::uint32_t page) const {
  static const std::vector<std::uint8_t> empty;
  if (page >= pages_.size()) return empty;
  return pages_[page].pixels;
}

std::uint64_t TextAtlas::page_revision(std::uint32_t page) const {
  return page < pages_.size() ? pages_[page].revision : 0;
}

TextAtlas::DirtyRegion TextAtlas::page_dirty_region(std::uint32_t page) const {
  return page < pages_.size() ? pages_[page].dirty_region : DirtyRegion{};
}

void TextAtlas::mark_page_uploaded(std::uint32_t page) {
  if (page >= pages_.size() || !pages_[page].dirty) return;
  pages_[page].dirty = false;
  pages_[page].dirty_region = {};
  const auto found = std::find(dirty_pages_.begin(), dirty_pages_.end(), page);
  if (found != dirty_pages_.end()) dirty_pages_.erase(found);
}

void TextAtlas::mark_page_uploaded(std::uint32_t page,
                                   std::uint64_t revision) {
  if (page_revision(page) == revision) mark_page_uploaded(page);
}

void TextAtlas::mark_all_pages_uploaded() {
  for (const auto page : dirty_pages_) {
    if (page < pages_.size()) {
      pages_[page].dirty = false;
      pages_[page].dirty_region = {};
    }
  }
  dirty_pages_.clear();
}

bool TextAtlas::create_page() {
  if (pages_.size() >= max_pages_) return false;
  Page page;
  try {
    page.pixels.assign(static_cast<std::size_t>(page_width_) * page_height_ * 4,
                       0);
    pages_.push_back(std::move(page));
  } catch (const std::bad_alloc&) {
    return false;
  }
  return true;
}

void TextAtlas::use_page(std::uint32_t page) {
  prepared_pages_ |= 1u << page;
  pages_[page].last_use = ++use_sequence_;
}

bool TextAtlas::reclaim_page() {
  std::uint32_t candidate = static_cast<std::uint32_t>(pages_.size());
  const auto protected_pages = retained_pages_ | prepared_pages_;
  for (std::uint32_t index = 0; index < pages_.size(); ++index) {
    if ((protected_pages & (1u << index)) == 0 &&
        (candidate == pages_.size() ||
         pages_[index].last_use < pages_[candidate].last_use))
      candidate = index;
  }
  if (candidate == pages_.size()) return false;
  std::erase_if(glyphs_, [candidate](const auto& entry) {
    return entry.second.width != 0 && entry.second.page == candidate;
  });
  auto& page = pages_[candidate];
  std::fill(page.pixels.begin(), page.pixels.end(), 0);
  page.pack_x = 1;
  page.pack_y = 1;
  page.pack_row_height = 0;
  ++page.revision;
  ++generation_;
  mark_page_dirty(candidate, 0, 0, page_width_, page_height_);
  packing_page_ = candidate;
  return true;
}

void TextAtlas::mark_page_dirty(std::uint32_t page, std::uint32_t x,
                                std::uint32_t y, std::uint32_t width,
                                std::uint32_t height) {
  if (page >= pages_.size() || width == 0 || height == 0) return;
  auto& atlas_page = pages_[page];
  if (!atlas_page.dirty) {
    atlas_page.dirty = true;
    atlas_page.dirty_region = {x, y, width, height};
    dirty_pages_.push_back(page);
    return;
  }

  auto& region = atlas_page.dirty_region;
  const auto left = std::min(region.x, x);
  const auto top = std::min(region.y, y);
  const auto right = std::max(static_cast<std::uint64_t>(region.x) + region.width,
                              static_cast<std::uint64_t>(x) + width);
  const auto bottom = std::max(static_cast<std::uint64_t>(region.y) + region.height,
                               static_cast<std::uint64_t>(y) + height);
  region = {left, top, static_cast<std::uint32_t>(right - left),
            static_cast<std::uint32_t>(bottom - top)};
}

bool TextAtlas::ensure_glyph(std::uint32_t size, std::uint32_t face_index,
                             std::uint32_t glyph_id,
                             Glyph* result) {
  const auto key = (static_cast<std::uint64_t>(size) << 48) |
                   (static_cast<std::uint64_t>(face_index) << 32) | glyph_id;
  const auto found = glyphs_.find(key);
  if (found != glyphs_.end()) {
    *result = found->second;
    if (result->width != 0) use_page(result->page);
    return true;
  }
  if (face_index >= faces_.size()) return false;
  auto* face = static_cast<FT_Face>(faces_[face_index].face);
  const auto bitmap_scale = set_bitmap_size(face, size);
  if (bitmap_scale == 0.0) return false;
  const FT_Int32 load_flags = bitmap_scale == 1.0
      ? FT_LOAD_RENDER : FT_LOAD_RENDER | FT_LOAD_COLOR;
  if (FT_Load_Glyph(face, glyph_id, load_flags) != 0) return false;
  const auto& bitmap = face->glyph->bitmap;
  if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY &&
      bitmap.pixel_mode != FT_PIXEL_MODE_MONO &&
      bitmap.pixel_mode != FT_PIXEL_MODE_GRAY2 &&
      bitmap.pixel_mode != FT_PIXEL_MODE_GRAY4 &&
      bitmap.pixel_mode != FT_PIXEL_MODE_BGRA)
    return false;
  const auto pitch = static_cast<std::size_t>(
      bitmap.pitch < 0 ? -static_cast<long long>(bitmap.pitch) : bitmap.pitch);
  const std::size_t source_row_bytes = bitmap.pixel_mode == FT_PIXEL_MODE_MONO
      ? (bitmap.width + 7U) / 8U
      : bitmap.pixel_mode == FT_PIXEL_MODE_GRAY2
          ? (bitmap.width + 3U) / 4U
          : bitmap.pixel_mode == FT_PIXEL_MODE_GRAY4
              ? (bitmap.width + 1U) / 2U
              : bitmap.pixel_mode == FT_PIXEL_MODE_BGRA
                  ? static_cast<std::size_t>(bitmap.width) * 4U
                  : bitmap.width;
  if ((bitmap.rows != 0 && bitmap.buffer == nullptr) ||
      (bitmap.rows != 0 && pitch < source_row_bytes)) return false;
  if (bitmap.width == 0 || bitmap.rows == 0) {
    Glyph glyph;
    glyph.left = face->glyph->bitmap_left;
    glyph.top = face->glyph->bitmap_top;
    try {
      glyphs_.emplace(key, glyph);
    } catch (const std::bad_alloc&) {
      return false;
    }
    *result = glyph;
    return true;
  }
  if (bitmap.width > page_width_ - 2 || bitmap.rows > page_height_ - 2)
    return false;

  // Resize fixed-strike coverage before packing so small glyphs use a
  // proportional share of the same bounded atlas as outline fonts.
  const auto width = std::max(1.0, std::round(bitmap.width * bitmap_scale));
  const auto height = std::max(1.0, std::round(bitmap.rows * bitmap_scale));
  if (width > page_width_ - 2 || height > page_height_ - 2) return false;

  Glyph glyph;
  glyph.left = static_cast<int>(std::lround(face->glyph->bitmap_left * bitmap_scale));
  glyph.top = static_cast<int>(std::lround(face->glyph->bitmap_top * bitmap_scale));
  glyph.width = static_cast<unsigned int>(width);
  glyph.rows = static_cast<unsigned int>(height);

  auto* page = &pages_[packing_page_];
  std::uint32_t pack_x = page->pack_x;
  std::uint32_t pack_y = page->pack_y;
  std::uint32_t pack_row_height = page->pack_row_height;
  if (pack_x + glyph.width + 1 > page_width_) {
    pack_x = 1;
    pack_y += pack_row_height + 1;
    pack_row_height = 0;
  }
  if (pack_y + glyph.rows + 1 > page_height_) {
    if (pages_.size() < max_pages_) {
      if (!create_page()) return false;
      packing_page_ = static_cast<std::uint32_t>(pages_.size() - 1);
    } else if (!reclaim_page()) {
      return false;
    }
    page = &pages_[packing_page_];
    pack_x = page->pack_x;
    pack_y = page->pack_y;
    pack_row_height = page->pack_row_height;
  }
  if (pack_x + glyph.width + 1 > page_width_ ||
      pack_y + glyph.rows + 1 > page_height_)
    return false;

  glyph.page = packing_page_;
  glyph.u0 = static_cast<float>(pack_x) / page_width_;
  glyph.v0 = static_cast<float>(pack_y) / page_height_;
  glyph.u1 = static_cast<float>(pack_x + glyph.width) / page_width_;
  glyph.v1 = static_cast<float>(pack_y + glyph.rows) / page_height_;
  const bool resize = glyph.width != bitmap.width || glyph.rows != bitmap.rows;
  for (unsigned int row = 0; row < glyph.rows; ++row) {
    const auto* source = resize ? nullptr : bitmap_row(bitmap, pitch, row);
    auto* target = page->pixels.data() +
                   (static_cast<std::size_t>(pack_y + row) * page_width_ +
                    pack_x) * 4;
    for (unsigned int column = 0; column < glyph.width; ++column) {
      target[column * 4 + 0] = 255;
      target[column * 4 + 1] = 255;
      target[column * 4 + 2] = 255;
      target[column * 4 + 3] = resize
          ? resampled_coverage(bitmap, pitch, column, row, glyph.width, glyph.rows)
          : bitmap_coverage(bitmap, source, column);
    }
  }
  try {
    const auto [entry, inserted] = glyphs_.emplace(key, glyph);
    *result = entry->second;
    if (!inserted) return true;
  } catch (const std::bad_alloc&) {
    return false;
  }
  page->pack_x = pack_x + glyph.width + 1;
  page->pack_y = pack_y;
  page->pack_row_height = std::max(pack_row_height, glyph.rows);
  ++page->revision;
  mark_page_dirty(packing_page_, pack_x, pack_y, glyph.width, glyph.rows);
  use_page(packing_page_);
  ++generation_;
  return true;
}

bool TextAtlas::ensure_layout_font(const plainroot_render_text_font_v2& font,
                                  std::uint32_t* face_index) {
  if (face_index == nullptr || font.font_id == 0 || font.data == nullptr ||
      font.data_size == 0 || font.data_size > LONG_MAX)
    return false;
  const auto existing = layout_faces_.find(font.font_id);
  if (existing != layout_faces_.end()) {
    *face_index = existing->second;
    return true;
  }
  auto bytes = std::make_shared<std::vector<std::uint8_t>>(
      static_cast<const std::uint8_t*>(font.data),
      static_cast<const std::uint8_t*>(font.data) + font.data_size);
  FT_Face face = nullptr;
  if (FT_New_Memory_Face(static_cast<FT_Library>(library_), bytes->data(),
                         static_cast<FT_Long>(bytes->size()),
                         static_cast<FT_Long>(font.face_index), &face) != 0)
    return false;
  if (font.variation_count != 0) {
    FT_MM_Var* mm_var = nullptr;
    if (FT_Get_MM_Var(face, &mm_var) != 0 || mm_var == nullptr) {
      FT_Done_Face(face);
      return false;
    }
    std::vector<FT_Fixed> coordinates(mm_var->num_axis);
    for (FT_UInt axis = 0; axis < mm_var->num_axis; ++axis)
      coordinates[axis] = mm_var->axis[axis].def;
    bool valid_variations = true;
    for (std::size_t index = 0; index < font.variation_count; ++index) {
      const auto& variation = font.variations[index];
      FT_UInt axis = 0;
      while (axis < mm_var->num_axis &&
             mm_var->axis[axis].tag != variation.axis_tag)
        ++axis;
      const double fixed = std::round(
          static_cast<double>(variation.value) * 65536.0);
      if (axis == mm_var->num_axis ||
          fixed < static_cast<double>(std::numeric_limits<FT_Fixed>::min()) ||
          fixed > static_cast<double>(std::numeric_limits<FT_Fixed>::max())) {
        valid_variations = false;
        break;
      }
      coordinates[axis] = static_cast<FT_Fixed>(fixed);
    }
    if (valid_variations &&
        FT_Set_Var_Design_Coordinates(face, mm_var->num_axis,
                                      coordinates.data()) != 0)
      valid_variations = false;
    FT_Done_MM_Var(static_cast<FT_Library>(library_), mm_var);
    if (!valid_variations) {
      FT_Done_Face(face);
      return false;
    }
  }
  hb_font_t* hb_font = hb_ft_font_create(face, nullptr);
  if (hb_font == nullptr) {
    FT_Done_Face(face);
    return false;
  }
  const auto index = static_cast<std::uint32_t>(faces_.size());
  try {
    layout_font_bytes_.push_back(std::move(bytes));
    faces_.push_back({face, hb_font});
    layout_faces_.emplace(font.font_id, index);
  } catch (...) {
    if (faces_.size() == index) {
      hb_font_destroy(hb_font);
      FT_Done_Face(face);
    }
    return false;
  }
  *face_index = index;
  return true;
}

bool TextAtlas::layout(const render::Command& command,
                       std::vector<TextQuad>* quads) {
  const std::string_view text = command.text != nullptr ? command.text : "";
  if (!available() || faces_.empty() || quads == nullptr || text.empty() ||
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
        quad.atlas_page = glyph.page;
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

bool TextAtlas::layout(const plainroot_render_text_layout* layout,
                      const render::Command& command, float scale,
                      std::vector<TextQuad>* quads) {
  if (library_ == nullptr || layout == nullptr || quads == nullptr ||
      !std::isfinite(scale) || scale <= 0.0F ||
      !std::isfinite(command.x) || !std::isfinite(command.y))
    return false;
  plainroot_render_text_font_v2 font{};
  font.struct_size = sizeof(font);
  plainroot_render_text_metrics_v1 metrics{};
  metrics.struct_size = sizeof(metrics);
  if (!plainroot_render_text_layout_font_v2(layout, &font) ||
      !plainroot_render_text_layout_metrics_v1(layout, &metrics) ||
      !std::isfinite(metrics.font_size) || metrics.font_size <= 0.0F ||
      metrics.font_size * scale > 4096.0F) return false;

  quads->clear();
  const auto pixel_size = static_cast<std::uint32_t>(
      std::max(1.0F, std::round(metrics.font_size * scale)));
  const auto count = plainroot_render_text_layout_glyph_count(layout);
  quads->reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    plainroot_render_text_glyph_v1 glyph{};
    glyph.struct_size = sizeof(glyph);
    plainroot_render_text_font_v2 glyph_font{};
    glyph_font.struct_size = sizeof(glyph_font);
    std::uint32_t face_index = 0;
    if (!plainroot_render_text_layout_glyph_v1(layout, index, &glyph) ||
        !plainroot_render_text_layout_glyph_font_v2(layout, index,
                                                   &glyph_font) ||
        !ensure_layout_font(glyph_font, &face_index)) {
      quads->clear();
      return false;
    }
    Glyph atlas_glyph;
    if (!ensure_glyph(pixel_size, face_index, glyph.glyph_id, &atlas_glyph)) {
      quads->clear();
      return false;
    }
    if (atlas_glyph.width == 0 || atlas_glyph.rows == 0) continue;
    TextQuad quad;
    quad.x = command.x + glyph.x * scale + atlas_glyph.left;
    quad.y = command.y + glyph.y * scale - atlas_glyph.top;
    quad.width = static_cast<float>(atlas_glyph.width);
    quad.height = static_cast<float>(atlas_glyph.rows);
    quad.atlas_page = atlas_glyph.page;
    quad.uv = {atlas_glyph.u0, atlas_glyph.v0,
               atlas_glyph.u1, atlas_glyph.v1};
    std::copy(std::begin(command.color), std::end(command.color),
              quad.color.begin());
    quad.has_clip = command.has_clip != 0;
    quad.clip_x = command.clip_x;
    quad.clip_y = command.clip_y;
    quad.clip_width = command.clip_width;
    quad.clip_height = command.clip_height;
    quads->push_back(quad);
  }
  return true;
}

}  // namespace plainroot::text
