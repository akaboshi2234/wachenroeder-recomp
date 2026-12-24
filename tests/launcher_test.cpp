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
#include <fstream>
#include <string>
#include <vector>

#include "app/launcher_core.hpp"
#include "app/music.hpp"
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
    CHECK_EQ(menu.size(), std::size_t{9});
    CHECK(menu[0].id == MenuId::Play && menu[0].primary);
    CHECK(menu[1].id == MenuId::Continue && !menu[1].primary);
    CHECK(menu[2].id == MenuId::Settings);
    CHECK(menu[3].id == MenuId::Controls);
    CHECK(menu[4].id == MenuId::Music);
    CHECK(menu[5].id == MenuId::Language);
    CHECK(menu[6].id == MenuId::Saves);
    CHECK(menu[7].id == MenuId::About);
    CHECK(menu[8].id == MenuId::Quit);
    CHECK_EQ(std::string(tr("pt-BR", menu[0].label_key)), std::string("Jogar"));
    CHECK_EQ(std::string(tr("pt-BR", menu[1].label_key)), std::string("Continuar"));
    CHECK_EQ(std::string(tr("pt-BR", menu[2].label_key)), std::string("Configurações"));
    CHECK_EQ(std::string(tr("pt-BR", menu[3].label_key)), std::string("Controles"));
    CHECK_EQ(std::string(tr("pt-BR", menu[4].label_key)), std::string("Música"));
    CHECK_EQ(std::string(tr("pt-BR", menu[5].label_key)), std::string("Idioma"));
    CHECK_EQ(std::string(tr("pt-BR", menu[6].label_key)), std::string("Partidas salvas"));
    CHECK_EQ(std::string(tr("pt-BR", menu[7].label_key)), std::string("Sobre"));
    CHECK_EQ(std::string(tr("pt-BR", menu[8].label_key)), std::string("Sair"));

    for (const Page page : {Page::Home, Page::Prepare, Page::Settings, Page::Controls, Page::Language, Page::Saves,
                            Page::Music, Page::About}) {
        Page parsed = Page::Home;
        CHECK(parse_page(page_id(page), parsed));
        CHECK(parsed == page);
        CHECK(tr("pt-BR", page_title_key(page))[0] != '\0');
    }
    Page ignored = Page::Home;
    CHECK(!parse_page("does-not-exist", ignored));
    CHECK(!parse_page("chapters", ignored));  // Wachenröder has no chapter selector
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
        for (const char* key : {"menu.prepare", "menu.about", "back", "status.ready", "status.unprepared",
                                "status.preparing", "status.failed", "footer.hint", "home.lead", "home.saves_none",
                                "prepare.title", "prepare.intro", "prepare.requirements", "prepare.choose",
                                "prepare.start", "prepare.rebuild", "prepare.done", "prepare.log", "prepare.running",
                                "settings.display", "settings.performance", "settings.data", "settings.note",
                                "settings.aspect", "settings.speed", "settings.rewind", "settings.states",
                                "saves.auto", "saves.manual", "saves.empty_slot", "saves.load",
                                "saves.recovered", "saves.frame", "saves.slot_label", "saves.files_title", "saves.note",
                                "saves.empty", "saves.refresh", "language.ui", "language.game", "language.ai_notice",
                                "language.pt_status", "language.shared_save", "pad.button", "home.pt_status",
                                "controls.note", "about.title", "about.tagline", "about.credits", "about.game",
                                "about.music", "about.disclaimer", "about.tools", "about.shortcuts",
                                "about.shortcut.rewind", "about.shortcut.fast", "about.shortcut.save",
                                "about.shortcut.load", "about.shortcut.quit", "about.github", "about.github_hint"}) {
            const char* text = tr(locale.id, key);
            CHECK(text != nullptr && text[0] != '\0');
            CHECK(std::strcmp(text, key) != 0);
        }
        CHECK(std::strstr(tr(locale.id, "footer.hint"), "\n") != nullptr);  // two tidy lines
    }
    // Removed options stay out of the interface strings.
    CHECK_EQ(std::string(tr("pt-BR", "menu.chapters")), std::string("menu.chapters"));
    CHECK_EQ(std::string(tr("pt-BR", "settings.nearest")), std::string("settings.nearest"));
    CHECK_EQ(std::string(tr("pt-BR", "settings.integer")), std::string("settings.integer"));
    CHECK_EQ(std::string(tr("en-US", "menu.play")), std::string("Play"));
    CHECK_EQ(std::string(tr("ja-JP", "menu.play")), std::string("プレイ"));
    CHECK_EQ(std::string(tr("pt-BR", "menu.music")), std::string("Música"));
    CHECK_EQ(std::string(tr("en-US", "menu.music")), std::string("Music"));
    CHECK_EQ(std::string(tr("ja-JP", "menu.music")), std::string("音楽"));
    CHECK_EQ(std::string(tr("pt-BR", "music.pause")), std::string("Pausar"));
    CHECK_EQ(std::string(tr("pt-BR", "music.credit.collective"))[0] != '\0', true);
    for (const UiLocale& locale : ui_locales()) {
        for (const char* key : {"music.caption.playing", "music.caption.paused", "music.caption.selected",
                                "music.composer", "music.unknown_composer", "music.play", "music.pause",
                                "music.prev", "music.next", "music.repeat.off_label", "music.repeat.all_label",
                                "music.repeat.one_label", "music.shuffle.off_label", "music.shuffle.on_label",
                                "music.volume", "music.playlist", "music.playlist_hint", "music.short_section",
                                "music.empty", "music.selected_hint", "music.library.count", "music.library.partial",
                                "music.extract.intro", "music.extract.running", "music.extract.start",
                                "music.extract.done", "music.credit.confirmed", "music.credit.main_theme",
                                "music.credit.arrangement", "music.credit.collective", "music.credit.unconfirmed",
                                "notice.music_play_failed", "notice.music_extract_failed", "notice.music_extract_done",
                                "prepare.phase.music"}) {
            const char* text = tr(locale.id, key);
            CHECK(text != nullptr && text[0] != '\0');
            CHECK(std::strcmp(text, key) != 0);
        }
    }
    CHECK_EQ(std::string(tr("fr-FR", "menu.play")), std::string("Play"));  // unknown -> en-US
    CHECK_EQ(std::string(tr("pt-BR", "no.such.key")), std::string("no.such.key"));
    for (const UiLocale& locale : ui_locales()) {
        char status[192];
        std::snprintf(status, sizeof(status), tr(locale.id, "language.pt_status"), 2854, 2854, 100);
        CHECK(std::strstr(status, "2854") != nullptr && std::strstr(status, "100%") != nullptr);
        std::snprintf(status, sizeof(status), tr(locale.id, "home.pt_status"), 100, 2854, 2854);
        CHECK(std::strstr(status, "2854") != nullptr && std::strstr(status, "100%") != nullptr);
        std::snprintf(status, sizeof(status), tr(locale.id, "pad.button"), 7);
        CHECK(std::strstr(status, "7") != nullptr);
    }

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
    // Hidden scaling/filtering settings keep their faithful defaults.
    CHECK(loaded.nearest && loaded.integer_scale);
    CHECK_EQ(loaded.music_volume, 80);
    CHECK(!loaded.music_shuffle);
    CHECK_EQ(loaded.music_repeat, std::string("all"));
    CHECK_EQ(loaded.music_track, -1);
    CHECK_EQ(loaded.game_audio_volume, 80);
    CHECK(!loaded.game_audio_mute);

    Config config;
    config.ui_language = "en-US";
    config.game_language = "pt-BR";
    config.fullscreen = true;
    config.vsync = false;
    config.nearest = config.integer_scale = config.rewind = config.states = false;
    config.aspect = "stretch";
    config.speed = 4;
    config.keys[0] = 44;
    config.pads[0] = 4;
    config.music_volume = 65;
    config.music_shuffle = true;
    config.music_repeat = "one";
    config.music_track = 37;
    config.game_audio_volume = 37;
    config.game_audio_mute = true;
    CHECK(save_config(path, config, &error));
    CHECK(fs::is_regular_file(path));
    Config roundtrip;
    CHECK(load_config(path, roundtrip, &error));
    CHECK_EQ(roundtrip.ui_language, std::string("en-US"));
    CHECK_EQ(roundtrip.game_language, std::string("pt-BR"));
    CHECK(roundtrip.fullscreen);
    CHECK(!roundtrip.vsync);
    CHECK(!roundtrip.nearest && !roundtrip.integer_scale && !roundtrip.rewind && !roundtrip.states);
    CHECK(roundtrip.aspect == "stretch" && roundtrip.speed == 4);
    CHECK(roundtrip.keys == config.keys && roundtrip.pads == config.pads);
    CHECK_EQ(roundtrip.music_volume, 65);
    CHECK(roundtrip.music_shuffle);
    CHECK_EQ(roundtrip.music_repeat, std::string("one"));
    CHECK_EQ(roundtrip.music_track, 37);
    CHECK_EQ(roundtrip.game_audio_volume, 37);
    CHECK(roundtrip.game_audio_mute);

    // Older launcher.json without music keys keeps the music defaults.
    CHECK(fs::write_text_file(path, "{\"schema\":\"wach.launcher/1\",\"ui_language\":\"pt-BR\"}", &error));
    Config legacy;
    legacy.music_volume = 12;
    legacy.music_track = 9;
    CHECK(load_config(path, legacy, &error));
    CHECK_EQ(legacy.music_volume, 80);
    CHECK_EQ(legacy.music_track, -1);
    CHECK_EQ(legacy.music_repeat, std::string("all"));
    CHECK_EQ(legacy.game_audio_volume, 80);
    CHECK(!legacy.game_audio_mute);
    CHECK_EQ(legacy.schema, std::string(kConfigSchema));  // v1 normalized to current

    // Versioned profile: v1 (v0.1) keeps every value and migrates to v2 on save,
    // including the scaling/filtering keys that the launcher no longer exposes.
    CHECK(fs::write_text_file(path,                              R"({"schema":"wach.launcher/1","ui_language":"en-US","game_language":"pt-BR","fullscreen":true,"nearest":false,"integer_scale":false,"music_volume":35,"music_repeat":"one","music_track":12,"game_audio_volume":42,"game_audio_mute":true})",
                              &error));
    Config migrated;
    CHECK(load_config(path, migrated, &error));
    CHECK_EQ(migrated.schema, std::string(kConfigSchema));
    CHECK_EQ(migrated.ui_language, std::string("en-US"));
    CHECK_EQ(migrated.game_language, std::string("pt-BR"));
    CHECK(migrated.fullscreen);
    CHECK(!migrated.nearest && !migrated.integer_scale);
    CHECK_EQ(migrated.music_volume, 35);
    CHECK_EQ(migrated.music_repeat, std::string("one"));
    CHECK_EQ(migrated.music_track, 12);
    CHECK_EQ(migrated.game_audio_volume, 42);
    CHECK(migrated.game_audio_mute);
    CHECK(save_config(path, migrated, &error));
    std::string saved;
    CHECK(fs::read_text_file(path, saved, &error));
    CHECK(saved.find("\"schema\": \"wach.launcher/2\"") != std::string::npos);
    CHECK(saved.find("\"nearest\": false") != std::string::npos);
    CHECK(saved.find("\"integer_scale\": false") != std::string::npos);
    Config reloaded;
    CHECK(load_config(path, reloaded, &error));
    CHECK_EQ(reloaded.schema, std::string(kConfigSchema));
    CHECK_EQ(reloaded.music_track, 12);
    CHECK(!reloaded.nearest && !reloaded.integer_scale);

    // Unknown/future profile schema is rejected with defaults, never a crash.
    CHECK(fs::write_text_file(path, "{\"schema\":\"wach.launcher/99\",\"ui_language\":\"ja-JP\"}", &error));
    Config future;
    future.ui_language = "en-US";
    CHECK(!load_config(path, future, &error));
    CHECK_EQ(future.schema, std::string(kConfigSchema));
    CHECK_EQ(future.ui_language, std::string("pt-BR"));
    CHECK(error.find("unsupported schema") != std::string::npos);

    // Out-of-range music preferences are clamped/sanitised, never fatal.
    CHECK(fs::write_text_file(path,
                              "{\"music_volume\":250,\"music_repeat\":\"weird\",\"music_track\":-5,\"music_shuffle\":true}",
                              &error));
    Config sanitised;
    CHECK(load_config(path, sanitised, &error));
    CHECK_EQ(sanitised.music_volume, 100);
    CHECK_EQ(sanitised.music_repeat, std::string("all"));
    CHECK_EQ(sanitised.music_track, -1);
    CHECK(sanitised.music_shuffle);
    CHECK(fs::write_text_file(path,
                              "{\"music_volume\":250,\"game_audio_volume\":250,\"game_audio_mute\":\"weird\"}",
                              &error));
    CHECK(load_config(path, sanitised, &error));
    CHECK_EQ(sanitised.game_audio_volume, 100);
    CHECK(!sanitised.game_audio_mute);
    CHECK(fs::write_text_file(path, R"({"keys":[59,82,81,80,79,29,27,6,4,22,7,20,8],
        "pads":[6,6,12,13,14,0,1,10,2,3,9,-1,-2],"speed":0,"aspect":"invalid"})", &error));
    CHECK(load_config(path, sanitised, &error));
    CHECK(sanitised.keys == Config{}.keys && sanitised.pads == Config{}.pads);
    CHECK(sanitised.speed == 2 && sanitised.aspect == "native");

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

void test_gamepad_labels() {
    CHECK_EQ(gamepad_binding_label(-2), std::string("RT"));
    CHECK_EQ(gamepad_binding_label(-1), std::string("LT"));
    CHECK_EQ(gamepad_binding_label(0), std::string("A"));
    CHECK_EQ(gamepad_binding_label(1), std::string("B"));
    CHECK_EQ(gamepad_binding_label(6), std::string("Start"));
    CHECK_EQ(gamepad_binding_label(9), std::string("LB"));
    CHECK_EQ(gamepad_binding_label(10), std::string("RB"));
    CHECK_EQ(gamepad_binding_label(11), std::string("D-pad ↑"));
    CHECK_EQ(gamepad_binding_label(14), std::string("D-pad →"));
    CHECK_EQ(gamepad_binding_label(200, "en-US"), std::string("Button 200"));
    CHECK_EQ(gamepad_binding_label(200, "pt-BR"), std::string("Botão 200"));
    CHECK_EQ(gamepad_binding_label(200, "ja-JP"), std::string("ボタン 200"));
    // The default bindings must never display raw SDL identifiers ("dpup", "a").
    for (const int code : wach::platform::default_pads) {
        const std::string label = gamepad_binding_label(code);
        CHECK(!label.empty());
        CHECK(label != "dpup" && label != "dpdown" && label != "dpleft" && label != "dpright");
        CHECK(label != "a" && label != "b" && label != "x" && label != "y");
    }
}

void test_string_table_status() {
    const std::string root = scratch();
    const std::string strings_dir = fs::resolve_path(root, "strings");
    std::string error;
    CHECK(fs::ensure_directory(strings_dir, &error));
    const std::string table =
        "{\"schema\":\"wach.stringtable/1\",\"locale\":\"pt-BR\",\"entries\":["
        "{\"id\":\"a\",\"status\":\"approved\",\"target_pt_br\":\"Olá\"},"
        "{\"id\":\"b\",\"status\":\"approved\",\"target_pt_br\":\"\"},"
        "{\"id\":\"c\",\"status\":\"draft\",\"target_pt_br\":\"Rascunho\"},"
        "{\"id\":\"d\",\"status\":\"skip\",\"target_pt_br\":null}]}";
    const std::string path = fs::resolve_path(strings_dir, "pt-BR.json");
    CHECK(fs::write_text_file(path, table, &error));
    const StringTableStatus status = inspect_string_table(path);
    CHECK(status.found);
    CHECK_EQ(status.total, 4);
    CHECK_EQ(status.approved, 2);
    CHECK_EQ(status.translated, 2);
    CHECK_EQ(status.approved_percent(), 50);
    CHECK_EQ(status.path, path);

    const StringTableStatus found = find_string_table({fs::resolve_path(root, "missing"), root}, "pt-BR");
    CHECK(found.found);
    CHECK_EQ(found.path, path);
    CHECK(!find_string_table({root}, "en-US").found);
    CHECK(!find_string_table({root}, "").found);
    CHECK(!inspect_string_table(fs::resolve_path(root, "nope.json")).found);
    CHECK(fs::write_text_file(fs::resolve_path(strings_dir, "ja-JP.json"), "{broken", &error));
    CHECK(!inspect_string_table(fs::resolve_path(strings_dir, "ja-JP.json")).found);

    // The reviewed table shipped beside the package strings folder.
#ifdef WACH_TEST_SOURCE_DIR
    const StringTableStatus shipped =
        inspect_string_table(fs::resolve_path(WACH_TEST_SOURCE_DIR, "strings/pt-BR.json"));
    CHECK(shipped.found);
    CHECK_EQ(shipped.total, 2854);
    CHECK_EQ(shipped.approved, 2854);
    CHECK_EQ(shipped.translated, 2854);
    CHECK_EQ(shipped.approved_percent(), 100);
#endif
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

void test_saves() {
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
    const std::string stamp = format_local_time(std::filesystem::file_time_type::clock::now());
    CHECK_EQ(stamp.size(), std::size_t{16});
    CHECK(stamp[4] == '-' && stamp[7] == '-' && stamp[10] == ' ' && stamp[13] == ':');
    CHECK_EQ(format_byte_size(32768, "pt-BR"), std::string("32,0 KB"));
    CHECK_EQ(format_byte_size(32768, "en-US"), std::string("32.0 KB"));
    CHECK_EQ(format_byte_size(512, "pt-BR"), std::string("512 B"));
    CHECK_EQ(format_byte_size(1572864, "en-US"), std::string("1.5 MB"));
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

void test_music_catalog() {
    using namespace wach::app::music;
    const auto& tracks = catalog_tracks();
    CHECK_EQ(tracks.size(), std::size_t{95});
    int main_count = 0, short_count = 0, bgm_count = 0, cdda_count = 0;
    for (const Track& track : tracks) {
        if (track.category == TrackCategory::Main) ++main_count;
        else ++short_count;
        if (track.kind == TrackKind::BgmAdx) ++bgm_count;
        else ++cdda_count;
        CHECK(!track.id.empty());
        CHECK(!track.file.empty());
        CHECK(!track.title.empty());
        if (track.category == TrackCategory::Main) {
            if (track.credit_status == "unconfirmed") {
                CHECK(track.composer.empty());
                CHECK_EQ(track.album_track, 0);
            } else {
                CHECK(!track.composer.empty());
                CHECK(!track.credit_status.empty());
                CHECK(track.album_track >= 1 && track.album_track <= 54);
            }
        } else {
            CHECK(track.composer.empty());
            CHECK_EQ(track.credit_status, std::string("unconfirmed"));
            CHECK_EQ(track.album_track, 0);
        }
    }
    CHECK_EQ(main_count, 54);
    CHECK_EQ(short_count, 41);
    CHECK_EQ(bgm_count, 92);
    CHECK_EQ(cdda_count, 3);
    // First main track in album order is the CD-DA opening song (album #1).
    CHECK_EQ(tracks[0].id, std::string("cdda_04"));
    CHECK_EQ(tracks[0].album_track, 1);
    CHECK_EQ(tracks[0].title, std::string("DAY DREAM"));
    CHECK_EQ(tracks[0].composer, std::string("Ian McDonald"));
    CHECK_EQ(tracks[0].credit_status, std::string("confirmed"));
    auto find_id = [&](const std::string& id) -> const Track* {
        for (const Track& track : tracks) {
            if (track.id == id) return &track;
        }
        return nullptr;
    };
    const Track* main_title = find_id("bgm_000");
    CHECK(main_title != nullptr);
    if (main_title != nullptr) {
        CHECK_EQ(main_title->title, std::string("Main Title"));
        CHECK_EQ(main_title->album_track, 2);
        CHECK_EQ(main_title->composer, std::string("Ian McDonald"));
        CHECK_EQ(main_title->credit_status, std::string("main-theme"));
        CHECK_EQ(main_title->source_label, std::string("BGM 0x00"));
    }
    const Track* raw_dream = find_id("bgm_011");
    CHECK(raw_dream != nullptr);
    if (raw_dream != nullptr) {
        CHECK_EQ(raw_dream->title, std::string("Raw Dream"));
        CHECK_EQ(raw_dream->album_track, 13);
        CHECK_EQ(raw_dream->composer, std::string("Johann Sebastian Bach"));
        CHECK_EQ(raw_dream->credit_status, std::string("arrangement"));
    }
    const Track* catastrophe = find_id("bgm_050");
    CHECK(catastrophe != nullptr);
    if (catastrophe != nullptr) {
        // No album track matches its 3:49 duration; keep it uncredited and
        // never claim CATASTROPHE (which is the CD-DA track 5).
        CHECK_EQ(catastrophe->title, std::string("BGM 0x32"));
        CHECK_EQ(catastrophe->album_track, 0);
        CHECK_EQ(catastrophe->credit_status, std::string("unconfirmed"));
        CHECK(catastrophe->composer.empty());
    }
    const Track* cdda_catastrophe = find_id("cdda_05");
    CHECK(cdda_catastrophe != nullptr);
    if (cdda_catastrophe != nullptr) {
        CHECK_EQ(cdda_catastrophe->title, std::string("CATASTROPHE"));
        CHECK_EQ(cdda_catastrophe->album_track, 52);
        CHECK_EQ(cdda_catastrophe->composer, std::string("Ian McDonald"));
        CHECK_EQ(cdda_catastrophe->credit_status, std::string("confirmed"));
    }
    const Track* blind_girl = find_id("cdda_03");
    CHECK(blind_girl != nullptr);
    if (blind_girl != nullptr) {
        CHECK_EQ(blind_girl->title, std::string("Blind Girl"));
        CHECK_EQ(blind_girl->album_track, 53);
        CHECK_EQ(blind_girl->credit_status, std::string("confirmed"));
    }
    const Track* unknown = find_id("bgm_051");
    CHECK(unknown != nullptr);
    if (unknown != nullptr) {
        CHECK_EQ(unknown->title, std::string("BGM 0x33"));
        CHECK_EQ(unknown->credit_status, std::string("unconfirmed"));
    }
    CHECK_EQ(format_time(0.0), std::string("0:00"));
    CHECK_EQ(format_time(73.74), std::string("1:14"));
    CHECK_EQ(format_time(229.0), std::string("3:49"));
    CHECK_EQ(format_time(3661.0), std::string("1:01:01"));
}

void test_music_playlist() {
    using namespace wach::app::music;
    PlaylistState state;
    state.reset(5, 1);
    CHECK_EQ(state.count, 5);
    CHECK_EQ(state.current, 0);
    CHECK_EQ(state.next_manual(), 1);
    CHECK_EQ(state.prev_manual(), 4);
    state.select(4);
    CHECK_EQ(state.current, 4);
    CHECK_EQ(state.next_manual(), 0);  // wraps
    state.repeat = RepeatMode::All;
    CHECK_EQ(state.on_finished(), 0);
    state.select(2);
    CHECK_EQ(state.on_finished(), 3);
    state.repeat = RepeatMode::One;
    CHECK_EQ(state.on_finished(), 2);
    state.repeat = RepeatMode::Off;
    state.select(4);
    CHECK_EQ(state.on_finished(), -1);  // stops at the end
    state.select(1);
    CHECK_EQ(state.on_finished(), 2);

    // Shuffle keeps the current track first and visits every track once.
    state.select(2);
    state.set_shuffle(true, 42, 2);
    CHECK(state.shuffle);
    CHECK_EQ(state.order.size(), std::size_t{5});
    bool seen[5] = {false, false, false, false, false};
    int cursor = 0;
    const int first = state.index_in_order(0);
    for (int step = 0; step < 5; ++step) {
        const int value = state.index_in_order(step);
        CHECK(value >= 0 && value < 5);
        if (value >= 0 && value < 5 && seen[value]) cursor = -1;
        if (value >= 0 && value < 5) seen[value] = true;
    }
    CHECK(cursor == 0);
    CHECK_EQ(first, 2);  // current track moved to the front
    for (const bool flag : seen) CHECK(flag);
    state.set_shuffle(false, 1, 3);
    CHECK(!state.shuffle);
    for (int i = 0; i < 5; ++i) CHECK_EQ(state.index_in_order(i), i);
    CHECK_EQ(state.cursor, 3);
}

void test_music_adx_and_wav() {
    using namespace wach::app::music;
    std::vector<u8> adx(0x24 + 18, 0);
    adx[0] = 0x80;
    adx[1] = 0x00;
    adx[2] = 0x00;
    adx[3] = 0x20;  // data offset = 0x20 + 4 = 0x24
    adx[4] = 3;     // encoding
    adx[5] = 18;    // block size
    adx[6] = 4;     // bit depth
    adx[7] = 1;     // mono
    adx[8] = 0x00;
    adx[9] = 0x00;
    adx[10] = 0xAC;
    adx[11] = 0x44;  // 44100 Hz
    adx[12] = 0;
    adx[13] = 0;
    adx[14] = 0;
    adx[15] = 32;  // 32 samples
    adx[16] = 0x01;
    adx[17] = 0xF4;  // cutoff 500
    const char cri[6] = {'(', 'c', ')', 'C', 'R', 'I'};
    std::memcpy(adx.data() + 0x1E, cri, 6);
    adx[0x24] = 0x01;
    adx[0x25] = 0x00;  // scale = 256
    adx[0x26] = 0x10;  // first nibble +1, rest 0
    AdxInfo info;
    CHECK(parse_adx_header(adx.data(), adx.size(), info));
    CHECK(info.valid);
    CHECK_EQ(info.channels, 1);
    CHECK_EQ(info.sample_rate, 44100);
    CHECK_EQ(info.samples, u32{32});
    CHECK_EQ(info.channels, 1);
    CHECK(info.duration > 0.0007 && info.duration < 0.0008);
    std::vector<u8> bad = adx;
    bad[0] = 0x81;
    CHECK(!parse_adx_header(bad.data(), bad.size(), info));
    AdxDecoder decoder;
    std::string error;
    CHECK(decoder.open_memory(adx, &error));
    std::vector<std::int16_t> pcm;
    decoder.decode_all(pcm);
    CHECK_EQ(pcm.size(), std::size_t{32 * 2});
    if (pcm.size() >= 2) {
        CHECK_EQ(pcm[0], std::int16_t{256});
        CHECK_EQ(pcm[1], std::int16_t{256});  // mono upmixed to stereo
    }
    // WAV header parser (PCM S16 stereo 44.1 kHz, 2 frames)
    std::vector<u8> wav;
    auto put16 = [&](u16 value) {
        wav.push_back(static_cast<u8>(value & 0xFF));
        wav.push_back(static_cast<u8>((value >> 8) & 0xFF));
    };
    auto put32 = [&](u32 value) {
        wav.push_back(static_cast<u8>(value & 0xFF));
        wav.push_back(static_cast<u8>((value >> 8) & 0xFF));
        wav.push_back(static_cast<u8>((value >> 16) & 0xFF));
        wav.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    wav.insert(wav.end(), {'R', 'I', 'F', 'F'});
    put32(36 + 8);
    wav.insert(wav.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(16);
    put16(1);
    put16(2);
    put32(44100);
    put32(176400);
    put16(4);
    put16(16);
    wav.insert(wav.end(), {'d', 'a', 't', 'a'});
    put32(8);
    for (int i = 0; i < 8; ++i) wav.push_back(0);
    const std::string root = scratch();
    const std::string wav_path = fs::resolve_path(root, "t.wav");
    std::string write_error;
    CHECK(fs::write_binary_file(wav_path, wav, &write_error));
    std::ifstream in(fs::path_from_utf8(wav_path), std::ios::binary);
    WavInfo wav_info;
    CHECK(parse_wav_header(in, wav_info));
    CHECK(wav_info.valid);
    CHECK_EQ(wav_info.channels, 2);
    CHECK_EQ(wav_info.sample_rate, 44100);
    CHECK_EQ(wav_info.bits, 16);
    CHECK_EQ(wav_info.frames, u64{2});
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

void test_music_library_inspection() {
    using namespace wach::app::music;
    const std::string root = scratch();
    Library empty = inspect_library(root);
    CHECK(!empty.present);
    CHECK(!empty.complete);
    CHECK(!empty.usable);
    CHECK(!empty.error.empty());
    CHECK_EQ(music_directory(root), fs::resolve_path(root, "music"));

    std::string error;
    CHECK(fs::write_text_file(fs::resolve_path(root, "disc.json"), "{\"source\":\"/tmp/disc.cue\"}", &error));
    CHECK_EQ(source_from_disc_json(root), std::string("/tmp/disc.cue"));

    const std::string tracks_dir = fs::resolve_path(music_directory(root), "tracks");
    CHECK(fs::ensure_directory(tracks_dir, &error));
    std::vector<u8> wav = {'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                           16, 0, 0, 0, 1, 0, 2, 0, 0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0,
                           4, 0, 16, 0, 'd', 'a', 't', 'a', 4, 0, 0, 0, 0, 0, 0, 0};
    const std::string wav_rel = "tracks/cdda_04.wav";
    CHECK(fs::write_binary_file(fs::resolve_path(music_directory(root), wav_rel), wav, &error));
    const std::string manifest =
        "{\"schema\":\"wach.music/1\",\"complete\":false,\"tracks\":[{\"id\":\"cdda_04\",\"kind\":\"cdda_wav\","
        "\"category\":\"main\",\"source_index\":4,\"album_track\":1,\"file\":\"tracks/cdda_04.wav\",\"format\":\"wav\","
        "\"bytes\":48,\"sample_rate\":44100,\"channels\":2,\"duration\":1.0,\"title\":\"DAY DREAM\",\"title_ja\":\"\","
        "\"composer\":\"Ian McDonald\",\"credit_status\":\"confirmed\",\"source_label\":\"CD-DA faixa 4\"}]}";
    CHECK(fs::write_text_file(fs::resolve_path(music_directory(root), "manifest.json"), manifest, &error));
    Library partial = inspect_library(root);
    CHECK(partial.present);
    CHECK(!partial.complete);
    CHECK(partial.usable);
    CHECK_EQ(partial.valid_tracks, 1);
    CHECK_EQ(partial.total_tracks, 1);
    CHECK_EQ(partial.tracks.size(), std::size_t{1});
    if (!partial.tracks.empty()) {
        CHECK(partial.tracks[0].available);
        CHECK_EQ(partial.tracks[0].title, std::string("DAY DREAM"));
        CHECK_EQ(partial.tracks[0].composer, std::string("Ian McDonald"));
    }
    CHECK(fs::write_text_file(fs::resolve_path(music_directory(root), "complete"), "ok\n", &error));
    Library complete = inspect_library(root);
    CHECK(complete.complete);
    CHECK(complete.error.empty());
    // Truncated file breaks completeness (incomplete cache detection).
    CHECK(fs::write_binary_file(fs::resolve_path(music_directory(root), wav_rel), std::vector<u8>(8, 0), &error));
    Library broken = inspect_library(root);
    CHECK(!broken.complete);
    CHECK(!broken.usable);
    // Malformed manifest is reported, never fatal.
    CHECK(fs::write_text_file(fs::resolve_path(music_directory(root), "manifest.json"), "{broken", &error));
    Library malformed = inspect_library(root);
    CHECK(!malformed.present);
    CHECK(!malformed.complete);
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(root), ec);
}

}  // namespace

int main() {
    test_menu_and_pages();
    test_translations();
    test_config();
    test_gamepad_labels();
    test_string_table_status();
    test_ppm();
    test_png();
    test_art_slots();
    test_saves();
    test_music_catalog();
    test_music_playlist();
    test_music_adx_and_wav();
    test_music_library_inspection();
    if (g_failures == 0) {
        std::printf("ALL LAUNCHER CORE TESTS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d LAUNCHER CORE TEST FAILURE(S)\n", g_failures);
    return 1;
}
