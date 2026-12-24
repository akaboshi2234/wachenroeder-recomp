// launcher_core.hpp - platform-neutral model for the Wachenröder graphical launcher.
//
// The launcher looks like the London Recompiled front-end (left panel with
// brand/gear emblem, side menu of icon buttons, double gold frame) painted with the
// Wachenröder title-screen palette. Everything in this file is pure C++ so it
// builds and is unit-tested without SDL3 or Dear ImGui; the SDL3/ImGui view
// lives in launcher_ui.cpp.
//
// BYOA: the launcher ships no game artwork. After `--prepare` recompiles the
// user's own disc, screenshots captured from that disc (title, prologue
// portraits, scene) are stored in <data>/launcher/art/*.ppm and composed into
// the launcher. When they are missing the view draws a procedural fallback.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "runtime/types.hpp"
#include "platform/controls.hpp"

namespace wach::app::launcher {

// ---------------------------------------------------------------------------
// Palette sampled from the Wachenröder title screen (704x480/320x224 frames):
// obsidian background, rusted plaque, brass/gold lettering, ivory highlights,
// patina-green machinery and the blue-violet "PRESS START BUTTON" accent.
// ---------------------------------------------------------------------------
struct Rgb {
    u8 r;
    u8 g;
    u8 b;
};

inline constexpr Rgb kObsidian{0x0a, 0x0c, 0x0c};   // dark negative space
inline constexpr Rgb kCharcoal{0x14, 0x11, 0x0f};   // window gradient ends
inline constexpr Rgb kUmber{0x2a, 0x1f, 0x18};      // panels / buttons
inline constexpr Rgb kPlaque{0x3d, 0x2c, 0x21};     // title plaque
inline constexpr Rgb kBronze{0x80, 0x68, 0x40};     // plaque edge metal
inline constexpr Rgb kBrass{0xb0, 0x80, 0x58};      // hairlines / subtitles
inline constexpr Rgb kGold{0xf0, 0xc8, 0x88};       // lettering / focus
inline constexpr Rgb kIvory{0xf7, 0xf6, 0xf5};      // bright text
inline constexpr Rgb kPromptBlue{0x7d, 0x7d, 0xf8}; // PRESS START accent
inline constexpr Rgb kSkyBlue{0xa0, 0xa0, 0xf8};    // prompt highlight
inline constexpr Rgb kPatina{0x4d, 0x5a, 0x47};     // green metal
inline constexpr Rgb kPatinaLight{0x70, 0x80, 0x70};  // mottled metal highlight
inline constexpr Rgb kAsh{0xa8, 0x9b, 0x86};        // secondary text

// ---------------------------------------------------------------------------
// Pages and home menu
// ---------------------------------------------------------------------------
enum class Page { Home, Prepare, Settings, Controls, Language, Saves, Music, About };

const char* page_id(Page page);  // stable CLI/JSON id ("home", "prepare", ...)
bool parse_page(const std::string& id, Page& out);
const char* page_title_key(Page page);

enum class MenuId { Play, Continue, Settings, Controls, Music, Language, Saves, About, Quit };

struct MenuEntry {
    MenuId id;
    const char* label_key;  // tr() key
    const char* icon;       // view-side icon name
    bool primary;           // filled gold button
};

// Jogar/Preparar and Continuar form the home action panel; the remaining
// entries are the page rows: Configurações, Controles, Música, Idioma,
// Partidas salvas, Sobre e Sair. (Wachenröder has no chapters.)
std::span<const MenuEntry> home_menu();
const char* menu_label_key(MenuId id);

// ---------------------------------------------------------------------------
// Built-in UI translations (pt-BR default, en-US, ja-JP)
// ---------------------------------------------------------------------------
struct UiLocale {
    const char* id;
    const char* name;
};

std::span<const UiLocale> ui_locales();
bool is_ui_locale(const std::string& id);
// Returns the localized string for *key*; falls back to en-US and then to the
// key itself so a missing entry never shows a blank widget.
const char* tr(const std::string& locale, const char* key);

// ---------------------------------------------------------------------------
// Launcher preferences (<data>/launcher.json). Private to the user's data dir.
// ---------------------------------------------------------------------------
// Profile schema versions: v1 shipped with v0.1; v2 adds explicit versioning
// and keeps every v1 key. v1 files load and migrate transparently (missing
// newer keys keep defaults); saving always writes the current schema.
inline constexpr const char* kConfigSchema = "wach.launcher/2";
inline constexpr const char* kLegacyConfigSchema = "wach.launcher/1";

struct Config {
    std::string schema = kConfigSchema;
    std::string ui_language = "pt-BR";
    std::string game_language = "ja-JP";
    bool fullscreen = false;
    bool vsync = true;
    // Scaling/filtering stay configurable for old launcher.json files and CLI
    // users, but the launcher no longer shows controls for them: the defaults
    // (integer scaling + sharp pixels) are the intended look.
    bool integer_scale = true, nearest = true, rewind = true, states = true;
    std::string aspect = "native";
    int speed = 2;
    platform::Bindings keys = platform::default_keys, pads = platform::default_pads;
    int music_volume = 80;          // 0..100
    bool music_shuffle = false;
    std::string music_repeat = "all";  // off | all | one
    int music_track = -1;           // last selected/played playlist index
    int game_audio_volume = 80;     // 0..100, sent to --audio-volume
    bool game_audio_mute = false;
};

// Missing file -> defaults, returns true. Malformed file -> defaults, *error
// filled, returns false (never blocks the launcher).
bool load_config(const std::string& path, Config& out, std::string* error = nullptr);
bool save_config(const std::string& path, const Config& cfg, std::string* error = nullptr);
std::string launcher_config_path(const std::string& data_dir);

// ---------------------------------------------------------------------------
// Artwork extracted from the user's disc (never committed, never packaged)
// ---------------------------------------------------------------------------
struct ArtSlot {
    const char* key;          // "title" | "prologue" | "landscape"
    const char* filename;     // relative to <data>/launcher/art
    const char* caption_key;  // tr() key describing the picture
};

std::span<const ArtSlot> art_slots();
std::string art_directory(const std::string& data_dir);  // <data>/launcher/art

struct Image {
    int width = 0;
    int height = 0;
    std::vector<u8> rgb;  // width * height * 3, top-down
    bool valid() const { return width > 0 && height > 0 && rgb.size() == static_cast<std::size_t>(width) * height * 3; }
};

// Binary PPM (P6, maxval 255). Returns false with *error on malformed input.
bool decode_ppm(std::span<const u8> bytes, Image& out, std::string* error = nullptr);
bool load_ppm(const std::string& path, Image& out, std::string* error = nullptr);
// Writes a binary PPM from tightly packed RGB bytes.
bool write_ppm(const std::string& path, int width, int height, std::span<const u8> rgb, std::string* error = nullptr);

// Existing artwork files for the known slots, in slot order, as UTF-8 paths.
std::vector<std::string> find_art(const std::string& data_dir);

// ---------------------------------------------------------------------------
// PNG screenshot writer (RGB8, top-down; alpha ignored). Uses stored DEFLATE
// blocks so the launcher needs no zlib/PNG dependency.
// ---------------------------------------------------------------------------
bool write_png(const std::string& path, int width, int height, std::span<const u8> rgba, std::string* error = nullptr);

// ---------------------------------------------------------------------------
// Saves listed by the launcher (10 slots: 1 automatic, 2..10 manual, plus
// legacy files such as backup_ram.bin kept directly in <data>/saves).
// ---------------------------------------------------------------------------
struct SaveFile {
    std::string name;
    u64 size = 0;
    std::string modified;  // "YYYY-MM-DD HH:MM" local time, empty when unknown
};

std::string saves_directory(const std::string& data_dir);  // <data>/saves
std::vector<SaveFile> list_saves(const std::string& data_dir, std::string* error = nullptr);
bool has_any_save(const std::string& data_dir);
std::string format_local_time(std::filesystem::file_time_type time);

// Launcher navigation reference shown on the "Controles" page. All three
// fields are tr() keys so the table follows the selected UI language.
struct BindingRow {
    const char* action_key;
    const char* keyboard_key;
    const char* gamepad_key;
};
std::span<const BindingRow> launcher_bindings();
std::span<const BindingRow> game_bindings();

// Display name for a stored gamepad binding code: the analog triggers
// (-1 left, -2 right) and standard SDL gamepad button ids (A/B/X/Y, D-pad,
// shoulders, Start/Back/Guide, sticks, paddles). Keeps the controls page
// readable instead of showing raw SDL names such as "dpup".
std::string gamepad_binding_label(int code, const std::string& locale = "pt-BR");

// Status of a shipped string table (strings/<locale>.json, schema
// wach.stringtable/1). The launcher reads it to show the real translation
// state (e.g. 2854 of 2854 pt-BR entries approved) instead of a stale text.
struct StringTableStatus {
    bool found = false;
    int total = 0;
    int approved = 0;
    int translated = 0;  // entries with a non-empty target_pt_br
    std::string path;
    int approved_percent() const;
};
StringTableStatus inspect_string_table(const std::string& path);
// Looks for <dir>/strings/<locale>.json in each directory (in order).
StringTableStatus find_string_table(const std::vector<std::string>& dirs, const std::string& locale);

// Formats a byte count for the saves list ("32,0 KB" in pt-BR, "32.0 KB" in en).
std::string format_byte_size(u64 bytes, const std::string& locale);

}  // namespace wach::app::launcher
