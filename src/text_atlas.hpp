#pragma once

#include <plainroot/render/render.h>
#include <plainroot/render/text.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace plainroot::text {

struct TextQuad {
  float x = 0.0F;
  float y = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
  std::uint32_t atlas_page = 0;
  std::array<float, 4> uv{0.0F, 0.0F, 0.0F, 0.0F};
  std::array<float, 4> color{1.0F, 1.0F, 1.0F, 1.0F};
  bool has_clip = false;
  float clip_x = 0.0F;
  float clip_y = 0.0F;
  float clip_width = 0.0F;
  float clip_height = 0.0F;
};

class TextAtlas final {
 public:
  struct DirtyRegion {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;

    bool empty() const { return width == 0 || height == 0; }
  };

  static constexpr std::uint32_t width = 1024;
  static constexpr std::uint32_t height = 1024;
  static constexpr std::uint32_t max_page_count = 4;

  TextAtlas();
  TextAtlas(std::uint32_t page_width, std::uint32_t page_height,
            std::uint32_t max_pages);
  ~TextAtlas();
  TextAtlas(const TextAtlas&) = delete;
  TextAtlas& operator=(const TextAtlas&) = delete;

  bool available() const { return library_ != nullptr; }
  bool configure(const std::vector<std::string>& font_paths,
                 std::string* error);
  bool layout(const render::Command& command,
              std::vector<TextQuad>* quads);
  bool layout(const plainroot_render_text_layout* layout,
              const render::Command& command, float scale,
              std::vector<TextQuad>* quads);
  std::uint64_t generation() const { return generation_; }
  std::size_t page_count() const { return pages_.size(); }
  const std::vector<std::uint32_t>& dirty_pages() const {
    return dirty_pages_;
  }
  DirtyRegion page_dirty_region(std::uint32_t page) const;
  const std::vector<std::uint8_t>& page_pixels(std::uint32_t page) const;
  std::uint64_t page_revision(std::uint32_t page) const;
  void mark_page_uploaded(std::uint32_t page);
  void mark_page_uploaded(std::uint32_t page, std::uint64_t revision);
  void mark_all_pages_uploaded();
  // Protect quads retained by existing scenes and all quads prepared from
  // this point until the next preparation begins.
  void begin_preparation(std::uint32_t retained_pages) {
    retained_pages_ = retained_pages;
    prepared_pages_ = 0;
  }
  std::uint32_t prepared_pages() const { return prepared_pages_; }

 private:
  struct Glyph {
    int left = 0;
    int top = 0;
    unsigned int width = 0;
    unsigned int rows = 0;
    std::uint32_t page = 0;
    float u0 = 0.0F;
    float v0 = 0.0F;
    float u1 = 0.0F;
    float v1 = 0.0F;
  };

  struct Page {
    std::vector<std::uint8_t> pixels;
    std::uint32_t pack_x = 1;
    std::uint32_t pack_y = 1;
    std::uint32_t pack_row_height = 0;
    std::uint64_t revision = 1;
    std::uint64_t last_use = 0;
    bool dirty = false;
    DirtyRegion dirty_region{};
  };

  bool ensure_glyph(std::uint32_t size, std::uint32_t face_index,
                    std::uint32_t glyph_id,
                    Glyph* glyph);
  bool create_page();
  bool reclaim_page();
  void use_page(std::uint32_t page);
  void mark_page_dirty(std::uint32_t page, std::uint32_t x, std::uint32_t y,
                       std::uint32_t width, std::uint32_t height);
  bool ensure_layout_font(const plainroot_render_text_font_v2& font,
                          std::uint32_t* face_index);
  void release_faces();

  std::uint32_t page_width_ = width;
  std::uint32_t page_height_ = height;
  std::uint32_t max_pages_ = max_page_count;
  void* library_ = nullptr;
  struct FontFace {
    void* face = nullptr;
    void* hb_font = nullptr;
  };
  std::vector<FontFace> faces_;
  std::map<std::uint64_t, std::uint32_t> layout_faces_;
  std::vector<std::shared_ptr<std::vector<std::uint8_t>>> layout_font_bytes_;
  std::unordered_map<std::uint64_t, Glyph> glyphs_;
  std::vector<Page> pages_;
  std::vector<std::uint32_t> dirty_pages_;
  std::uint32_t packing_page_ = 0;
  std::uint32_t retained_pages_ = 0;
  std::uint32_t prepared_pages_ = 0;
  std::uint64_t use_sequence_ = 0;
  std::uint64_t generation_ = 1;
};

}  // namespace plainroot::text
