#pragma once

#include <lattice/render/render.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lattice::text {

struct TextQuad {
  float x = 0.0F;
  float y = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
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
  static constexpr std::uint32_t width = 1024;
  static constexpr std::uint32_t height = 1024;

  TextAtlas();
  ~TextAtlas();
  TextAtlas(const TextAtlas&) = delete;
  TextAtlas& operator=(const TextAtlas&) = delete;

  bool available() const { return !faces_.empty(); }
  bool configure(const std::vector<std::string>& font_paths,
                 std::string* error);
  bool layout(const render::Command& command,
              std::vector<TextQuad>* quads);
  std::uint64_t generation() const { return generation_; }
  const std::vector<std::uint8_t>& pixels() const { return pixels_; }

 private:
  struct Glyph {
    int left = 0;
    int top = 0;
    unsigned int width = 0;
    unsigned int rows = 0;
    float u0 = 0.0F;
    float v0 = 0.0F;
    float u1 = 0.0F;
    float v1 = 0.0F;
  };

  bool ensure_glyph(std::uint32_t size, std::uint32_t face_index,
                    std::uint32_t glyph_id,
                    Glyph* glyph);
  void release_faces();

  void* library_ = nullptr;
  struct FontFace {
    void* face = nullptr;
    void* hb_font = nullptr;
  };
  std::vector<FontFace> faces_;
  std::unordered_map<std::uint64_t, Glyph> glyphs_;
  std::vector<std::uint8_t> pixels_;
  std::uint32_t pack_x_ = 1;
  std::uint32_t pack_y_ = 1;
  std::uint32_t pack_row_height_ = 0;
  std::uint64_t generation_ = 1;
};

}  // namespace lattice::text
