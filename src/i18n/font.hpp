// font.hpp - glyph metrics seam and pt-BR glyph coverage checks.
//
// The original game font encoding/metrics are TODO(re); M0 ships a placeholder
// monospace metric so layout and coverage logic can be exercised. Font
// loading (extended original bitmap font or opt-in TTF/atlas) is TODO(M4).
#pragma once

#include <vector>

#include "i18n/encoding.hpp"
#include "i18n/text_layout.hpp"

namespace wach::i18n {

// Placeholder monospace font: one cell per printable code point.
class PlaceholderFont final : public GlyphMetrics {
public:
    explicit PlaceholderFont(double cell_width = 8.0) : metrics_(cell_width) {}
    double advance(char32_t codepoint) const override { return metrics_.advance(codepoint); }
    bool has_glyph(char32_t codepoint) const override { return metrics_.has_glyph(codepoint); }
    double cell_width() const { return metrics_.cell_width(); }

private:
    MonospaceMetrics metrics_;
};

struct CoverageReport {
    std::vector<char32_t> missing;  // required code points not provided by the font
    bool complete() const { return missing.empty(); }
};

// Checks every code point of pt_br_required_glyphs() against *font*. A pt-BR
// atlas/TTF must pass this check before it may be activated (M4).
CoverageReport check_pt_br_coverage(const GlyphMetrics& font);

}  // namespace wach::i18n
