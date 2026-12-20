#include "i18n/text_layout.hpp"

#include <algorithm>
#include <string_view>

namespace wach::i18n {

namespace {

bool is_space_cp(char32_t cp) {
    switch (cp) {
        case U' ':
        case U'\t':
        case U'\n':
        case U'\r':
        case U'\v':
        case U'\f':
        case 0x0085u:
        case 0x00A0u:
        case 0x1680u:
        case 0x2028u:
        case 0x2029u:
        case 0x202Fu:
        case 0x205Fu:
        case 0x3000u:
            return true;
        default:
            return cp >= 0x2000u && cp <= 0x200Au;
    }
}

std::u32string rstrip_ws(std::u32string_view text) {
    std::size_t end = text.size();
    while (end > 0 && is_space_cp(text[end - 1])) {
        --end;
    }
    return std::u32string(text.substr(0, end));
}

std::u32string lstrip_spaces(std::u32string_view text) {
    std::size_t start = 0;
    while (start < text.size() && text[start] == U' ') {
        ++start;
    }
    return std::u32string(text.substr(start));
}

double measure(std::u32string_view text, const GlyphMetrics& metrics) {
    double width = 0.0;
    for (char32_t cp : text) {
        width += metrics.advance(cp);
    }
    return width;
}

LayoutLine make_line(std::u32string text, const GlyphMetrics& metrics, bool overflow, bool explicit_break) {
    LayoutLine line;
    line.width = measure(text, metrics);
    line.text = std::move(text);
    line.overflow = overflow;
    line.explicit_break = explicit_break;
    return line;
}

}  // namespace

double MonospaceMetrics::advance(char32_t codepoint) const {
    if (is_combining(codepoint) || codepoint < 0x20u || codepoint == 0x7Fu) {
        return 0.0;
    }
    return cell_width_;
}

double aligned_offset(double line_width, double box_width, Align align) {
    const double spare = std::max(0.0, box_width - line_width);
    switch (align) {
        case Align::Center: return spare / 2.0;
        case Align::Right: return spare;
        case Align::Left: break;
    }
    return 0.0;
}

std::vector<LayoutLine> wrap_line(std::u32string_view line, const GlyphMetrics& metrics, double max_width,
                                  bool break_on_cjk) {
    std::vector<LayoutLine> results;
    const double limit = max_width > 0.0 ? max_width : 1.0;
    std::u32string remaining(line);
    if (remaining.empty()) {
        results.push_back(make_line(std::u32string(), metrics, false, false));
        return results;
    }
    int guard = 0;
    while (!remaining.empty()) {
        if (++guard > 100000) {
            break;  // convergence guard (mirrors the Python wrapper)
        }
        double width = 0.0;
        std::size_t fit = 0;
        bool has_break = false;
        std::size_t last_break = 0;
        bool broke = false;
        const std::size_t n = remaining.size();
        for (std::size_t i = 0; i < n; ++i) {
            const char32_t ch = remaining[i];
            const double advance = metrics.advance(ch);
            if (width + advance > limit) {
                broke = true;
                break;
            }
            width += advance;
            fit = i + 1;
            const bool has_next = (i + 1) < n;
            const char32_t next = has_next ? remaining[i + 1] : 0;
            if (ch == U' ') {
                if (i > 0) {
                    last_break = i + 1;  // next line starts after the space
                    has_break = true;
                }
            } else if ((ch == U'-' || ch == 0x2010u) && has_next && !is_space_cp(next)) {
                last_break = i + 1;  // keep the hyphen on the current line
                has_break = true;
            } else if (break_on_cjk && is_cjk(ch) && has_next) {
                last_break = i + 1;
                has_break = true;
            } else if (break_on_cjk && has_next && is_cjk(next)) {
                last_break = i + 1;
                has_break = true;
            }
        }
        if (!broke) {
            results.push_back(make_line(rstrip_ws(remaining), metrics, false, false));
            break;
        }
        if (fit == 0) {
            // A single character is wider than max_width.
            results.push_back(make_line(remaining.substr(0, 1), metrics, true, false));
            remaining = lstrip_spaces(std::u32string_view(remaining).substr(1));
            continue;
        }
        if (fit < n && remaining[fit] == U' ') {
            // The overflow happens exactly at a space: the fitting prefix is a full line.
            std::u32string chunk = rstrip_ws(std::u32string_view(remaining).substr(0, fit));
            std::u32string rest = lstrip_spaces(std::u32string_view(remaining).substr(fit));
            results.push_back(make_line(std::move(chunk), metrics, false, false));
            remaining = std::move(rest);
            continue;
        }
        if (has_break && last_break > 0 && last_break <= fit) {
            // Overflow cuts through a word: fall back to the last legal break.
            std::u32string chunk = rstrip_ws(std::u32string_view(remaining).substr(0, last_break));
            std::u32string rest = lstrip_spaces(std::u32string_view(remaining).substr(last_break));
            if (!chunk.empty()) {
                results.push_back(make_line(std::move(chunk), metrics, false, false));
                remaining = std::move(rest);
                continue;
            }
        }
        // No legal break inside the fitting prefix: an unbreakable word is too wide.
        std::u32string chunk = remaining.substr(0, fit);
        std::u32string rest = lstrip_spaces(std::u32string_view(remaining).substr(fit));
        results.push_back(make_line(std::move(chunk), metrics, true, false));
        remaining = std::move(rest);
    }
    return results;
}

LayoutResult layout_text(std::u32string_view text, const GlyphMetrics& metrics, const LayoutOptions& options) {
    LayoutResult result;
    const bool wrap = options.max_width > 0.0;
    const std::size_t npos = std::u32string_view::npos;
    std::size_t start = 0;
    while (true) {
        const std::size_t newline = text.find(U'\n', start);
        const std::u32string_view paragraph =
            (newline == npos) ? text.substr(start) : text.substr(start, newline - start);
        if (wrap) {
            std::vector<LayoutLine> wrapped = wrap_line(paragraph, metrics, options.max_width, options.break_on_cjk);
            for (LayoutLine& line : wrapped) {
                line.explicit_break = false;
                result.lines.push_back(std::move(line));
            }
        } else {
            LayoutLine line;
            line.text = std::u32string(paragraph);
            line.width = measure(line.text, metrics);
            line.overflow = false;
            line.explicit_break = false;
            result.lines.push_back(std::move(line));
        }
        if (newline == npos) {
            break;
        }
        result.lines.back().explicit_break = true;
        start = newline + 1;
    }

    for (const LayoutLine& line : result.lines) {
        result.widest_line = std::max(result.widest_line, line.width);
        if (line.overflow || (wrap && line.width > options.max_width)) {
            result.overflow = true;
        }
    }
    result.too_many_lines = options.max_lines > 0 && result.lines.size() > options.max_lines;

    for (char32_t cp : text) {
        if (cp == U'\n' || cp == U'\r') {
            continue;
        }
        if (!metrics.has_glyph(cp)) {
            result.missing_glyph = true;
            break;
        }
    }

    const double box_width = wrap ? options.max_width : result.widest_line;
    for (LayoutLine& line : result.lines) {
        line.x_offset = aligned_offset(line.width, box_width, options.align);
    }
    return result;
}

LayoutResult wrap_text(std::u32string_view text, const GlyphMetrics& metrics, double max_width, bool break_on_cjk) {
    LayoutOptions options;
    options.max_width = max_width;
    options.max_lines = 0;
    options.align = Align::Left;
    options.break_on_cjk = break_on_cjk;
    return layout_text(text, metrics, options);
}

}  // namespace wach::i18n
