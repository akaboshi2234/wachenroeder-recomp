#include "i18n/encoding.hpp"

namespace wach::i18n {

std::string_view pt_br_required_glyphs() {
    // á à â ã é ê í ó ô õ ú ç | Á À Â Ã É Ê Í Ó Ô Õ Ú Ç | ü Ü
    static constexpr std::string_view kGlyphs = "áàâãéêíóôõúçÁÀÂÃÉÊÍÓÔÕÚÇüÜ";
    return kGlyphs;
}

void append_utf8(std::string& out, char32_t codepoint) {
    char32_t cp = codepoint;
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        cp = 0xFFFDu;
    }
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::u32string utf8_to_utf32(std::string_view text, bool* ok) {
    std::u32string out;
    out.reserve(text.size());
    bool valid = true;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char first = static_cast<unsigned char>(text[i]);
        char32_t cp = 0;
        std::size_t extra = 0;
        char32_t minimum = 0;
        if (first < 0x80u) {
            cp = first;
            extra = 0;
        } else if ((first & 0xE0u) == 0xC0u) {
            cp = first & 0x1Fu;
            extra = 1;
            minimum = 0x80u;
        } else if ((first & 0xF0u) == 0xE0u) {
            cp = first & 0x0Fu;
            extra = 2;
            minimum = 0x800u;
        } else if ((first & 0xF8u) == 0xF0u) {
            cp = first & 0x07u;
            extra = 3;
            minimum = 0x10000u;
        } else {
            valid = false;
            out.push_back(0xFFFDu);
            ++i;
            continue;
        }
        if (i + extra >= text.size()) {
            valid = false;
            out.push_back(0xFFFDu);
            break;
        }
        bool continuation_ok = true;
        for (std::size_t k = 1; k <= extra; ++k) {
            const unsigned char next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0u) != 0x80u) {
                continuation_ok = false;
                break;
            }
            cp = (cp << 6) | (next & 0x3Fu);
        }
        if (!continuation_ok) {
            valid = false;
            out.push_back(0xFFFDu);
            ++i;
            continue;
        }
        if (cp < minimum || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            valid = false;
            out.push_back(0xFFFDu);
        } else {
            out.push_back(cp);
        }
        i += extra + 1u;
    }
    if (ok != nullptr) {
        *ok = valid;
    }
    return out;
}

std::string utf32_to_utf8(std::u32string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char32_t cp : text) {
        append_utf8(out, cp);
    }
    return out;
}

bool is_valid_utf8(std::string_view text) {
    bool ok = false;
    (void)utf8_to_utf32(text, &ok);
    return ok;
}

bool is_combining(char32_t cp) {
    return (cp >= 0x0300u && cp <= 0x036Fu) || (cp >= 0x1AB0u && cp <= 0x1AFFu) ||
           (cp >= 0x1DC0u && cp <= 0x1DFFu) || (cp >= 0x20D0u && cp <= 0x20FFu) ||
           (cp >= 0xFE20u && cp <= 0xFE2Fu);
}

bool is_wide_east_asian(char32_t cp) {
    // Subset of Unicode East Asian Width W/F ranges relevant to Japanese and
    // fullwidth forms (the game's source language plus Latin fullwidth glyphs).
    return (cp >= 0x1100u && cp <= 0x115Fu) || (cp >= 0x2E80u && cp <= 0x303Eu) ||
           (cp >= 0x3041u && cp <= 0x33FFu) || (cp >= 0x3400u && cp <= 0x4DBFu) ||
           (cp >= 0x4E00u && cp <= 0x9FFFu) || (cp >= 0xA000u && cp <= 0xA4CFu) ||
           (cp >= 0xA960u && cp <= 0xA97Fu) || (cp >= 0xAC00u && cp <= 0xD7A3u) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) || (cp >= 0xFE10u && cp <= 0xFE19u) ||
           (cp >= 0xFE30u && cp <= 0xFE6Fu) || (cp >= 0xFF00u && cp <= 0xFF60u) ||
           (cp >= 0xFFE0u && cp <= 0xFFE6u) || (cp >= 0x1F300u && cp <= 0x1F64Fu) ||
           (cp >= 0x1F900u && cp <= 0x1F9FFu) || (cp >= 0x20000u && cp <= 0x3FFDFu);
}

bool is_cjk(char32_t cp) {
    // Same ranges as tools/wachlib/stringtable.py::is_cjk.
    return (cp >= 0x2E80u && cp <= 0x9FFFu) || (cp >= 0xAC00u && cp <= 0xD7AFu) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) || (cp >= 0xFF00u && cp <= 0xFFEFu) ||
           (cp >= 0x20000u && cp <= 0x2FA1Fu);
}

int codepoint_columns(char32_t cp) {
    if (is_combining(cp)) {
        return 0;
    }
    return is_wide_east_asian(cp) ? 2 : 1;
}

int text_columns(std::u32string_view text) {
    int total = 0;
    for (char32_t cp : text) {
        total += codepoint_columns(cp);
    }
    return total;
}

}  // namespace wach::i18n
