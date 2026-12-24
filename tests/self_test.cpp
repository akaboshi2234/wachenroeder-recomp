// self_test.cpp - component self-tests for the C++ M0 scaffold.
//
// No game assets or BIOS dumps are needed: the tests exercise configuration and
// JSON/TOML parsers, the i18n string-table/layout stack, locale fallback, the
// recomp block registry and JSONL format, bus/devices, BIOS/backup RAM loading,
// the deterministic framebuffer/mixer, and filesystem helpers.
//
// Built as the `wach_selftest` CTest target; WACH_TEST_SOURCE_DIR points at the
// repository root so sample config/string files are found from any cwd.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "app/module.hpp"
#include "app/portable.hpp"
#include "app/toml_lite.hpp"
#include "audio/mixer.hpp"
#include "game/wachenroeder.hpp"
#include "i18n/encoding.hpp"
#include "i18n/font.hpp"
#include "i18n/game_text.hpp"
#include "i18n/json_mini.hpp"
#include "i18n/locale.hpp"
#include "i18n/string_table.hpp"
#include "i18n/text_layout.hpp"
#include "platform/fs.hpp"
#include "recomp/sh2_lift.hpp"
#include "runtime/recomp.hpp"
#include "runtime/system.hpp"
#include "video/software_renderer.hpp"

namespace {

int g_failures = 0;

// Resolves a repository-relative path against WACH_TEST_SOURCE_DIR.
std::string source_path(const std::string& relative) {
    return wach::fs::utf8_from_path(wach::fs::path_from_utf8(WACH_TEST_SOURCE_DIR) /
                                    wach::fs::path_from_utf8(relative));
}

// Per-run scratch directory under the OS temp directory.
std::string scratch_dir() {
    static const std::string dir =
        wach::fs::utf8_from_path(std::filesystem::temp_directory_path() / "wach_selftest_scratch");
    return dir;
}

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto va = (a);                                                               \
        const auto vb = (b);                                                               \
        if (!(va == vb)) {                                                                 \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ": " #a " == " #b << '\n'; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

void test_toml() {
    using namespace wach::toml;
    Table table;
    std::string error;
    const std::string text =
        "\xEF\xBB\xBF# comment\n"
        "root = \"hello\\n\\u00e9\"\n"
        "num = 0x1F\n"
        "neg = -42\n"
        "under = 1_000_000\n"
        "flag = true\n"
        "arr = [\"a\", \"b\\\"c\", ]\n"
        "\n"
        "[section.sub]\n"
        "key = 'value' # trailing\n";
    // Single-quoted strings are not supported by toml_lite (documented subset); use double quotes.
    std::string fixed = text;
    const std::string bad_line = "key = 'value' # trailing";
    const std::size_t pos = fixed.find(bad_line);
    fixed.replace(pos, bad_line.size(), "key = \"value\" # trailing");
    CHECK(parse(fixed, table, &error));
    CHECK_EQ(table.get_string("root"), std::string("hello\n\xC3\xA9"));
    CHECK_EQ(table.get_int("num"), INT64_C(31));
    CHECK_EQ(table.get_int("neg"), INT64_C(-42));
    CHECK_EQ(table.get_int("under"), INT64_C(1000000));
    CHECK(table.get_bool("flag"));
    const auto arr = table.get_string_array("arr");
    CHECK_EQ(arr.size(), std::size_t(2));
    CHECK_EQ(arr[1], std::string("b\"c"));
    CHECK_EQ(table.get_string("section.sub.key"), std::string("value"));
    CHECK(!table.has("section.missing"));
    CHECK_EQ(table.get_string("missing", "fallback"), std::string("fallback"));

    // Insertion order + set() replacement.
    table.set("section", "sub", Value::make_string("replaced"));  // section.sub.key does not exist as "sub"
    CHECK_EQ(table.get_string("section.sub"), std::string("replaced"));
    table.set("paths", "disc", Value::make_string("x"));
    CHECK_EQ(table.get_string("paths.disc"), std::string("x"));
    table.set("paths", "disc", Value::make_string("y"));
    CHECK_EQ(table.get_string("paths.disc"), std::string("y"));
    CHECK_EQ(table.entries().size(), std::size_t(9));

    // Rendering round-trips through parse().
    std::ostringstream rendered;
    std::string last_section = "<none>";
    for (const auto& entry : table.entries()) {
        if (entry.section != last_section) {
            if (!entry.section.empty()) rendered << '[' << entry.section << "]\n";
            last_section = entry.section;
        }
        rendered << entry.key << " = " << entry.value.to_string() << '\n';
    }
    Table reparsed;
    CHECK(parse(rendered.str(), reparsed, &error));
    CHECK_EQ(reparsed.get_string("root"), std::string("hello\n\xC3\xA9"));
    CHECK_EQ(reparsed.get_string("paths.disc"), std::string("y"));

    // Error cases.
    Table bad;
    CHECK(!parse("[a]\nx = \"unterminated\n", bad, &error));
    CHECK(error.find("line 2") != std::string::npos);
    CHECK(!parse("x = 1\nx = 2\n", bad, &error));
    CHECK(error.find("duplicate") != std::string::npos);
    CHECK(!parse("[[arr]]\nx = 1\n", bad, &error));
    CHECK(!parse("x = 1.5\n", bad, &error));
    CHECK(!parse("x = [1, 2]\n", bad, &error));
    CHECK(!parse("x = \"\\q\"\n", bad, &error));
    CHECK(!parse("[bad section]\n", bad, &error));
    // Lone surrogates in a \u escape are replaced by U+FFFD by append_utf8.
    CHECK(parse("x = \"\\uD800\"\n", bad, &error));
    CHECK_EQ(bad.get_string("x"), std::string("\xEF\xBF\xBD"));
    CHECK(!parse("x = 99999999999999999999999\n", bad, &error));
    CHECK(!parse("key only\n", bad, &error));
    CHECK(!parse("[]\n", bad, &error));
    CHECK(!parse("x = 1 # ok\ny = \n", bad, &error));
    CHECK(error.find("line 2") != std::string::npos);

    // Real files.
    Table cfg;
    CHECK(parse_file(source_path("config.toml"), cfg, &error));
    CHECK_EQ(cfg.get_string("general.game_cfg"), std::string("game.cfg"));
    CHECK_EQ(cfg.get_int("video.width"), INT64_C(704));
    CHECK_EQ(cfg.get_int("video.height"), INT64_C(480));
    CHECK_EQ(cfg.get_string("localization.language"), std::string("ja-JP"));
    CHECK_EQ(cfg.get_string("localization.font.metrics"), std::string("placeholder-monospace"));
    CHECK(!cfg.get_bool("enhancements.widescreen_16_9"));
}

void test_game_profile() {
    wach::game::GameProfile profile;
    std::string error;
    CHECK(wach::game::load_game_profile(source_path("game.cfg"), profile, &error));
    CHECK_EQ(profile.id, std::string("wachenroeder"));
    CHECK_EQ(profile.serial, std::string("GS-9183"));
    CHECK_EQ(profile.disc.ip_size, std::uint64_t(0x1800));
    CHECK_EQ(profile.disc.first_read_address, std::uint64_t(0x06004000));
    CHECK_EQ(profile.disc.boot_executable_bytes, std::uint64_t(404832));
    CHECK_EQ(profile.disc.audio_tracks, 4);
    CHECK_EQ(profile.localization.supported_languages.size(), std::size_t(3));
    CHECK_EQ(profile.localization.string_table_pattern, std::string("strings/{locale}.json"));
    CHECK_EQ(profile.recomp.targets.size(), std::size_t(1));
    CHECK_EQ(profile.recomp.targets[0], std::string("sh2-master"));
    CHECK_EQ(profile.recomp.fallback_log, std::string("logs/fallback.jsonl"));

    wach::game::GameProfile bad;
    CHECK(!wach::game::parse_game_profile("[game]\nid = \"x\"\n", bad, &error));
    CHECK(error.find("title") != std::string::npos);
    CHECK(wach::game::parse_game_profile("[game]\nid=\"x\"\ntitle=\"T\"\nserial=\"S\"\n", bad, &error));
}

void test_json_mini() {
    using namespace wach::i18n;
    Json value;
    std::string error;
    const std::string text =
        "\xEF\xBB\xBF{\"s\":\"a\\n\\t\\\"\\\\\\/\\b\\f\\r\",\"u\":\"\\u00e9\\u20ac\\ud83d\\ude00\","
        "\"n\":-12.5e2,\"i\":0,\"t\":true,\"f\":false,\"z\":null,\"a\":[1,2,{}],\"o\":{\"k\":\"v\"}}";
    CHECK(parse_json(text, value, &error));
    CHECK(value.is_object());
    CHECK_EQ(value.find("s")->as_string(), std::string("a\n\t\"\\/\b\f\r"));
    CHECK_EQ(value.find("u")->as_string(), std::string("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"));
    CHECK(std::fabs(value.find("n")->as_number() - (-1250.0)) < 1e-9);
    CHECK_EQ(value.find("i")->as_number(), 0.0);
    CHECK(value.find("t")->as_bool());
    CHECK(!value.find("f")->as_bool(true));
    CHECK(value.find("z")->is_null());
    CHECK_EQ(value.find("a")->items().size(), std::size_t(3));
    CHECK_EQ(value.find("o")->find("k")->as_string(), std::string("v"));
    CHECK(value.find("missing") == nullptr);

    Json bad;
    CHECK(!parse_json("{\"a\":1} trailing", bad, &error));
    CHECK(!parse_json("[1,2", bad, &error));
    CHECK(!parse_json("\"\\ud800\"", bad, &error));
    CHECK(!parse_json("\"\\udc00\"", bad, &error));
    CHECK(!parse_json("01", bad, &error));
    CHECK(!parse_json("", bad, &error));
    CHECK(!parse_json("{\"a\":\"line\nbreak\"}", bad, &error));
    std::string deep = "[";
    for (int i = 0; i < 200; ++i) deep += "[";
    for (int i = 0; i < 200; ++i) deep += "]";
    CHECK(!parse_json(deep, bad, &error));

    Json escaped;
    CHECK(parse_json("{\"emoji\":\"\\ud83d\\ude00\",\"e\":\"\\u00e9\"}", escaped, &error));
    CHECK_EQ(escaped.find("emoji")->as_string(), std::string("\xF0\x9F\x98\x80"));
    CHECK_EQ(escaped.find("e")->as_string(), std::string("\xC3\xA9"));
}

void test_encoding() {
    using namespace wach::i18n;
    CHECK_EQ(std::string(pt_br_required_glyphs()), std::string("áàâãéêíóôõúçÁÀÂÃÉÊÍÓÔÕÚÇüÜ"));
    CHECK_EQ(utf8_to_utf32(pt_br_required_glyphs()).size(), std::size_t(26));
    CHECK(is_valid_utf8("Wachenröder — ação ção"));
    CHECK(!is_valid_utf8("\xC3\x28"));
    CHECK(!is_valid_utf8("\xED\xA0\x80"));  // surrogate
    bool ok = false;
    const std::u32string decoded = utf8_to_utf32("A\xC3\xA9\xF0\x9F\x98\x80", &ok);
    CHECK(ok);
    CHECK_EQ(decoded.size(), std::size_t(3));
    CHECK_EQ(decoded[1], U'\u00e9');
    CHECK_EQ(decoded[2], U'\U0001F600');
    CHECK_EQ(utf32_to_utf8(decoded), std::string("A\xC3\xA9\xF0\x9F\x98\x80"));
    bool bad_ok = true;
    const std::u32string broken = utf8_to_utf32("a\xFFz", &bad_ok);
    CHECK(!bad_ok);
    CHECK_EQ(broken.size(), std::size_t(3));
    CHECK_EQ(broken[2], U'z');
    CHECK_EQ(broken[1], U'\uFFFD');
    CHECK_EQ(utf32_to_utf8(std::u32string(1, static_cast<char32_t>(0xD800))), std::string("\xEF\xBF\xBD"));
    CHECK_EQ(utf8_to_utf32(utf32_to_utf8(U"ção — 日本語")).size(), std::size_t(9));
    CHECK(is_cjk(U'日'));
    CHECK(is_cjk(U'あ'));
    CHECK(is_cjk(U'　'));  // fullwidth space U+3000
    CHECK(!is_cjk(U'é'));
    CHECK(!is_cjk(U'A'));
    CHECK(is_combining(U'\u0301'));
    CHECK_EQ(codepoint_columns(U'\u0301'), 0);
    CHECK_EQ(codepoint_columns(U'日'), 2);
    CHECK_EQ(codepoint_columns(U'é'), 1);
    CHECK_EQ(text_columns(utf8_to_utf32("ação 日本")), 9);
}

void test_string_tables() {
    using namespace wach::i18n;
    StringTable demo;
    std::string error;
    CHECK(demo.load_file(source_path("strings/examples/demo.pt-BR.json"), &error));
    CHECK_EQ(demo.schema(), std::string("wach.stringtable/1"));
    CHECK_EQ(demo.locale(), std::string("pt-BR"));
    CHECK_EQ(demo.game(), std::string("wachenroeder"));
    CHECK_EQ(demo.revision(), 1);
    CHECK_EQ(demo.entries().size(), std::size_t(6));
    const StringEntry* e2 = demo.find("demo.0002");
    CHECK(e2 != nullptr);
    if (e2 != nullptr) {
        CHECK(!e2->speaker.has_value());
        CHECK_EQ(*e2->original_jp, std::string("{PLAYER}、ようこそ。\n準備はいいか？"));
        CHECK_EQ(e2->control_codes.size(), std::size_t(2));
        CHECK(e2->preserve_linebreaks);
        CHECK_EQ(*e2->max_width, 26);
        CHECK_EQ(*e2->max_lines, 2);
        CHECK_EQ(e2->status, std::string("draft"));
        CHECK_EQ(*StringTable::display_text(*e2), std::string("{PLAYER}, bem-vindo.\nPronto para começar?"));
    }
    const StringEntry* e5 = demo.find("demo.0005");
    CHECK(e5 != nullptr);
    if (e5 != nullptr) {
        CHECK_EQ(e5->box, std::string("menu"));
        CHECK(!e5->notes.empty());
    }
    CHECK(demo.find("missing") == nullptr);

    StringTable pt;
    CHECK(pt.load_file(source_path("strings/pt-BR.json"), &error));
    CHECK(pt.find("opmes.04.0002") != nullptr);
    const PixelFont pixel;
    CHECK(check_pt_br_coverage(pixel).complete());
    CHECK(pixel.glyph(U'ç') != pixel.glyph(U'c'));
    CHECK(pixel.glyph(U'ã') != pixel.glyph(U'a'));
    CHECK(pixel.glyph(U'．') == pixel.glyph(U'.'));
    CHECK(pixel.glyph(U'？') == pixel.glyph(U'?'));
    for (const auto& entry : pt.entries()) {
        if (!entry.target_pt_br) continue;
        auto layout = layout_text(utf8_to_utf32(*entry.target_pt_br), pixel, {288, 0, Align::Left});
        CHECK(!layout.missing_glyph);
        CHECK(!layout.overflow);
    }
    StringTable ja, en;
    CHECK(ja.load_file(source_path("strings/ja-JP.json"), &error));
    CHECK(en.load_file(source_path("strings/en-US.json"), &error));

    // Failure leaves the previous table intact.
    CHECK(!demo.load_from_string("{\"schema\":\"wrong/1\",\"locale\":\"pt-BR\",\"entries\":[]}", &error));
    CHECK_EQ(demo.entries().size(), std::size_t(6));
    CHECK(!demo.load_from_string("{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":[{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\"},{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\"}]}", &error));
    CHECK(error.find("duplicate") != std::string::npos);
    CHECK_EQ(demo.entries().size(), std::size_t(6));
    CHECK(!demo.load_from_string("{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":[{\"id\":\"a\",\"context\":\"c\",\"status\":\"bogus\"}]}", &error));
    CHECK(!demo.load_from_string("{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":[{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\",\"max_width\":0}]}", &error));
    CHECK(!demo.load_from_string("{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":[{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\",\"max_width\":1.5}]}", &error));
    CHECK(!demo.load_from_string("{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":[{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\",\"max_width\":true}]}", &error));
    CHECK(!demo.load_from_string("{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":[{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\",\"speaker\":5}]}", &error));
    CHECK(!demo.load_from_string("{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":[{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\",\"control_codes\":[1]}]}", &error));

    // Display fallback chain and unicode escapes.
    StringTable custom;
    CHECK(custom.load_from_string(
        "{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":["
        "{\"id\":\"a\",\"context\":\"c\",\"status\":\"todo\",\"ref_en\":\"Ref \\u00e9\",\"target_pt_br\":null},"
        "{\"id\":\"b\",\"context\":\"c\",\"status\":\"todo\",\"original_jp\":\"JP\",\"ref_en\":null,\"target_pt_br\":null},"
        "{\"id\":\"c\",\"context\":\"c\",\"status\":\"skip\"}]}",
        &error));
    CHECK_EQ(custom.entries().size(), std::size_t(3));
    CHECK_EQ(*StringTable::display_text(custom.entries()[0]), std::string("Ref \xC3\xA9"));
    CHECK_EQ(*StringTable::display_text(custom.entries()[1]), std::string("JP"));
    CHECK(!StringTable::display_text(custom.entries()[2]).has_value());
    CHECK_EQ(custom.entries()[0].max_width, std::optional<int>());
    CHECK(!custom.load_file("does-not-exist.json", &error));
}

std::u32string U(const char* utf8) { return wach::i18n::utf8_to_utf32(utf8); }
std::string A(const std::u32string& text) { return wach::i18n::utf32_to_utf8(text); }

void test_game_text_battle_overlay() {
    using namespace wach;
    using namespace wach::i18n;
    std::string error;
    StringTable table;
    CHECK(table.load_from_string(
        "{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":["
        "{\"id\":\"mm01.02.0000.0000\",\"context\":\"test\",\"status\":\"approved\",\"target_pt_br\":\"Comandos\"}]}",
        &error));

    // Synthetic MM01.PS:2-shaped bank: one 16-word record field, eight visible
    // glyphs (code 307) followed by ideographic-space padding. Source-free,
    // like game_index.inc: only a signature and layout are supplied.
    std::vector<u8> low(0x100000, 0), high(0x100000, 0);
    constexpr u32 code = 307;
    constexpr size_t glyph_offset = (code - 32) * 32;
    std::array<u8, 32> glyph{};
    for (int row = 0; row < 16; ++row) {
        const u16 bits = row == 0 ? 0xffff : 0x8001;
        glyph[static_cast<size_t>(row * 2)] = static_cast<u8>(bits >> 8);
        glyph[static_cast<size_t>(row * 2 + 1)] = static_cast<u8>(bits & 0xff);
    }
    std::copy(glyph.begin(), glyph.end(), low.begin() + glyph_offset);

    std::array<u8, 40> raw{};
    raw[3] = 4;  // pointer table: one record at offset 4
    for (size_t i = 0; i < 8; ++i) {
        raw[6 + i * 2] = static_cast<u8>(code >> 8);
        raw[7 + i * 2] = static_cast<u8>(code & 0xff);
        raw[22 + i * 2] = 0;
        raw[23 + i * 2] = 0x20;
    }
    const TextBank bank{0, 4, raw.size(), verify::fnv1a64(raw), "mm01.02."};
    std::copy(raw.begin(), raw.end(), low.begin() + 0x800);
    std::array<TextBank, 1> banks{bank};

    const auto make_frame = [&](u32 ink) {
        video::FrameBuffer frame;
        frame.resize(320, 224);
        frame.clear(0xff202020u);
        for (size_t i = 0; i < 8; ++i)
            for (int row = 0; row < 16; ++row)
                for (int col = 0; col < 16; ++col) {
                    const u16 bits = row == 0 ? 0xffff : 0x8001;
                    if (bits & (0x8000u >> col))
                        frame.pixels[static_cast<size_t>((16 + row) * 320 + 16 + i * 16 + col)] = ink;
                }
        return frame;
    };

    GameText text(table, banks);
    for (u32 ink : {0xfff8f8f8u, 0xffa0a0a0u}) {
        auto frame = make_frame(ink);
        const auto& out = text.present(frame, low, high);
        CHECK(&out != &frame);
        CHECK_EQ(out.pixels[static_cast<size_t>(16 * 320 + 16)], 0xff101821u);  // panel
        CHECK_EQ(frame.pixels[static_cast<size_t>(16 * 320 + 16)], ink);        // input untouched
    }
    auto dark = make_frame(0xff808080u);
    const auto& untouched = text.present(dark, low, high);
    CHECK(&untouched == &dark);
}

void test_text_layout() {
    using namespace wach::i18n;
    PlaceholderFont font(1.0);
    CoverageReport coverage = check_pt_br_coverage(font);
    CHECK(coverage.complete());
    CHECK_EQ(coverage.missing.size(), std::size_t(0));

    // Basic word wrap (cell width 1.0 so columns == widths for Latin text).
    {
        auto lines = wrap_line(U("O Equipamento de Refino a Vapor está funcionando."), font, 30.0);
        CHECK(lines.size() >= 2);
        for (const auto& line : lines) {
            CHECK(line.width <= 30.0);
            CHECK(!line.overflow);
        }
        CHECK_EQ(A(lines[0].text), std::string("O Equipamento de Refino a"));
        CHECK_EQ(A(lines[1].text), std::string("Vapor está funcionando."));
    }
    // Hyphen break keeps the hyphen.
    {
        auto lines = wrap_line(U("um texto bem-composto para teste"), font, 14.0);
        CHECK(!lines.empty());
        if (!lines.empty()) CHECK_EQ(A(lines[0].text), std::string("um texto bem-"));
    }
    // CJK breaks around wide characters (placeholder cell 2.0 => 2 columns each).
    {
        PlaceholderFont wide(2.0);
        auto lines = wrap_line(U("日本語のテキスト"), wide, 4.0);
        CHECK_EQ(lines.size(), std::size_t(4));
        CHECK_EQ(A(lines[0].text), std::string("日本"));
        CHECK_EQ(A(lines[3].text), std::string("スト"));
        for (const auto& line : lines) CHECK(line.width <= 4.0);
        auto lines_off = wrap_line(U("日本語のテキスト"), wide, 4.0, false);
        CHECK_EQ(lines_off.size(), std::size_t(4));
        for (std::size_t i = 0; i < 3; ++i) CHECK(lines_off[i].overflow);
        CHECK(!lines_off[3].overflow);  // final remainder fits exactly, so it was not split
    }
    // Unbreakable over-wide word is flagged, not clipped.
    {
        auto lines = wrap_line(U("Pneumoultramicroscopicosilicovulcanoconiotico ok"), font, 10.0);
        CHECK(lines.size() >= 2);
        CHECK(lines[0].overflow);
        CHECK_EQ(lines[0].width, 10.0);
        CHECK(!lines.back().overflow);
    }
    // Combining marks add zero width.
    {
        auto lines = wrap_line(U("a\u0301b\u0301c\u0301d\u0301"), font, 4.0);
        CHECK_EQ(lines.size(), std::size_t(1));
        CHECK_EQ(lines[0].width, 4.0);
    }
    // Empty explicit line.
    {
        auto lines = wrap_line(U(""), font, 10.0);
        CHECK_EQ(lines.size(), std::size_t(1));
        CHECK(lines[0].text.empty());
    }

    // layout_text: explicit newlines, limits, alignment, missing glyph.
    {
        LayoutOptions options;
        options.max_width = 10.0;
        options.max_lines = 2;
        options.align = Align::Center;
        auto result = layout_text(U("abc def ghi jkl\nshort"), font, options);
        CHECK(result.too_many_lines);
        CHECK_EQ(result.lines.size(), std::size_t(3));
        CHECK(result.lines[1].explicit_break);
        CHECK(!result.lines[2].explicit_break);
        CHECK(std::fabs(result.lines[2].x_offset - 2.5) < 1e-9);
        CHECK(!result.missing_glyph);
        CHECK(!result.overflow);
    }
    {
        LayoutOptions options;
        options.max_width = 0.0;
        options.align = Align::Right;
        auto result = layout_text(U("abcde\nxy"), font, options);
        CHECK_EQ(result.lines.size(), std::size_t(2));
        CHECK(result.lines[0].explicit_break);
        CHECK_EQ(result.lines[0].x_offset, 0.0);
        CHECK_EQ(result.lines[1].x_offset, 3.0);
        CHECK_EQ(result.widest_line, 5.0);
    }
    {
        // demo.0005 wraps to 2 lines at max_width 16 columns.
        auto result = wrap_text(U("Equipamento de Refino a Vapor"), font, 16.0);
        CHECK_EQ(result.lines.size(), std::size_t(2));
        CHECK(!result.overflow);
        CHECK_EQ(A(result.lines[0].text), std::string("Equipamento de"));
        CHECK_EQ(A(result.lines[1].text), std::string("Refino a Vapor"));
    }
    {
        auto result = wrap_text(U("abc"), font, 10.0);
        CHECK(std::fabs(aligned_offset(4.0, 10.0, Align::Left)) < 1e-9);
        CHECK(std::fabs(aligned_offset(4.0, 10.0, Align::Center) - 3.0) < 1e-9);
        CHECK(std::fabs(aligned_offset(4.0, 10.0, Align::Right) - 6.0) < 1e-9);
        CHECK(std::fabs(aligned_offset(12.0, 10.0, Align::Right)) < 1e-9);
    }

    // Missing glyph detection via a restrictive metrics implementation.
    struct AsciiOnly final : GlyphMetrics {
        double advance(char32_t cp) const override { return cp < 0x80 ? 1.0 : 1.0; }
        bool has_glyph(char32_t cp) const override { return cp < 0x80; }
    } ascii;
    const CoverageReport partial = check_pt_br_coverage(ascii);
    CHECK_EQ(partial.missing.size(), std::size_t(26));
    auto result = wrap_text(U("ação"), ascii, 10.0);
    CHECK(result.missing_glyph);
}

void test_locale() {
    using namespace wach::i18n;
    CHECK(is_supported_locale("ja-JP"));
    CHECK(is_supported_locale("en-US"));
    CHECK(is_supported_locale("pt-BR"));
    CHECK(!is_supported_locale("fr-FR"));
    const auto pt = fallback_chain("pt-BR");
    CHECK_EQ(pt.size(), std::size_t(3));
    CHECK_EQ(pt[0], std::string("pt-BR"));
    CHECK_EQ(pt[1], std::string("en-US"));
    CHECK_EQ(pt[2], std::string("ja-JP"));
    const auto en = fallback_chain("en-US");
    CHECK_EQ(en.size(), std::size_t(2));
    const auto ja = fallback_chain("ja-JP");
    CHECK_EQ(ja.size(), std::size_t(1));
    const auto fr = fallback_chain("fr-FR");
    CHECK_EQ(fr.size(), std::size_t(4));
    CHECK_EQ(fr[0], std::string("fr-FR"));
    CHECK_EQ(resolve_locale("pt-BR", {"ja-JP", "en-US"}), std::string("en-US"));
    CHECK_EQ(resolve_locale("pt-BR", {"ja-JP"}), std::string("ja-JP"));
    CHECK_EQ(resolve_locale("fr-FR", {"pt-BR", "ja-JP"}), std::string("pt-BR"));
    CHECK_EQ(resolve_locale("ja-JP", {"pt-BR", "en-US"}), std::string(""));

    LocaleManager manager;
    CHECK(manager.select("pt-BR"));
    CHECK_EQ(manager.active(), std::string("pt-BR"));
    CHECK(!manager.fallback_used());
    manager.set_available({"ja-JP", "en-US"});
    CHECK(manager.select("pt-BR"));
    CHECK_EQ(manager.active(), std::string("en-US"));
    CHECK(manager.fallback_used());
    CHECK(manager.select("fr-FR"));
    CHECK_EQ(manager.active(), std::string("en-US"));
    CHECK(manager.fallback_used());
    manager.set_available({});
    CHECK(!manager.select("pt-BR"));
    CHECK(manager.active().empty());
}

// ---------------------------------------------------------------------------
// Recomp registry
// ---------------------------------------------------------------------------
void probe_master_block(wach::Sh2&, wach::Bus&) {}
void probe_slave_block(wach::Sh2&, wach::Bus&) {}
WACH_REGISTER_BLOCK(wach::CpuRole::Master, 0x06004000u, &probe_master_block);

void test_recomp() {
    using namespace wach;
    BlockRegistry& generated = generated_blocks();
    CHECK(generated.lookup(CpuRole::Master, 0x06004000u) == &probe_master_block);
    CHECK(generated.lookup(CpuRole::Master, 0x06004004u) == nullptr);
    CHECK_EQ(generated.registered_count(), std::size_t(1));
    BlockRegistrar extra(CpuRole::Slave, 0x06008000u, &probe_slave_block, "0;1");
    CHECK(generated.lookup(CpuRole::Slave, 0x06008000u) == &probe_slave_block);
    CHECK_EQ(generated.registered_count(), std::size_t(2));

    BlockRegistry registry;
    registry.set_active_module("0;1");
    registry.register_block(CpuRole::Master, 0x06004000u, &probe_master_block);
    registry.register_block(CpuRole::Master, 0x06004010u, &probe_master_block);
    registry.register_block(CpuRole::Slave, 0x06004000u, &probe_slave_block, "0;1");
    CHECK_EQ(registry.registered_count(), std::size_t(3));
    CHECK_EQ(registry.block_count(), std::size_t(3));

    registry.record_fallback_hit(CpuRole::Master, 0x06004000u, 16, 2);
    registry.record_fallback_hit(CpuRole::Master, 0x06004010u, 12, 1);
    registry.record_aot_hit(CpuRole::Master, 0x06004000u, 16, 5);
    registry.record_aot_hit(CpuRole::Slave, 0x06008000u, 8, 3);
    registry.record_edge(CpuRole::Master, 0x06004000u, CpuRole::Master, 0x06004010u, EdgeKind::Fallthrough);
    registry.record_edge(CpuRole::Master, 0x06004000u, CpuRole::Master, 0x06004010u, EdgeKind::Fallthrough);
    registry.record_edge(CpuRole::Master, 0x06004000u, CpuRole::Master, 0x06004010u, EdgeKind::Branch);
    registry.record_edge(CpuRole::Master, 0x06004000u, CpuRole::Slave, 0x06008000u, EdgeKind::Call);
    registry.record_edge(CpuRole::Master, 0x06004000u, CpuRole::Master, 0x06004010u, EdgeKind::Indirect);
    registry.set_active_module("EVTTK01.PAC");
    registry.record_fallback_hit(CpuRole::Master, 0x06002000u, 4, 0);
    registry.record_fallback_hit(CpuRole::Master, 0x06002000u, 0, 7);

    CHECK_EQ(registry.total_hits(), std::uint64_t(6));
    CHECK_EQ(registry.total_fallback_hits(), std::uint64_t(4));
    CHECK_EQ(registry.total_aot_hits(), std::uint64_t(2));
    CHECK_EQ(registry.block_count(), std::size_t(5));

    const std::string jsonl = registry.to_jsonl();
    const std::string expected_master =
        "{\"cpu\":\"master\",\"pc\":\"0x06004000\",\"hits\":2,\"size\":16,\"module\":\"0;1\",\"first_frame\":2,"
        "\"last_frame\":5,\"edges\":[{\"to\":\"0x06004010\",\"kind\":\"branch\",\"hits\":1},"
        "{\"to\":\"0x06004010\",\"kind\":\"fallthrough\",\"hits\":2},"
        "{\"to\":\"0x06004010\",\"kind\":\"indirect\",\"hits\":1},"
        "{\"to\":\"0x06008000\",\"kind\":\"call\",\"hits\":1,\"cpu\":\"slave\"}]}\n";
    CHECK(jsonl.find(expected_master) != std::string::npos);
    CHECK(jsonl.find("{\"cpu\":\"slave\",\"pc\":\"0x06004000\",\"hits\":0,\"module\":\"0;1\",\"edges\":[]}\n") != std::string::npos);
    CHECK(jsonl.find("{\"cpu\":\"slave\",\"pc\":\"0x06008000\",\"hits\":1,\"size\":8,\"module\":\"0;1\",\"first_frame\":3,\"last_frame\":3,\"edges\":[]}\n") != std::string::npos);
    CHECK(jsonl.find("{\"cpu\":\"master\",\"pc\":\"0x06002000\",\"hits\":2,\"size\":4,\"module\":\"EVTTK01.PAC\",\"first_frame\":0,\"last_frame\":7,\"edges\":[]}\n") != std::string::npos);
    // Records sorted by (cpu role, pc): master 0x06002000, master 0x06004000, master 0x06004010, slave 0x06004000, slave 0x06008000
    CHECK(jsonl.find("\"pc\":\"0x06002000\"") < jsonl.find("\"pc\":\"0x06004000\""));
    CHECK(jsonl.find("{\"cpu\":\"master\",\"pc\":\"0x06004000\"") < jsonl.find("{\"cpu\":\"slave\",\"pc\":\"0x06004000\""));
    CHECK(!registry.write_jsonl_file("Z:/definitely/not/a/dir/fallback.jsonl", nullptr));
    CHECK_EQ(BlockRegistry().to_jsonl(), std::string(""));

    // Self-modifying code invalidation: writes into a page containing a
    // registered block force interpreter fallback for that page only.
    BlockRegistry smc;
    smc.register_block(CpuRole::Master, 0x06004000u, &probe_master_block, "0;1", 4u, 1u);
    smc.register_block(CpuRole::Master, 0x06008000u, &probe_master_block, "0;1", 4u, 1u);
    CHECK(smc.lookup_dispatch(CpuRole::Master, 0x06004000u).fn == &probe_master_block);
    CHECK_EQ(smc.invalidated_code_pages(), std::size_t(0));
    smc.note_code_write(0x0600C000u, 4u);  // page without code blocks
    CHECK_EQ(smc.invalidated_code_pages(), std::size_t(0));
    CHECK_EQ(smc.code_page_write_count(), std::uint64_t(0));
    smc.note_code_write(0x06004FFEu, 4u);  // straddles into 0x06005 but only 0x06004 holds code
    CHECK_EQ(smc.invalidated_code_pages(), std::size_t(1));
    CHECK_EQ(smc.code_page_write_count(), std::uint64_t(1));
    CHECK(smc.lookup(CpuRole::Master, 0x06004000u) == nullptr);
    CHECK(smc.lookup_dispatch(CpuRole::Master, 0x06004000u).fn == nullptr);
    CHECK(smc.lookup_dispatch(CpuRole::Master, 0x06008000u).fn == &probe_master_block);
    smc.note_code_write(0x26008000u, 2u);  // cache-through alias invalidates the same page
    CHECK_EQ(smc.invalidated_code_pages(), std::size_t(2));
    CHECK(smc.lookup_dispatch(CpuRole::Master, 0x06008000u).fn == nullptr);
    smc.clear();
    CHECK_EQ(smc.invalidated_code_pages(), std::size_t(0));
    CHECK_EQ(smc.code_page_write_count(), std::uint64_t(0));
}

void test_bus_system() {
    using namespace wach;
    System system;
    SystemConfig cfg;
    cfg.video_width = 64;
    cfg.video_height = 32;
    std::string error;
    CHECK(system.reset(cfg, &error));
    CHECK_EQ(system.frame(), 0u);
    CHECK(!system.bios().loaded());

    Bus& bus = system.bus();
    // WRAM-L and cache-through canonicalisation (0x20200000 -> 0x00200000).
    bus.write32(addr::WRAM_L_BASE, 0x11223344u);
    CHECK_EQ(bus.read8(addr::WRAM_L_BASE), u8(0x11));
    CHECK_EQ(bus.read16(addr::WRAM_L_BASE + 2u), u16(0x3344));
    CHECK_EQ(bus.read32(0x20200000u), 0x11223344u);
    CHECK_EQ(bus.read32(addr::WRAM_L_BASE), 0x11223344u);
    // WRAM-H mirror across 32 MiB window.
    bus.write32(addr::WRAM_H_BASE, 0xAABBCCDDu);
    CHECK_EQ(bus.read32(addr::WRAM_H_BASE + 0x00100000u), 0xAABBCCDDu);
    CHECK_EQ(bus.read32(addr::WRAM_H_BASE + 0x01F00000u), 0xAABBCCDDu);
    bus.write32(addr::WRAM_H_END - 3u, 0xCAFEBABEu);
    CHECK_EQ(bus.read32(addr::WRAM_H_BASE + 0x000FFFFCu), 0xCAFEBABEu);
    CHECK_EQ(bus.read32(addr::WRAM_H_END - 3u), 0xCAFEBABEu);
    // Self-modifying code hook: a WRAM-H write into a page with a registered
    // block invalidates that block so dispatch falls back to the interpreter.
    {
        BlockRegistry smc_registry;
        smc_registry.register_block(CpuRole::Master, 0x06004300u, &probe_master_block, "0;1", 4u, 1u);
        system.set_block_registry(&smc_registry);
        CHECK(system.blocks().lookup_dispatch(CpuRole::Master, 0x06004300u).fn == &probe_master_block);
        bus.write32(0x26004300u, 0x12345678u);  // cache-through alias still hits WRAM-H
        CHECK_EQ(smc_registry.invalidated_code_pages(), std::size_t(1));
        CHECK_EQ(smc_registry.code_page_write_count(), std::uint64_t(1));
        CHECK(system.blocks().lookup_dispatch(CpuRole::Master, 0x06004300u).fn == nullptr);
        CHECK_EQ(bus.read32(0x06004300u), 0x12345678u);
        system.set_block_registry(nullptr);
    }
    // CRAM mirror in 0x05F00000-0x05F7FFFF (4 KiB backing).
    bus.write16(addr::VDP2_CRAM_BASE + 0x10u, 0x7FFF);
    CHECK_EQ(bus.read16(addr::VDP2_CRAM_BASE + 0x1010u), u16(0x7FFF));
    CHECK_EQ(bus.read16(addr::VDP2_CRAM_BASE + 0x20010u), u16(0x7FFF));
    // Sound RAM and VDP VRAM storage.
    bus.write8(addr::SOUND_RAM_BASE + 5u, 0x42);
    CHECK_EQ(bus.read8(addr::SOUND_RAM_BASE + 5u), u8(0x42));
    bus.write16(addr::VDP1_VRAM_BASE + 2u, 0xBEEF);
    CHECK_EQ(bus.read16(addr::VDP1_VRAM_BASE + 2u), u16(0xBEEF));
    // VDP1 registers: 16-bit interface; byte accesses are ignored/return 0,
    // write-only registers read 0 and TVMR status (0x16) returns 0x1000 plus
    // the mirrored PTMR/FBCR/TVMR fields.
    bus.write8(addr::VDP1_REGS_BASE, 0x5Au);
    CHECK_EQ(bus.read8(addr::VDP1_REGS_BASE), u8(0x00));
    bus.write16(addr::VDP1_REGS_BASE, 0x0005u);        // TVMR: 16-bit color, 512x256
    bus.write16(addr::VDP1_REGS_BASE + 2u, 0x0012u);   // FBCR bits mirrored in TVMR status
    CHECK_EQ(bus.read16(addr::VDP1_REGS_BASE), u16(0x0000));  // TVMR is write-only
    CHECK_EQ(bus.read16(addr::VDP1_REGS_BASE + 0x16u), u16(0x1095));
    CHECK_EQ(bus.read16(addr::VDP1_REGS_BASE + 0x18u), u16(0x0000));
    // SMPC: byte, mirrored and word writes to COMREG trigger commands.
    bus.write8(addr::SMPC_BASE + 0x1Fu, 0x02u);
    CHECK(system.smpc().slave_enabled());
    CHECK_EQ(system.smpc().command_count(), std::uint64_t(1));
    CHECK_EQ(system.smpc().last_command(), 0x02u);
    CHECK_EQ(bus.read8(addr::SMPC_BASE + 0x1Fu), u8(0x02));
    CHECK_EQ(bus.read8(addr::SMPC_BASE + 0x9Fu), u8(0x02));  // 128-byte mirror
    system.smpc().reset();
    CHECK(!system.smpc().slave_enabled());
    bus.write8(addr::SMPC_BASE + 0x1Fu, 0x02u);
    CHECK(system.smpc().slave_enabled());
    CHECK_EQ(system.smpc().command_count(), std::uint64_t(1));
    system.smpc().reset();
    bus.write16(addr::SMPC_BASE + 0x1Fu, 0x0200u);  // first byte 0x1F = 0x02
    CHECK(system.smpc().slave_enabled());
    CHECK_EQ(system.smpc().last_command(), 0x02u);
    // Other SMPC commands counted but not decoded.
    bus.write8(addr::SMPC_BASE + 0x1Fu, 0x00u);
    CHECK_EQ(system.smpc().command_count(), std::uint64_t(2));
    CHECK_EQ(system.smpc().last_command(), 0x00u);
    CHECK(system.smpc().slave_enabled());

    // Unmapped accesses return 0 and are counted.
    const u64 reads_before = bus.unmapped_reads();
    CHECK_EQ(bus.read32(0x04000000u), 0u);
    CHECK_EQ(bus.unmapped_reads(), reads_before + 1u);
    const u64 writes_before = bus.unmapped_writes();
    bus.write8(0x04000000u, 0x55u);
    CHECK_EQ(bus.unmapped_writes(), writes_before + 1u);
    CHECK_EQ(bus.last_unmapped_address(), 0x04000000u);

    // CD block disc seam + register storage.
    struct FakeDisc final : DiscAccess {
        u32 sector_count() const override { return 3; }
        bool read_user_sector(u32 lba, std::span<u8> out_2048) override {
            if (lba >= 3 || out_2048.size() < 2048) return false;
            out_2048[0] = static_cast<u8>(lba);
            return true;
        }
    } fake;
    system.cd_block().set_disc(&fake);
    CHECK(system.cd_block().disc() == &fake);
    CHECK_EQ(bus.read8(addr::CD_BLOCK_BASE + 0x123u), u8(0));
    CHECK_EQ(bus.read8(0x25890000u), u8(0));

    // CDDA transport bookkeeping.
    const CddaTrack tracks[2] = {{2, 189340, 100, 0}, {3, 189440, 200, 150}};
    system.cdda().set_tracks(tracks);
    CHECK_EQ(system.cdda().tracks().size(), std::size_t(2));
    CHECK(system.cdda().play(3, true));
    CHECK(system.cdda().playing());
    CHECK_EQ(system.cdda().current_track(), u8(3));
    CHECK(!system.cdda().play(9));
    CHECK(system.cdda().playing());
    CHECK(system.cdda().advance(202));
    CHECK_EQ(system.cdda().position_frames(), 2u);
    system.cdda().stop();
    CHECK(!system.cdda().playing());

    // SH-2 interpreter: run a tiny program from WRAM-L:
    //   0x00200000  D103  MOV.L @(0x00200010),R1  ; R1 = 0x12345678
    //   0x00200002  6013  MOV   R1,R0
    //   0x00200004  E1FF  MOV   #-1,R1
    //   0x00200006  301C  ADD   R1,R0             ; R0 = 0x12345677
    //   0x00200008  000B  RTS                     ; returns to PR (0)
    //   0x0020000A  0009  NOP                     ; delay slot
    //   0x00200010  12345678  literal
    {
        bus.write16(addr::WRAM_L_BASE + 0x00u, 0xD103u);
        bus.write16(addr::WRAM_L_BASE + 0x02u, 0x6013u);
        bus.write16(addr::WRAM_L_BASE + 0x04u, 0xE1FFu);
        bus.write16(addr::WRAM_L_BASE + 0x06u, 0x301Cu);  // ADD R1,R0
        bus.write16(addr::WRAM_L_BASE + 0x08u, 0x000Bu);
        bus.write16(addr::WRAM_L_BASE + 0x0Au, 0x0009u);
        bus.write32(addr::WRAM_L_BASE + 0x10u, 0x12345678u);
        Sh2 cpu(CpuRole::Master);
        cpu.reset(addr::WRAM_L_BASE);
        for (int i = 0; i < 6; ++i) {
            CHECK(cpu.step(bus) == Sh2::StepStatus::Ok);
        }
        CHECK_EQ(cpu.state().r[0], 0x12345677u);
        CHECK_EQ(cpu.state().pc, 0u);  // RTS returned to PR (0)
        CHECK_EQ(cpu.illegal_instructions(), std::uint64_t(0));
        CHECK_EQ(cpu.instructions_executed(), std::uint64_t(6));
    }
    // MC68EC000: stepping a freshly reset core fetches the first instruction
    // from sound RAM and accounts a positive cycle cost.
    CHECK(system.m68k().step(bus) > 0u);
    CHECK_EQ(system.m68k().step_attempts(), std::uint64_t(1));
    system.m68k().set_reset_vector(0x1234u, 0x5678u);
    CHECK_EQ(system.m68k().state().a[7], 0x1234u);
    CHECK_EQ(system.m68k().state().pc, 0x5678u);
    Sh2 probe(CpuRole::Master);
    probe.reset(0x06004000u);
    probe.set_t(true);
    probe.set_s(true);
    probe.set_q(true);
    probe.set_m(true);
    probe.set_interrupt_mask(7);
    CHECK(probe.t() && probe.s() && probe.q() && probe.m());
    CHECK_EQ(probe.interrupt_mask(), u8(7));
    const u64 h1 = probe.state_hash();
    probe.set_reg(3, 0xDEADBEEFu);
    CHECK_EQ(probe.reg(3), 0xDEADBEEFu);
    CHECK_EQ(probe.reg(19), 0xDEADBEEFu);  // masked to 4 bits
    CHECK(probe.state_hash() != h1);

    // Frame loop and checkpoint determinism.
    system.run_frame();
    CHECK_EQ(system.frame(), 1u);
    const auto cp1 = system.checkpoint();
    CHECK_EQ(cp1.frame, 1u);
    CHECK_EQ(cp1.hashes.size(), std::size_t(6));
    CHECK_EQ(cp1.hashes[0].first, std::string("master"));
    CHECK_EQ(cp1.hashes[5].first, std::string("sound_ram"));
    const std::string line1 = verify::format_checkpoint(cp1);
    CHECK(line1.rfind("{\"frame\":1,\"hashes\":{\"master\":\"", 0) == 0);
    CHECK_EQ(line1.back(), '}');
    // Changing VRAM alters the checkpoint's vram hash.
    bus.write8(addr::VDP2_VRAM_BASE, 0x99u);
    CHECK(system.checkpoint().hashes[3].second != cp1.hashes[3].second);
    system.run_frames(4);
    CHECK_EQ(system.frame(), 5u);
    // Two fresh systems produce identical checkpoints for every field; the
    // tampered bus state above must differ from a fresh WRAM-H hash.
    System fresh_a;
    System fresh_b;
    CHECK(fresh_a.reset(cfg, &error));
    CHECK(fresh_b.reset(cfg, &error));
    fresh_a.run_frame();
    fresh_b.run_frame();
    const auto cp_a = fresh_a.checkpoint();
    const auto cp_b = fresh_b.checkpoint();
    CHECK_EQ(cp_a.hashes.size(), cp_b.hashes.size());
    for (std::size_t i = 0; i < cp_a.hashes.size() && i < cp_b.hashes.size(); ++i) {
        CHECK_EQ(cp_a.hashes[i].first, cp_b.hashes[i].first);
        CHECK_EQ(cp_a.hashes[i].second, cp_b.hashes[i].second);
    }
    CHECK(cp1.hashes[2].second != cp_a.hashes[2].second);  // WRAM-H was modified above
    CHECK_EQ(cp_a.hashes[0].second, cp1.hashes[0].second); // CPUs untouched

    // Invalid dimensions are rejected.
    SystemConfig bad_cfg = cfg;
    bad_cfg.video_width = 0;
    CHECK(!system.reset(bad_cfg, &error));
    CHECK(!error.empty());

    // BIOS loader: exact size, signature detection, read-only MMIO.
    Bios bios;
    std::vector<u8> rom(addr::BIOS_SIZE, 0);
    std::memcpy(rom.data(), "SEGA SEGASATURN ", 16);
    CHECK(bios.load_bytes(rom, &error));
    CHECK(bios.loaded());
    CHECK(bios.looks_like_saturn_ipl());
}

void test_sound_irq_register_save() {
    using namespace wach;
    Bus bus;
    M68k cpu;
    cpu.set_reset_vector(0x2000, 0x100);
    auto ram = bus.sound_ram();
    // MOVEM.L D1,-(SP) / MOVEM.L (SP)+,D1
    const u8 program[] = {0x48,0xe7,0x40,0,0x4c,0xdf,0,2};
    std::copy_n(program, 8, ram.begin()+0x100);
    cpu.state().d[1] = 0x12345678;
    cpu.step(bus);
    CHECK_EQ(cpu.state().a[7], 0x1ffcu);
    cpu.state().d[1] = 0;
    cpu.step(bus);
    CHECK_EQ(cpu.state().d[1], 0x12345678u);
    CHECK_EQ(cpu.state().a[7], 0x2000u);
}

void test_burst_count() {
    using namespace wach;
    System s;
    std::string error;
    CHECK(s.reset({}, &error));
    auto& cpu = s.master();
    auto& bus = s.bus();
    constexpr u32 src = addr::WRAM_L_BASE, dst = addr::VDP2_VRAM_BASE;
    bus.write32(src + 12, 0x12345678);
    bus.write32(dst + 16, 0xdeadbeef);
    cpu.aot_write32(bus, 0xffffff80, src);
    cpu.aot_write32(bus, 0xffffff84, dst);
    cpu.aot_write32(bus, 0xffffff88, 4);
    cpu.aot_write32(bus, 0xffffff8c, 0x5e01);
    cpu.aot_write32(bus, 0xffffffb0, 1);
    CHECK_EQ(bus.read32(dst + 12), 0x12345678u);
    CHECK_EQ(bus.read32(dst + 16), 0xdeadbeefu);
    CHECK_EQ(cpu.onchip().dar0, dst + 16);
}

void put_pcm16(std::vector<wach::u8>& ram, wach::u32 address, std::int16_t value) {
    using namespace wach;
    const u16 word = static_cast<u16>(value);
    ram[address] = static_cast<u8>((word >> 8) & 0xFFu);
    ram[address + 1] = static_cast<u8>(word & 0xFFu);
}

void test_scsp_slot_pcm8() {
    using namespace wach;
    Scsp chip;
    chip.reset();
    std::vector<u8> wave(0x80000, 0);
    wave[0x100] = 0x40;  // +64  -> +16384
    wave[0x101] = 0xC0;  // -64  -> -16384
    wave[0x102] = 0x7F;  // +127 -> +32512
    wave[0x103] = 0x80;  // -128 -> -32768
    chip.bind_memory(wave);
    chip.write_m68k16(0x400, 0x020F);  // MEM4MB + MVOL=15 (0 dB)
    CHECK_EQ(chip.read_m68k16(0x400), 0x020Fu);
    chip.write_m68k16(0x02, 0x0100);   // SA[15:0]
    chip.write_m68k16(0x04, 0x0000);   // LSA = 0 samples
    chip.write_m68k16(0x06, 0x0004);   // LEA = 4 samples, loop off
    chip.write_m68k16(0x0C, 0x0000);   // TL = 0 dB
    chip.write_m68k16(0x10, 0x0000);   // OCT=0, FNS=0 -> 1x
    chip.write_m68k16(0x16, 0xE000);   // DISDL=7 (0 dB), DIPAN=0x00 centre

    // KYONB alone only arms the slot; KYONEX is what starts it.
    chip.write_m68k16(0x00, 0x0810);   // KYONB=1, PCM8B=1, SA[19:16]=0
    CHECK_EQ(chip.read_m68k16(0x00), 0x0810u);
    std::int16_t silent[4] = {};
    chip.render(silent, 44100, 2);
    CHECK_EQ(silent[0], 0);
    CHECK_EQ(silent[2], 0);

    chip.write_m68k16(0x00, 0x1810);   // KYONB=1 + KYONEX=1
    CHECK_EQ(chip.read_m68k16(0x00), 0x0810u);  // KYONEX reads back 0
    std::int16_t pcm[12] = {};
    chip.render(pcm, 44100, 2);
    // PCM8, 1x pitch, centre pan, full level, loop off after 4 samples.
    const std::int16_t expected[5] = {16384, -16384, 32512, -32768, 0};
    for (u32 i = 0; i < 5; ++i) {
        CHECK_EQ(pcm[i * 2u], expected[i]);
        CHECK_EQ(pcm[i * 2u + 1u], expected[i]);
    }
}

void test_scsp_slot_pcm16_pan_mvol() {
    using namespace wach;
    Scsp chip;
    chip.reset();
    std::vector<u8> wave(0x80000, 0);
    put_pcm16(wave, 0x300, 4096);
    put_pcm16(wave, 0x302, -4096);
    put_pcm16(wave, 0x304, 32767);
    put_pcm16(wave, 0x306, -32768);
    chip.bind_memory(wave);
    chip.write_m68k16(0x400, 0x020F);  // MVOL=15

    // Slot 1 (0x20): 16-bit, hard right (DIPAN=0x0F), loop off after 4 samples.
    chip.write_m68k16(0x20 + 0x02, 0x0300);
    chip.write_m68k16(0x20 + 0x06, 0x0004);
    chip.write_m68k16(0x20 + 0x16, 0xEF00);  // DISDL=7, DIPAN=0x0F
    chip.write_m68k16(0x20 + 0x00, 0x1800);  // KYONB + KYONEX
    std::int16_t pcm[10] = {};
    chip.render(pcm, 44100, 2);
    const std::int16_t samples[4] = {4096, -4096, 32767, -32768};
    for (u32 i = 0; i < 5; ++i) {
        CHECK_EQ(pcm[i * 2u], 0);
        CHECK_EQ(pcm[i * 2u + 1u], i < 4u ? samples[i] : std::int16_t(0));
    }

    // Slot 2 (0x40): hard left (DIPAN=0x1F). MVOL=0 silences the DAC output
    // but the voice keeps advancing; restoring MVOL resumes at sample 2.
    chip.write_m68k16(0x40 + 0x02, 0x0300);
    chip.write_m68k16(0x40 + 0x06, 0x0004);
    chip.write_m68k16(0x40 + 0x16, 0xFF00);  // DISDL=7, DIPAN=0x1F
    chip.write_m68k16(0x40 + 0x00, 0x1800);  // KYONB + KYONEX
    chip.write_m68k16(0x400, 0x0200);        // MVOL=0
    std::int16_t muted[4] = {7, 7, 7, 7};
    chip.render(muted, 44100, 2);
    for (std::int16_t v : muted) CHECK_EQ(v, 0);
    chip.write_m68k16(0x400, 0x020F);        // MVOL=15 again
    std::int16_t resumed[8] = {};
    chip.render(resumed, 44100, 2);
    CHECK_EQ(resumed[0], 32767);
    CHECK_EQ(resumed[1], 0);
    CHECK_EQ(resumed[2], -32768);
    CHECK_EQ(resumed[3], 0);
    for (u32 i = 4; i < 8; ++i) CHECK_EQ(resumed[i], 0);

    // DISDL=6 is -6 dB; the sample is attenuated accordingly.
    chip.write_m68k16(0x40 + 0x00, 0x1000);  // KYONB=0 + KYONEX (key off clears ended)
    chip.write_m68k16(0x40 + 0x16, (6u << 13) | (0x1F00u));  // DIPAN=0x1F too
    chip.write_m68k16(0x40 + 0x00, 0x1800);
    std::int16_t atten[2] = {};
    chip.render(atten, 44100, 2);
    const auto expected = static_cast<std::int16_t>(
        std::lround(4096.0 * std::pow(10.0, -6.0 / 20.0)));
    CHECK(std::abs(static_cast<int>(atten[0]) - static_cast<int>(expected)) <= 1);
    CHECK_EQ(atten[1], 0);
}

void test_scsp_slot_loop_pitch() {
    using namespace wach;
    Scsp chip;
    chip.reset();
    std::vector<u8> wave(0x80000, 0);
    const std::int16_t ramp[6] = {1000, 2000, 3000, 4000, 5000, 6000};
    for (u32 i = 0; i < 6u; ++i) put_pcm16(wave, 0x400 + i * 2u, ramp[i]);
    for (u32 i = 0; i < 8u; ++i) put_pcm16(wave, 0x480 + i * 2u, (i & 1u) ? 1000 : 0);
    chip.bind_memory(wave);
    chip.write_m68k16(0x400, 0x020F);  // MVOL=15

    // Slot 3 (0x60): normal loop LSA=1, LEA=4.
    chip.write_m68k16(0x60 + 0x02, 0x0400);
    chip.write_m68k16(0x60 + 0x04, 0x0001);
    chip.write_m68k16(0x60 + 0x06, 0x0004);
    chip.write_m68k16(0x60 + 0x16, 0xE000);
    chip.write_m68k16(0x60 + 0x00, 0x1820);  // KYONB + KYONEX + LPCTL=1
    std::int16_t looped[16] = {};
    chip.render(looped, 44100, 2);
    const std::int16_t loop_expected[8] = {1000, 2000, 3000, 4000, 2000, 3000, 4000, 2000};
    for (u32 i = 0; i < 8u; ++i) {
        CHECK_EQ(looped[i * 2u], loop_expected[i]);
        CHECK_EQ(looped[i * 2u + 1u], loop_expected[i]);
    }
    // Key off stops a looping slot immediately (no EG release yet).
    chip.write_m68k16(0x60 + 0x00, 0x1020);  // KYONB=0 + KYONEX
    std::int16_t off[4] = {};
    chip.render(off, 44100, 2);
    for (std::int16_t v : off) CHECK_EQ(v, 0);

    // Slot 4 (0x80): OCT=1 doubles the read speed: 1000, 3000, 5000 then end.
    chip.write_m68k16(0x80 + 0x02, 0x0400);
    chip.write_m68k16(0x80 + 0x06, 0x0006);
    chip.write_m68k16(0x80 + 0x10, 0x0800);  // OCT=1, FNS=0
    chip.write_m68k16(0x80 + 0x16, 0xE000);
    chip.write_m68k16(0x80 + 0x00, 0x1800);
    std::int16_t octave[8] = {};
    chip.render(octave, 44100, 2);
    CHECK_EQ(octave[0], 1000);
    CHECK_EQ(octave[1], 1000);
    CHECK_EQ(octave[2], 3000);
    CHECK_EQ(octave[3], 3000);
    CHECK_EQ(octave[4], 5000);
    CHECK_EQ(octave[5], 5000);
    CHECK_EQ(octave[6], 0);
    CHECK_EQ(octave[7], 0);

    // Slot 5 (0xA0): FNS=512 gives a 1.5x step with linear interpolation.
    chip.write_m68k16(0xA0 + 0x02, 0x0480);
    chip.write_m68k16(0xA0 + 0x06, 0x0008);
    chip.write_m68k16(0xA0 + 0x10, 0x0200);  // OCT=0, FNS=512
    chip.write_m68k16(0xA0 + 0x16, 0xE000);
    chip.write_m68k16(0xA0 + 0x00, 0x1800);
    std::int16_t interp[14] = {};
    chip.render(interp, 44100, 2);
    const std::int16_t interp_expected[7] = {0, 500, 1000, 500, 0, 500, 0};
    for (u32 i = 0; i < 7u; ++i) {
        CHECK_EQ(interp[i * 2u], interp_expected[i]);
        CHECK_EQ(interp[i * 2u + 1u], interp_expected[i]);
    }
}

void test_scsp_register_decode() {
    using namespace wach;
    Scsp chip;
    chip.reset();
    std::vector<u8> wave(0x80000, 0);
    chip.bind_memory(wave);
    chip.write_m68k16(0x400, 0x020F);  // MEM4MB + MVOL=15
    // DSP-area writes used to alias the common control block through offset&0x3F:
    // 0x800 cleared MVOL, 0x818 reloaded timer A and 0x820 raised a CPU IRQ.
    chip.write_m68k16(0x800, 0x0000);
    chip.write_m68k16(0x818, 0xFFFF);
    chip.write_m68k16(0x820, 0x0020);
    chip.write_m68k16(0x840, 0x0000);
    chip.write_m68k16(0xEC0, 0x0000);
    CHECK_EQ(chip.read_m68k16(0x400), 0x020Fu);
    CHECK_EQ(chip.read_m68k16(0x418), 0u);
    CHECK_EQ(chip.read_m68k16(0x420), 0u);
    CHECK_EQ(chip.sound_irq_level(), 0);
    chip.write_m68k16(0x804, 0x1234);
    CHECK_EQ(chip.read_m68k16(0x804), 0x1234u);

    // Timer A interrupt path still works inside the real control block.
    chip.write_m68k16(0x426, 0x40);
    chip.write_m68k16(0x41E, 0x40);
    chip.write_m68k16(0x418, 254);
    chip.tick_samples(2);
    CHECK_EQ(chip.sound_irq_level(), 2);
    chip.write_m68k16(0x422, 0x40);
    CHECK_EQ(chip.sound_irq_level(), 0);
}

void test_save_roundtrip() {
    using namespace wach;
    System s;
    std::string error;
    CHECK(s.reset({}, &error));
    auto& bus = s.bus();
    constexpr u32 name = addr::WRAM_L_BASE, data = name + 128;
    auto call = [&](u32 pc, u32 a, u32 b, u32 c) {
        auto& cpu = s.master().state();
        cpu.pc = pc;
        cpu.r[4] = 0; cpu.r[5] = a; cpu.r[6] = b; cpu.r[7] = c;
        CHECK(s.hle_bios().handle(s.master(), bus, false));
        return cpu.r[0];
    };
    bus.write32(name, 0x41424300);
    bus.write32(name + 28, 512);
    bus.write32(data + 508, 0x12345678);
    CHECK_EQ(call(0x390, name, data, 0), 0u);
    CHECK(s.backup().dirty());
    const auto path = scratch_dir() + "/wach_slot.bin";
    CHECK(s.backup().save_file(path, &error));
    s.backup().clear();
    CHECK(s.backup().load_file(path, &error));
    std::remove(path.c_str());
    CHECK_EQ(call(0x39c, name, 1, data + 512), 1u);
    CHECK_EQ(bus.read32(data + 540), 512u);
    bus.write32(data + 508, 0);
    CHECK(call(0x3a0, name, data, 0) != 0);
    CHECK_EQ(call(0x394, name, data, 0), 0u);
    CHECK_EQ(bus.read32(data + 508), 0x12345678u);
    CHECK_EQ(call(0x3a0, name, data, 0), 0u);
    CHECK_EQ(call(0x398, name, 0, 0), 0u);
    CHECK(call(0x394, name, data, 0) != 0);
}

void test_bios_backup() {
    using namespace wach;
    Bios bios;
    std::string error;
    CHECK(!bios.load_bytes(std::vector<u8>(100, 0), &error));
    CHECK(!bios.loaded());
    std::vector<u8> rom(addr::BIOS_SIZE, 0);
    std::memcpy(rom.data(), "SEGA SEGASATURN ", 16);
    CHECK(bios.load_bytes(rom, &error));
    CHECK(bios.loaded());
    CHECK(bios.looks_like_saturn_ipl());
    CHECK_EQ(bios.read(0, AccessSize::Byte), u32('S'));
    CHECK_EQ(bios.read(0, AccessSize::Long), u32(0x53454741u));
    bios.write(0, 0x12345678u, AccessSize::Long);  // ignored
    CHECK_EQ(bios.read(0, AccessSize::Long), u32(0x53454741u));
    rom[0] = 'X';
    CHECK(bios.load_bytes(rom, &error));
    CHECK(!bios.looks_like_saturn_ipl());
    bios.clear();
    CHECK(!bios.loaded());
    CHECK_EQ(bios.read(0, AccessSize::Byte), 0u);

    Backup backup;
    CHECK_EQ(backup.read(0, AccessSize::Byte), 0u);
    CHECK(!backup.dirty());
    backup.write(0x7FFCu, 0xDEADBEEFu, AccessSize::Long);
    CHECK(backup.dirty());
    CHECK_EQ(backup.read(0x7FFCu, AccessSize::Long), 0xDEADBEEFu);
    backup.write(0x8000u, 0x11u, AccessSize::Byte);  // mirror
    CHECK_EQ(backup.read(0, AccessSize::Byte), 0x11u);
    backup.clear();
    CHECK(backup.dirty());
    CHECK_EQ(backup.read(0, AccessSize::Byte), 0u);
    const std::string path = scratch_dir() + "/wach_backup_test.bin";
    backup.write(4, 0x01020304u, AccessSize::Long);
    CHECK(backup.save_file(path, &error));
    backup.clear_dirty();
    CHECK(!backup.dirty());
    backup.reset();  // battery-backed contents survive a soft reset
    CHECK_EQ(backup.read(4, AccessSize::Long), 0x01020304u);
    Backup loaded;
    CHECK(loaded.load_file(path, &error));
    CHECK_EQ(loaded.read(4, AccessSize::Long), 0x01020304u);
    CHECK(!loaded.dirty());
    CHECK(loaded.loaded_from_file());
    std::remove(path.c_str());
}

void test_video_audio() {
    using namespace wach;
    video::FrameBuffer a, b;
    a.resize(704, 480);
    b.resize(704, 480);
    CHECK(!a.empty());
    CHECK_EQ(a.pixel_count(), std::size_t(704 * 480));
    CHECK_EQ(a.data()[0], 0xFF000000u);
    video::SoftwareRenderer renderer;
    renderer.render_placeholder(a, 0);
    renderer.render_placeholder(b, 0);
    CHECK_EQ(a.content_hash(), b.content_hash());
    CHECK(a.content_hash() != verify::fnv1a64(std::span<const u8>()));
    renderer.render_placeholder(b, 1);
    CHECK(a.content_hash() != b.content_hash());
    CHECK_EQ(a.data()[0] & 0xFF000000u, 0xFF000000u);
    a.clear(0xFF112233u);
    CHECK_EQ(a.data()[0], 0xFF112233u);
    video::FrameBuffer odd;
    odd.resize(13, 7);
    renderer.render_placeholder(odd, 3);
    for (u32 pixel : odd.pixels) CHECK_EQ(pixel & 0xFF000000u, 0xFF000000u);

    audio::Mixer mixer;
    mixer.configure(0, 3);
    CHECK_EQ(mixer.sample_rate(), 44100u);
    CHECK_EQ(mixer.channels(), 2u);
    mixer.configure(48000, 2);
    mixer.set_scsp_volume(150);
    mixer.set_cdda_volume(50);
    CHECK_EQ(mixer.scsp_volume(), 100u);
    CHECK_EQ(mixer.cdda_volume(), 50u);
    const std::int16_t scsp[4] = {1000, -1000, 30000, 30000};
    const std::int16_t cdda[4] = {1000, -1000, 30000, -30000};
    std::int16_t out[4] = {7, 7, 7, 7};
    CHECK_EQ(mixer.mix(out, scsp, cdda), std::size_t(2));
    CHECK_EQ(out[0], std::int16_t(1500));
    CHECK_EQ(out[1], std::int16_t(-1500));
    CHECK_EQ(out[2], std::int16_t(32767));   // 30000 + 15000 saturates
    CHECK_EQ(out[3], std::int16_t(15000));   // 30000 - 15000
    // Missing sources are silence; short sources pad with zero.
    std::int16_t out2[8] = {9, 9, 9, 9, 9, 9, 9, 9};
    CHECK_EQ(mixer.mix(out2, std::span<const std::int16_t>(), std::span<const std::int16_t>()), std::size_t(4));
    for (std::int16_t s : out2) CHECK_EQ(s, std::int16_t(0));
    std::int16_t out3[8] = {9, 9, 9, 9, 9, 9, 9, 9};
    CHECK_EQ(mixer.mix(out3, std::span<const std::int16_t>(scsp, 2), std::span<const std::int16_t>()), std::size_t(4));
    CHECK_EQ(out3[0], std::int16_t(1000));
    CHECK_EQ(out3[1], std::int16_t(-1000));
    CHECK_EQ(out3[2], std::int16_t(0));
    std::int16_t out4[3] = {9, 9, 9};
    CHECK_EQ(mixer.mix(out4, std::span<const std::int16_t>(scsp, 4), std::span<const std::int16_t>()), std::size_t(1));
    CHECK_EQ(out4[2], std::int16_t(0));
}

void test_fs() {
    using namespace wach;
    std::string error;
    CHECK(fs::resolve_path("base/repo", "strings/pt-BR.json") == "base/repo/strings/pt-BR.json");
    CHECK(fs::resolve_path("base/repo", "a/../b") == "base/repo/b");
    CHECK(fs::resolve_path("base/repo", "") == "");
    CHECK(fs::parent_directory("base/repo/config.toml") == "base/repo");
    CHECK(fs::parent_directory("config.toml") == "");
#ifdef _WIN32
    // Drive-qualified paths count as absolute on Windows only.
    CHECK(fs::resolve_path("C:/repo", "C:/abs/x.txt") == "C:/abs/x.txt");
    CHECK(fs::resolve_path("base/repo", "C:/abs/x.txt") == "C:/abs/x.txt");
#else
    CHECK(fs::resolve_path("base/repo", "C:/abs/x.txt") == "base/repo/C:/abs/x.txt");
#endif
    const std::string abs_path = fs::utf8_from_path(std::filesystem::temp_directory_path() / "wach_abs_x.txt");
    CHECK(fs::resolve_path("base/repo", abs_path) == abs_path);
    CHECK(fs::is_regular_file(source_path("config.toml")));
    CHECK(fs::is_directory(source_path("src")));
    CHECK(!fs::is_regular_file(source_path("src")));

    const std::string dir = scratch_dir() + "/fs";
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    CHECK(fs::ensure_directory(dir + "/a/b", &error));
    const std::string file = dir + "/a/b/test.txt";
    CHECK(fs::write_text_file(file, "hello\n", &error));
    std::string text;
    CHECK(fs::read_text_file(file, text, &error));
    CHECK_EQ(text, std::string("hello\n"));
    std::vector<u8> bytes;
    CHECK(fs::read_binary_file(file, bytes, &error));
    CHECK_EQ(bytes.size(), std::size_t(6));
    std::vector<u8> payload = {1, 2, 3, 255};
    CHECK(fs::write_binary_file(dir + "/a/bin.dat", payload, &error));
    CHECK(fs::read_binary_file(dir + "/a/bin.dat", bytes, &error));
    CHECK(bytes == payload);
    CHECK(!fs::read_text_file(dir + "/missing.txt", text, &error));
    CHECK(!error.empty());
    CHECK(fs::ensure_parent_directory(dir + "/x/y/z.txt", &error));
    CHECK(fs::is_directory(dir + "/x/y"));

    // UTF-8 paths (non-ASCII characters) must work on Windows and Linux alike.
    const std::string unicode_file = dir + "/a/b/Wachenr\xC3\xB6" "der_" "\xE8\xAA\xAD" ".txt";
    CHECK(fs::write_text_file(unicode_file, "caf\xC3\xA9\n", &error));
    CHECK(fs::is_regular_file(unicode_file));
    text.clear();
    CHECK(fs::read_text_file(unicode_file, text, &error));
    CHECK_EQ(text, std::string("caf\xC3\xA9\n"));

    // replace_file must overwrite an existing destination (rename semantics).
    CHECK(fs::ensure_directory(dir + "/replace", &error));
    const std::string replace_src = dir + "/replace/src.bin";
    const std::string replace_dst = dir + "/replace/dst.bin";
    CHECK(fs::write_text_file(replace_src, "new", &error));
    CHECK(fs::write_text_file(replace_dst, "old", &error));
    CHECK(fs::replace_file(replace_src, replace_dst, &error));
    text.clear();
    CHECK(fs::read_text_file(replace_dst, text, &error));
    CHECK_EQ(text, std::string("new"));
    CHECK(!fs::is_regular_file(replace_src));
    CHECK(!fs::replace_file(dir + "/replace/missing.bin", replace_dst, &error));
    CHECK(!error.empty());

    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    CHECK(!fs::executable_directory().empty());
    CHECK(fs::is_directory(fs::executable_directory()));
}

void test_sh2_lift_and_portable() {
    using namespace wach;
    std::string error;

    // SH-2 decode (mirrors tools/recomp/sh2_disasm.py formatting).
    const recomp::DecodedInsn nop = recomp::decode_sh2(0x0009, 0x06004000u);
    CHECK_EQ(nop.text, std::string("NOP"));
    CHECK(!nop.delayed && nop.known);
    const recomp::DecodedInsn rts = recomp::decode_sh2(0x000B, 0x06004000u);
    CHECK_EQ(rts.text, std::string("RTS"));
    CHECK(rts.delayed);
    const recomp::DecodedInsn bra = recomp::decode_sh2(0xA002, 0x06004000u);
    CHECK_EQ(bra.text, std::string("BRA 0x06004008"));
    CHECK(bra.delayed && bra.has_target && bra.target == 0x06004008u);
    const recomp::DecodedInsn unknown = recomp::decode_sh2(0xFFFF, 0x06004000u);
    CHECK(!unknown.known);
    CHECK_EQ(unknown.text, std::string(".word 0xFFFF"));

    // Synthetic module: NOP; RTS; (delay slot) NOP at 0x06004000.
    const std::vector<u8> image = {0x00, 0x09, 0x00, 0x0B, 0x00, 0x09};
    const std::vector<recomp::Seed> seeds = {{CpuRole::Master, 0x06004000u}};
    const std::vector<recomp::LiftBlock> blocks = recomp::discover_blocks(image, 0x06004000u, seeds, 128, &error);
    CHECK_EQ(blocks.size(), std::size_t(1));
    CHECK_EQ(blocks[0].cpu, std::string("master"));
    CHECK_EQ(blocks[0].pc, 0x06004000u);
    CHECK_EQ(blocks[0].size, 6u);
    CHECK(blocks[0].liftable);
    CHECK_EQ(blocks[0].end, std::string("delayed_rts"));
    u32 max_cycles = 0;
    const std::string source = recomp::emit_block_source(image, 0x06004000u, blocks[0], max_cycles, &error);
    CHECK(source.find("void block_master_06004000(::wach::Sh2& cpu, ::wach::Bus& bus)") != std::string::npos);
    CHECK(source.find("cpu.aot_finish_instruction(cycles);") != std::string::npos);
    CHECK(max_cycles >= 2u);

    const std::string dir = scratch_dir() + "/lift";
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    int written = 0;
    CHECK(recomp::lift_blocks_to_dir(image, 0x06004000u, blocks, 400, dir, &written, &error));
    CHECK_EQ(written, 1);
    std::string generated;
    CHECK(fs::read_text_file(dir + "/blocks_gen_000.cpp", generated, &error));
    CHECK(generated.find("WACH_REGISTER_BLOCK_META(CpuRole::Master, 0x06004000u, &block_master_06004000, 6u,") !=
          std::string::npos);
    CHECK(generated.find("#include \"runtime/aot_helpers.hpp\"") != std::string::npos);
    CHECK(recomp::write_blocks_json(blocks, 0x06004000u, image.size(), dir + "/blocks.json", &error));
    std::string json;
    CHECK(fs::read_text_file(dir + "/blocks.json", json, &error));
    CHECK(json.find("\"format\": \"wach-recomp-blocks-v1\"") != std::string::npos);
    CHECK(json.find("\"end\": \"delayed_rts\"") != std::string::npos);
    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);

    // Portable helpers (no disc data needed).
    const std::string module = app::portable::module_filename();
#ifdef _WIN32
    CHECK(!module.empty());
#else
    CHECK_EQ(module, std::string("libwachblocks.so"));
#endif
#ifdef _WIN32
    CHECK_EQ(app::portable::resolve_data_dir("C:/tmp/wach-data"), std::string("C:/tmp/wach-data"));
#else
    CHECK_EQ(app::portable::resolve_data_dir("/tmp/wach-data"), std::string("/tmp/wach-data"));
#endif
    CHECK(!app::portable::is_complete(scratch_dir() + "/no-such-data-dir"));
}

}  // namespace

int main() {
    std::error_code ec;
    std::filesystem::create_directories(wach::fs::path_from_utf8(scratch_dir()), ec);
    test_toml();
    test_game_profile();
    test_json_mini();
    test_encoding();
    test_string_tables();
    test_game_text_battle_overlay();
    test_text_layout();
    test_locale();
    test_recomp();
    test_bus_system();
    test_bios_backup();
    test_save_roundtrip();
    test_scsp_slot_pcm8();
    test_scsp_slot_pcm16_pan_mvol();
    test_scsp_slot_loop_pitch();
    test_scsp_register_decode();
    test_burst_count();
    test_sound_irq_register_save();
    test_video_audio();
    test_fs();
    test_sh2_lift_and_portable();
    std::filesystem::remove_all(wach::fs::path_from_utf8(scratch_dir()), ec);
    if (g_failures == 0) {
        std::cout << "ALL C++ SELF-TESTS PASSED\n";
        return 0;
    }
    std::cerr << g_failures << " C++ SELF-TEST FAILURE(S)\n";
    return 1;
}
