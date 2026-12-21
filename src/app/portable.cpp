// portable.cpp - BYOA portable prepare/play pipeline (see portable.hpp).
#include "app/portable.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#endif

#include "platform/fs.hpp"
#include "recomp/sh2_lift.hpp"
#include "runtime/abi.hpp"
#include "runtime/disc_image.hpp"
#include "runtime/recomp.hpp"
#include "runtime/system.hpp"
#include "runtime/verify.hpp"
#include "i18n/json_mini.hpp"

#include "app/launcher_core.hpp"
#include "app/module.hpp"
#include "app/music.hpp"

#ifndef WACH_VERSION
#define WACH_VERSION "0.0.0-dev"
#endif

namespace wach::app::portable {

namespace {

constexpr u32 kPortableSchemaVersion = 2;  // "schema": "wach.portable/N" in disc.json
constexpr u32 kBaselineFrames = 380;   // boot + title, same as tools/recomp/aot_pipeline.py
constexpr u32 kBaseAddress = 0x06004000u;
constexpr u32 kChunkSize = 400;
// Launcher artwork frames captured from the user's own disc after compiling:
// the title screen comes free from the 380-frame baseline; the prologue
// artwork (character portraits) and a gameplay scene need pad input and the
// compiled module, so they are captured once from one 4,050-frame run.
constexpr u32 kPrologueArtFrame = 800;
constexpr u32 kSceneArtFrame = 4050;

// Writes an ARGB8888 framebuffer as a binary PPM (P6) for launcher artwork.
bool save_frame_ppm(const video::FrameBuffer& fb, const std::string& path, std::string* error) {
    if (fb.empty()) {
        if (error != nullptr) *error = "empty framebuffer";
        return false;
    }
    std::vector<u8> rgb(fb.pixels.size() * 3);
    for (std::size_t i = 0; i < fb.pixels.size(); ++i) {
        const u32 pixel = fb.pixels[i];
        rgb[i * 3 + 0] = static_cast<u8>((pixel >> 16) & 0xFFu);
        rgb[i * 3 + 1] = static_cast<u8>((pixel >> 8) & 0xFFu);
        rgb[i * 3 + 2] = static_cast<u8>(pixel & 0xFFu);
    }
    return launcher::write_ppm(path, static_cast<int>(fb.width), static_cast<int>(fb.height), rgb, error);
}

std::string join_path(const std::string& base, const std::string& rel) { return fs::resolve_path(base, rel); }

void cleanup_chd_temp(const std::string& work_dir) {
    std::error_code ec;
    for (const char* name : {"chd.cue", "chd.bin", "chd.cue.tmp", "chd.bin.tmp"}) {
        std::filesystem::remove(fs::path_from_utf8(join_path(work_dir, name)), ec);
    }
}

std::string env_var(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

std::string trim_text(std::string text) {
    const auto not_space = [](unsigned char ch) { return std::isspace(ch) == 0; };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), not_space));
    text.erase(std::find_if(text.rbegin(), text.rend(), not_space).base(), text.end());
    return text;
}

std::string upper_ascii(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string lower_ascii_file(std::string text) {
    std::size_t slash = text.find_last_of("/\\");
    if (slash != std::string::npos) {
        text = text.substr(slash + 1);
    }
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string shell_quote(const std::string& arg) {
#ifdef _WIN32
    std::string out = "\"";
    for (char ch : arg) {
        if (ch == '"') {
            out += "\\\"";
        } else {
            out += ch;
        }
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char ch : arg) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out += ch;
        }
    }
    out += "'";
    return out;
#endif
}

int normalize_exit(int status) {
#ifdef _WIN32
    return status;
#else
    if (status == -1) {
        return 127;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
#endif
}

// Runs *args* through the system shell, redirecting combined output to
// *log_path*. Returns the exit code (0 = success).
int run_logged(const std::vector<std::string>& args, const std::string& log_path) {
    std::string command;
    for (const std::string& arg : args) {
        command += shell_quote(arg);
        command += ' ';
    }
    if (!log_path.empty()) {
        command += "> ";
        command += shell_quote(log_path);
        command += " 2>&1";
    }
    std::fflush(stdout);
    std::fflush(stderr);
    const int status = std::system(command.c_str());
    return normalize_exit(status);
}

std::string read_log_tail(const std::string& path, std::size_t bytes = 1200) {
    std::string text;
    std::string error;
    if (!fs::read_text_file(path, text, &error)) {
        return {};
    }
    if (text.size() > bytes) {
        text = text.substr(text.size() - bytes);
    }
    return trim_text(text);
}

bool write_atomic(const std::string& path, const std::string& data, std::string* error) {
    const std::string tmp = path + ".tmp";
    if (!fs::write_text_file(tmp, data, error)) {
        return false;
    }
    return fs::replace_file(tmp, path, error);
}

std::string json_escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char raw : text) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                    out += buffer;
                } else {
                    out.push_back(raw);
                }
                break;
        }
    }
    return out;
}

struct DiscInfo {
    std::string source;
    std::string hardware_id;
    std::string product;
    std::string title;
    u32 sectors = 0;
    u32 boot_size = 0;
};

std::string ip_field(const std::vector<u8>& sector0, std::size_t offset, std::size_t length) {
    std::string raw;
    for (std::size_t i = offset; i < offset + length && i < sector0.size(); ++i) {
        if (sector0[i] == 0) {
            break;
        }
        raw.push_back(static_cast<char>(sector0[i]));
    }
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) {
        raw.pop_back();
    }
    return raw;
}

// Converts a CHD to CUE/BIN with chdman (only needed for .chd inputs).
bool chd_to_cue_bin(const std::string& chd_path, const std::string& work_dir, std::string& cue_out,
                    std::string* error) {
    const std::string chdman = !env_var("WACH_CHDMAN").empty() ? env_var("WACH_CHDMAN") : std::string("chdman");
    cue_out = join_path(work_dir, "chd.cue");
    const std::string bin_out = join_path(work_dir, "chd.bin");
    const std::string log = join_path(work_dir, "chdman.log");
    const std::vector<std::string> args = {chdman, "extractcd", "-i", chd_path, "-o", cue_out, "-ob", bin_out};
    const int code = run_logged(args, log);
    if (code != 0 || !fs::is_regular_file(cue_out)) {
        if (error != nullptr) {
            const std::string tail = read_log_tail(log);
            *error = "CHD conversion failed: running '" + chdman +
                     " extractcd' did not produce a CUE/BIN (install MAME chdman on PATH or pass a CUE/BIN dump)." +
                     (tail.empty() ? "" : " chdman: " + tail);
        }
        return false;
    }
    return true;
}

// Validates the IP.BIN / ISO9660 layout and writes the cooked Track 1 ISO.
// Returns false with *wrong_input set for discs that are not Wachenröder.
bool cook_track1(const std::string& disc_arg, const std::string& data_dir, const std::string& work_dir,
                 DiscInfo& info, std::string* error, bool* wrong_input) {
    *wrong_input = false;
    if (!fs::is_regular_file(disc_arg)) {
        *wrong_input = true;
        if (error != nullptr) *error = "disc image not found: " + disc_arg;
        return false;
    }
    std::string source = disc_arg;
    const std::string ext = upper_ascii(fs::utf8_from_path(fs::path_from_utf8(disc_arg).extension()));
    std::string chd_cue;
    if (ext == ".CHD") {
        if (!chd_to_cue_bin(disc_arg, work_dir, chd_cue, error)) {
            *wrong_input = true;
            return false;
        }
        source = chd_cue;
    } else if (ext != ".CUE" && ext != ".ISO" && ext != ".IMG" && ext != ".BIN") {
        *wrong_input = true;
        if (error != nullptr) {
            *error = "unsupported disc format '" + ext + "' (expected .chd, .cue, .bin or .iso)";
        }
        return false;
    }

    DiscImage image;
    std::string open_error;
    if (!image.open(source, &open_error)) {
        cleanup_chd_temp(work_dir);
        *wrong_input = true;
        if (error != nullptr) *error = open_error;
        return false;
    }
    std::vector<u8> sector0(2048, 0);
    if (!image.read_user_sector_to(0, sector0.data())) {
        *wrong_input = true;
        if (error != nullptr) *error = "cannot read IP.BIN sector 0 from " + disc_arg;
        return false;
    }
    info.hardware_id = ip_field(sector0, 0x00, 16);
    info.product = ip_field(sector0, 0x20, 10);
    info.title = ip_field(sector0, 0x60, 112);
    if (info.hardware_id.rfind("SEGA SEGASATURN", 0) != 0) {
        *wrong_input = true;
        if (error != nullptr) {
            *error = "not a Sega Saturn disc (IP.BIN hardware id '" + info.hardware_id + "')";
        }
        return false;
    }
    if (info.product != "GS-9183") {
        *wrong_input = true;
        if (error != nullptr) {
            *error = "not Wachenröder GS-9183 (IP.BIN product '" + info.product + "')";
        }
        return false;
    }
    std::string iso_error;
    if (!image.iso_probe(&iso_error)) {
        *wrong_input = true;
        if (error != nullptr) *error = iso_error;
        return false;
    }
    if (image.iso_find("0;1") == nullptr) {
        *wrong_input = true;
        if (error != nullptr) *error = "Wachenröder boot file 0;1 is missing from the disc root directory";
        return false;
    }

    // Cook every data sector (2,048 user bytes) into track1.iso.
    const u32 sectors = image.sector_count();
    const std::string iso_path = join_path(data_dir, "track1.iso");
    const std::string tmp_path = iso_path + ".tmp";
    {
        std::ofstream out(fs::path_from_utf8(tmp_path), std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error != nullptr) *error = "cannot create cooked Track 1 image: " + tmp_path;
            return false;
        }
        std::vector<u8> sector(2048, 0);
        for (u32 lba = 0; lba < sectors; ++lba) {
            if (!image.read_user_sector_to(lba, sector.data())) {
                if (error != nullptr) *error = "failed reading LBA " + std::to_string(lba) + " from " + disc_arg;
                return false;
            }
            out.write(reinterpret_cast<const char*>(sector.data()), 2048);
            if (!out) {
                if (error != nullptr) *error = "failed writing cooked Track 1 image";
                return false;
            }
            if (lba % 40000 == 0 && lba != 0) {
                std::printf("  cooking LBA %u/%u\n", static_cast<unsigned>(lba), static_cast<unsigned>(sectors));
                std::fflush(stdout);
            }
        }
    }
    if (!fs::replace_file(tmp_path, iso_path, error)) {
        return false;
    }
    cleanup_chd_temp(work_dir);
    info.source = disc_arg;
    info.sectors = sectors;
    return true;
}

}  // namespace

namespace {

bool extract_boot_file(const std::string& track1_iso, const std::string& data_dir, u32& boot_size, std::string* error) {
    DiscImage image;
    if (!image.open(track1_iso, error)) {
        return false;
    }
    std::vector<u8> data;
    if (!image.iso_read_file("0;1", data, error)) {
        return false;
    }
    if (data.empty()) {
        if (error != nullptr) *error = "boot executable 0;1 is empty";
        return false;
    }
    const std::string extracted_dir = join_path(data_dir, "extracted");
    if (!fs::ensure_directory(extracted_dir, error)) {
        return false;
    }
    const std::string dest = join_path(extracted_dir, "0");
    if (!fs::write_binary_file(dest, data, error)) {
        return false;
    }
    boot_size = static_cast<u32>(data.size());
    return true;
}

bool run_baseline(const std::string& track1_iso, const std::string& data_dir, const std::string& work_dir,
                  std::vector<recomp::Seed>& seeds, u32& blocks_seen, const std::string& art_dir,
                  std::vector<std::string>& art_written, const std::function<void(double)>& on_progress,
                  std::string* error, bool quiet = false) {
    const std::string trace_path = join_path(work_dir, "baseline_trace.jsonl");
    const std::string fallback_path = join_path(work_dir, "fallback.jsonl");
    std::ofstream trace_file(fs::path_from_utf8(trace_path), std::ios::binary | std::ios::trunc);
    if (!trace_file) {
        if (error != nullptr) *error = "cannot write baseline trace: " + trace_path;
        return false;
    }
    verify::TraceWriter trace_writer(trace_file);

    generated_blocks().clear();
    SystemConfig config;
    config.disc_path = track1_iso;
    config.use_hle_bios = true;
    config.fallback_logging = true;
    config.video_width = 704;
    config.video_height = 480;
    config.audio_sample_rate = 44100;
    config.audio_channels = 2;
    System system;
    std::string reset_error;
    if (!system.reset(config, &reset_error)) {
        if (error != nullptr) *error = "baseline interpreter run failed to boot: " + reset_error;
        return false;
    }
    for (u32 frame = 0; frame < kBaselineFrames; ++frame) {
        system.run_frame();
        trace_writer.write(system.checkpoint());
        if (!quiet && frame % 100 == 99) {
            std::printf("  baseline frame %u/%u\n", static_cast<unsigned>(frame + 1),
                        static_cast<unsigned>(kBaselineFrames));
            std::fflush(stdout);
        }
        if (on_progress) on_progress(static_cast<double>(frame + 1) / static_cast<double>(kBaselineFrames));
    }
    // The 380-frame baseline ends on the title screen: keep it as launcher art.
    if (!art_dir.empty()) {
        std::string art_error;
        const std::string title_path = join_path(art_dir, "title.ppm");
        if (save_frame_ppm(system.framebuffer(), title_path, &art_error)) {
            art_written.push_back("title.ppm");
        } else {
            std::printf("  warning: launcher title art skipped: %s\n", art_error.c_str());
        }
    }
    trace_file.flush();
    if (!trace_file) {
        system.shutdown();
        if (error != nullptr) *error = "failed while writing baseline trace: " + trace_path;
        return false;
    }
    trace_file.close();

    std::string fallback_error;
    if (!system.blocks().write_jsonl_file(fallback_path, &fallback_error)) {
        system.shutdown();
        if (error != nullptr) *error = "cannot write fallback block log: " + fallback_error;
        return false;
    }
    seeds.clear();
    blocks_seen = 0;
    for (const auto& [key, stats] : system.blocks().records()) {
        seeds.push_back(recomp::Seed{key.cpu, key.pc});
        ++blocks_seen;
        for (const auto& [edge, hits] : stats.edges) {
            (void)hits;
            seeds.push_back(recomp::Seed{edge.cpu, edge.pc});
        }
    }
    system.shutdown();
    (void)data_dir;
    return true;
}

struct Compiler {
    std::vector<std::string> base;
    std::string label;
    bool msvc = false;
};

std::vector<std::string> split_command(const std::string& text) {
    std::istringstream stream(text);
    std::vector<std::string> parts;
    std::string part;
    while (stream >> part) {
        parts.push_back(part);
    }
    return parts;
}

bool is_msvc_name(const std::string& name) {
    const std::string lower = lower_ascii_file(name);
    return lower == "cl" || lower == "cl.exe" || lower == "clang-cl" || lower == "clang-cl.exe";
}

bool find_compiler(const std::string& exe_dir, const std::string& work_dir, Compiler& compiler, std::string* error) {
    std::vector<Compiler> candidates;
    const std::string env_cxx = !env_var("WACH_CXX").empty() ? env_var("WACH_CXX") : env_var("CXX");
    if (!env_cxx.empty()) {
        std::vector<std::string> parts = split_command(env_cxx);
        if (!parts.empty()) {
            Compiler c;
            c.msvc = is_msvc_name(parts[0]);
            c.label = parts[0];
            c.base = parts;
            candidates.push_back(c);
        }
    }
    std::vector<std::string> zig_candidates;
#ifdef _WIN32
    zig_candidates.push_back(join_path(join_path(exe_dir, "tools"), "zig/zig.exe"));
#endif
    zig_candidates.push_back(join_path(join_path(exe_dir, "tools"), "zig/zig"));
    for (const std::string& zig_path : zig_candidates) {
        if (fs::is_regular_file(zig_path)) {
            Compiler c;
            c.base = {zig_path, "c++"};
            c.label = "bundled zig (" + zig_path + ")";
            candidates.push_back(c);
            break;
        }
    }
#ifdef _WIN32
    const char* fallback_names[] = {"clang-cl", "cl"};
#else
    const char* fallback_names[] = {"c++", "g++", "clang++"};
#endif
    for (const char* name : fallback_names) {
        Compiler c;
        c.base = {name};
        c.label = name;
        c.msvc = is_msvc_name(name);
        candidates.push_back(c);
    }
    const std::string probe_log = join_path(work_dir, "cxx_probe.log");
    for (const Compiler& candidate : candidates) {
        if (!candidate.msvc) {
            std::vector<std::string> probe = candidate.base;
            probe.push_back("--version");
            if (run_logged(probe, probe_log) != 0) {
                continue;
            }
        }
        compiler = candidate;
        return true;
    }
    if (error != nullptr) {
        *error = "no C++20 compiler found (install g++/clang++, set WACH_CXX/CXX, or bundle Zig at tools/zig/zig)";
    }
    return false;
}

std::string find_include_dir(const std::string& exe_dir) {
    std::vector<std::string> candidates;
    const std::string env_inc = env_var("WACH_RUNTIME_INCLUDE");
    if (!env_inc.empty()) candidates.push_back(env_inc);
    if (!exe_dir.empty()) {
        candidates.push_back(join_path(exe_dir, "include"));
        candidates.push_back(exe_dir);
        candidates.push_back(fs::resolve_path(exe_dir, "../include"));
        candidates.push_back(fs::resolve_path(exe_dir, "../src"));
        candidates.push_back(fs::resolve_path(exe_dir, "../../src"));
    }
    for (const std::string& candidate : candidates) {
        if (fs::is_regular_file(join_path(candidate, "runtime/aot_helpers.hpp"))) {
            return candidate;
        }
    }
    return {};
}

bool compile_module(const std::string& data_dir, const std::string& exe_dir, const std::string& include_dir,
                    const std::string& generated_dir, const std::string& work_dir, const std::string& module_path,
                    std::string& compiler_label, std::string* error) {
    if (include_dir.empty()) {
        if (error != nullptr) {
            *error = "runtime headers not found next to the executable (expected include/runtime/aot_helpers.hpp)";
        }
        return false;
    }
    Compiler compiler;
    if (!find_compiler(exe_dir, work_dir, compiler, error)) {
        return false;
    }
    compiler_label = compiler.label;
    std::error_code ec;
    std::vector<std::string> sources;
    for (const auto& entry : std::filesystem::directory_iterator(fs::path_from_utf8(generated_dir), ec)) {
        if (ec) break;
        const std::string name = fs::utf8_from_path(entry.path().filename());
        if (name.rfind("blocks_gen_", 0) == 0 && entry.path().extension() == ".cpp") {
            sources.push_back(fs::utf8_from_path(entry.path()));
        }
    }
    if (sources.empty()) {
        if (error != nullptr) *error = "no generated block sources to compile in " + generated_dir;
        return false;
    }
    std::sort(sources.begin(), sources.end());
    // ABI stamp: every freshly compiled module advertises the module ABI it
    // was built against (optional exports for older launchers, checked by
    // newer launchers before loading). Kept as a separate small translation
    // unit so lifted sources stay byte-identical to tools/recomp/lift.py.
    const std::string stamp_path = join_path(work_dir, "module_abi.cpp");
    {
        const std::string stamp =
            "// Generated by the portable launcher: block-module ABI stamp.\n"
            "#include \"runtime/abi.hpp\"\n"
            "extern \"C\" {\n"
            "WACH_ABI_MODULE_EXPORT wach::u32 wach_module_abi_version() { return wach::abi::kVersion; }\n"
            "WACH_ABI_MODULE_EXPORT wach::u32 wach_module_capabilities() { return wach::abi::kModuleCapabilities; }\n"
            "}\n";
        std::string stamp_error;
        if (!fs::write_text_file(stamp_path, stamp, &stamp_error)) {
            if (error != nullptr) *error = "cannot write module ABI stamp: " + stamp_error;
            return false;
        }
        sources.push_back(stamp_path);
    }

    std::vector<std::string> args = compiler.base;
#ifdef _WIN32
    if (compiler.msvc) {
        args.push_back("/nologo");
        args.push_back("/std:c++20");
        args.push_back("/O2");
        args.push_back("/EHsc");
        args.push_back("/MD");
        args.push_back("/LD");
        args.push_back("/I" + include_dir);
        args.insert(args.end(), sources.begin(), sources.end());
        args.push_back("/Fe:" + module_path);
        args.push_back("/link");
        args.push_back("/LIBPATH:" + exe_dir);
        args.push_back("WachRecomp.lib");
    } else {
        args.push_back("-std=c++20");
        args.push_back("-O1");
        args.push_back("-shared");
        args.push_back("-I" + include_dir);
        args.insert(args.end(), sources.begin(), sources.end());
        args.push_back("-o");
        args.push_back(module_path);
        args.push_back(join_path(exe_dir, "WachRecomp.lib"));
    }
#else
    args.push_back("-std=c++20");
    args.push_back("-O1");
    args.push_back("-shared");
    args.push_back("-fPIC");
    args.push_back("-I" + include_dir);
    args.insert(args.end(), sources.begin(), sources.end());
    args.push_back("-o");
    args.push_back(module_path);
#endif
    const std::string log = join_path(data_dir, "compile.log");
    std::printf("  compiling %zu generated source(s) with %s\n", sources.size(), compiler.label.c_str());
    std::fflush(stdout);
    const int code = run_logged(args, log);
    if (code != 0 || !fs::is_regular_file(module_path)) {
        if (error != nullptr) {
            const std::string tail = read_log_tail(log);
            *error = "compiling recompiled blocks failed (exit " + std::to_string(code) +
                     "); see compile.log" + (tail.empty() ? "" : ":\n" + tail);
        }
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Versioned runtime metadata and automatic module regeneration
// ---------------------------------------------------------------------------

std::string module_temp_name() {
#ifdef _WIN32
    return "wachblocks.new.dll";
#else
    return "libwachblocks.new.so";
#endif
}

std::string portable_schema_string() { return "wach.portable/" + std::to_string(kPortableSchemaVersion); }

bool has_generated_sources(const std::string& generated_dir) {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(fs::path_from_utf8(generated_dir), ec)) {
        if (ec) break;
        const std::string name = fs::utf8_from_path(entry.path().filename());
        if (name.rfind("blocks_gen_", 0) == 0 && entry.path().extension() == ".cpp" && entry.is_regular_file(ec)) {
            return true;
        }
    }
    return false;
}

bool json_find_value_span(const std::string& text, const std::string& key, std::size_t& start, std::size_t& end) {
    const std::string token = "\"" + key + "\"";
    const std::size_t pos = text.find(token);
    if (pos == std::string::npos) return false;
    const std::size_t colon = text.find(':', pos + token.size());
    if (colon == std::string::npos) return false;
    start = colon + 1;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) ++start;
    if (start >= text.size()) return false;
    end = start;
    if (text[start] == '"') {
        ++end;
        while (end < text.size()) {
            if (text[end] == '\\') {
                end += 2;
                continue;
            }
            if (text[end] == '"') {
                ++end;
                break;
            }
            ++end;
        }
    } else if (text[start] == '{' || text[start] == '[') {
        const char open = text[start];
        const char close = open == '{' ? '}' : ']';
        int depth = 0;
        bool in_string = false;
        for (; end < text.size(); ++end) {
            const char ch = text[end];
            if (in_string) {
                if (ch == '\\') ++end;
                else if (ch == '"') in_string = false;
                continue;
            }
            if (ch == '"') {
                in_string = true;
                continue;
            }
            if (ch == open) {
                ++depth;
            } else if (ch == close && --depth == 0) {
                ++end;
                break;
            }
        }
    } else {
        while (end < text.size() && text[end] != ',' && text[end] != '}' && text[end] != '\n' && text[end] != '\r') ++end;
        while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
    }
    return end > start;
}

bool json_set_field(std::string& text, const std::string& key, const std::string& raw_value) {
    std::size_t start = 0, end = 0;
    if (json_find_value_span(text, key, start, end)) {
        text.replace(start, end - start, raw_value);
        return true;
    }
    const std::size_t close = text.find_last_of('}');
    if (close == std::string::npos) return false;
    std::size_t last = close;
    while (last > 0 && (text[last - 1] == ' ' || text[last - 1] == '\t' || text[last - 1] == '\n' || text[last - 1] == '\r')) {
        --last;
    }
    bool has_members = false;
    if (last > 0 && text[last - 1] != '{' && text[last - 1] != ',') {
        text.insert(last, ",");
        has_members = true;
    } else if (last > 0 && text[last - 1] == ',') {
        has_members = true;
    }
    const std::size_t new_close = text.find_last_of('}');
    const std::string member = std::string(has_members ? "" : "\n") + "  \"" + key + "\": " + raw_value + "\n";
    text.insert(new_close, member);
    return true;
}

bool update_complete_marker(const std::string& data_dir, u32 abi_version, std::string* error) {
    const std::string path = join_path(data_dir, "complete");
    std::string text;
    if (!fs::read_text_file(path, text, nullptr)) {
        text = "WachenroederRecomp portable runtime\n";
    }
    std::istringstream in(text);
    std::ostringstream out;
    std::string line;
    bool replaced = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("runtime_abi ", 0) == 0) {
            out << "runtime_abi " << abi_version << "\n";
            replaced = true;
        } else {
            out << line << "\n";
        }
    }
    if (!replaced) {
        out << "runtime_abi " << abi_version << "\n";
    }
    return write_atomic(path, out.str(), error);
}

bool regenerate_module_file(const std::string& data_dir, const std::string& module_path, std::string* error,
                            std::string* method_used) {
    const std::string exe_dir = fs::executable_directory();
    const std::string work_dir = join_path(data_dir, "work");
    const std::string generated_dir = join_path(data_dir, "generated");
    const std::string include_dir = find_include_dir(exe_dir);
    const std::string temp_module = join_path(data_dir, module_temp_name());
    std::error_code ec;
    std::filesystem::remove(fs::path_from_utf8(temp_module), ec);
    if (!fs::ensure_directory(work_dir, error)) {
        return false;
    }
    bool compiled = false;
    std::string compiler_label;
    std::string first_error;
    if (has_generated_sources(generated_dir)) {
        std::string compile_error;
        if (compile_module(data_dir, exe_dir, include_dir, generated_dir, work_dir, temp_module, compiler_label,
                           &compile_error)) {
            compiled = true;
            if (method_used != nullptr) *method_used = "recompiled existing generated sources with " + compiler_label;
        } else {
            first_error = compile_error;
        }
    }
    if (!compiled) {
        // Missing/uncompilable lifted sources: re-lift from the already
        // extracted boot executable and cooked Track 1 (no original disc
        // needed) into the same private data directory.
        const std::string iso_path = join_path(data_dir, "track1.iso");
        const std::string extracted_path = join_path(data_dir, "extracted/0");
        std::string relift_error;
        if (!fs::is_regular_file(iso_path) || !fs::is_regular_file(extracted_path)) {
            relift_error = "missing track1.iso or extracted/0 for re-lifting";
        } else if (!fs::ensure_directory(generated_dir, &relift_error)) {
            // relift_error filled
        } else {
            std::vector<u8> image;
            std::vector<recomp::Seed> seeds;
            u32 blocks_seen = 0;
            std::vector<std::string> art_written;
            if (!fs::read_binary_file(extracted_path, image, &relift_error)) {
                // relift_error filled
            } else if (!run_baseline(iso_path, data_dir, work_dir, seeds, blocks_seen, "", art_written,
                                     std::function<void(double)>(), &relift_error, true)) {
                // relift_error filled
            } else {
                const std::vector<recomp::LiftBlock> blocks =
                    recomp::discover_blocks(image, kBaseAddress, seeds, 128, &relift_error);
                const std::string blocks_json = join_path(work_dir, "blocks.json");
                int generated_files = 0;
                if (!recomp::write_blocks_json(blocks, kBaseAddress, image.size(), blocks_json, &relift_error)) {
                    // relift_error filled
                } else if (!recomp::lift_blocks_to_dir(image, kBaseAddress, blocks, kChunkSize, generated_dir,
                                                       &generated_files, &relift_error)) {
                    // relift_error filled
                } else if (!compile_module(data_dir, exe_dir, include_dir, generated_dir, work_dir, temp_module,
                                           compiler_label, &relift_error)) {
                    // relift_error filled
                } else {
                    compiled = true;
                    if (method_used != nullptr) {
                        *method_used = "re-lifted " + std::to_string(generated_files) +
                                       " generated source file(s) from extracted/0";
                    }
                }
            }
        }
        if (!compiled) {
            if (!first_error.empty()) relift_error = first_error + "; " + relift_error;
            if (error != nullptr) {
                *error = relift_error.empty() ? std::string("cannot regenerate block module") : relift_error;
            }
            std::filesystem::remove(fs::path_from_utf8(temp_module), ec);
            return false;
        }
    }
    ModuleAbiInfo info;
    std::string probe_error;
    if (!probe_blocks_module(temp_module, info, &probe_error)) {
        if (error != nullptr) *error = "regenerated module failed validation: " + probe_error;
        std::filesystem::remove(fs::path_from_utf8(temp_module), ec);
        return false;
    }
    if (!info.supported || info.version != abi::kVersion) {
        if (error != nullptr) {
            *error = "regenerated module reports ABI " + std::to_string(info.version) + " (expected " +
                     std::to_string(abi::kVersion) + ")";
        }
        std::filesystem::remove(fs::path_from_utf8(temp_module), ec);
        return false;
    }
    std::string replace_error;
    if (!fs::replace_file(temp_module, module_path, &replace_error)) {
        if (error != nullptr) *error = "cannot replace block module: " + replace_error;
        std::filesystem::remove(fs::path_from_utf8(temp_module), ec);
        return false;
    }
    return true;
}

// Captures the prologue artwork (character portraits) and a gameplay scene
// from the user's own disc into the launcher art directory. Runs the freshly
// compiled block module with the same scripted pad replay used by
// tools/m3_replay.py (title->prologue). Any failure is reported as a warning
// by the caller and never blocks playing.
bool capture_scene_art(const std::string& track1_iso, const std::string& module_path, const std::string& art_dir,
                       std::vector<std::string>& art_written, const std::function<void(double)>& on_progress,
                       std::string* error) {
    std::string module_error;
    if (!fs::is_regular_file(module_path)) {
        if (error != nullptr) *error = "compiled block module is missing: " + module_path;
        return false;
    }
    generated_blocks().clear();
    if (!::wach::app::load_blocks_module(module_path, &module_error)) {
        if (error != nullptr) *error = "cannot load the compiled block module for artwork capture: " + module_error;
        return false;
    }
    struct Press {
        u32 first;
        u32 last;
        u32 mask;
    };
    std::vector<Press> presses;
    for (u32 i = 460; i <= kSceneArtFrame; i += 20) {
        presses.push_back(Press{i, i + 9, (i % 40 == 0) ? 64u : 128u});
    }
    SystemConfig config;
    config.disc_path = track1_iso;
    config.use_hle_bios = true;
    config.fallback_logging = false;
    config.video_width = 704;
    config.video_height = 480;
    config.audio_sample_rate = 44100;
    config.audio_channels = 2;
    System system;
    std::string reset_error;
    if (!system.reset(config, &reset_error)) {
        if (error != nullptr) *error = "artwork capture run failed to boot: " + reset_error;
        return false;
    }
    std::string capture_error;
    for (u32 frame = 0; frame < kSceneArtFrame; ++frame) {
        u32 buttons = 0;
        for (const Press& press : presses) {
            if (frame >= press.first - 1 && frame < press.last) buttons |= press.mask;
        }
        system.smpc().set_pad1(static_cast<u16>(buttons));
        system.run_frame();
        const u32 number = frame + 1;
        const char* filename = nullptr;
        if (number == kPrologueArtFrame) filename = "prologue.ppm";
        else if (number == kSceneArtFrame) filename = "scene.ppm";
        if (filename != nullptr) {
            std::string write_error;
            const std::string path = join_path(art_dir, filename);
            if (save_frame_ppm(system.framebuffer(), path, &write_error)) {
                art_written.push_back(filename);
            } else {
                capture_error = std::string(filename) + ": " + write_error;
            }
        }
        if (on_progress && (frame % 50 == 49 || number == kSceneArtFrame)) {
            on_progress(static_cast<double>(number) / static_cast<double>(kSceneArtFrame));
        }
    }
    system.shutdown();
    if (!capture_error.empty() && error != nullptr) *error = capture_error;
    return capture_error.empty();
}

}  // namespace

std::string default_data_dir() {
    const std::string exe_dir = fs::executable_directory();
    if (!exe_dir.empty()) {
        const std::string beside = join_path(exe_dir, "recompdata");
        if (fs::is_directory(beside)) {
            return beside;
        }
    }
#ifdef _WIN32
    const std::string local = env_var("LOCALAPPDATA");
    if (!local.empty()) {
        return join_path(local, "WachenroederRecomp");
    }
    return join_path(fs::current_directory(), "recompdata");
#else
    const std::string xdg = env_var("XDG_DATA_HOME");
    if (!xdg.empty()) {
        return join_path(xdg, "wachenroeder-recomp");
    }
    const std::string home = env_var("HOME");
    if (!home.empty()) {
        return join_path(home, ".local/share/wachenroeder-recomp");
    }
    return join_path(fs::current_directory(), "recompdata");
#endif
}

std::string resolve_data_dir(const std::string& cli_data_dir) {
    if (!cli_data_dir.empty()) {
        return fs::resolve_path(fs::current_directory(), cli_data_dir);
    }
    for (const char* name : {"WACH_DATA", "RECOMPLAUNCHER_DATA"}) {
        const std::string value = env_var(name);
        if (!value.empty()) {
            return fs::resolve_path(fs::current_directory(), value);
        }
    }
    return default_data_dir();
}

std::string module_filename() {
#ifdef _WIN32
    return "wachblocks.dll";
#else
    return "libwachblocks.so";
#endif
}

bool is_complete(const std::string& data_dir) {
    return fs::is_regular_file(join_path(data_dir, "complete"));
}

RuntimeInfo inspect_runtime(const std::string& data_dir) {
    RuntimeInfo info;
    const std::string disc_json = join_path(data_dir, "disc.json");
    std::string text;
    bool have_disc_abi = false;
    bool have_runtime_abi = false;
    if (fs::read_text_file(disc_json, text, nullptr)) {
        i18n::Json root;
        if (i18n::parse_json(text, root, nullptr) && root.is_object()) {
            if (const i18n::Json* schema = root.find("schema"); schema != nullptr && schema->is_string()) {
                const std::string& value = schema->as_string();
                const std::string prefix = "wach.portable/";
                if (value.rfind(prefix, 0) == 0 && value.size() > prefix.size()) {
                    u32 parsed = 0;
                    bool valid = true;
                    for (char ch : value.substr(prefix.size())) {
                        if (ch < '0' || ch > '9' || parsed > 1000000u) {
                            valid = false;
                            break;
                        }
                        parsed = parsed * 10u + static_cast<u32>(ch - '0');
                    }
                    if (valid) info.schema_version = parsed;
                }
            }
            auto read_abi = [&](const char* key, u32& target, bool& seen) {
                const i18n::Json* value = root.find(key);
                if (value == nullptr || !value->is_number()) return;
                const double number = value->as_number();
                if (number >= 1.0 && number < 1000000.0 && number == static_cast<double>(static_cast<u32>(number))) {
                    target = static_cast<u32>(number);
                    seen = true;
                }
            };
            read_abi("module_abi", info.module_abi, have_disc_abi);
            read_abi("runtime_abi", info.runtime_abi, have_runtime_abi);
            if (const i18n::Json* value = root.find("version"); value != nullptr && value->is_string()) {
                info.version = value->as_string();
            }
        }
    }
    const std::string marker_path = join_path(data_dir, "complete");
    std::string marker;
    const bool has_marker = fs::read_text_file(marker_path, marker, nullptr);
    if (has_marker) {
        std::istringstream in(marker);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("runtime_abi ", 0) == 0 && !have_runtime_abi) {
                u32 parsed = 0;
                bool valid = true;
                const std::string digits = line.substr(12);
                if (digits.empty()) valid = false;
                for (char ch : digits) {
                    if (ch < '0' || ch > '9') {
                        valid = false;
                        break;
                    }
                    parsed = parsed * 10u + static_cast<u32>(ch - '0');
                }
                if (valid && parsed >= 1) info.runtime_abi = parsed;
            } else if (line.rfind("version ", 0) == 0 && info.version.empty()) {
                info.version = line.substr(8);
            }
        }
    }
    (void)have_disc_abi;
    info.prepared = has_marker && fs::is_regular_file(join_path(data_dir, "track1.iso")) &&
                    fs::is_regular_file(join_path(data_dir, module_filename()));
    info.upgrade_needed = info.prepared && (info.schema_version < kPortableSchemaVersion ||
                                            info.module_abi != abi::kVersion || info.runtime_abi != abi::kVersion);
    return info;
}

bool update_prepared_abi_metadata(const std::string& data_dir, u32 abi_version, const std::string& version,
                                  std::string* error) {
    const std::string disc_json = join_path(data_dir, "disc.json");
    std::string text;
    bool have_text = fs::read_text_file(disc_json, text, nullptr);
    if (have_text) {
        i18n::Json root;
        std::string parse_error;
        if (!i18n::parse_json(text, root, &parse_error) || !root.is_object()) {
            if (error != nullptr) *error = "disc.json is malformed: " + parse_error;
            return false;
        }
    } else {
        text = "{\n}\n";
    }
    if (!json_set_field(text, "schema", "\"" + portable_schema_string() + "\"") ||
        !json_set_field(text, "runtime_abi", std::to_string(abi_version)) ||
        !json_set_field(text, "module_abi", std::to_string(abi_version)) ||
        (!version.empty() && !json_set_field(text, "version", "\"" + json_escape(version) + "\""))) {
        if (error != nullptr) *error = "cannot update disc.json fields";
        return false;
    }
    i18n::Json check;
    std::string check_error;
    if (!i18n::parse_json(text, check, &check_error) || !check.is_object()) {
        if (error != nullptr) *error = "disc.json update produced invalid JSON: " + check_error;
        return false;
    }
    if (!write_atomic(disc_json, text, error)) return false;
    std::string marker_error;
    if (!update_complete_marker(data_dir, abi_version, &marker_error)) {
        if (error != nullptr) *error = marker_error;
        return false;
    }
    return true;
}

bool ensure_runtime_current(const std::string& data_dir, std::string* error, const PrepareCallbacks* callbacks,
                            bool* upgraded, bool* legacy_fallback) {
    if (upgraded != nullptr) *upgraded = false;
    if (legacy_fallback != nullptr) *legacy_fallback = false;
    auto log_line = [callbacks](const std::string& line) {
        if (callbacks != nullptr && callbacks->log) {
            callbacks->log(line);
        } else {
            std::printf("%s\n", line.c_str());
            std::fflush(stdout);
        }
    };
    const RuntimeInfo info = inspect_runtime(data_dir);
    if (!info.prepared) {
        if (error != nullptr) {
            *error = "no prepared game data in " + data_dir +
                     " (run --prepare --disc <your Wachenröder CHD/CUE/BIN> --data <dir> first)";
        }
        return false;
    }
    if (!info.upgrade_needed) return true;
    if (info.module_abi > abi::kVersion || info.runtime_abi > abi::kVersion) {
        if (error != nullptr) {
            *error = "prepared data uses module ABI " + std::to_string(info.module_abi) + " / launcher ABI " +
                     std::to_string(info.runtime_abi) + ", newer than this launcher (ABI " +
                     std::to_string(abi::kVersion) + "); use the matching launcher release or rebuild with --prepare";
        }
        return false;
    }
    log_line("runtime upgrade: prepared data uses module ABI " + std::to_string(info.module_abi) +
             " (schema wach.portable/" + std::to_string(info.schema_version) + "); regenerating for ABI " +
             std::to_string(abi::kVersion));
    const std::string module_path = join_path(data_dir, module_filename());
    std::string regen_error;
    std::string method;
    if (!regenerate_module_file(data_dir, module_path, &regen_error, &method)) {
        // Legacy compatibility fallback: keep the old module when this launcher
        // still supports its ABI (exports are kept, new exports are optional).
        if (info.module_abi >= abi::kMinModuleVersion && info.module_abi <= abi::kVersion &&
            fs::is_regular_file(module_path)) {
            if (legacy_fallback != nullptr) *legacy_fallback = true;
            log_line("  warning: runtime upgrade failed (" + regen_error + "); continuing with legacy module ABI " +
                     std::to_string(info.module_abi) + " (saves, launcher.json and music untouched)");
            return true;
        }
        if (error != nullptr) *error = "runtime upgrade failed: " + regen_error;
        return false;
    }
    log_line("  " + method);
    std::string meta_error;
    if (!update_prepared_abi_metadata(data_dir, abi::kVersion, WACH_VERSION, &meta_error)) {
        if (error != nullptr) *error = "module regenerated but metadata update failed: " + meta_error;
        return false;
    }
    if (upgraded != nullptr) *upgraded = true;
    log_line("  runtime module regenerated: ABI " + std::to_string(info.module_abi) + " -> " +
             std::to_string(abi::kVersion) + " (saves, launcher.json and music preserved)");
    return true;
}

int prepare(const std::string& disc, const std::string& cli_data_dir, bool force, const PrepareCallbacks* callbacks) {
    const std::string data_dir = resolve_data_dir(cli_data_dir);
    const std::string module_path = join_path(data_dir, module_filename());
    const std::string iso_path = join_path(data_dir, "track1.iso");
    std::string error;
    double last_reported = -1.0;
    auto report = [&](double fraction, const std::string& label) {
        if (fraction < 1.0 && fraction - last_reported < 0.03 - 1e-9) {
            if (callbacks != nullptr && callbacks->progress) callbacks->progress(fraction, label);
            return;
        }
        last_reported = fraction;
        char number[32];
        if (fraction >= 1.0) {
            std::snprintf(number, sizeof(number), "1");
        } else {
            std::snprintf(number, sizeof(number), "%.2f", fraction);
        }
        std::printf("progress %s %s\n", number, label.c_str());
        std::fflush(stdout);
        if (callbacks != nullptr && callbacks->progress) callbacks->progress(fraction, label);
    };
    auto emit_log = [&](const std::string& line) {
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
        if (callbacks != nullptr && callbacks->log) callbacks->log(line);
    };
    auto emit_error = [&](const std::string& message) {
        std::fprintf(stderr, "error: %s\n", message.c_str());
        if (callbacks != nullptr && callbacks->log) callbacks->log("error: " + message);
    };
    if (!fs::ensure_directory(data_dir, &error)) {
        emit_error(error);
        return 2;
    }
    bool cached_ok = !force && is_complete(data_dir) && fs::is_regular_file(iso_path) && fs::is_regular_file(module_path);
    if (cached_ok) {
        const RuntimeInfo runtime = inspect_runtime(data_dir);
        if (runtime.upgrade_needed) {
            PrepareCallbacks upgrade_callbacks;
            upgrade_callbacks.log = emit_log;
            upgrade_callbacks.progress = [&](double fraction, const std::string& label) { report(fraction, label); };
            bool upgraded = false;
            bool legacy = false;
            std::string upgrade_error;
            if (!ensure_runtime_current(data_dir, &upgrade_error, &upgrade_callbacks, &upgraded, &legacy)) {
                emit_log("  runtime upgrade could not be completed locally: " + upgrade_error);
                emit_log("  rebuilding from the original disc");
                cached_ok = false;
            } else if (legacy) {
                emit_log("  legacy module kept (ABI 1 compatibility fallback)");
            }
        }
    }
    if (cached_ok) {
        // Existing installations created before the music player get their
        // private library filled automatically from the original disc.
        const music::Library music_before = music::inspect_library(data_dir);
        if (!music_before.complete) {
            emit_log("music library missing or incomplete; extracting from the original disc");
            report(0.85, "Extracting music from disc");
            music::Callbacks music_callbacks;
            music_callbacks.progress = [&](double fraction, const std::string& label) {
                report(0.85 + fraction * 0.14, label);
            };
            music_callbacks.log = emit_log;
            const std::string source = !disc.empty() ? disc : music::source_from_disc_json(data_dir);
            music::extract(data_dir, source, &music_callbacks);
            const music::Library music_after = music::inspect_library(data_dir);
            if (!music_after.complete) {
                emit_log("  warning: music library incomplete (" + std::to_string(music_after.valid_tracks) + "/" +
                         std::to_string(music_after.total_tracks) + " tracks); the game is still playable");
            } else {
                emit_log("  music library: " + std::to_string(music_after.valid_tracks) +
                         " tracks in music/ (private data)");
            }
            const std::string disc_json = join_path(data_dir, "disc.json");
            if (fs::is_regular_file(disc_json)) {
                std::ifstream in(fs::path_from_utf8(disc_json), std::ios::binary);
                std::ostringstream buffer;
                buffer << in.rdbuf();
                std::string text = buffer.str();
                auto replace_field = [&](const std::string& key, const std::string& value) {
                    const std::string token = "\"" + key + "\":";
                    const auto pos = text.find(token);
                    if (pos == std::string::npos) return;
                    auto start = pos + token.size();
                    while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) ++start;
                    auto end = start;
                    while (end < text.size() && text[end] != ',' && text[end] != '\n' && text[end] != '}') ++end;
                    text.replace(start, end - start, value);
                };
                replace_field("music_complete", music_after.complete ? "true" : "false");
                replace_field("music_tracks_valid", std::to_string(music_after.valid_tracks));
                replace_field("music_tracks_total", std::to_string(music_after.total_tracks));
                write_atomic(disc_json, text, &error);
            }
        }
        report(1.0, "Ready");
        emit_log("cached setup reused: " + data_dir);
        return 0;
    }

    const std::string work_dir = join_path(data_dir, "work");
    const std::string generated_dir = join_path(data_dir, "generated");
    const std::string extracted_dir = join_path(data_dir, "extracted");
    const std::string art_dir = launcher::art_directory(data_dir);
    const std::string exe_dir = fs::executable_directory();
    if (!fs::ensure_directory(work_dir, &error) || !fs::ensure_directory(generated_dir, &error) ||
        !fs::ensure_directory(extracted_dir, &error) || !fs::ensure_directory(art_dir, &error)) {
        emit_error(error);
        return 2;
    }
    std::error_code ec;
    std::filesystem::remove(fs::path_from_utf8(join_path(data_dir, "complete")), ec);

    report(0.03, "Validating disc");
    DiscInfo info;
    bool wrong_input = false;
    if (!cook_track1(disc, data_dir, work_dir, info, &error, &wrong_input)) {
        if (wrong_input) {
            std::printf("wrong-input game %s: %s\n", disc.c_str(), error.c_str());
            std::fflush(stdout);
            if (callbacks != nullptr && callbacks->log) {
                callbacks->log(std::string("wrong-input game ") + disc + ": " + error);
            }
        } else {
            emit_error(error);
        }
        return 2;
    }
    {
        char line[512];
        std::snprintf(line, sizeof(line), "  validated %s %s \"%s\" (%u data sectors)", info.hardware_id.c_str(),
                      info.product.c_str(), info.title.c_str(), static_cast<unsigned>(info.sectors));
        emit_log(line);
    }

    report(0.12, "Cooking Track 1");
    emit_log("  cooked " + iso_path);

    report(0.20, "Extracting 0;1");
    if (!extract_boot_file(iso_path, data_dir, info.boot_size, &error)) {
        emit_error(error);
        return 2;
    }
    emit_log("  extracted 0;1 (" + std::to_string(static_cast<unsigned>(info.boot_size)) + " bytes)");

    report(0.24, "Discovering blocks (interpreter baseline)");
    std::vector<recomp::Seed> seeds;
    u32 blocks_seen = 0;
    std::vector<std::string> art_written;
    if (!run_baseline(iso_path, data_dir, work_dir, seeds, blocks_seen, art_dir, art_written,
                      [&](double fraction) {
                          report(0.24 + fraction * 0.14, "Discovering blocks (interpreter baseline)");
                      },
                      &error)) {
        emit_error(error);
        return 2;
    }

    const std::string module_image_path = join_path(extracted_dir, "0");
    std::vector<u8> image;
    if (!fs::read_binary_file(module_image_path, image, &error)) {
        emit_error(error);
        return 2;
    }
    const std::vector<recomp::LiftBlock> blocks = recomp::discover_blocks(image, kBaseAddress, seeds, 128, &error);
    std::size_t liftable = 0;
    u64 liftable_bytes = 0;
    for (const recomp::LiftBlock& block : blocks) {
        if (block.liftable) {
            ++liftable;
            liftable_bytes += block.size;
        }
    }
    {
        char line[256];
        std::snprintf(line, sizeof(line), "  discovered %zu block(s) from %u executed block(s) (%zu liftable, %llu bytes)",
                      blocks.size(), static_cast<unsigned>(blocks_seen), liftable,
                      static_cast<unsigned long long>(liftable_bytes));
        emit_log(line);
    }
    const std::string blocks_json = join_path(work_dir, "blocks.json");
    if (!recomp::write_blocks_json(blocks, kBaseAddress, image.size(), blocks_json, &error)) {
        emit_error(error);
        return 2;
    }

    report(0.42, "Lifting recompiled blocks");
    int generated_files = 0;
    if (!recomp::lift_blocks_to_dir(image, kBaseAddress, blocks, kChunkSize, generated_dir, &generated_files, &error)) {
        emit_error(error);
        return 2;
    }
    {
        char line[256];
        std::snprintf(line, sizeof(line), "  lifted %zu block(s) into %d generated source file(s)", liftable,
                      generated_files);
        emit_log(line);
    }

    report(0.56, "Compiling recompiled blocks");
    const std::string include_dir = find_include_dir(exe_dir);
    std::string compiler_label;
    if (!compile_module(data_dir, exe_dir, include_dir, generated_dir, work_dir, module_path, compiler_label, &error)) {
        emit_error(error);
        return 2;
    }
    emit_log("  module: " + module_path);

    // Post-recompile artwork extraction from the user's own disc. This only
    // feeds the launcher; a failure is a warning and never blocks playing.
    report(0.68, "Extracting disc artwork");
    std::string art_warning;
    const bool scene_ok = capture_scene_art(
        iso_path, module_path, art_dir, art_written,
        [&](double fraction) { report(0.68 + fraction * 0.25, "Extracting disc artwork"); }, &art_warning);
    if (!scene_ok) emit_log("  warning: launcher artwork extraction incomplete: " + art_warning);
    if (!art_written.empty()) {
        std::string names;
        for (const std::string& name : art_written) {
            if (!names.empty()) names += ", ";
            names += name;
        }
        emit_log("  launcher art: " + names);
    }

    // Post-recompile music extraction from the user's own disc. This only
    // feeds the launcher's Music page; any failure is a warning and never
    // blocks playing.
    report(0.93, "Extracting music from disc");
    music::Callbacks music_callbacks;
    music_callbacks.progress = [&](double fraction, const std::string& label) {
        report(0.93 + fraction * 0.06, label);
    };
    music_callbacks.log = emit_log;
    const int music_code = music::extract(data_dir, disc, &music_callbacks);
    const music::Library music_lib = music::inspect_library(data_dir);
    if (music_code != 0) {
        emit_log("  warning: music library incomplete (" + std::to_string(music_lib.valid_tracks) + "/" +
                 std::to_string(music_lib.total_tracks) + " tracks); the game is still playable");
    } else {
        emit_log("  music library: " + std::to_string(music_lib.valid_tracks) + " tracks in music/ (private data)");
    }

    // Metadata stays in the private data directory (never shipped).
    std::ostringstream meta;
    meta << "{\n";
    meta << "  \"schema\": \"" << portable_schema_string() << "\",\n";
    meta << "  \"version\": \"" << WACH_VERSION << "\",\n";
    meta << "  \"runtime_abi\": " << abi::kVersion << ",\n";
    meta << "  \"module_abi\": " << abi::kVersion << ",\n";
    meta << "  \"source\": \"" << json_escape(info.source) << "\",\n";
    meta << "  \"product\": \"" << json_escape(info.product) << "\",\n";
    meta << "  \"title\": \"" << json_escape(info.title) << "\",\n";
    meta << "  \"data_sectors\": " << info.sectors << ",\n";
    meta << "  \"boot_executable\": \"0;1\",\n";
    meta << "  \"boot_executable_bytes\": " << info.boot_size << ",\n";
    meta << "  \"blocks_discovered\": " << blocks.size() << ",\n";
    meta << "  \"blocks_lifted\": " << liftable << ",\n";
    meta << "  \"generated_files\": " << generated_files << ",\n";
    meta << "  \"compiler\": \"" << json_escape(compiler_label) << "\",\n";
    meta << "  \"module\": \"" << json_escape(module_filename()) << "\",\n";
    meta << "  \"launcher_art\": [";
    for (std::size_t i = 0; i < art_written.size(); ++i) {
        if (i != 0) meta << ", ";
        meta << "\"" << json_escape(art_written[i]) << "\"";
    }
    meta << "],\n";
    meta << "  \"launcher_art_dir\": \"launcher/art\",\n";
    meta << "  \"music_complete\": " << (music_lib.complete ? "true" : "false") << ",\n";
    meta << "  \"music_tracks_valid\": " << music_lib.valid_tracks << ",\n";
    meta << "  \"music_tracks_total\": " << music_lib.total_tracks << ",\n";
    meta << "  \"music_dir\": \"music\"\n";
    meta << "}\n";
    if (!write_atomic(join_path(data_dir, "disc.json"), meta.str(), &error)) {
        emit_error(error);
        return 2;
    }

    std::ostringstream marker;
    marker << "WachenroederRecomp portable runtime\n";
    marker << "version " << WACH_VERSION << "\n";
    marker << "runtime_abi " << abi::kVersion << "\n";
    marker << "product " << info.product << "\n";
    marker << "source " << info.source << "\n";
    marker << "blocks " << liftable << "\n";
    marker << "module " << module_filename() << "\n";
    if (!write_atomic(join_path(data_dir, "complete"), marker.str(), &error)) {
        emit_error(error);
        return 2;
    }
    report(1.0, "Ready");
    return 0;
}

bool check_play_ready(const std::string& data_dir, std::string* cooked_iso, std::string* module_path,
                      std::string* error) {
    const std::string iso = join_path(data_dir, "track1.iso");
    const std::string module = join_path(data_dir, module_filename());
    if (!is_complete(data_dir) || !fs::is_regular_file(iso) || !fs::is_regular_file(module)) {
        if (error != nullptr) {
            *error = "no prepared game data in " + data_dir +
                     " (run --prepare --disc <your Wachenröder CHD/CUE/BIN> --data <dir> first)";
        }
        return false;
    }
    if (cooked_iso != nullptr) *cooked_iso = iso;
    if (module_path != nullptr) *module_path = module;
    return true;
}

}  // namespace wach::app::portable
