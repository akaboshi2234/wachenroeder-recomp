// launcher.hpp - graphical front-end for the portable Wachenröder package.
//
// The launcher mirrors the London Recompiled front-end layout (left panel with
// brand/mechanical emblem, side menu of icon buttons, double gold frame) in the
// Wachenröder title-screen palette, and wraps the same --prepare/--play flow.
// It requires SDL3 + Dear ImGui; builds without SDL3 keep the CLI only.
#pragma once

#include <string>

namespace wach::app::launcher {

struct LauncherOptions {
    std::string data_dir;         // resolved private data directory
    std::string screenshot_path;  // non-empty: render, save PNG, exit (diagnostics)
    std::string page;             // optional initial page id ("home", "settings", ...)
    std::string press;            // optional scripted input: "down,down,return" / "pad:down,pad:a"
    std::string disc_path;        // optional disc path pre-filled on the prepare page
    bool headless = false;        // create a hidden window (screenshot diagnostics)
};

// Runs the launcher event loop. Returns 0 on success, 1 when SDL/ImGui cannot
// start, 2 when a screenshot could not be written.
int run(const LauncherOptions& options);

}  // namespace wach::app::launcher
