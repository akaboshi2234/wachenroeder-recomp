#include "app/module.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <cstdio>
#include <cstring>
#include <string>

#include "platform/fs.hpp"
#include "runtime/abi.hpp"
#include "runtime/recomp.hpp"

namespace wach::app {

namespace {

#ifdef _WIN32
using ModuleHandle = HMODULE;
constexpr ModuleHandle kInvalidHandle = nullptr;
#else
using ModuleHandle = void*;
constexpr ModuleHandle kInvalidHandle = nullptr;
#endif

ModuleHandle open_module(const std::string& path, std::string* error) {
#ifdef _WIN32
    const std::filesystem::path wide_path = fs::path_from_utf8(path);
    HMODULE handle = ::LoadLibraryW(wide_path.c_str());
    if (handle == nullptr) {
        if (error != nullptr) {
            *error = "cannot load block module " + path + " (Windows error " +
                     std::to_string(static_cast<unsigned long>(::GetLastError())) + ")";
        }
        return kInvalidHandle;
    }
    return handle;
#else
    void* handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* detail = ::dlerror();
        if (error != nullptr) {
            *error = "cannot load block module " + path + ": " + (detail != nullptr ? detail : "unknown error");
        }
        return kInvalidHandle;
    }
    return handle;
#endif
}

void close_module(ModuleHandle handle) {
    if (handle == kInvalidHandle) return;
#ifdef _WIN32
    ::FreeLibrary(handle);
#else
    ::dlclose(handle);
#endif
}

#ifdef _WIN32
using ModuleSymbol = FARPROC;
ModuleSymbol find_symbol(ModuleHandle handle, const char* name) { return ::GetProcAddress(handle, name); }
#else
using ModuleSymbol = void*;
ModuleSymbol find_symbol(ModuleHandle handle, const char* name) { return ::dlsym(handle, name); }
#endif

template <typename Fn>
Fn symbol_as(ModuleSymbol symbol) {
    Fn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(symbol), "function and symbol handles must have the same size");
    std::memcpy(&fn, &symbol, sizeof(fn));
    return fn;
}

void query_module_abi(ModuleHandle handle, ModuleAbiInfo& info) {
    info = ModuleAbiInfo{};
    using U32Fn = u32 (*)();
    U32Fn version_fn = symbol_as<U32Fn>(find_symbol(handle, "wach_module_abi_version"));
    if (version_fn != nullptr) {
        info.versioned = true;
        const u32 reported = version_fn();
        if (reported != 0) info.version = reported;
    }
    U32Fn capabilities_fn = symbol_as<U32Fn>(find_symbol(handle, "wach_module_capabilities"));
    if (capabilities_fn != nullptr) {
        info.capabilities = capabilities_fn();
    }
    info.supported = info.version >= abi::kMinModuleVersion && info.version <= abi::kVersion;
}

std::string unsupported_message(const ModuleAbiInfo& info) {
    if (info.version > abi::kVersion) {
        return "block module ABI " + std::to_string(info.version) + " is newer than this launcher (ABI " +
               std::to_string(abi::kVersion) + "); use the matching launcher release or regenerate the module";
    }
    return "block module ABI " + std::to_string(info.version) + " is older than the minimum supported ABI " +
           std::to_string(abi::kMinModuleVersion) + "; regenerate the module with --prepare/--upgrade";
}

}  // namespace

bool load_blocks_module(const std::string& path, std::string* error, ModuleAbiInfo* info) {
    if (path.empty()) {
        if (error != nullptr) *error = "empty block module path";
        return false;
    }
    if (!fs::is_regular_file(path)) {
        if (error != nullptr) *error = "block module not found: " + path;
        return false;
    }
    std::string open_error;
    ModuleHandle handle = open_module(path, &open_error);
    if (handle == kInvalidHandle) {
        if (error != nullptr) *error = open_error;
        return false;
    }
    ModuleAbiInfo abi_info;
    query_module_abi(handle, abi_info);
    if (!abi_info.supported) {
        generated_blocks().clear();
        close_module(handle);
        if (error != nullptr) *error = unsupported_message(abi_info);
        return false;
    }
    if (info != nullptr) *info = abi_info;
    if (abi_info.version < abi::kVersion) {
        // Legacy modules remain loadable: keep the old registration contract
        // (size/max_cycles fallback to 0) and report the compatibility path.
        std::fprintf(stderr,
                     "warning: block module %s uses legacy ABI %u (launcher ABI %u); using compatibility fallback\n",
                     path.c_str(), static_cast<unsigned>(abi_info.version), static_cast<unsigned>(abi::kVersion));
        std::fflush(stderr);
    }
    // Intentionally never unloaded: registered BlockFn pointers live in the module.
    return true;
}

bool probe_blocks_module(const std::string& path, ModuleAbiInfo& info, std::string* error) {
    info = ModuleAbiInfo{};
    if (path.empty()) {
        if (error != nullptr) *error = "empty block module path";
        return false;
    }
    if (!fs::is_regular_file(path)) {
        if (error != nullptr) *error = "block module not found: " + path;
        return false;
    }
    std::string open_error;
    ModuleHandle handle = open_module(path, &open_error);
    if (handle == kInvalidHandle) {
        if (error != nullptr) *error = open_error;
        return false;
    }
    query_module_abi(handle, info);
    // Static registrars in the probed module already pointed into its memory;
    // drop them before unloading so the next module starts from a clean slate.
    generated_blocks().clear();
    close_module(handle);
    return true;
}

std::string module_abi_label(const ModuleAbiInfo& info) {
    if (!info.versioned) {
        return "1 (legacy, no ABI export)";
    }
    if (info.version < abi::kVersion) {
        return std::to_string(info.version) + " (older, compatible)";
    }
    if (info.version > abi::kVersion) {
        return std::to_string(info.version) + " (newer than launcher)";
    }
    return std::to_string(info.version) + " (versioned)";
}

std::string module_capabilities_label(u32 capabilities) {
    char bits[32];
    std::snprintf(bits, sizeof(bits), "0x%x", static_cast<unsigned>(capabilities));
    std::string label = bits;
    if (capabilities == 0) {
        return label + " (none; legacy fallback)";
    }
    label += " (";
    bool first = true;
    auto add = [&](const char* name) {
        if (!first) label += ", ";
        label += name;
        first = false;
    };
    if ((capabilities & abi::kCapBlockMetadata) != 0) add("block-metadata");
    if ((capabilities & abi::kCapAbiVersioning) != 0) add("abi-versioning");
    const u32 known = abi::kCapBlockMetadata | abi::kCapAbiVersioning;
    if ((capabilities & ~known) != 0) add("unknown");
    label += ")";
    return label;
}

}  // namespace wach::app
