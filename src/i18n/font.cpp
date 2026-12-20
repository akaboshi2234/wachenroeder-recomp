#include "i18n/font.hpp"

namespace wach::i18n {

CoverageReport check_pt_br_coverage(const GlyphMetrics& font) {
    CoverageReport report;
    const std::u32string required = utf8_to_utf32(pt_br_required_glyphs());
    for (char32_t cp : required) {
        if (!font.has_glyph(cp)) {
            report.missing.push_back(cp);
        }
    }
    return report;
}

}  // namespace wach::i18n
