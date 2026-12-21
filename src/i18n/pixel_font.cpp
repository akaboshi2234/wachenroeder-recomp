#include "i18n/game_text.hpp"
#include <algorithm>

namespace wach::i18n {
namespace {
// Original 5x7 designs. Each digit is one five-bit row (0..9,A..V).
// Two extra rows above the baseline design and two below for accents/tails.
constexpr std::u32string_view alphabet =
    U"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 !?.,:;-—/…\"'()~+%&º<>_=*";
constexpr std::string_view rows[] = {
    "EHHVHHH", "UHHUHHU", "EHGGGHE", "UHHHHHU", "VGGUGGV", "VGGUGGG", "EGGNHHF", "HHHVHHH", "E44444E", "71111HE",
    "HIKOKIH", "GGGGGGV", "HRLLHHH", "HPNLJHH", "EHHHHHE", "UHHUGGG", "EHHHLID", "UHHUKIH", "FGGE11U", "V444444",
    "HHHHHHE", "HHHHHA4", "HHHLLLA", "HHA4AHH", "HHA4444", "V1248GV", "00E1FHF", "GGMPHHU", "00FGGGF", "11DJHHF",
    "00EHVGE", "689U888", "00FHHF1", "GGMPHHH", "404444E", "2022222", "GGIKOKI", "C44444E", "00QLLLL", "00MPHHH",
    "00EHHHE", "00UHHHG", "00FHHH1", "00MPGGG", "00FE01U", "88U8896", "00HHHJF", "00HHHA4", "00HHLLA", "00HA4AH",
    "00HHHF1", "00V248V", "EHJLPHE", "4C4444E", "EH1248V", "U11E11U", "26AIV22", "VGGU11U", "EGGUHHE", "V124888",
    "EHHEHHE", "EHHF11E", "0000000", "4444404", "EH12404", "0000004", "0000004", "0040040", "0040040", "000E000",
    "000V000", "124488G", "000000L", "AA00000", "4400000", "2488842", "8422248", "000DI00", "044V440", "PH248HJ",
    "CIA8LID", "EHE0000", "248G842", "8421248", "000000V", "00V0V00", "0A4V4A0"};
static_assert(std::size(rows) == alphabet.size());
static_assert([] {
    for (auto r : rows)
        if (r.size() != 7) return false;
    return true;
}());
} // namespace
PixelFont::Bitmap PixelFont::glyph(char32_t c) {
    // Local English references retain the original fullwidth punctuation.
    if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0;
    if (c == U'‘') c = U'\'';
    if (c == U'‐') c = U'-';
    if (c == U'〜') c = U'~';
    Bitmap bits{};
    constexpr std::u32string_view accents = U"áéíóúÁÉÍÓÚàÀâêôÂÊÔãõÃÕçÇüÜöÖäÄ";
    constexpr std::u32string_view base = U"aeiouAEIOUaAaeoAEOaoAOcCuUoOaA";
    auto i = accents.find(c);
    if (i != accents.npos) {
        c = base[i];
        if (i < 10) {
            bits[0] = 2;
            bits[1] = 4;
        } else if (i < 12) {
            bits[0] = 8;
            bits[1] = 4;
        } else if (i < 18) {
            bits[0] = 4;
            bits[1] = 10;
        } else if (i < 22) {
            bits[0] = 13;
            bits[1] = 18;
        } else if (i < 24) {
            bits[9] = 4;
            bits[10] = 8;
        } else {
            bits[0] = 10;
        }
    }
    if (c == U'“' || c == U'”') c = U'"';
    if (c == U'’') c = U'\'';
    if (c == U'–') c = U'-';
    auto pos = alphabet.find(c);
    if (pos == alphabet.npos) return bits;
    auto row = rows[pos];
    for (size_t y = 0; y < 7; ++y)
        bits[y + 2] = static_cast<u8>(row[y] <= '9' ? row[y] - '0' : row[y] - 'A' + 10);
    if (i != accents.npos && c == 'i') bits[2] = 0;
    if (c == 'g' || c == 'y' || c == 'j') bits[9] = c == 'j' ? 12 : 14;
    if (c == 'p') bits[9] = 16;
    if (c == 'q') bits[9] = 1;
    if (c == ',' || c == ';') {
        bits[8] = 4;
        bits[9] = 8;
    }
    return bits;
}
bool PixelFont::has_glyph(char32_t c) const {
    auto b = glyph(c);
    return c == ' ' || c == '\n' || std::any_of(b.begin(), b.end(), [](u8 v) { return v != 0; });
}
} // namespace wach::i18n
