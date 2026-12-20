// wachenroeder.hpp - per-game profile loaded from game.cfg and opt-in enhancement switches.
//
// The game layer knows only what is declared in game.cfg (observed disc facts
// and TODO(re) placeholders). It must not invent addresses, formats or text:
// future hook tables and module maps are added here only once reversed.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace wach::game {

struct DiscProfile {
    std::string format;
    std::string filesystem;
    int sector_size = 0;
    int data_track = 0;
    int audio_tracks = 0;
    std::string boot_executable;
    std::uint64_t ip_size = 0;
    std::uint64_t first_read_address = 0;
    std::uint64_t boot_executable_bytes = 0;
};

struct RecompProfile {
    std::string boot_executable;
    std::string block_db;
    std::string fallback_log;
    std::string oracle_trace;
    std::vector<std::string> targets;
};

struct LocalizationProfile {
    std::string source_language;
    std::vector<std::string> supported_languages;
    std::string string_table_pattern = "strings/{locale}.json";
    std::string reference_translation_locale;
};

struct GameProfile {
    // [game]
    std::string id;
    std::string title;
    std::string serial;
    std::string publisher;
    std::string region;
    std::string release_date;
    int disc_count = 0;
    std::string disc_profile;

    // [disc], [recomp], [localization]
    DiscProfile disc;
    RecompProfile recomp;
    LocalizationProfile localization;
};

// Loads a game.cfg document. Required identity fields are [game].id, title and
// serial; the rest fall back to empty/zero so partially filled profiles load.
bool load_game_profile(const std::string& path, GameProfile& out, std::string* error = nullptr);
bool parse_game_profile(const std::string& text, GameProfile& out, std::string* error = nullptr);

// [enhancements] - every switch is opt-in and defaults to the faithful value.
struct Enhancements {
    bool widescreen_16_9 = false;
    bool hi_res = false;
    std::string texture_filtering = "nearest";  // "nearest" | "bilinear"
    bool replace_font = false;
    bool fast_forward = false;
    bool skip_fmv = false;
    bool save_states = false;
    bool unlock_expressions = false;
};

}  // namespace wach::game
