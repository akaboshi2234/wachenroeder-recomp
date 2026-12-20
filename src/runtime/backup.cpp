#include "runtime/backup.hpp"

#include <algorithm>
#include <fstream>

#include "platform/fs.hpp"

namespace wach {

Backup::Backup() : data_(kSize, 0) {}

bool Backup::load_file(const std::string& path, std::string* error) {
    std::ifstream in(fs::path_from_utf8(path), std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "cannot open backup RAM image: " + path;
        }
        return false;
    }
    std::vector<u8> data(kSize);
    in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    const std::streamsize got = in.gcount();
    if (got != static_cast<std::streamsize>(kSize) || in.peek() != std::char_traits<char>::eof()) {
        if (error != nullptr) {
            *error = "backup RAM image must be exactly " + std::to_string(kSize) + " bytes, got " +
                     std::to_string(got) + " bytes: " + path;
        }
        return false;
    }
    data_ = std::move(data);
    dirty_ = false;
    loaded_ = true;
    return true;
}

bool Backup::save_file(const std::string& path, std::string* error) const {
    std::ofstream out(fs::path_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) {
            *error = "cannot write backup RAM image: " + path;
        }
        return false;
    }
    out.write(reinterpret_cast<const char*>(data_.data()), static_cast<std::streamsize>(data_.size()));
    out.close();
    if (!out) {
        if (error != nullptr) {
            *error = "failed while writing backup RAM image: " + path;
        }
        return false;
    }
    return true;
}

void Backup::clear() {
    std::fill(data_.begin(), data_.end(), static_cast<u8>(0));
    dirty_ = true;
}

u32 Backup::read(u32 offset, AccessSize size) {
    const std::size_t n = static_cast<std::size_t>(size);
    u32 value = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t index = (static_cast<std::size_t>(offset) + i) & (data_.size() - 1u);
        value = (value << 8) | data_[index];
    }
    return value;
}

void Backup::write(u32 offset, u32 value, AccessSize size) {
    const std::size_t n = static_cast<std::size_t>(size);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t shift = 8u * (n - 1u - i);
        const std::size_t index = (static_cast<std::size_t>(offset) + i) & (data_.size() - 1u);
        data_[index] = static_cast<u8>((value >> shift) & 0xFFu);
    }
    dirty_ = true;
}

}  // namespace wach
