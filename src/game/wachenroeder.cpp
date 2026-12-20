#include "game/wachenroeder.hpp"

#include "app/toml_lite.hpp"

namespace wach::game {

namespace {

std::uint64_t non_negative_u64(const toml::Table& table, const char* key, std::uint64_t fallback) {
    const std::int64_t value = table.get_int(key, -1);
    return value < 0 ? fallback : static_cast<std::uint64_t>(value);
}

int non_negative_int(const toml::Table& table, const char* key, int fallback) {
    const std::int64_t value = table.get_int(key, -1);
    if (value < 0 || value > 2147483647LL) {
        return fallback;
    }
    return static_cast<int>(value);
}

bool build_profile(const toml::Table& table, GameProfile& out, std::string& error) {
    GameProfile profile;
    profile.id = table.get_string("game.id");
    profile.title = table.get_string("game.title");
    profile.serial = table.get_string("game.serial");
    profile.publisher = table.get_string("game.publisher");
    profile.region = table.get_string("game.region");
    profile.release_date = table.get_string("game.release_date");
    profile.disc_count = non_negative_int(table, "game.disc_count", 0);
    profile.disc_profile = table.get_string("game.disc_profile");

    if (profile.id.empty() || profile.title.empty() || profile.serial.empty()) {
        error = "game.cfg requires [game] id, title and serial";
        return false;
    }

    profile.disc.format = table.get_string("disc.format");
    profile.disc.filesystem = table.get_string("disc.filesystem");
    profile.disc.sector_size = non_negative_int(table, "disc.sector_size", 0);
    profile.disc.data_track = non_negative_int(table, "disc.data_track", 0);
    profile.disc.audio_tracks = non_negative_int(table, "disc.audio_tracks", 0);
    profile.disc.boot_executable = table.get_string("disc.boot_executable");
    profile.disc.ip_size = non_negative_u64(table, "disc.ip_size", 0);
    profile.disc.first_read_address = non_negative_u64(table, "disc.first_read_address", 0);
    profile.disc.boot_executable_bytes = non_negative_u64(table, "disc.boot_executable_bytes", 0);

    profile.recomp.boot_executable = table.get_string("recomp.boot_executable");
    profile.recomp.block_db = table.get_string("recomp.block_db");
    profile.recomp.fallback_log = table.get_string("recomp.fallback_log");
    profile.recomp.oracle_trace = table.get_string("recomp.oracle_trace");
    profile.recomp.targets = table.get_string_array("recomp.targets");

    profile.localization.source_language = table.get_string("localization.source_language", "ja-JP");
    profile.localization.supported_languages = table.get_string_array("localization.supported_languages");
    if (profile.localization.supported_languages.empty()) {
        profile.localization.supported_languages = {"ja-JP", "en-US", "pt-BR"};
    }
    profile.localization.string_table_pattern =
        table.get_string("localization.string_table_pattern", "strings/{locale}.json");
    profile.localization.reference_translation_locale =
        table.get_string("localization.reference_translation_locale", "en-US");

    out = std::move(profile);
    return true;
}

}  // namespace

bool parse_game_profile(const std::string& text, GameProfile& out, std::string* error) {
    toml::Table table;
    std::string detail;
    if (!toml::parse(text, table, &detail)) {
        if (error != nullptr) {
            *error = detail;
        }
        return false;
    }
    std::string build_error;
    if (!build_profile(table, out, build_error)) {
        if (error != nullptr) {
            *error = build_error;
        }
        return false;
    }
    return true;
}

bool load_game_profile(const std::string& path, GameProfile& out, std::string* error) {
    toml::Table table;
    std::string detail;
    if (!toml::parse_file(path, table, &detail)) {
        if (error != nullptr) {
            *error = detail;
        }
        return false;
    }
    std::string build_error;
    if (!build_profile(table, out, build_error)) {
        if (error != nullptr) {
            *error = path + ": " + build_error;
        }
        return false;
    }
    return true;
}

}  // namespace wach::game
