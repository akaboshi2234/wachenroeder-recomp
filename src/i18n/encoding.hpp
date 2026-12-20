// encoding.hpp - UTF-8 <-> UTF-32 helpers and character classification for text layout.
//
// Mirrors the Python tooling's width model (tools/wachlib/stringtable.py):
// combining marks count 0 columns, East Asian wide/fullwidth characters 2,
// everything else 1.
#pragma once

#include <string>
#include <string_view>

#include "runtime/types.hpp"

namespace wach::i18n {

// Precomposed glyphs required for Brazilian Portuguese plus ü/Ü for German
// names: "áàâãéêíóôõúç" + uppercase + "üÜ". Must match PT_BR_REQUIRED_GLYPHS
// in tools/wachlib/stringtable.py.
std::string_view pt_br_required_glyphs();

bool is_valid_utf8(std::string_view text);
// Decodes UTF-8; invalid sequences become U+FFFD and set *ok to false (when provided).
std::u32string utf8_to_utf32(std::string_view text, bool* ok = nullptr);
std::string utf32_to_utf8(std::u32string_view text);
// Appends one code point as UTF-8; surrogates and out-of-range values become U+FFFD.
void append_utf8(std::string& out, char32_t codepoint);

// True for Unicode combining marks (general category M with non-zero combining class subset).
bool is_combining(char32_t codepoint);
// True for East Asian Wide / Fullwidth characters (columns = 2).
bool is_wide_east_asian(char32_t codepoint);
// Break opportunity classes identical to the Python is_cjk() helper.
bool is_cjk(char32_t codepoint);
// Column width: 0 for combining marks, 2 for wide/fullwidth, 1 otherwise.
int codepoint_columns(char32_t codepoint);
int text_columns(std::u32string_view text);

}  // namespace wach::i18n
