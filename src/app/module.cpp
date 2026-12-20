#include "app/module.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "platform/fs.hpp"

namespace wach::app {

bool load_blocks_module(const std::string& path, std::string* error) {
    if (path.empty()) {
        if (error != nullptr) *error = "empty block module path";
        return false;
    }
    if (!fs::is_regular_file(path)) {
        if (error != nullptr) *error = "block module not found: " + path;
        return false;
    }
#ifdef _WIN32
    const std::filesystem::path wide_path = fs::path_from_utf8(path);
    HMODULE handle = ::LoadLibraryW(wide_path.c_str());
    if (handle == nullptr) {
        if (error != nullptr) {
            *error = "cannot load block module " + path + " (Windows error " +
                     std::to_string(static_cast<unsigned long>(::GetLastError())) + ")";
        }
        return false;
    }
#else
    void* handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* detail = ::dlerror();
        if (error != nullptr) {
            *error = "cannot load block module " + path + ": " + (detail != nullptr ? detail : "unknown error");
        }
        return false;
    }
#endif
    // Intentionally never unloaded: registered BlockFn pointers live in the module.
    return true;
}

}  // namespace wach::app
