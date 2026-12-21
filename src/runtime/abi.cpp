// abi.cpp - runtime-side ABI exports (see runtime/abi.hpp).
#include "runtime/abi.hpp"

extern "C" {

WACH_ABI_RUNTIME_EXPORT wach::u32 wach_abi_version() { return wach::abi::kVersion; }
WACH_ABI_RUNTIME_EXPORT wach::u32 wach_abi_capabilities() { return wach::abi::kRuntimeCapabilities; }
WACH_ABI_RUNTIME_EXPORT wach::u32 wach_abi_min_module_version() { return wach::abi::kMinModuleVersion; }

}  // extern "C"
