// portable.hpp - Bring Your Own Assets (BYOA) portable pipeline.
//
// No game data ships with the distribution. The user points the launcher at
// their own original Wachenröder disc (CHD, CUE/BIN or ISO), and this layer:
//   1. validates the disc (IP.BIN product GS-9183, ISO9660, boot file 0;1);
//   2. cooks Track 1 into a 2,048-byte/sector track1.iso;
//   3. extracts the boot executable 0;1 locally;
//   4. runs the interpreter baseline to discover executed blocks;
//   5. lifts those blocks to C++ and compiles them into libwachblocks.so /
//      wachblocks.dll with the system compiler or a bundled Zig;
//   6. writes everything (plus the `complete` marker) to the private user
//      data directory: recompdata beside the executable when present, else
//      ~/.local/share/wachenroeder-recomp (Linux) or
//      %LOCALAPPDATA%\WachenroederRecomp (Windows), overridable with --data
//      or WACH_DATA.
//
// Versioned runtime: disc.json records the portable schema and the module ABI
// (src/runtime/abi.hpp). Prepared data from an older launcher is detected and
// regenerated automatically into the current ABI while preserving saves,
// launcher.json, music and launcher art.
#pragma once

#include <functional>
#include <string>

#include "runtime/types.hpp"

namespace wach::app::portable {

// Optional progress/log sinks for the graphical launcher (CLI runs pass null).
// progress: fraction in [0, 1] and a short phase label.
// log: every human-readable output line, including diagnostics on failure.
struct PrepareCallbacks {
    std::function<void(double, const std::string&)> progress;
    std::function<void(const std::string&)> log;
};

// recompdata beside the executable if that directory exists, otherwise the
// per-user data directory for this platform. CLI/env overrides are applied by
// resolve_data_dir().
std::string default_data_dir();
std::string resolve_data_dir(const std::string& cli_data_dir);

// File name of the compiled block module on this platform.
std::string module_filename();

bool is_complete(const std::string& data_dir);

// Full first-run setup. Prints `progress ...` lines and `progress 1 Ready` on
// success (cached runs reuse the existing marker). Exit codes match the main
// program: 0 ok, 2 invalid input/setup error. After the blocks compile, the
// title/prologue/scene frames of the user's own disc are captured into
// <data>/launcher/art/ for the graphical launcher; art extraction failures are
// warnings and never abort a working setup.
int prepare(const std::string& disc, const std::string& cli_data_dir, bool force,
            const PrepareCallbacks* callbacks = nullptr);

// Returns true when *data_dir* has a completed setup and fills the cooked
// image and module paths. On failure fills *error with a user-facing hint.
bool check_play_ready(const std::string& data_dir, std::string* cooked_iso, std::string* module_path,
                      std::string* error);

// Version information read from <data>/disc.json and the complete marker.
// Missing fields mean a legacy (v0.1) install: schema 1, module ABI 1.
struct RuntimeInfo {
    bool prepared = false;        // complete marker + track1.iso + module present
    u32 schema_version = 1;       // N from "schema": "wach.portable/N"
    u32 module_abi = 1;           // ABI recorded for the compiled module
    u32 runtime_abi = 1;          // launcher ABI that generated the data
    bool upgrade_needed = false;  // prepared data/module is from an older ABI/schema
    std::string version;          // recorded launcher version, if any
};

// Reads the prepared-data metadata without loading the block module.
RuntimeInfo inspect_runtime(const std::string& data_dir);

// Rewrites disc.json and the complete marker to *abi_version* / *version*,
// preserving every other recorded field. Used by prepare and runtime upgrades.
bool update_prepared_abi_metadata(const std::string& data_dir, u32 abi_version, const std::string& version,
                                  std::string* error = nullptr);

// Ensures the prepared module matches the launcher ABI. Prepared data from an
// older version is regenerated automatically: the existing lifted sources are
// recompiled with the current runtime headers and ABI stamp, or (when those
// are missing) blocks are re-lifted from extracted/0 + track1.iso. saves/,
// launcher.json, music/ and launcher/art/ are never modified. If regeneration
// fails but the old module is still loadable under the legacy contract it is
// kept and *legacy_fallback is set; otherwise returns false with *error.
bool ensure_runtime_current(const std::string& data_dir, std::string* error = nullptr,
                            const PrepareCallbacks* callbacks = nullptr, bool* upgraded = nullptr,
                            bool* legacy_fallback = nullptr);

}  // namespace wach::app::portable
