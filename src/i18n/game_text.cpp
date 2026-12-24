#include "i18n/game_text.hpp"
#include <algorithm>
#include <cstdio>

namespace wach::i18n {
namespace {
using Frame = video::FrameBuffer;
using Bytes = std::span<const u8>;
using Text = std::string_view;
constexpr u32 gold = 0xfffbd486, white = 0xfffff8e8, panel = 0xff101821;
// Non-constexpr: GCC 11 (Ubuntu 22.04) rejects a constexpr object whose class
// has a virtual base before the implicit destructor is defined.
const PixelFont font{};

u32 word(Bytes b, size_t i) { return (u32(b[i]) << 8) | b[i + 1]; }
u32 pointer(Bytes b, size_t i) { return (word(b, i) << 16) | word(b, i + 2); }
u64 hash(Bytes b) { return verify::fnv1a64_update(verify::kFnvOffsetBasis, b); }
constexpr TextBank banks[] = {
#include "game_index.inc"
};

// Match an expanded member, not a CD read or elapsed frame. A partially
// overwritten workspace must not inherit the preceding scene's translation.
const TextBank *identify(Bytes ram, std::span<const TextBank> marker_banks) {
    if (ram.size() < 8) return nullptr;
    auto header = pointer(ram, 0);
    if (!header || header > 0x2000) return nullptr;
    for (auto &b : marker_banks) {
        if (header != (b.start ? b.start : b.first) || ram.size() < b.size || pointer(ram, b.start) != b.first)
            continue;
        if (hash(ram.first(b.size)) == b.signature) return &b;
    }
    return nullptr;
}

Text speaker(Bytes data, size_t start, u32 slot) {
    if (!slot || slot * 24 + 4 > start) return {};
    // The same slot can mean different people between chapters.
    static const std::unordered_map<u64, Text> names = {{0x367ce31d7019042, "Lucian"},
                                                        {0xa4938f35c52bd572, "Guardião"},
                                                        {0xedbc443e78ec88ed, "Carroll"},
                                                        {0x31b1646eefec146d, "Mestre"},
                                                        {0x5efac2c299208696, "Titus"},
                                                        {0xfe84610e3fd04924, "Zappa"},
                                                        {0xa02c33717da98795, "Small"},
                                                        {0x82bff66c6c9ffbba, "Orange"},
                                                        {0xd7b9308c174bdf47, "Chemical"},
                                                        {0x75d743ce481757cf, "Velvet"},
                                                        {0x3df3cb9e499cf2a9, "Idol"},
                                                        {0x3196846aeb460dad, "Slim"},
                                                        {0x96c16097b83a4e7e, "Durren"},
                                                        {0x81c069a4874a0389, "Benoit"},
                                                        {0xe86b9508bf742ec8, "Georg"},
                                                        {0x940b3d8dfe2b48a3, "Leonora"},
                                                        {0xe7075db5103c5d28, "Leome"},
                                                        {0xc3fcabda07953458, "Vlad"},
                                                        {0xdaddbd4285be8be0, "Helder"},
                                                        {0xd8d32612e66c6748, "Walter"},
                                                        {0x3b62894a39ba4298, "Caliph"},
                                                        {0x268b8c1fcbdabf9a, "Chefe da vila"},
                                                        {0x69f01665253f1d13, "Gilberto"},
                                                        {0x9a7d3698b9658704, "Esquadrão de assassinos"},
                                                        {0xf09f28c6c390316f, "Rei Weezer"},
                                                        {0x19dac6db881af42d, "Proprietária"},
                                                        {0x7882bef37efcbdc3, "Criada"},
                                                        {0x7f302cce85494fc, "Atendente"},
                                                        {0x5760534e64f5b444, "Criança"},
                                                        {0x2debb7d8648c8777, "Iwazaru"},
                                                        {0xbf4d7ef5f06a4bdc, "Kikazaru"},
                                                        {0x8c62319ce420f3c5, "Slap"},
                                                        {0x7b475c51ffb0d279, "Blue Oyster"},
                                                        {0x4af6f71542a19c35, "Aquele que recorda"},
                                                        {0x398c222e7adedb7e, "Style"},
                                                        {0xddbd9cdce2eed8e, "Guarda Berilo"},
                                                        {0x41aa891103e648e3, "Homem de preto"},
                                                        {0xb868414baa000c29, "Irmã"},
                                                        {0x4b9d39ad04fbd5f7, "Pai"},
                                                        {0xcbc1e92cba92fb00, "Valentão"},
                                                        {0x9c0badfb039fc858, "Bêbado"},
                                                        {0xb81a0033423a2d49, "PFM"},
                                                        {0xf3d93f173ed9be61, "Ladrão"}};
    auto it = names.find(hash(data.subspan(4 + (slot - 1) * 24, 24)));
    return it == names.end() ? Text{} : it->second;
}

void rect(Frame &f, int x, int y, int w, int h, u32 color) {
    for (int j = y; j < y + h; ++j)
        std::fill_n(f.pixels.begin() + 320 * j + x, w, color);
}
void line(Frame &f, std::u32string_view s, int x, int y, u32 color, bool compact = false) {
    for (auto c : s) {
        auto bits = font.glyph(c);
        for (int r = 0; r < 11; ++r)
            for (int col = 0; col < 5; ++col) {
                if (!(bits[static_cast<size_t>(r)] & (16 >> col))) continue;
                int yy = y + (compact ? std::min(r, 8) : r);
                if (x + col >= 0 && x + col < 320 && yy >= 0 && yy < 224)
                    f.pixels[static_cast<size_t>(yy * 320 + x + col)] = color;
            }
        x += 6;
    }
}

bool box(Frame &f, Text text, Text name, bool bottom) {
    auto title = utf8_to_utf32(name);
    auto layout = layout_text(utf8_to_utf32(text), font, {288, 6, bottom ? Align::Center : Align::Left});
    if (text.empty() || layout.overflow || layout.too_many_lines || layout.missing_glyph || title.size() > 48)
        return false;
    const int rows = static_cast<int>(layout.lines.size()) + (!title.empty() ? 1 : 0);
    int height = std::max(bottom ? 26 : 58, rows * 12 + 10);
    int y = bottom ? 208 - height : 10;
    rect(f, 8, y, 304, height, panel);
    rect(f, 8, y, 304, 1, 0xffa27a46);
    rect(f, 8, y + height - 1, 304, 1, 0xff654f32);
    y += (height - rows * 12) / 2;
    if (!title.empty()) {
        line(f, title, 16, y, gold);
        y += 12;
    }
    for (auto &l : layout.lines) {
        line(f, l.text, 16 + static_cast<int>(l.x_offset), y, white);
        y += 12;
    }
    return true;
}

// The title/option labels are image art, not PAC strings. Fingerprint the
// stationary lettering independent of selected brightness, retaining switches,
// lamps and the original selected row. Coordinates are native 320x224.
u64 mask(const Frame &f, int x, int y, int w, int h) {
    u64 value = verify::kFnvOffsetBasis;
    for (int j = y; j < y + h; ++j)
        for (int i = x; i < x + w; ++i) {
            auto p = f.pixels[static_cast<size_t>(320 * j + i)];
            bool on = std::min({p & 255, (p >> 8) & 255, (p >> 16) & 255}) > 88;
            value = (value ^ static_cast<u64>(on)) * verify::kFnvPrime;
        }
    return value;
}
bool menu(Frame &out, const Frame &f) {
    if (mask(f, 130, 172, 68, 9) != 0x5fff830560cf2bbbull) return false;
    out = f;
    int y = 159;
    for (auto label : {U"INICIAR", U"CONTINUAR", U"OPÇÕES"}) {
        auto first = f.pixels.begin() + 320 * y + 130;
        bool active = std::any_of(first, first + 68, [](u32 p) { return (p & 255) > 180; });
        rect(out, 128, y - 1, 72, 12, 0xff080909);
        line(out, label, 164 - 3 * static_cast<int>(std::char_traits<char32_t>::length(label)), y - 1,
             active ? gold : 0xffa8acae);
        y += 13;
    }
    if (mask(f, 100, 56, 64, 6) == 0xafdacd231c553e85ull) {
        auto label = [&](int x, int top, int w, std::u32string_view text) {
            rect(out, x, top - 1, w, 9, panel);
            line(out, text, x, top - 1, white, true);
        };
        label(90, 55, 84, U"   OPÇÕES");
        rect(out, 96, 64, 43, 14, panel);
        line(out, U"SOM", 97, 65, gold);
        rect(out, 96, 87, 46, 15, panel);
        line(out, U"LUTA 3D", 97, 88, gold);
        label(145, 63, 42, U"ESTÉREO");
        label(199, 81, 18, U"SIM");
        label(217, 94, 18, U"NÃO");
        label(96, 107, 78, U"VÍDEOS");
        label(96, 116, 78, U"ARTE");
        label(96, 125, 78, U"VOZES");
        label(96, 134, 78, U"SAIR");
    }
    return true;
}

// Recover glyph indices from the visible Saturn ink plane, using the player's
// ASCII.PAC in low WRAM. Matching the actual pixels handles pauses, loading a
// state, text reveal, and windows hidden between consecutive lines. Dialogue
// glyphs use gray ink while battle menus/PSEL use white ink; keep the color
// exact so unrelated map pixels cannot contaminate a glyph cell.
using Tile = std::array<u8, 32>;
Tile ink(const Frame &f, int x, int y, u32 rgb = 0xa0a0a0) {
    Tile tile{};
    for (int j = 0; j < 16; ++j)
        for (int i = 0; i < 16; ++i)
            if ((f.pixels[static_cast<size_t>((y + j) * 320 + x + i)] & 0xffffff) == rgb)
                tile[static_cast<size_t>(j * 2 + i / 8)] |= static_cast<u8>(128 >> (i % 8));
    return tile;
}
struct Match {
    size_t record = 0, page = 0, pages = 0;
    unsigned score = 0;
    bool tied = false;
};
Match recognize(const Frame &frame, Bytes low, Bytes data, const TextBank &bank, bool bottom, size_t cursor) {
    // Scan only possible first-line positions. A name occupies the first row
    // on page zero; later pages can start there directly.
    std::array<Tile, 39> cells{};
    int count = bottom ? 39 : 36;
    for (int i = 0; i < count; ++i)
        cells[static_cast<size_t>(i)] =
            bottom ? ink(frame, i * 8, 184) : ink(frame, 16 + i % 18 * 16, 16 + i / 18 * 16);
    Match best;
    for (size_t pos = bank.start; pos < bank.first; pos += 4) {
        size_t begin = pointer(data, pos) + 2,
               end = (pos + 4 < bank.first ? pointer(data, pos + 4) : bank.size) - 2;
        if (begin >= end || end > data.size()) continue;
        size_t page = 0;
        for (size_t p = begin; p < end; ++page) {
            std::array<u16, 18> codes{};
            int n = 0;
            bool newline = false;
            while (p < end) {
                auto c = word(data, p);
                p += 2;
                if (c == 1) break;
                if (c == 6 || c == 7) {
                    p += 2;
                    continue;
                }
                if (!c) {
                    newline = n != 0;
                    continue;
                }
                if (!newline && n < 18 && (c > 32 || n)) codes[static_cast<size_t>(n++)] = static_cast<u16>(c);
            }
            if (!n) continue;
            for (int a = 0; a < count; ++a) {
                int step = bottom ? 2 : 1;
                unsigned score = 0;
                for (int j = 0; j < n && a + j * step < count; ++j) {
                    auto code = codes[static_cast<size_t>(j)];
                    if (code < 32 || code >= 3443) break;
                    if (code == 32) continue;
                    auto &cell = cells[static_cast<size_t>(a + j * step)];
                    if (!std::equal(cell.begin(), cell.end(), low.begin() + (code - 32) * 32)) break;
                    ++score;
                }
                if (!score || (score == 1 && n > 1 && (bottom || cursor != pos + 4))) continue;
                score = score * 4 + (cursor == pos + 4 ? 2u : 0u) + (score == static_cast<unsigned>(n) ? 1u : 0u);
                if (score > best.score)
                    best = {(pos - bank.start) / 4, page, 0, score, false};
                else if (score == best.score && (best.record != (pos - bank.start) / 4 || best.page != page))
                    best.tied = true;
            }
        }
        if (best.record == (pos - bank.start) / 4) best.pages = page;
    }
    return best;
}

Text paragraph(Text text, size_t page, size_t pages) {
    const size_t lines = 1 + static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
    if (lines != pages) return text;
    for (size_t i = 0; i < page; ++i)
        text.remove_prefix(text.find('\n') + 1);
    return text.substr(0, text.find('\n'));
}
} // namespace

GameText::GameText(const StringTable &table) : GameText(table, banks) {}

GameText::GameText(const StringTable &table, std::span<const TextBank> banks)
    : banks_(banks), portuguese_(table.locale() == "pt-BR") {
    if (!portuguese_ && table.locale() != "en-US") return;
    for (auto &e : table.entries()) {
        const auto &value = portuguese_ ? e.target_pt_br : e.ref_en;
        if (value && !value->empty() && e.status != "skip") strings_.emplace(e.id, *value);
    }
}
Text GameText::lookup(Text key) const {
    auto it = strings_.find(key);
    return it == strings_.end() ? Text{} : it->second;
}

// MM command rows and fixed-width location/item names have no live dialogue
// cursor. Require a complete visible run from a verified resident bank. Never
// extend a label over a neighbour, icon or selection marker.
bool GameText::fixed_rows(const Frame &f, Bytes low) {
    bool changed = false;
    // Index each visible tile once even if several banks are resident. Keep the
    // ink color per candidate: dialogue/box text is gray, battle menus white.
    struct Candidate {
        int xy;
        u32 rgb;
    };
    std::unordered_multimap<u64, Candidate> positions;
    bool indexed = false;
    for (size_t base = 0; base + 8 < low.size(); base += 0x800) {
        auto data = low.subspan(base);
        auto first = pointer(data, 0);
        if (first != 128 && first != 4) continue;
        auto bank = identify(data, banks_);
        if (!bank || !bank->prefix.starts_with("m") || bank->start != 0) continue;
        if (!indexed) {
            for (int y = 0; y <= 208; y += 8)
                for (int x = 0; x <= 304; x += 8) {
                    for (u32 rgb : {0xf8f8f8u, 0xa0a0a0u}) {
                        auto tile = ink(f, x, y, rgb);
                        if (tile != Tile{}) positions.emplace(hash(tile), Candidate{320 * y + x, rgb});
                    }
                }
            indexed = true;
        }
        const size_t stride = bank->prefix == "mm01.02." ? 16 : bank->prefix.ends_with(".09.") ? 10 : 12;
        for (size_t pos = 0; pos < bank->first; pos += 4) {
            size_t begin = pointer(data, pos) + 2;
            size_t end = (pos + 4 < bank->first ? pointer(data, pos + 4) : bank->size) - 2;
            if (stride == 12) end = std::min(end, begin + 468 * 2);
            for (size_t field = begin; field + stride * 2 <= end; field += stride * 2) {
                size_t left = field, right = field + stride * 2;
                while (left < right && word(data, left) == 32)
                    left += 2;
                while (right > left && word(data, right - 2) == 32)
                    right -= 2;
                if (right - left < 4) continue;
                const int width = static_cast<int>(right - left) * 8;
                auto first_code = word(data, left);
                if (first_code <= 32 || first_code >= 3443) continue;
                auto candidates = positions.equal_range(hash(low.subspan((first_code - 32) * 32, 32)));
                for (auto it = candidates.first; it != candidates.second; ++it) {
                    int x = it->second.xy % 320, y = it->second.xy / 320;
                    const u32 rgb = it->second.rgb;
                    if (x + width > 320) continue;
                    size_t p = left;
                    for (; p < right; p += 2) {
                        auto code = word(data, p);
                        if (code < 32 || code >= 3443) break;
                        auto tile = ink(f, x + static_cast<int>(p - left) * 8, y, rgb);
                        if (!std::equal(tile.begin(), tile.end(), low.begin() + (code - 32) * 32)) break;
                    }
                    if (p != right) continue;
                    char suffix[48];
                    std::snprintf(suffix, sizeof suffix, "%04zu.%04zu", pos / 4, (field - begin) / 2);
                    auto text = lookup(std::string(bank->prefix) + suffix);
                    if (text.empty()) continue;
                    auto layout =
                        layout_text(utf8_to_utf32(text), font, {static_cast<double>(width), 1, Align::Center});
                    if (layout.overflow || layout.too_many_lines || layout.missing_glyph || layout.lines.empty())
                        continue;
                    if (!changed) output_ = f;
                    changed = true;
                    rect(output_, x, y, width, 16, panel);
                    line(output_, layout.lines.front().text, x + static_cast<int>(layout.lines.front().x_offset),
                         y + 2, white);
                }
            }
        }
    }
    return changed;
}
const Frame &GameText::present(const Frame &f, Bytes low, Bytes high) {
    if (f.width != 320 || f.height != 224 || f.empty() || low.size() != 0x100000 || high.size() != 0x100000)
        return f;
    if (portuguese_ && menu(output_, f)) return output_;
    if (strings_.empty()) return f;
    for (size_t base : {0xb5000u, 0xb0000u, 0xf6000u}) {
        auto data = low.subspan(base);
        auto bank = identify(data, banks_);
        if (!bank) continue;
        const bool bottom = bank->prefix.starts_with("opmes") || bank->prefix.starts_with("vtkall");
        size_t cursor = pointer(high, 0x72368) == base + 0x200000 ? pointer(high, 0x7236c) : 0;
        auto m = recognize(f, low, data, *bank, bottom, cursor);
        if (!m.score || m.tied || !m.pages) continue;
        char record[24];
        std::snprintf(record, sizeof record, "%04zu", m.record);
        auto text = lookup(std::string(bank->prefix) + record);
        if (text.empty()) continue;
        auto slot = word(data, pointer(data, bank->start + 4 * m.record)) & 0x7fff;
        auto name = portuguese_ && !bottom ? speaker(data, bank->start, slot) : Text{};
        output_ = f;
        if (box(output_, paragraph(text, m.page, m.pages), name, bottom)) return output_;
    }
    return fixed_rows(f, low) ? output_ : f;
}
} // namespace wach::i18n
