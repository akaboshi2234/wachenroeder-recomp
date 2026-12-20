// text_layout.hpp - glyph-metric word-wrap, alignment and box-overflow detection.
//
// The C++ implementation mirrors the Python validator's greedy wrapper
// (tools/wachlib/stringtable.py::wrap_line_metric): breaks at spaces, after
// hyphens and around CJK characters; an unbreakable segment wider than the
// box is reported as overflow instead of being silently clipped.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "i18n/encoding.hpp"
#include "runtime/types.hpp"

namespace wach::i18n {

// Injected glyph metrics. Weights are in layout units (pixels for the real
// game font or a replacement TTF; columns for the tooling placeholder).
class GlyphMetrics {
public:
    virtual ~GlyphMetrics() = default;
    virtual double advance(char32_t codepoint) const = 0;
    virtual bool has_glyph(char32_t codepoint) const {
        (void)codepoint;
        return true;
    }
};

// Placeholder monospace metrics: one cell per printable code point, zero for
// combining marks and control characters. The real glyph widths are TODO(re).
class MonospaceMetrics final : public GlyphMetrics {
public:
    explicit MonospaceMetrics(double cell_width = 8.0) : cell_width_(cell_width) {}
    double advance(char32_t codepoint) const override;
    bool has_glyph(char32_t codepoint) const override { return !(codepoint < 0x20u || codepoint == 0x7Fu); }
    double cell_width() const { return cell_width_; }

private:
    double cell_width_;
};

enum class Align : u8 { Left = 0, Center = 1, Right = 2 };

struct LayoutOptions {
    double max_width = 0.0;     // <= 0: no wrapping (explicit newlines only)
    std::size_t max_lines = 0;  // 0: unlimited
    Align align = Align::Left;
    bool break_on_cjk = true;
};

struct LayoutLine {
    std::u32string text;
    double width = 0.0;
    bool overflow = false;        // unbreakable segment wider than max_width
    bool explicit_break = false;  // line ended at an explicit '\n' in the input
    double x_offset = 0.0;        // horizontal offset inside the box after alignment
};

struct LayoutResult {
    std::vector<LayoutLine> lines;
    double widest_line = 0.0;
    bool overflow = false;        // any line wider than max_width
    bool too_many_lines = false;  // lines.size() > max_lines (when max_lines > 0)
    bool missing_glyph = false;   // some code point has no glyph in the metrics
};

// Greedy word-wrap of a single explicit line (no '\n' inside). *max_width* must be > 0.
std::vector<LayoutLine> wrap_line(std::u32string_view line, const GlyphMetrics& metrics, double max_width,
                                  bool break_on_cjk = true);

// Wraps every paragraph (split at '\n'), measures lines, applies limits and alignment.
LayoutResult layout_text(std::u32string_view text, const GlyphMetrics& metrics, const LayoutOptions& options);

// Convenience wrapper: no line limit, left alignment, offsets relative to max_width.
LayoutResult wrap_text(std::u32string_view text, const GlyphMetrics& metrics, double max_width,
                       bool break_on_cjk = true);

// Horizontal offset of a line inside a box of *box_width*.
double aligned_offset(double line_width, double box_width, Align align);

}  // namespace wach::i18n
