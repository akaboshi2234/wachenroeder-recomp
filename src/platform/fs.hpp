// fs.hpp - small filesystem helpers for the host layer (config, logs, saves).
//
// All path strings crossing this API are UTF-8. Use path_from_utf8() before
// constructing a std::filesystem::path or opening a C++ stream: on Windows the
// std::string overloads use the active ANSI code page, not UTF-8.
//
// Only platform/app/game code should call these; the Saturn core takes data
// through spans and plain C++ streams.
#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/types.hpp"

namespace wach::fs {

std::filesystem::path path_from_utf8(const std::string& utf8);
std::string utf8_from_path(const std::filesystem::path& path);

bool exists(const std::string& path);
bool is_regular_file(const std::string& path);
bool is_directory(const std::string& path);

bool read_text_file(const std::string& path, std::string& out, std::string* error = nullptr);
bool read_binary_file(const std::string& path, std::vector<u8>& out, std::string* error = nullptr);
bool write_text_file(const std::string& path, std::string_view data, std::string* error = nullptr);
bool write_binary_file(const std::string& path, std::span<const u8> data, std::string* error = nullptr);

// Resolves *path* against *base_dir* unless it is absolute or empty; returns
// a lexically normalised generic UTF-8 path ("/" separators). Empty stays empty.
std::string resolve_path(const std::string& base_dir, const std::string& path);
std::string parent_directory(const std::string& path);

bool ensure_directory(const std::string& path, std::string* error = nullptr);
bool ensure_parent_directory(const std::string& path, std::string* error = nullptr);
std::string current_directory();
// Absolute UTF-8 path of the running executable (Linux /proc/self/exe,
// Windows GetModuleFileNameW); empty when it cannot be determined.
std::string executable_path();
// Directory containing the running executable (empty when unknown).
std::string executable_directory();

// Atomically replaces *to* with *from* (overwriting an existing file), matching
// POSIX rename semantics on every platform. On Windows this uses MoveFileExW
// with MOVEFILE_REPLACE_EXISTING because std::filesystem::rename behaviour on
// an existing destination differs across CRTs.
bool replace_file(const std::string& from, const std::string& to, std::string* error = nullptr);

}  // namespace wach::fs
