#include "platform/fs.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace wach::fs {

std::filesystem::path path_from_utf8(const std::string& utf8) {
    // Unconditionally wrap the bytes as char8_t so the path constructor treats
    // them as UTF-8 on Windows as well (Linux/BSD narrow paths are already UTF-8).
    const auto* data = reinterpret_cast<const char8_t*>(utf8.data());
    return std::filesystem::path(std::u8string(data, utf8.size()));
}

std::string utf8_from_path(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

namespace {

std::string error_text(const std::string& what, const std::string& path, const std::error_code& ec) {
    return what + ": " + path + (ec ? " (" + ec.message() + ")" : std::string());
}

}  // namespace

bool exists(const std::string& path) {
    std::error_code ec;
    const bool result = std::filesystem::exists(path_from_utf8(path), ec);
    return !ec && result;
}

bool is_regular_file(const std::string& path) {
    std::error_code ec;
    const bool result = std::filesystem::is_regular_file(path_from_utf8(path), ec);
    return !ec && result;
}

bool is_directory(const std::string& path) {
    std::error_code ec;
    const bool result = std::filesystem::is_directory(path_from_utf8(path), ec);
    return !ec && result;
}

bool read_text_file(const std::string& path, std::string& out, std::string* error) {
    std::ifstream in(path_from_utf8(path), std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "cannot open file for reading: " + path;
        }
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
        if (error != nullptr) {
            *error = "failed while reading file: " + path;
        }
        return false;
    }
    out = buffer.str();
    return true;
}

bool read_binary_file(const std::string& path, std::vector<u8>& out, std::string* error) {
    std::ifstream in(path_from_utf8(path), std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "cannot open file for reading: " + path;
        }
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) {
        if (error != nullptr) {
            *error = "cannot determine size of file: " + path;
        }
        return false;
    }
    in.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<std::size_t>(size));
    if (!data.empty()) {
        in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (in.gcount() != static_cast<std::streamsize>(data.size())) {
            if (error != nullptr) {
                *error = "short read on file: " + path;
            }
            return false;
        }
    }
    out = std::move(data);
    return true;
}

bool write_text_file(const std::string& path, std::string_view data, std::string* error) {
    std::ofstream out(path_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) {
            *error = "cannot open file for writing: " + path;
        }
        return false;
    }
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) {
        if (error != nullptr) {
            *error = "failed while writing file: " + path;
        }
        return false;
    }
    return true;
}

bool write_binary_file(const std::string& path, std::span<const u8> data, std::string* error) {
    std::ofstream out(path_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) {
            *error = "cannot open file for writing: " + path;
        }
        return false;
    }
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    if (!out) {
        if (error != nullptr) {
            *error = "failed while writing file: " + path;
        }
        return false;
    }
    return true;
}

std::string resolve_path(const std::string& base_dir, const std::string& path) {
    if (path.empty()) {
        return {};
    }
    const std::filesystem::path p = path_from_utf8(path);
    if (p.is_absolute() || base_dir.empty()) {
        return utf8_from_path(p.lexically_normal());
    }
    return utf8_from_path((path_from_utf8(base_dir) / p).lexically_normal());
}

std::string parent_directory(const std::string& path) {
    return utf8_from_path(path_from_utf8(path).parent_path());
}

bool ensure_directory(const std::string& path, std::string* error) {
    if (path.empty()) {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(path_from_utf8(path), ec);
    if (ec) {
        if (error != nullptr) {
            *error = error_text("cannot create directory", path, ec);
        }
        return false;
    }
    if (!is_directory(path)) {
        if (error != nullptr) {
            *error = "path exists but is not a directory: " + path;
        }
        return false;
    }
    return true;
}

bool ensure_parent_directory(const std::string& path, std::string* error) {
    const std::string parent = parent_directory(path);
    if (parent.empty()) {
        return true;
    }
    return ensure_directory(parent, error);
}

std::string current_directory() {
    std::error_code ec;
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (ec) {
        return ".";
    }
    return utf8_from_path(cwd);
}

std::string executable_path() {
#ifdef _WIN32
    std::vector<wchar_t> buffer(1024);
    for (;;) {
        const DWORD size = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (size == 0) {
            return {};
        }
        if (size < buffer.size() - 1) {
            return utf8_from_path(std::filesystem::path(std::wstring(buffer.data(), size)));
        }
        buffer.resize(buffer.size() * 2);
    }
#else
    std::error_code ec;
    const std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) {
        return {};
    }
    return utf8_from_path(path);
#endif
}

std::string executable_directory() {
    const std::string path = executable_path();
    return path.empty() ? std::string() : parent_directory(path);
}

bool replace_file(const std::string& from, const std::string& to, std::string* error) {
#ifdef _WIN32
    const std::filesystem::path source = path_from_utf8(from);
    const std::filesystem::path target = path_from_utf8(to);
    if (::MoveFileExW(source.c_str(), target.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        if (error != nullptr) {
            const std::error_code ec(static_cast<int>(::GetLastError()), std::system_category());
            *error = error_text("cannot replace file", to, ec);
        }
        return false;
    }
    return true;
#else
    std::error_code ec;
    std::filesystem::rename(path_from_utf8(from), path_from_utf8(to), ec);
    if (ec) {
        if (error != nullptr) {
            *error = error_text("cannot replace file", to, ec);
        }
        return false;
    }
    return true;
#endif
}

}  // namespace wach::fs
