#include "platform/fs.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace wach::fs {

namespace {

std::filesystem::path to_path(const std::string& text) { return std::filesystem::path(text); }

std::string error_text(const std::string& what, const std::string& path, const std::error_code& ec) {
    return what + ": " + path + (ec ? " (" + ec.message() + ")" : std::string());
}

}  // namespace

bool exists(const std::string& path) {
    std::error_code ec;
    const bool result = std::filesystem::exists(to_path(path), ec);
    return !ec && result;
}

bool is_regular_file(const std::string& path) {
    std::error_code ec;
    const bool result = std::filesystem::is_regular_file(to_path(path), ec);
    return !ec && result;
}

bool is_directory(const std::string& path) {
    std::error_code ec;
    const bool result = std::filesystem::is_directory(to_path(path), ec);
    return !ec && result;
}

bool read_text_file(const std::string& path, std::string& out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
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
    std::ifstream in(path, std::ios::binary);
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
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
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
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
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
    const std::filesystem::path p = to_path(path);
    if (p.is_absolute() || base_dir.empty()) {
        return p.lexically_normal().generic_string();
    }
    return (to_path(base_dir) / p).lexically_normal().generic_string();
}

std::string parent_directory(const std::string& path) {
    return to_path(path).parent_path().generic_string();
}

bool ensure_directory(const std::string& path, std::string* error) {
    if (path.empty()) {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(to_path(path), ec);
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
    return cwd.generic_string();
}

}  // namespace wach::fs
