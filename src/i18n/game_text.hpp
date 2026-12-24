#pragma once
#include "i18n/font.hpp"
#include "i18n/string_table.hpp"
#include "video/framebuffer.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_map>

namespace wach::i18n {
class PixelFont final : public GlyphMetrics {
  public:
    using Bitmap = std::array<u8, 11>;
    static Bitmap glyph(char32_t c);
    double advance(char32_t) const override { return 6; }
    bool has_glyph(char32_t c) const override;
};

// Presentation only: never write translated bytes to guest memory or save states.
struct TextBank {
    std::size_t start, first, size;
    std::uint64_t signature;
    std::string_view prefix;
};

class GameText {
  public:
    explicit GameText(const StringTable &table);
    // Test seam: production uses the generated source-free WRAM index.
    GameText(const StringTable &table, std::span<const TextBank> banks);
    const video::FrameBuffer &present(const video::FrameBuffer &frame, std::span<const u8> low,
                                      std::span<const u8> high);

  private:
    std::unordered_map<std::string_view, std::string_view> strings_;
    std::span<const TextBank> banks_;
    video::FrameBuffer output_;
    std::string_view lookup(std::string_view key) const;
    bool fixed_rows(const video::FrameBuffer &frame, std::span<const u8> low);
    bool portuguese_;
};
} // namespace wach::i18n
