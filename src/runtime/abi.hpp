// abi.hpp - versioned ABI between the launcher/runtime and locally compiled
// recompiled-block modules (libwachblocks.so / wachblocks.dll).
//
// Compatibility contract:
//  * Existing runtime exports (BlockRegistry::register_block, BlockRegistrar,
//    Sh2::read*/write*, generated_blocks, ...) keep their exact names and
//    signatures. New exports are additive and optional: modules only use them
//    after checking the ABI version/capabilities, and keep a fallback path.
//  * Modules advertise their ABI through optional exports
//    (wach_module_abi_version / wach_module_capabilities). Modules built
//    before ABI 2 lack those exports and are treated as legacy ABI 1 with
//    capabilities 0; the launcher keeps the legacy contract working instead of
//    refusing to load them.
//  * A module newer than the launcher is rejected with a clear message; an
//    older module is regenerated automatically into the current ABI by the
//    portable launcher (saves, launcher.json, music and launcher art are
//    preserved).
#pragma once

#include "runtime/types.hpp"

#if defined(_WIN32)
// The launcher executable exports the runtime ABI for block modules.
#if defined(WACH_MODULE_EXPORTS)
#define WACH_ABI_RUNTIME_EXPORT __declspec(dllexport)
#else
#define WACH_ABI_RUNTIME_EXPORT
#endif
// Block modules export the ABI query functions from their DLL.
#define WACH_ABI_MODULE_EXPORT __declspec(dllexport)
#else
#define WACH_ABI_RUNTIME_EXPORT __attribute__((visibility("default")))
#define WACH_ABI_MODULE_EXPORT __attribute__((visibility("default")))
#endif

namespace wach::abi {

// Current launcher <-> module ABI revision. Bump only together with a
// compatibility note here and tests covering old and new modules.
inline constexpr u32 kVersion = 2;
// Oldest module ABI this launcher still loads (legacy compatibility path).
inline constexpr u32 kMinModuleVersion = 1;

// Capabilities (bitmask). Capability 0 means a legacy module: no metadata on
// registrations (size/max_cycles 0 -> scheduler keeps the interpreter-aligned
// fallback) and no ABI exports.
inline constexpr u32 kCapBlockMetadata = 1u << 0;  // registrations carry size + max_cycles
inline constexpr u32 kCapAbiVersioning = 1u << 1;  // ABI query exports present
inline constexpr u32 kRuntimeCapabilities = kCapBlockMetadata | kCapAbiVersioning;
inline constexpr u32 kModuleCapabilities = kCapBlockMetadata | kCapAbiVersioning;

}  // namespace wach::abi

extern "C" {

// Runtime (launcher) exports, added in ABI 2. Old modules never reference
// them; new modules may probe them to pick optional code paths.
WACH_ABI_RUNTIME_EXPORT wach::u32 wach_abi_version();
WACH_ABI_RUNTIME_EXPORT wach::u32 wach_abi_capabilities();
WACH_ABI_RUNTIME_EXPORT wach::u32 wach_abi_min_module_version();

// Module exports, added in ABI 2. Missing in legacy (ABI 1) modules.
WACH_ABI_MODULE_EXPORT wach::u32 wach_module_abi_version();
WACH_ABI_MODULE_EXPORT wach::u32 wach_module_capabilities();

}  // extern "C"
