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
#pragma once

#include <functional>
#include <string>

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

}  // namespace wach::app::portable
