// module.hpp - load a locally compiled recompiled-block module at runtime.
//
// The portable package compiles the lifted blocks from the user's own disc
// into a shared library (libwachblocks.so on Linux, wachblocks.dll on Windows)
// that resolves the runtime ABI (src/runtime/recomp.hpp) from the main
// executable. Loading it runs the WACH_REGISTER_BLOCK registrars, populating
// the process-wide BlockRegistry before the Saturn machine starts.
//
// Since ABI 2 modules also export wach_module_abi_version() and
// wach_module_capabilities() (src/runtime/abi.hpp). Those exports are optional:
// modules produced by older launchers are treated as legacy ABI 1 with no
// capabilities and keep working through the original runtime exports.
#pragma once

#include <string>

#include "runtime/types.hpp"

namespace wach::app {

struct ModuleAbiInfo {
    u32 version = 1;        // 1 for legacy modules without an ABI export
    u32 capabilities = 0;   // wach::abi capability bits
    bool versioned = false; // false = no wach_module_abi_version export
    bool supported = true;  // within [abi::kMinModuleVersion, abi::kVersion]
};

// Loads *path* and keeps it mapped for the lifetime of the process (unloading
// would leave dangling registered block pointers). Returns false with *error
// when the file cannot be loaded or requires an ABI this launcher does not
// support. When *info is non-null it receives the module's ABI details.
bool load_blocks_module(const std::string& path, std::string* error = nullptr, ModuleAbiInfo* info = nullptr);

// Inspects a module file's ABI and unloads it again. Returns false with *error
// only when the file cannot be loaded; *info.supported reports whether this
// launcher can load it.
bool probe_blocks_module(const std::string& path, ModuleAbiInfo& info, std::string* error = nullptr);

// Labels used by diagnostics (--module-info).
std::string module_abi_label(const ModuleAbiInfo& info);
std::string module_capabilities_label(u32 capabilities);

}  // namespace wach::app
