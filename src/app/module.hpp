// module.hpp - load a locally compiled recompiled-block module at runtime.
//
// The portable package compiles the lifted blocks from the user's own disc
// into a shared library (libwachblocks.so on Linux, wachblocks.dll on Windows)
// that resolves the runtime ABI (src/runtime/recomp.hpp) from the main
// executable. Loading it runs the WACH_REGISTER_BLOCK registrars, populating
// the process-wide BlockRegistry before the Saturn machine starts.
#pragma once

#include <string>

namespace wach::app {

// Loads *path* and keeps it mapped for the lifetime of the process (unloading
// would leave dangling registered block pointers). Returns false with *error.
bool load_blocks_module(const std::string& path, std::string* error = nullptr);

}  // namespace wach::app
