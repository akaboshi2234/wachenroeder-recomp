// fs.hpp - small filesystem helpers for the host layer (config, logs, saves).
//
// Only platform/app/game code should call these; the Saturn core takes data
// through spans and plain C++ streams.
#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/types.hpp"

namespace wach::fs {

bool exists(const std::string& path);
bool is_regular_file(const std::string& path);
bool is_directory(const std::string& path);

bool read_text_file(const std::string& path, std::string& out, std::string* error = nullptr);
bool read_binary_file(const std::string& path, std::vector<u8>& out, std::string* error = nullptr);
bool write_text_file(const std::string& path, std::string_view data, std::string* error = nullptr);
bool write_binary_file(const std::string& path, std::span<const u8> data, std::string* error = nullptr);

// Resolves *path* against *base_dir* unless it is absolute or empty; returns
// a lexically normalised generic path ("/" separators). Empty stays empty.
std::string resolve_path(const std::string& base_dir, const std::string& path);
std::string parent_directory(const std::string& path);

bool ensure_directory(const std::string& path, std::string* error = nullptr);
bool ensure_parent_directory(const std::string& path, std::string* error = nullptr);
std::string current_directory();

}  // namespace wach::fs
