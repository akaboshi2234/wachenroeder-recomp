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
#include "runtime/disc_image.hpp"
#include "runtime/recomp.hpp"
#include "runtime/system.hpp"
#include "runtime/verify.hpp"

#ifndef WACH_VERSION
#define WACH_VERSION "0.0.0-dev"
#endif

namespace wach::app::portable {

namespace {

constexpr u32 kBaselineFrames = 380;   // boot + title, same as tools/recomp/aot_pipeline.py
constexpr u32 kBaseAddress = 0x06004000u;
constexpr u32 kChunkSize = 400;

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
                  std::vector<recomp::Seed>& seeds, u32& blocks_seen, std::string* error) {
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
        if (frame % 100 == 99) {
            std::printf("  baseline frame %u/%u\n", static_cast<unsigned>(frame + 1),
                        static_cast<unsigned>(kBaselineFrames));
            std::fflush(stdout);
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

int prepare(const std::string& disc, const std::string& cli_data_dir, bool force) {
    const std::string data_dir = resolve_data_dir(cli_data_dir);
    const std::string module_path = join_path(data_dir, module_filename());
    const std::string iso_path = join_path(data_dir, "track1.iso");
    std::string error;
    if (!fs::ensure_directory(data_dir, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    if (!force && is_complete(data_dir) && fs::is_regular_file(iso_path) && fs::is_regular_file(module_path)) {
        std::printf("progress 1 Ready\n");
        std::printf("cached setup reused: %s\n", data_dir.c_str());
        std::fflush(stdout);
        return 0;
    }

    const std::string work_dir = join_path(data_dir, "work");
    const std::string generated_dir = join_path(data_dir, "generated");
    const std::string extracted_dir = join_path(data_dir, "extracted");
    const std::string exe_dir = fs::executable_directory();
    if (!fs::ensure_directory(work_dir, &error) || !fs::ensure_directory(generated_dir, &error) ||
        !fs::ensure_directory(extracted_dir, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    std::error_code ec;
    std::filesystem::remove(fs::path_from_utf8(join_path(data_dir, "complete")), ec);

    std::printf("progress 0 Validating disc\n");
    std::fflush(stdout);
    DiscInfo info;
    bool wrong_input = false;
    if (!cook_track1(disc, data_dir, work_dir, info, &error, &wrong_input)) {
        if (wrong_input) {
            std::printf("wrong-input game %s: %s\n", disc.c_str(), error.c_str());
            std::fflush(stdout);
        } else {
            std::fprintf(stderr, "error: %s\n", error.c_str());
        }
        return 2;
    }
    std::printf("  validated %s %s \"%s\" (%u data sectors)\n", info.hardware_id.c_str(), info.product.c_str(),
                info.title.c_str(), static_cast<unsigned>(info.sectors));
    std::fflush(stdout);

    std::printf("progress 0 Cooking Track 1\n");
    std::fflush(stdout);
    std::printf("  cooked %s\n", iso_path.c_str());
    std::fflush(stdout);

    std::printf("progress 0 Extracting 0;1\n");
    std::fflush(stdout);
    if (!extract_boot_file(iso_path, data_dir, info.boot_size, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    std::printf("  extracted 0;1 (%u bytes)\n", static_cast<unsigned>(info.boot_size));
    std::fflush(stdout);

    std::printf("progress 0 Discovering blocks (interpreter baseline)\n");
    std::fflush(stdout);
    std::vector<recomp::Seed> seeds;
    u32 blocks_seen = 0;
    if (!run_baseline(iso_path, data_dir, work_dir, seeds, blocks_seen, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }

    const std::string module_image_path = join_path(extracted_dir, "0");
    std::vector<u8> image;
    if (!fs::read_binary_file(module_image_path, image, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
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
    std::printf("  discovered %zu block(s) from %u executed block(s) (%zu liftable, %llu bytes)\n", blocks.size(),
                static_cast<unsigned>(blocks_seen), liftable, static_cast<unsigned long long>(liftable_bytes));
    std::fflush(stdout);
    const std::string blocks_json = join_path(work_dir, "blocks.json");
    if (!recomp::write_blocks_json(blocks, kBaseAddress, image.size(), blocks_json, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }

    std::printf("progress 0 Lifting recompiled blocks\n");
    std::fflush(stdout);
    int generated_files = 0;
    if (!recomp::lift_blocks_to_dir(image, kBaseAddress, blocks, kChunkSize, generated_dir, &generated_files, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    std::printf("  lifted %zu block(s) into %d generated source file(s)\n", liftable, generated_files);
    std::fflush(stdout);

    std::printf("progress 0 Compiling recompiled blocks\n");
    std::fflush(stdout);
    const std::string include_dir = find_include_dir(exe_dir);
    std::string compiler_label;
    if (!compile_module(data_dir, exe_dir, include_dir, generated_dir, work_dir, module_path, compiler_label, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    std::printf("  module: %s\n", module_path.c_str());
    std::fflush(stdout);

    // Metadata stays in the private data directory (never shipped).
    std::ostringstream meta;
    meta << "{\n";
    meta << "  \"schema\": \"wach.portable/1\",\n";
    meta << "  \"version\": \"" << WACH_VERSION << "\",\n";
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
    meta << "  \"module\": \"" << json_escape(module_filename()) << "\"\n";
    meta << "}\n";
    if (!write_atomic(join_path(data_dir, "disc.json"), meta.str(), &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }

    std::ostringstream marker;
    marker << "WachenroederRecomp portable runtime\n";
    marker << "version " << WACH_VERSION << "\n";
    marker << "product " << info.product << "\n";
    marker << "source " << info.source << "\n";
    marker << "blocks " << liftable << "\n";
    marker << "module " << module_filename() << "\n";
    if (!write_atomic(join_path(data_dir, "complete"), marker.str(), &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    std::printf("progress 1 Ready\n");
    std::fflush(stdout);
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
