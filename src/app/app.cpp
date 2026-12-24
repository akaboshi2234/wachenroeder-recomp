#include "app/app.hpp"
#include "app/saves.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "app/module.hpp"
#include "app/portable.hpp"
#include "app/toml_lite.hpp"
// launcher_core.hpp is SDL-free (config model shared with headless --play).
#include "app/launcher_core.hpp"
#ifdef WACH_HAVE_SDL3
#include "app/launcher.hpp"
#endif
#include <chrono>
#include <thread>
#include "app/music.hpp"
#include "audio/mixer.hpp"
#include "game/wachenroeder.hpp"
#include "i18n/game_text.hpp"
#include "i18n/locale.hpp"
#include "i18n/string_table.hpp"
#include "platform/fs.hpp"
#include "platform/platform.hpp"
#include "platform/platform_factory.hpp"
#include "runtime/abi.hpp"
#include "runtime/system.hpp"
#include "runtime/verify.hpp"

#ifndef WACH_VERSION
#define WACH_VERSION "0.0.0-dev"
#endif

namespace wach::app {

namespace {

constexpr int kExitOk = 0;
constexpr int kExitRuntimeError = 1;
constexpr int kExitUsageConfigIo = 2;

struct Options {
    int load_slot = 0, save_slot = 0;
    bool autosave = false;
    std::string config_path = "config.toml";
    bool config_explicit = false;
    bool headless = false;
    bool frames_set = false;
    u32 frames = 0;
    bool print_config = false;
    bool help = false;
    bool version = false;
    bool prepare = false;
    bool play = false;
    bool upgrade = false;
    bool extract_music = false;
    bool force = false;
    bool launcher = false;
    bool fullscreen = false;
    std::optional<u32> audio_volume;
    std::optional<std::string> data;
    std::optional<std::string> module;
    std::optional<std::string> module_info;
    std::optional<std::string> disc;
    std::optional<std::string> bios;
    std::optional<std::string> language;
    std::optional<std::string> fallback_log;
    std::optional<std::string> trace_out;
    std::optional<std::string> screenshot;
    std::optional<std::string> launcher_screenshot;
    std::optional<std::string> launcher_page;
    std::optional<std::string> launcher_press;
};

void print_usage(std::ostream& out) {
    out << "Usage: wach [options]\n"
           "\n"
           "Wachenroeder Recomp - static recompilation and preservation project (Sega Saturn, GS-9183).\n"
           "M1 bring-up: with a disc image the runtime boots the IP.BIN stub using an HLE IPL work\n"
           "area and executes SH-2 code in the interpreter fallback (dual CPU, SCU/SMPC, partial CD\n"
           "block). VDP rendering, audio and backup services are partial. Without a\n"
           "disc it validates configuration and runs deterministic M0 stub frames. Bring your own\n"
           "legally obtained disc dump (convert CHD to a cooked .iso with tools/disc/cook_track1.py).\n"
           "\n"
           "Options:\n"
           "  --config PATH        Configuration file (default: config.toml, relative to the cwd)\n"
           "  --disc PATH          Disc image override (.cue CUE/BIN, cooked .iso, or .chd for the loader)\n"
           "  --bios PATH          User-dumped 512 KiB Saturn BIOS override (user-IPL boot path: untested)\n"
           "  --language LOCALE    String table locale override (ja-JP | en-US | pt-BR)\n"
           "  --headless           Use the headless null platform backend\n"
           "  --load-slot N        Resume slot 1-10 before running\n"
           "  --save-slot N        Save slot 2-10 at exit\n"
           "  --autosave           Enable automatic checkpoints even in headless runs\n"
           "  --frames N           Run N frames, then exit (N >= 1; default: 1 headless, unlimited\n"
           "                       interactive unless [emulation].verify_frames is set)\n"
           "  --trace-out PATH     Write deterministic per-frame checkpoint JSONL\n"
           "  --screenshot PATH    Save the last presented frame (PPM for null, BMP for SDL3)\n"
           "  --fallback-log PATH  Write the fallback block log JSONL (also when empty)\n"
           "  --module PATH        Load a recompiled block module (libwachblocks.so / wachblocks.dll)\n"
           "  --module-info PATH   Print a block module's ABI version/capabilities and whether this\n"
           "                       launcher can load it (exit 0 compatible, 1 incompatible)\n"
           "  --upgrade            Regenerate an older prepared runtime/module into the current ABI\n"
           "                       (keeps saves, launcher.json, music and launcher art)\n"
           "  --prepare            Portable BYOA setup: validate --disc, cook Track 1, extract 0;1,\n"
           "                       lift and compile recompiled blocks into the data directory\n"
           "  --extract-music      Extract/repair the local music library into <data>/music from\n"
           "                       --disc (or the source recorded in disc.json); never ships music\n"
           "  --play               Run from a prepared portable data directory\n"
           "  --data DIR           Portable data directory (default: recompdata beside the\n"
           "                       executable if present, else the per-user data directory)\n"
           "  --force              With --prepare: rebuild even when the complete marker exists\n"
           "  --launcher           Open the graphical launcher (SDL3 builds; wraps prepare/play)\n"
           "  --launcher-screenshot PATH\n"
           "                       Render the launcher, save a PNG to PATH and exit (diagnostics)\n"
           "  --launcher-page NAME Open the launcher on a page: home, prepare, settings, controls,\n"
           "                       language, saves, music, about\n"
           "  --launcher-press LIST\n"
           "                       Scripted launcher input for diagnostics, e.g. down,return or\n"
           "                       pad:down,pad:a (keyboard tokens: up down left right return escape\n"
           "                       backspace space wait[:N])\n"
           "  --fullscreen         Start the game fullscreen (same as [video].fullscreen = true)\n"
           "  --audio-volume PERCENT\n"
           "                     Override scsp_volume/cdda_volume (0..100) for this run\n"
           "  --print-config       Print the effective configuration and exit\n"
           "  --help, -h           Show this help and exit\n"
           "  --version            Show version and exit\n"
           "\n"
           "Exit codes: 0 success, 2 usage/configuration/input-output setup error, 1 runtime error.\n";
}

bool parse_unsigned(const std::string& text, u32& out) {
    if (text.empty()) {
        return false;
    }
    u64 value = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        value = value * 10u + static_cast<u64>(ch - '0');
        if (value > std::numeric_limits<u32>::max()) {
            return false;
        }
    }
    out = static_cast<u32>(value);
    return true;
}

// Splits "--flag=value" into name and optional inline value.
std::pair<std::string, std::optional<std::string>> split_option(const std::string& arg) {
    const std::size_t eq = arg.find('=');
    if (eq == std::string::npos) {
        return {arg, std::nullopt};
    }
    return {arg.substr(0, eq), arg.substr(eq + 1)};
}

// Returns false and fills *error on a usage error.
bool parse_options(int argc, char** argv, Options& options, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i] != nullptr ? argv[i] : "";
        const auto [name, inline_value] = split_option(arg);
        auto take_value = [&](std::string& out) -> bool {
            if (inline_value.has_value()) {
                out = *inline_value;
                return true;
            }
            if (i + 1 >= argc || argv[i + 1] == nullptr) {
                error = "option " + name + " requires a value";
                return false;
            }
            out = argv[++i];
            return true;
        };
        auto reject_inline = [&]() -> bool {
            if (inline_value.has_value()) {
                error = "option " + name + " does not take a value";
                return false;
            }
            return true;
        };

        if (name == "--help" || name == "-h") {
            if (!reject_inline()) return false;
            options.help = true;
        } else if (name == "--version") {
            if (!reject_inline()) return false;
            options.version = true;
        } else if (name == "--headless") {
            if (!reject_inline()) return false;
            options.headless = true;
        } else if (name == "--print-config") {
            if (!reject_inline()) return false;
            options.print_config = true;
        } else if (name == "--prepare") {
            if (!reject_inline()) return false;
            options.prepare = true;
        } else if (name == "--play") {
            if (!reject_inline()) return false;
            options.play = true;
        } else if (name == "--upgrade") {
            if (!reject_inline()) return false;
            options.upgrade = true;
        } else if (name == "--module-info") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --module-info requires a non-empty path";
                return false;
            }
            options.module_info = value;
        } else if (name == "--extract-music") {
            if (!reject_inline()) return false;
            options.extract_music = true;
        } else if (name == "--force") {
            if (!reject_inline()) return false;
            options.force = true;
        } else if (name == "--launcher") {
            if (!reject_inline()) return false;
            options.launcher = true;
        } else if (name == "--fullscreen") {
            if (!reject_inline()) return false;
            options.fullscreen = true;
        } else if (name == "--audio-volume") {
            std::string value;
            if (!take_value(value)) return false;
            u32 percent = 0;
            if (!parse_unsigned(value, percent) || percent > 100u) {
                error = "option --audio-volume requires an integer from 0 to 100";
                return false;
            }
            options.audio_volume = percent;
        } else if (name == "--launcher-screenshot") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --launcher-screenshot requires a non-empty path";
                return false;
            }
            options.launcher_screenshot = value;
        } else if (name == "--launcher-page") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --launcher-page requires a page name";
                return false;
            }
            options.launcher_page = value;
        } else if (name == "--launcher-press") {
            std::string value;
            if (!take_value(value)) return false;
            options.launcher_press = value;
        } else if (name == "--data") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --data requires a non-empty directory";
                return false;
            }
            options.data = value;
        } else if (name == "--module") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --module requires a non-empty path";
                return false;
            }
            options.module = value;
        } else if (name == "--config") {
            if (!take_value(options.config_path)) return false;
            if (options.config_path.empty()) {
                error = "option --config requires a non-empty path";
                return false;
            }
            options.config_explicit = true;
        } else if (name == "--disc") {
            std::string value;
            if (!take_value(value)) return false;
            options.disc = value;
        } else if (name == "--bios") {
            std::string value;
            if (!take_value(value)) return false;
            options.bios = value;
        } else if (name == "--language") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --language requires a non-empty locale";
                return false;
            }
            options.language = value;
        } else if (name == "--fallback-log") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --fallback-log requires a non-empty path";
                return false;
            }
            options.fallback_log = value;
        } else if (name == "--trace-out") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --trace-out requires a non-empty path";
                return false;
            }
            options.trace_out = value;
        } else if (name == "--screenshot") {
            std::string value;
            if (!take_value(value)) return false;
            if (value.empty()) {
                error = "option --screenshot requires a non-empty path";
                return false;
            }
            options.screenshot = value;
        } else if (name == "--autosave") {
            if (!reject_inline()) return false;
            options.autosave = true;
        } else if (name == "--load-slot" || name == "--save-slot") {
            std::string value;
            if (!take_value(value)) return false;
            u32 n = 0;
            if (!parse_unsigned(value, n) || n < (name == "--save-slot" ? 2u : 1u) || n > saves::slots) {
                error = "invalid slot (1 is automatic only; manual slots 2-10)";
                return false;
            }
            (name == "--save-slot" ? options.save_slot : options.load_slot) = static_cast<int>(n);
        } else if (name == "--frames") {
            std::string value;
            if (!take_value(value)) return false;
            u32 parsed = 0;
            if (!parse_unsigned(value, parsed) || parsed == 0) {
                error = "option --frames expects an integer >= 1 (got '" + value + "')";
                return false;
            }
            options.frames = parsed;
            options.frames_set = true;
        } else if (!arg.empty() && arg[0] == '-') {
            error = "unknown option '" + arg + "'";
            return false;
        } else {
            error = "unexpected positional argument '" + arg + "'";
            return false;
        }
    }
    return true;
}

// Settings extracted from config.toml with validation.
struct RuntimeConfig {
    std::string game_cfg_rel;
    std::string disc_raw;
    std::string bios_raw;
    std::string saves_dir_rel;
    std::string block_db_rel;
    u32 width = 704;
    u32 height = 480;
    bool fullscreen = false;
    bool integer_scale = true;
    u32 sample_rate = 44100;
    u32 channels = 2;
    u32 cdda_volume = 100;
    u32 scsp_volume = 100;
    bool fallback_interpreter = true;
    bool enable_fallback_logging = true;
    std::string bios_mode = "user";
    std::string oracle_trace_rel;
    u32 verify_frames = 0;
    std::string source_language = "ja-JP";
    std::string language = "ja-JP";
    bool strict_layout = true;
    std::string font_metrics = "placeholder-monospace";
    std::string backup_ram_file = "backup_ram.bin";
    bool trace_io = false;
    bool print_frame_hash = false;
    game::Enhancements enhancements;
};

bool read_int_in_range(const toml::Table& table, const char* key, std::int64_t fallback, std::int64_t minimum,
                       std::int64_t maximum, std::int64_t& out, std::string& error) {
    const std::int64_t value = table.get_int(key, fallback);
    if (value < minimum || value > maximum) {
        error = "configuration key '" + std::string(key) + "' must be in [" + std::to_string(minimum) + ", " +
                std::to_string(maximum) + "] (got " + std::to_string(value) + ")";
        return false;
    }
    out = value;
    return true;
}

bool extract_runtime_config(const toml::Table& table, RuntimeConfig& cfg, std::string& error) {
    cfg.game_cfg_rel = table.get_string("general.game_cfg", "game.cfg");
    if (cfg.game_cfg_rel.empty()) {
        error = "configuration key 'general.game_cfg' must not be empty";
        return false;
    }
    cfg.disc_raw = table.get_string("paths.disc");
    cfg.bios_raw = table.get_string("paths.bios");
    cfg.saves_dir_rel = table.get_string("paths.saves_dir", "saves");
    cfg.block_db_rel = table.get_string("paths.block_db", "data/blocks/wachenroeder.sqlite");

    std::int64_t value = 0;
    if (!read_int_in_range(table, "video.width", 704, 1, 7680, value, error)) return false;
    cfg.width = static_cast<u32>(value);
    if (!read_int_in_range(table, "video.height", 480, 1, 4320, value, error)) return false;
    cfg.height = static_cast<u32>(value);
    cfg.fullscreen = table.get_bool("video.fullscreen", false);
    cfg.integer_scale = table.get_bool("video.integer_scale", true);

    if (!read_int_in_range(table, "audio.sample_rate", 44100, 8000, 192000, value, error)) return false;
    cfg.sample_rate = static_cast<u32>(value);
    if (!read_int_in_range(table, "audio.channels", 2, 1, 2, value, error)) return false;
    cfg.channels = static_cast<u32>(value);
    if (!read_int_in_range(table, "audio.cdda_volume", 100, 0, 100, value, error)) return false;
    cfg.cdda_volume = static_cast<u32>(value);
    if (!read_int_in_range(table, "audio.scsp_volume", 100, 0, 100, value, error)) return false;
    cfg.scsp_volume = static_cast<u32>(value);

    cfg.fallback_interpreter = table.get_bool("emulation.fallback_interpreter", true);
    cfg.enable_fallback_logging = table.get_bool("emulation.enable_fallback_logging", true);
    cfg.bios_mode = table.get_string("emulation.bios_mode", "user");
    if (cfg.bios_mode != "user" && cfg.bios_mode != "hle") {
        error = "configuration key 'emulation.bios_mode' must be \"user\" or \"hle\"";
        return false;
    }
    cfg.oracle_trace_rel = table.get_string("emulation.oracle_trace");
    if (!read_int_in_range(table, "emulation.verify_frames", 0, 0, 100000000, value, error)) return false;
    cfg.verify_frames = static_cast<u32>(value);

    cfg.source_language = table.get_string("localization.source_language", "ja-JP");
    cfg.language = table.get_string("localization.language", "ja-JP");
    if (cfg.language.empty()) {
        error = "configuration key 'localization.language' must not be empty";
        return false;
    }
    cfg.strict_layout = table.get_bool("localization.strict_layout", true);
    cfg.font_metrics = table.get_string("localization.font.metrics", "placeholder-monospace");
    cfg.backup_ram_file = table.get_string("saves.backup_ram_file", "backup_ram.bin");

    cfg.trace_io = table.get_bool("debug.trace_io", false);
    cfg.print_frame_hash = table.get_bool("debug.print_frame_hash", false);

    game::Enhancements& enh = cfg.enhancements;
    enh.widescreen_16_9 = table.get_bool("enhancements.widescreen_16_9", false);
    enh.hi_res = table.get_bool("enhancements.hi_res", false);
    enh.texture_filtering = table.get_string("enhancements.texture_filtering", "nearest");
    if (enh.texture_filtering != "nearest" && enh.texture_filtering != "bilinear") {
        error = "configuration key 'enhancements.texture_filtering' must be \"nearest\" or \"bilinear\"";
        return false;
    }
    enh.replace_font = table.get_bool("enhancements.replace_font", false);
    enh.fast_forward = table.get_bool("enhancements.fast_forward", false);
    enh.skip_fmv = table.get_bool("enhancements.skip_fmv", false);
    enh.save_states = table.get_bool("enhancements.save_states", false);
    enh.unlock_expressions = table.get_bool("enhancements.unlock_expressions", false);
    return true;
}

std::string print_config_text(const toml::Table& table, const std::string& config_path, const Options& options) {
    std::ostringstream out;
    out << "# Effective configuration from " << config_path << " (CLI overrides applied)\n";
    out << "# Relative paths are resolved against the directory containing the config file.\n";
    if (options.frames_set || options.headless || options.fallback_log.has_value() ||
        options.trace_out.has_value() || options.screenshot.has_value()) {
        out << "# CLI:";
        if (options.headless) out << " headless=true";
        if (options.frames_set) out << " frames=" << options.frames;
        if (options.fallback_log.has_value()) out << " fallback_log=" << toml::Value::make_string(*options.fallback_log).to_string();
        if (options.trace_out.has_value()) out << " trace_out=" << toml::Value::make_string(*options.trace_out).to_string();
        if (options.screenshot.has_value()) out << " screenshot=" << toml::Value::make_string(*options.screenshot).to_string();
        out << '\n';
    }
    std::string current_section;
    bool first = true;
    for (const toml::Table::Entry& entry : table.entries()) {
        if (first || entry.section != current_section) {
            out << '\n' << '[' << entry.section << "]\n";
            current_section = entry.section;
            first = false;
        }
        out << entry.key << " = " << entry.value.to_string() << '\n';
    }
    return out.str();
}

std::string replace_all(std::string text, std::string_view needle, std::string_view replacement) {
    if (needle.empty()) {
        return text;
    }
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        text.replace(pos, needle.size(), replacement);
        pos += replacement.size();
    }
    return text;
}

std::string join_enabled_enhancements(const game::Enhancements& enh) {
    std::vector<std::string> parts;
    if (enh.widescreen_16_9) parts.emplace_back("widescreen_16_9");
    if (enh.hi_res) parts.emplace_back("hi_res");
    if (enh.texture_filtering != "nearest") parts.emplace_back("texture_filtering=" + enh.texture_filtering);
    if (enh.replace_font) parts.emplace_back("replace_font");
    if (enh.fast_forward) parts.emplace_back("fast_forward");
    if (enh.skip_fmv) parts.emplace_back("skip_fmv");
    if (enh.save_states) parts.emplace_back("save_states");
    if (enh.unlock_expressions) parts.emplace_back("unlock_expressions");
    if (parts.empty()) {
        return "faithful defaults (all off)";
    }
    std::string joined;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i != 0) joined += ", ";
        joined += parts[i];
    }
    return joined;
}

std::string format_volume_line(const RuntimeConfig& cfg) {
    std::ostringstream out;
    out << cfg.sample_rate << " Hz, " << (cfg.channels == 2 ? "stereo" : "mono") << ", scsp " << cfg.scsp_volume
        << "%, cdda " << cfg.cdda_volume << '%';
    return out.str();
}

int error_usage(const std::string& message) {
    std::fprintf(stderr, "error: %s\n", message.c_str());
    std::fprintf(stderr, "Run 'wach --help' for usage.\n");
    return kExitUsageConfigIo;
}

int error_config(const std::string& message) {
    std::fprintf(stderr, "error: %s\n", message.c_str());
    return kExitUsageConfigIo;
}

int error_runtime(const std::string& message) {
    std::fprintf(stderr, "error: %s\n", message.c_str());
    return kExitRuntimeError;
}

}  // namespace

int run(int argc, char** argv) {
    Options options;
    std::string parse_error;
    if (!parse_options(argc, argv, options, parse_error)) {
        return error_usage(parse_error);
    }
    if (options.help) {
        print_usage(std::cout);
        return kExitOk;
    }
    if (options.version) {
        std::cout << "wachenroeder-recomp " << WACH_VERSION << " (M1 bring-up)\n";
        return kExitOk;
    }
    if (options.module_info.has_value()) {
        ModuleAbiInfo info;
        std::string probe_error;
        if (!probe_blocks_module(*options.module_info, info, &probe_error)) {
            std::fprintf(stderr, "error: %s\n", probe_error.c_str());
            return kExitRuntimeError;
        }
        std::printf("module: %s\n", options.module_info->c_str());
        std::printf("module ABI: %s\n", module_abi_label(info).c_str());
        std::printf("module capabilities: %s\n", module_capabilities_label(info.capabilities).c_str());
        // Call the exported runtime ABI functions so the linker always keeps
        // the runtime ABI object in the executable (modules resolve them).
        const u32 launcher_abi = wach_abi_version();
        const u32 launcher_min_abi = wach_abi_min_module_version();
        std::printf("launcher ABI: %u (supports module ABI %u..%u)\n", static_cast<unsigned>(launcher_abi),
                    static_cast<unsigned>(launcher_min_abi), static_cast<unsigned>(launcher_abi));
        std::printf("compatible: %s\n", info.supported ? "yes" : "no");
        if (!info.supported) {
            if (info.version > abi::kVersion) {
                std::fprintf(stderr,
                             "error: block module ABI %u is newer than this launcher (ABI %u); use the matching "
                             "launcher release or regenerate the module\n",
                             static_cast<unsigned>(info.version), static_cast<unsigned>(abi::kVersion));
            } else {
                std::fprintf(stderr,
                             "error: block module ABI %u is older than the minimum supported ABI %u; regenerate "
                             "the module with --prepare/--upgrade\n",
                             static_cast<unsigned>(info.version), static_cast<unsigned>(abi::kMinModuleVersion));
            }
            return kExitRuntimeError;
        }
        return kExitOk;
    }

    // -------------------------------------------------------------------
    // Portable BYOA flow (--prepare / --play / graphical launcher).
    // -------------------------------------------------------------------
    const std::string data_dir = portable::resolve_data_dir(options.data.value_or(""));
    if (options.prepare) {
        if (!options.disc.has_value() || options.disc->empty()) {
            return error_usage("option --prepare requires --disc PATH (your original Wachenröder CHD/CUE/BIN)");
        }
        return portable::prepare(*options.disc, options.data.value_or(""), options.force);
    }
    if (options.extract_music) {
        music::Callbacks callbacks;
        int last_percent = -1;
        callbacks.progress = [&last_percent](double fraction, const std::string& label) {
            const int percent = fraction >= 1.0 ? 100 : static_cast<int>(fraction * 100.0);
            if (percent == last_percent && percent != 100) return;
            last_percent = percent;
            char number[32];
            if (fraction >= 1.0) std::snprintf(number, sizeof(number), "1");
            else std::snprintf(number, sizeof(number), "%.2f", fraction);
            std::printf("progress %s %s\n", number, label.c_str());
            std::fflush(stdout);
        };
        callbacks.log = [](const std::string& line) {
            std::printf("%s\n", line.c_str());
            std::fflush(stdout);
        };
        const int code = music::extract(data_dir, options.disc.value_or(""), &callbacks);
        if (code == 0) {
            std::printf("progress 1 Music ready\n");
            std::fflush(stdout);
        } else {
            const music::Library library = music::inspect_library(data_dir);
            std::fprintf(stderr, "error: music extraction incomplete: %s\n",
                         library.error.empty() ? "some tracks could not be extracted" : library.error.c_str());
        }
        return code;
    }
    if (options.upgrade) {
        std::string upgrade_error;
        bool upgraded = false;
        bool legacy = false;
        if (!portable::is_complete(data_dir)) {
            return error_config("no prepared game data in " + data_dir +
                                " (run --prepare --disc <your Wachenröder CHD/CUE/BIN> --data <dir> first)");
        }
        if (!portable::ensure_runtime_current(data_dir, &upgrade_error, nullptr, &upgraded, &legacy)) {
            return error_runtime(upgrade_error);
        }
        if (upgraded) {
            std::printf("runtime upgraded to module ABI %u\n", static_cast<unsigned>(abi::kVersion));
        } else if (legacy) {
            std::printf("runtime compatible with legacy module ABI 1 (regeneration unavailable; see warning above)\n");
        } else {
            std::printf("runtime up to date (module ABI %u)\n", static_cast<unsigned>(abi::kVersion));
        }
        return kExitOk;
    }
    const bool explicit_launcher = options.launcher || options.launcher_screenshot.has_value() ||
                                   options.launcher_page.has_value();
#ifdef WACH_HAVE_SDL3
    bool default_launcher = false;
#ifdef WACH_PORTABLE
    // Double-click launch: no arguments at all opens the graphical launcher,
    // which shows the prepare page when the data directory is not ready yet.
    default_launcher = !explicit_launcher && !options.play && !options.disc.has_value() && !options.config_explicit &&
                       !options.headless && !options.print_config && argc == 1;
#endif
    if (explicit_launcher || default_launcher) {
        launcher::LauncherOptions launcher_options;
        launcher_options.data_dir = data_dir;
        launcher_options.screenshot_path = options.launcher_screenshot.value_or("");
        launcher_options.page = options.launcher_page.value_or("");
        launcher_options.press = options.launcher_press.value_or("");
        launcher_options.disc_path = options.disc.value_or("");
        launcher_options.headless = options.headless;
        return launcher::run(launcher_options);
    }
#else
    if (explicit_launcher) {
        return error_usage(
            "the graphical launcher requires SDL3 (SDL3 was not found at configure time); use --prepare/--play");
    }
#endif
#ifdef WACH_PORTABLE
#ifndef WACH_HAVE_SDL3
    // Headless build: keep the previous double-click behaviour (play when prepared).
    if (!options.play && !options.disc.has_value() && !options.config_explicit &&
        !fs::is_regular_file(options.config_path) && portable::is_complete(data_dir)) {
        options.play = true;
    }
#endif
#endif
    std::string module_path;
    if (options.play) {
        std::string play_error;
        std::string cooked_iso;
        if (!portable::check_play_ready(data_dir, &cooked_iso, &module_path, &play_error)) {
            return error_config(play_error);
        }
        std::string upgrade_error;
        bool legacy_module = false;
        if (!portable::ensure_runtime_current(data_dir, &upgrade_error, nullptr, nullptr, &legacy_module)) {
            return error_runtime(upgrade_error);
        }
        options.disc = cooked_iso;
    } else if (options.module.has_value()) {
        module_path = *options.module;
    }
    if (!module_path.empty()) {
        std::string module_error;
        if (!load_blocks_module(module_path, &module_error)) {
            return error_runtime(module_error);
        }
    }

    // Resolve default config next to the executable when the cwd has none.
    if (!options.config_explicit && !fs::is_regular_file(options.config_path)) {
        const std::string exe_dir = fs::executable_directory();
        if (!exe_dir.empty()) {
            const std::string candidate = fs::resolve_path(exe_dir, "config.toml");
            if (fs::is_regular_file(candidate)) {
                options.config_path = candidate;
            }
        }
    }

    // -------------------------------------------------------------------
    // Load configuration and apply CLI overrides.
    // -------------------------------------------------------------------
    if (!fs::is_regular_file(options.config_path)) {
        return error_config("configuration file not found: " + options.config_path +
                            " (pass --config PATH or run from the repository root)");
    }
    toml::Table table;
    std::string toml_error;
    if (!toml::parse_file(options.config_path, table, &toml_error)) {
        return error_config(toml_error);
    }

    if (options.disc.has_value()) {
        table.set("paths", "disc", toml::Value::make_string(*options.disc));
    }
    if (options.bios.has_value()) {
        table.set("paths", "bios", toml::Value::make_string(*options.bios));
    }
    if (options.language.has_value()) {
        table.set("localization", "language", toml::Value::make_string(*options.language));
    }
    launcher::Config prefs;
    if (options.play) {
        const auto path = launcher::launcher_config_path(data_dir);
        if (fs::is_regular_file(path) && launcher::load_config(path, prefs)) {
            table.set("video", "fullscreen", toml::Value::make_boolean(prefs.fullscreen));
            table.set("video", "integer_scale", toml::Value::make_boolean(prefs.integer_scale));
            table.set("localization", "language", toml::Value::make_string(prefs.game_language));
        }
    }
    if (options.fullscreen) {
        table.set("video", "fullscreen", toml::Value::make_boolean(true));
    }
    if (options.audio_volume.has_value()) {
        table.set("audio", "scsp_volume", toml::Value::make_integer(*options.audio_volume));
        table.set("audio", "cdda_volume", toml::Value::make_integer(*options.audio_volume));
    }
    if (options.play) {
        table.set("paths", "disc", toml::Value::make_string(*options.disc));
        table.set("paths", "saves_dir", toml::Value::make_string(fs::resolve_path(data_dir, "saves")));
        if (!options.fallback_log.has_value()) {
            // Keep the portable package directory read-only: block logging is a
            // recompilation-tooling feature and would write logs/ next to the exe.
            table.set("emulation", "enable_fallback_logging", toml::Value::make_boolean(false));
        }
    }

    RuntimeConfig cfg;
    std::string config_value_error;
    if (!extract_runtime_config(table, cfg, config_value_error)) {
        return error_config(options.config_path + ": " + config_value_error);
    }

    if (options.print_config) {
        std::cout << print_config_text(table, options.config_path, options);
        return kExitOk;
    }

    const std::string config_dir = fs::parent_directory(options.config_path);

    // -------------------------------------------------------------------
    // Game profile (game.cfg).
    // -------------------------------------------------------------------
    const std::string game_cfg_path = fs::resolve_path(config_dir, cfg.game_cfg_rel);
    game::GameProfile profile;
    std::string game_error;
    if (!game::load_game_profile(game_cfg_path, profile, &game_error)) {
        return error_config("cannot load game profile: " + game_error);
    }

    // -------------------------------------------------------------------
    // External inputs (BYOA): check configured paths before starting.
    // -------------------------------------------------------------------
    const std::string disc_path = fs::resolve_path(config_dir, cfg.disc_raw);
    if (!disc_path.empty() && !fs::is_regular_file(disc_path)) {
        return error_config("disc image not found: " + disc_path +
                            " (set [paths].disc, pass --disc PATH, or leave empty for the M0 stub)");
    }
    const std::string bios_path = fs::resolve_path(config_dir, cfg.bios_raw);
    if (!bios_path.empty() && !fs::is_regular_file(bios_path)) {
        return error_config("BIOS file not found: " + bios_path + " (set [paths].bios or pass --bios PATH)");
    }

    // -------------------------------------------------------------------
    // Locale selection and external string table.
    // -------------------------------------------------------------------
    i18n::LocaleManager locales;
    std::vector<std::string> available_locales;
    for (const std::string& locale : profile.localization.supported_languages) {
        if (!i18n::is_supported_locale(locale)) {
            continue;
        }
        const std::string rel = replace_all(profile.localization.string_table_pattern, "{locale}", locale);
        const std::string path = fs::resolve_path(config_dir, rel);
        if (fs::is_regular_file(path)) {
            available_locales.push_back(locale);
        }
    }
    locales.set_available(available_locales);
    if (!locales.select(cfg.language)) {
        std::string available_text;
        for (const std::string& locale : available_locales) {
            if (!available_text.empty()) available_text += ", ";
            available_text += locale;
        }
        return error_config("no string table available for locale '" + cfg.language + "' (found: " +
                            (available_text.empty() ? std::string("none") : available_text) +
                            "); expected " + profile.localization.string_table_pattern);
    }
    const std::string active_locale = locales.active();
    const std::string string_table_path =
        fs::resolve_path(config_dir, replace_all(profile.localization.string_table_pattern, "{locale}", active_locale));
    i18n::StringTable string_table;
    std::string string_table_error;
    if (!string_table.load_file(string_table_path, &string_table_error)) {
        return error_config("cannot load string table: " + string_table_error);
    }

    // -------------------------------------------------------------------
    // Platform backend.
    // -------------------------------------------------------------------
    const bool use_headless = options.headless || !platform::sdl3_backend_compiled();
    if (!options.headless && !platform::sdl3_backend_compiled()) {
        std::fprintf(stderr,
                     "warning: SDL3 backend was not compiled in (SDL3 not found at configure time); "
                     "falling back to the headless null backend\n");
    }
    platform::PlatformConfig platform_config;
    platform_config.title = profile.title + " Recomp";
    platform_config.width = cfg.width;
    platform_config.height = cfg.height;
    platform_config.fullscreen = cfg.fullscreen;
    platform_config.integer_scale = cfg.integer_scale;
    platform_config.nearest = prefs.nearest;
    platform_config.vsync = prefs.vsync;
    platform_config.aspect = prefs.aspect;
    platform_config.keys = prefs.keys;
    platform_config.pads = prefs.pads;
    platform_config.headless = use_headless;
    platform_config.audio_sample_rate = cfg.sample_rate;
    platform_config.audio_channels = cfg.channels;
    platform_config.audio_enabled = true;

    std::unique_ptr<platform::Platform> platform_backend = platform::create_platform(use_headless);
    std::string platform_error;
    if (!platform_backend->init(platform_config, &platform_error)) {
        return error_runtime(std::string("platform backend '") + platform_backend->name() + "' failed to start: " +
                             platform_error);
    }
    const std::string backend_name = platform_backend->name();

    // -------------------------------------------------------------------
    // Saturn machine reset (M0: devices + placeholder framebuffer only).
    // -------------------------------------------------------------------
    SystemConfig system_config;
    system_config.disc_path = disc_path;
    system_config.bios_path = bios_path;
    system_config.use_hle_bios = cfg.bios_mode == "hle" || bios_path.empty();
    system_config.fallback_logging = cfg.enable_fallback_logging;
    system_config.video_width = cfg.width;
    system_config.video_height = cfg.height;
    system_config.audio_sample_rate = cfg.sample_rate;
    system_config.audio_channels = cfg.channels;

    System system;
    i18n::GameText game_text(string_table);
    auto present_game = [&] {
        platform_backend->present(game_text.present(system.framebuffer(), system.bus().wram_l(), system.bus().wram_h()));
    };
    std::string system_error;
    if (!system.reset(system_config, &system_error)) {
        platform_backend->shutdown();
        return error_config("cannot reset Saturn machine: " + system_error);
    }

    audio::Mixer mixer;
    mixer.configure(cfg.sample_rate, cfg.channels);
    mixer.set_scsp_volume(cfg.scsp_volume);
    mixer.set_cdda_volume(cfg.cdda_volume);

    // -------------------------------------------------------------------
    // Frame loop setup: optional trace and frame budget.
    // -------------------------------------------------------------------
    u32 max_frames = 0;
    if (options.frames_set) {
        max_frames = options.frames;
    } else if (cfg.verify_frames > 0) {
        max_frames = cfg.verify_frames;
    } else {
        max_frames = use_headless ? 1u : 0u;  // 0 = run until the user quits
    }

    std::ofstream trace_file;
    std::optional<verify::TraceWriter> trace_writer;
    const std::string trace_path = options.trace_out.value_or("");
    if (!trace_path.empty()) {
        std::string dir_error;
        if (!fs::ensure_parent_directory(trace_path, &dir_error)) {
            platform_backend->shutdown();
            return error_config("cannot create trace output directory: " + dir_error);
        }
        trace_file.open(fs::path_from_utf8(trace_path), std::ios::binary | std::ios::trunc);
        if (!trace_file) {
            platform_backend->shutdown();
            return error_config("cannot open trace output for writing: " + trace_path);
        }
        trace_writer.emplace(trace_file);
    }

    // Per-frame stereo audio quantum at 60 Hz (exact sample count is M3 timing work).
    const u32 audio_frames_per_video_frame = std::max<u32>(1u, cfg.sample_rate / 60u);
    std::vector<std::int16_t> audio_out(static_cast<std::size_t>(audio_frames_per_video_frame) * cfg.channels, 0);
    auto pcm = audio_out, cd_pcm = audio_out;
    u64 audible_frames = 0;

    struct Press { u64 first, last; u32 mask; };
    std::vector<Press> replay;
    if (const char* script = std::getenv("WACH_PAD_SCRIPT")) {
        std::istringstream rows(script);
        std::string row;
        while (std::getline(rows, row, ',')) {
            std::istringstream fields(row);
            Press p{};
            char extra;
            if (!(fields >> p.first >> p.last >> p.mask) || fields >> extra ||
                !p.first || p.last < p.first || p.mask > 8191) {
                platform_backend->shutdown();
                return error_config("WACH_PAD_SCRIPT expects comma-separated first last mask triples");
            }
            replay.push_back(p);
        }
    }
    const std::filesystem::path save_dir = fs::path_from_utf8(fs::resolve_path(config_dir, cfg.saves_dir_rel));
    const auto save_path = save_dir / fs::path_from_utf8(cfg.backup_ram_file);
    std::error_code io;
    if (!disc_path.empty()) {
        if (cfg.backup_ram_file.empty() || fs::utf8_from_path(save_path.filename()) != cfg.backup_ram_file ||
            cfg.backup_ram_file == "." || cfg.backup_ram_file == "..") return error_config("invalid backup filename");
        std::filesystem::create_directories(save_dir, io);
        if (io) return error_config(io.message());
        if (std::filesystem::exists(save_path, io)) {
            if (!system.backup().load_file(fs::utf8_from_path(save_path), &system_error)) return error_config(system_error);
            if (!saves::protect(save_path)) return error_runtime("cannot protect original backup RAM");
        } else if (io) return error_config(io.message());
        else system.backup().clear();
    }
    saves::Store store(save_dir, system);
    if ((options.load_slot || options.save_slot) && disc_path.empty()) return error_config("slots require a disc");
    if (options.load_slot) {
        if (!store.load(options.load_slot)) return error_runtime("slot missing, damaged or incompatible");
        if (store.recovered) platform_backend->slot_message("previous.lstr");
    }
    bool saving = false;
    int selected = 2;
    std::vector<saves::Preview> choices;
    using Clock = std::chrono::steady_clock;
    auto deadline = Clock::now();
    auto pace = [&] {
        if (use_headless) return;
        deadline += std::chrono::nanoseconds(1000000000 / 60);
        if (Clock::now() > deadline + std::chrono::milliseconds(17)) deadline = Clock::now();
        std::this_thread::sleep_until(deadline);
    };
    int rewind_wait = 0;
    u64 frames_rendered = 0;
    platform::InputState input;
    while (true) {
        platform_backend->poll(input);
        if (input.quit_requested) {
            break;
        }
        if (max_frames > 0 && frames_rendered >= max_frames) {
            break;
        }
        using A = platform::SlotAction;
        auto action = input.action;
        if (prefs.states && !disc_path.empty() && action != A::None) {
            if (action == A::ChooseSave || action == A::ChooseLoad) {
                input.choosing = true;
                saving = action == A::ChooseSave;
                selected = saving ? 2 : 1;
                choices = saves::previews(save_dir);
            } else if (action == A::Cancel) {
                input.choosing = false;
                platform_backend->slot_message("");
            } else if (action == A::Accept || action == A::Load || action == A::Save) {
                if (!input.choosing) {
                    selected = 2;
                    saving = action == A::Save;
                }
                input.choosing = false;
                const bool ok = saving ? store.save(selected) : store.load(selected);
                const std::string label = !ok ? "Erro" : saving ? "Salvo" : store.recovered ? "Recuperado" : "Carregado";
                platform_backend->slot_message(label + " - Slot " + std::to_string(selected));
            }
            if (input.choosing) {
                const int first = saving ? 2 : 1;
                if (action == A::Prev) selected = selected == first ? saves::slots : selected - 1;
                if (action == A::Next) selected = selected == saves::slots ? first : selected + 1;
                const auto it = std::find_if(choices.begin(), choices.end(), [&](const auto& p){return p.slot == selected;});
                std::string text = saving ? "Salvar " : "Carregar ";
                text += "< " + std::to_string(selected) + " >";
                if (selected == 1) text += " AUTO";
                if (it == choices.end()) text += " [--]";
                else if (it->previous) text += " [backup]";
                platform_backend->slot_message(text + "\nEnter: OK   Esc: voltar", it == choices.end() ? nullptr : &it->image, true);
            }
        }
        if (input.choosing) {
            present_game();
            pace();
            continue;
        }
        if (prefs.rewind && input.rewind && !disc_path.empty() && action == A::None) {
            if (!rewind_wait) {
                platform_backend->slot_message(store.rewind() ? "<< F2" : "|< F2");
                rewind_wait = 6;
            }
            --rewind_wait;
            present_game();
            pace();
            continue;
        }
        rewind_wait = 0;
        u32 buttons = input.buttons;
        for (const auto& p : replay) {
            if (frames_rendered >= p.first - 1 && frames_rendered < p.last) buttons |= p.mask;
        }
        system.smpc().set_pad1(static_cast<u16>(buttons));
        system.run_frame();
        if (!disc_path.empty() && system.backup().dirty()) {
            const std::string staging_utf8 = fs::utf8_from_path(save_path) + ".pending";
            const auto staging = fs::path_from_utf8(staging_utf8);
            if (!std::filesystem::create_directory(staging, io)) return error_runtime("cannot stage save: " + staging_utf8);
            const auto tmp = staging / "image";
            if (!system.backup().save_file(fs::utf8_from_path(tmp), &system_error)) return error_runtime(system_error);
            if (!fs::replace_file(fs::utf8_from_path(tmp), fs::utf8_from_path(save_path), &system_error)) {
                return error_runtime(system_error);
            }
            std::filesystem::remove(staging, io);
            system.backup().clear_dirty();
        }
        const bool show = !input.fast || (frames_rendered + 1) % static_cast<u64>(prefs.speed) == 0 ||
                          frames_rendered + 1 == max_frames;
        if (show) present_game();
        system.scsp().render(pcm, cfg.sample_rate, cfg.channels);
        system.cdda().render(cd_pcm, cfg.sample_rate, cfg.channels);
        (void)mixer.mix(audio_out, pcm, cd_pcm);
        if (std::any_of(audio_out.begin(), audio_out.end(), [](auto v){ return v != 0; })) ++audible_frames;
        if (!input.fast) platform_backend->push_audio(audio_out);
        if (!disc_path.empty()) {
            if ((!use_headless && prefs.states) || options.autosave) store.tick();
            if (!use_headless && prefs.rewind && system.frame() % 30 == 0) store.remember();
        }
        if (show) pace();
        ++frames_rendered;
        if (trace_writer.has_value()) {
            trace_writer->write(system.checkpoint());
        }
    }

    if (options.save_slot && !store.save(options.save_slot)) return error_runtime("cannot save slot");
    if (trace_writer.has_value()) {
        trace_file.flush();
        if (!trace_file) {
            platform_backend->shutdown();
            return error_runtime("failed while writing trace output: " + trace_path);
        }
        trace_file.close();
    }

    // -------------------------------------------------------------------
    // Optional screenshot of the last presented frame.
    // -------------------------------------------------------------------
    const std::string screenshot_path = options.screenshot.value_or("");
    if (!screenshot_path.empty()) {
        std::string dir_error;
        if (!fs::ensure_parent_directory(screenshot_path, &dir_error)) {
            platform_backend->shutdown();
            return error_config("cannot create screenshot directory: " + dir_error);
        }
        std::string screenshot_error;
        if (!platform_backend->save_screenshot(screenshot_path, &screenshot_error)) {
            platform_backend->shutdown();
            return error_runtime("cannot save screenshot: " + screenshot_error);
        }
    }

    // -------------------------------------------------------------------
    // Fallback block log: written when explicitly requested, or when logging
    // is enabled and at least one block was seen. In M0 no block executes.
    // -------------------------------------------------------------------
    const bool fallback_log_explicit = options.fallback_log.has_value();
    std::string fallback_path;
    if (fallback_log_explicit) {
        fallback_path = *options.fallback_log;
    } else if (cfg.enable_fallback_logging && !profile.recomp.fallback_log.empty()) {
        fallback_path = fs::resolve_path(config_dir, profile.recomp.fallback_log);
    }
    bool fallback_written = false;
    u64 fallback_records = 0;
    const BlockRegistry& blocks = system.blocks();
    const bool should_write_fallback =
        !fallback_path.empty() && (fallback_log_explicit || (cfg.enable_fallback_logging && blocks.block_count() > 0));
    if (should_write_fallback) {
        std::string dir_error;
        if (!fs::ensure_parent_directory(fallback_path, &dir_error)) {
            platform_backend->shutdown();
            return error_config("cannot create fallback log directory: " + dir_error);
        }
        std::string log_error;
        if (!blocks.write_jsonl_file(fallback_path, &log_error)) {
            platform_backend->shutdown();
            return error_runtime("cannot write fallback log: " + log_error);
        }
        fallback_written = true;
        fallback_records = blocks.records().size();
    }

    // -------------------------------------------------------------------
    // Summary report.
    // -------------------------------------------------------------------
    const verify::Checkpoint final_checkpoint = system.checkpoint();
    std::ostringstream report;
    report << "wachenroeder-recomp " << WACH_VERSION << " (M1 bring-up)\n";
    report << "game        : " << profile.title << " [" << profile.serial << "]\n";
    report << "config      : " << options.config_path << "  |  game.cfg: " << game_cfg_path << '\n';
    report << "backend     : " << backend_name << (use_headless ? " (headless)" : "") << '\n';
    if (disc_path.empty()) {
        report << "disc        : none configured (no disc: M0 stub frames only; pass --disc PATH)\n";
    } else if (system.booted()) {
        report << "disc        : " << disc_path << " (opened; booted IP.BIN stub + 0;1 via HLE IPL work area)\n";
    } else {
        report << "disc        : " << disc_path << " (present, not booted)\n";
    }
    if (bios_path.empty()) {
        report << "bios        : none loaded (HLE IPL work-area boot; user-BIOS boot path is experimental)\n";
    } else {
        report << "bios        : " << bios_path << " (loaded, "
               << (system.bios().loaded() ? "Saturn IPL header recognised" : "header not recognised") << ")\n";
    }
    if (system.booted()) {
        report << "engine      : "
               << (blocks.registered_count() > 0 ? "static recompiler (AOT blocks) + interpreter fallback"
                                                 : "interpreter fallback only (no AOT blocks linked)")
               << "\n";
        report << "master sh2  : PC=" << std::hex << system.master().state().pc << std::dec
               << " instructions=" << system.master().instructions_executed()
               << " illegal=" << system.master().illegal_instructions() << '\n';
        report << "slave sh2   : " << (system.slave_running() ? "running" : "held") << " PC=" << std::hex
               << system.slave().state().pc << std::dec
               << " instructions=" << system.slave().instructions_executed()
               << " illegal=" << system.slave().illegal_instructions() << '\n';
    }
    report << "locale      : " << active_locale;
    if (locales.fallback_used()) {
        report << " (fallback from '" << locales.requested() << "')";
    } else if (locales.requested() != active_locale) {
        report << " (requested '" << locales.requested() << "')";
    }
    report << "  |  string table: " << string_table_path << " (" << string_table.entries().size() << " entries)\n";
    if (string_table.locale() != active_locale) {
        report << "warning     : string table locale field is '" << string_table.locale() << "', expected '"
               << active_locale << "'\n";
    }
    report << "video       : " << cfg.width << 'x' << cfg.height
           << (cfg.integer_scale && prefs.aspect != "stretch" ? " (integer scaling)" : " (fit)")
           << " aspect=" << prefs.aspect << (prefs.nearest ? " nearest" : " linear")
           << " vsync=" << prefs.vsync << " F3=" << prefs.speed << "x F2=" << prefs.rewind
           << " states=" << prefs.states << '\n';
    report << "audio       : " << format_volume_line(cfg) << ", nonzero frames=" << audible_frames << '\n';
    report << "enhancements: " << join_enabled_enhancements(cfg.enhancements) << '\n';
    if (system.booted()) {
        report << "frames      : " << frames_rendered << " Saturn frame(s) executed"
               << (max_frames == 0 ? " (interactive, no limit)" : "")
               << " (263 scanlines each; VDP1/VDP2 software output)\n";
    } else {
        report << "frames      : " << frames_rendered << " stub frame(s) rendered"
               << (max_frames == 0 ? " (interactive, no limit)" : "") << "; no Saturn code executed\n";
    }
    report << "blocks      : " << blocks.registered_count() << " registered, " << blocks.total_hits()
           << " executed, " << blocks.total_fallback_hits() << " fallback hits, " << blocks.total_aot_hits()
           << " AOT hits (" << blocks.block_count() << " block(s) seen";
    if (blocks.invalidated_code_pages() > 0) {
        report << ", " << blocks.invalidated_code_pages() << " self-modified code page(s) invalidated";
    }
    report << ")\n";
    if (fallback_written) {
        report << "fallback log: " << fallback_path << " (" << fallback_records << " record(s))\n";
    } else if (fallback_log_explicit) {
        report << "fallback log: not written\n";
    } else if (blocks.block_count() == 0) {
        report << "fallback log: not written (no blocks recorded by the dispatcher yet; pass --fallback-log PATH to force)\n";
    } else {
        report << "fallback log: disabled by [emulation].enable_fallback_logging\n";
    }
    if (!trace_path.empty()) {
        report << "trace       : " << trace_path << " (" << frames_rendered << " checkpoint(s))\n";
    }
    if (!screenshot_path.empty()) {
        report << "screenshot  : " << screenshot_path << '\n';
    }
    report << "checkpoint  : " << verify::format_checkpoint(final_checkpoint) << '\n';
    std::cout << report.str();

    platform_backend->shutdown();
    system.shutdown();
    return kExitOk;
}

}  // namespace wach::app
