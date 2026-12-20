// launcher_test.cpp - unit tests for the platform-neutral launcher model.
//
// Covers the menu/page model, the pt-BR/en-US/ja-JP interface strings, the
// launcher.json preferences, PPM decoding (disc artwork), the dependency-free
// PNG screenshot writer (round-trip through a stored-DEFLATE reader), save and
// chapter discovery, and the artwork slot lookup. No SDL3/ImGui or game data
// is required; the pixel-art composition itself is exercised by the real
// screenshot run against the user's own prepared disc.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "app/launcher_core.hpp"
#include "platform/fs.hpp"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto lhs = (a);                                                              \
        const auto rhs = (b);                                                              \
        if (!(lhs == rhs)) {                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);    \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

using namespace wach::app::launcher;
namespace fs = wach::fs;
using wach::u16;
using wach::u32;
using wach::u64;
using wach::u8;

std::string scratch() {
    const std::string dir = fs::utf8_from_path(std::filesystem::temp_directory_path() / "wach_launcher_test_scratch");
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    std::filesystem::create_directories(fs::path_from_utf8(dir), ec);
    return dir;
}

void test_menu_and_pages() {
    const auto menu = home_menu();
    CHECK_EQ(menu.size(), std::size_t{8});
    CHECK(menu[0].id == MenuId::Play && menu[0].primary);
    CHECK(menu[1].id == MenuId::Continue && !menu[1].primary);
    CHECK(menu[2].id == MenuId::Settings);
    CHECK(menu[3].id == MenuId::Controls);
    CHECK(menu[4].id == MenuId::Language);
    CHECK(menu[5].id == MenuId::Chapters);
    CHECK(menu[6].id == MenuId::Saves);
    CHECK(menu[7].id == MenuId::Quit);
    CHECK_EQ(std::string(tr("pt-BR", menu[0].label_key)), std::string("Jogar"));
    CHECK_EQ(std::string(tr("pt-BR", menu[1].label_key)), std::string("Continuar"));
    CHECK_EQ(std::string(tr("pt-BR", menu[2].label_key)), std::string("Configurações"));
    CHECK_EQ(std::string(tr("pt-BR", menu[3].label_key)), std::string("Controles"));
    CHECK_EQ(std::string(tr("pt-BR", menu[4].label_key)), std::string("Idioma"));
    CHECK_EQ(std::string(tr("pt-BR", menu[5].label_key)), std::string("Capítulos"));
    CHECK_EQ(std::string(tr("pt-BR", menu[6].label_key)), std::string("Partidas salvas"));
    CHECK_EQ(std::string(tr("pt-BR", menu[7].label_key)), std::string("Sair"));

    for (const Page page : {Page::Home, Page::Prepare, Page::Settings, Page::Controls, Page::Language, Page::Chapters,
                            Page::Saves}) {
        Page parsed = Page::Home;
        CHECK(parse_page(page_id(page), parsed));
        CHECK(parsed == page);
        CHECK(tr("pt-BR", page_title_key(page))[0] != '\0');
    }
    Page ignored = Page::Home;
    CHECK(!parse_page("does-not-exist", ignored));
}

void test_translations() {
    CHECK(is_ui_locale("pt-BR"));
    CHECK(is_ui_locale("en-US"));
    CHECK(is_ui_locale("ja-JP"));
    CHECK(!is_ui_locale("xx-YY"));
    for (const UiLocale& locale : ui_locales()) {
        for (const MenuEntry& entry : home_menu()) {
            const char* text = tr(locale.id, entry.label_key);
            CHECK(text != nullptr && text[0] != '\0');
            CHECK(std::strcmp(text, entry.label_key) != 0);
        }
        CHECK(std::strstr(tr(locale.id, "footer.hint"), "\n") != nullptr);  // two tidy lines
    }
    CHECK_EQ(std::string(tr("en-US", "menu.play")), std::string("Play"));
    CHECK_EQ(std::string(tr("ja-JP", "menu.play")), std::string("プレイ"));
    CHECK_EQ(std::string(tr("fr-FR", "menu.play")), std::string("Play"));  // unknown -> en-US
    CHECK_EQ(std::string(tr("pt-BR", "no.such.key")), std::string("no.such.key"));

    const auto launcher_rows = launcher_bindings();
    CHECK(launcher_rows.size() >= 3);
    for (const BindingRow& row : launcher_rows) {
        CHECK(tr("pt-BR", row.action_key)[0] != '\0');
        CHECK(tr("pt-BR", row.keyboard_key)[0] != '\0');
        CHECK(tr("pt-BR", row.gamepad_key)[0] != '\0');
    }
    for (const BindingRow& row : game_bindings()) {
        CHECK(tr("pt-BR", row.action_key)[0] != '\0');
    }
}

void test_config() {
    const std::string root = scratch();
    const std::string path = launcher_config_path(root);
    Config defaults;
    Config loaded;
    std::string error;
    CHECK(load_config(path, loaded, &error));  // missing file -> defaults
    CHECK_EQ(loaded.ui_language, defaults.ui_language);
    CHECK_EQ(loaded.game_language, defaults.game_language);
    CHECK(!loaded.fullscreen);
    CHECK(loaded.vsync);

    Config config;
    config.ui_language = "en-US";
    config.game_language = "pt-BR";
    config.fullscreen = true;
    config.vsync = false;
    CHECK(save_config(path, config, &error));
    CHECK(fs::is_regular_file(path));
    Config roundtrip;
    CHECK(load_config(path, roundtrip, &error));
    CHECK_EQ(roundtrip.ui_language, std::string("en-US"));
    CHECK_EQ(roundtrip.game_language, std::string("pt-BR"));
    CHECK(roundtrip.fullscreen);
    CHECK(!roundtrip.vsync);

    // Garbage config must not brick the launcher: defaults with an error.
    CHECK(fs::write_text_file(path, "{not json", &error));
    Config broken;
    broken.ui_language = "ja-JP";
    CHECK(!load_config(path, broken, &error));
    CHECK_EQ(broken.ui_language, std::string("pt-BR"));
    CHECK(!error.empty());
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

void test_ppm() {
    std::vector<u8> ppm = {'P', '6', '\n', '#', ' ', 'c', 'o', 'm', 'm', 'e', 'n', 't', '\n', '2', ' ', '1', '\n', '2',
                           '5', '5', '\n', 10, 20, 30, 40, 50, 60};
    Image image;
    std::string error;
    CHECK(decode_ppm(ppm, image, &error));
    CHECK_EQ(image.width, 2);
    CHECK_EQ(image.height, 1);
    CHECK(image.valid());
    CHECK_EQ(image.rgb[0], u8{10});
    CHECK_EQ(image.rgb[5], u8{60});

    std::vector<u8> ascii = {'P', '5', '\n', '2', ' ', '1', '\n', '2', '5', '5', '\n', 0, 0};
    CHECK(!decode_ppm(ascii, image, &error));
    std::vector<u8> truncated = {'P', '6', '\n', '2', ' ', '1', '\n', '2', '5', '5', '\n', 10, 20, 30};
    CHECK(!decode_ppm(truncated, image, &error));
    std::vector<u8> bad_maxval = {'P', '6', '\n', '1', ' ', '1', '\n', '1', '5', '\n', 10, 20, 30};
    CHECK(!decode_ppm(bad_maxval, image, &error));

    const std::string root = scratch();
    const std::string ppm_path = fs::resolve_path(root, "a.ppm");
    std::vector<u8> pixels = {1, 2, 3, 4, 5, 6};
    CHECK(write_ppm(ppm_path, 2, 1, pixels, &error));
    Image roundtrip;
    CHECK(load_ppm(ppm_path, roundtrip, &error));
    CHECK_EQ(roundtrip.width, 2);
    CHECK(roundtrip.rgb == pixels);
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

// Minimal reader for the PNG flavour written by write_png (RGB8, stored
// DEFLATE blocks, filter 0) used to verify the bytes round-trip.
bool read_stored_png(const std::vector<u8>& png, int& width, int& height, std::vector<u8>& rgb) {
    static const u8 signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (png.size() < 8 || std::memcmp(png.data(), signature, 8) != 0) return false;
    std::size_t pos = 8;
    std::vector<u8> idat;
    bool saw_ihdr = false, saw_iend = false;
    while (pos + 12 <= png.size()) {
        const u32 length = (static_cast<u32>(png[pos]) << 24) | (static_cast<u32>(png[pos + 1]) << 16) |
                           (static_cast<u32>(png[pos + 2]) << 8) | png[pos + 3];
        if (pos + 12 + length > png.size()) return false;
        const char* type = reinterpret_cast<const char*>(png.data() + pos + 4);
        const u8* data = png.data() + pos + 8;
        if (std::memcmp(type, "IHDR", 4) == 0) {
            if (length != 13) return false;
            width = (data[0] << 24) | (data[1] << 16) | (data[2] << 8) | data[3];
            height = (data[4] << 24) | (data[5] << 16) | (data[6] << 8) | data[7];
            if (data[8] != 8 || data[9] != 2) return false;
            saw_ihdr = true;
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), data, data + length);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            saw_iend = true;
        }
        pos += 12 + length;
    }
    if (!saw_ihdr || !saw_iend || idat.size() < 6 || idat[0] != 0x78) return false;
    const std::size_t stride = static_cast<std::size_t>(width) * 3 + 1;
    std::vector<u8> raw(stride * static_cast<std::size_t>(height));
    std::size_t in = 2, out = 0;
    while (out < raw.size()) {
        if (in + 5 > idat.size()) return false;
        const u8 header = idat[in];
        if ((header & 0x06) != 0) return false;  // stored blocks only
        const u16 len = static_cast<u16>(idat[in + 1] | (idat[in + 2] << 8));
        const u16 nlen = static_cast<u16>(idat[in + 3] | (idat[in + 4] << 8));
        if (static_cast<u16>(~len) != nlen) return false;
        in += 5;
        if (in + len > idat.size() || out + len > raw.size()) return false;
        std::memcpy(raw.data() + out, idat.data() + in, len);
        in += len;
        out += len;
        if ((header & 0x01) != 0) break;
    }
    if (out != raw.size()) return false;
    rgb.clear();
    for (int y = 0; y < height; ++y) {
        const u8* row = raw.data() + stride * static_cast<std::size_t>(y);
        if (row[0] != 0) return false;
        rgb.insert(rgb.end(), row + 1, row + 1 + static_cast<std::size_t>(width) * 3);
    }
    return true;
}

void test_png() {
    const int width = 4, height = 3;
    std::vector<u8> rgba(static_cast<std::size_t>(width) * height * 4);
    for (std::size_t i = 0; i < rgba.size(); i += 826) rgba[i] = static_cast<u8>(i);  // (keeps patch count low)
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            u8* p = rgba.data() + (static_cast<std::size_t>(y) * width + x) * 4;
            p[0] = static_cast<u8>(x * 60);
            p[1] = static_cast<u8>(y * 90);
            p[2] = 0xAB;
            p[3] = 0xFF;
        }
    }
    const std::string root = scratch();
    const std::string path = fs::resolve_path(root, "shot.png");
    std::string error;
    CHECK(write_png(path, width, height, rgba, &error));
    std::vector<u8> bytes;
    CHECK(fs::read_binary_file(path, bytes, &error));
    CHECK(bytes.size() > 32);
    int out_w = 0, out_h = 0;
    std::vector<u8> rgb;
    CHECK(read_stored_png(bytes, out_w, out_h, rgb));
    CHECK_EQ(out_w, width);
    CHECK_EQ(out_h, height);
    bool pixels_match = rgb.size() == static_cast<std::size_t>(width) * height * 3;
    for (int y = 0; pixels_match && y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const u8* expected = rgba.data() + (static_cast<std::size_t>(y) * width + x) * 4;
            const u8* actual = rgb.data() + (static_cast<std::size_t>(y) * width + x) * 3;
            pixels_match = actual[0] == expected[0] && actual[1] == expected[1] && actual[2] == expected[2];
        }
    }
    CHECK(pixels_match);
    CHECK(!write_png(path, 0, 2, rgba, &error));
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

void test_art_slots() {
    const auto slots = art_slots();
    CHECK_EQ(slots.size(), std::size_t{3});
    CHECK_EQ(std::string(slots[0].key), std::string("title"));
    CHECK_EQ(std::string(slots[1].key), std::string("prologue"));
    CHECK_EQ(std::string(slots[2].key), std::string("scene"));
    const std::string root = scratch();
    CHECK(find_art(root).empty());  // prepared data without artwork -> fallback path
    CHECK_EQ(art_directory(root), fs::resolve_path(fs::resolve_path(root, "launcher"), "art"));
    const std::string dir = art_directory(root);
    std::string error;
    CHECK(fs::ensure_directory(dir, &error));
    std::vector<u8> ppm = {'P', '6', '\n', '1', ' ', '1', '\n', '2', '5', '5', '\n', 1, 2, 3};
    CHECK(fs::write_binary_file(fs::resolve_path(dir, "scene.ppm"), ppm, &error));
    CHECK(fs::write_binary_file(fs::resolve_path(dir, "title.ppm"), ppm, &error));
    const std::vector<std::string> found = find_art(root);
    CHECK_EQ(found.size(), std::size_t{2});
    if (found.size() == 2) {
        CHECK(found[0].find("title.ppm") != std::string::npos);
        CHECK(found[1].find("scene.ppm") != std::string::npos);
    }
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

void test_saves_and_chapters() {
    const std::string root = scratch();
    std::string error;
    CHECK(!has_any_save(root));
    CHECK(list_saves(root, &error).empty());
    CHECK_EQ(saves_directory(root), fs::resolve_path(root, "saves"));
    CHECK(fs::ensure_directory(saves_directory(root), &error));
    std::vector<u8> backup(32768, 0);
    CHECK(fs::write_binary_file(fs::resolve_path(saves_directory(root), "backup_ram.bin"), backup, &error));
    CHECK(has_any_save(root));
    const auto saves = list_saves(root, &error);
    CHECK_EQ(saves.size(), std::size_t{1});
    if (!saves.empty()) {
        CHECK_EQ(saves[0].name, std::string("backup_ram.bin"));
        CHECK_EQ(saves[0].size, u64{32768});
        CHECK(!saves[0].modified.empty());
    }
    CHECK_EQ(format_byte_size(32768, "pt-BR"), std::string("32,0 KB"));
    CHECK_EQ(format_byte_size(32768, "en-US"), std::string("32.0 KB"));
    CHECK_EQ(format_byte_size(512, "pt-BR"), std::string("512 B"));
    CHECK_EQ(format_byte_size(1572864, "en-US"), std::string("1.5 MB"));

    CHECK(list_chapters(root).empty());
    CHECK(fs::write_text_file(fs::resolve_path(saves_directory(root), "chapters.json"),
                              "[{\"title\": \"Prólogo\", \"unlocked\": true}, \"Capítulo 2\"]", &error));
    const auto chapters = list_chapters(root);
    CHECK_EQ(chapters.size(), std::size_t{2});
    if (chapters.size() == 2) {
        CHECK_EQ(chapters[0].index, 0);
        CHECK_EQ(chapters[0].title, std::string("Prólogo"));
        CHECK(chapters[0].unlocked);
        CHECK_EQ(chapters[1].index, 1);
        CHECK(chapters[1].unlocked);
    }
    CHECK(fs::write_text_file(fs::resolve_path(saves_directory(root), "chapters.json"), "{broken", &error));
    CHECK(list_chapters(root).empty());
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

}  // namespace

int main() {
    test_menu_and_pages();
    test_translations();
    test_config();
    test_ppm();
    test_png();
    test_art_slots();
    test_saves_and_chapters();
    if (g_failures == 0) {
        std::printf("ALL LAUNCHER CORE TESTS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d LAUNCHER CORE TEST FAILURE(S)\n", g_failures);
    return 1;
}
