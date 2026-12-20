#include "runtime/bios.hpp"

#include <cstring>
#include <fstream>

#include "platform/fs.hpp"

namespace wach {

bool Bios::load_bytes(std::span<const u8> data, std::string* error) {
    if (data.size() != kRomSize) {
        if (error != nullptr) {
            *error = "BIOS dump must be exactly " + std::to_string(kRomSize) + " bytes (512 KiB), got " +
                     std::to_string(data.size()) + " bytes";
        }
        return false;
    }
    rom_.assign(data.begin(), data.end());
    loaded_ = true;
    source_path_.clear();
    return true;
}

bool Bios::load_file(const std::string& path, std::string* error) {
    std::ifstream in(fs::path_from_utf8(path), std::ios::binary);
    if (!in) {
        if (error != nullptr) {
            *error = "cannot open BIOS file: " + path;
        }
        return false;
    }
    std::vector<u8> data(kRomSize);
    in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    const std::streamsize got = in.gcount();
    if (got != static_cast<std::streamsize>(kRomSize)) {
        if (error != nullptr) {
            *error = "BIOS dump must be exactly " + std::to_string(kRomSize) +
                     " bytes (512 KiB); read " + std::to_string(got) + " bytes from " + path;
        }
        return false;
    }
    // Reject files larger than 512 KiB instead of silently truncating them.
    char extra = 0;
    if (in.read(&extra, 1)) {
        if (error != nullptr) {
            *error = "BIOS dump is larger than " + std::to_string(kRomSize) + " bytes: " + path;
        }
        return false;
    }
    rom_ = std::move(data);
    loaded_ = true;
    source_path_ = path;
    return true;
}

void Bios::clear() {
    rom_.clear();
    loaded_ = false;
    source_path_.clear();
}

bool Bios::looks_like_saturn_ipl() const {
    static constexpr char kSignature[] = "SEGA SEGASATURN ";
    return loaded_ && rom_.size() >= kSignatureLength &&
           std::memcmp(rom_.data(), kSignature, kSignatureLength) == 0;
}

u32 Bios::read(u32 offset, AccessSize size) {
    if (!loaded_) {
        return 0;
    }
    const std::size_t n = static_cast<std::size_t>(size);
    u32 value = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t index = (static_cast<std::size_t>(offset) + i) & (rom_.size() - 1u);
        value = (value << 8) | rom_[index];
    }
    return value;
}

void Bios::write(u32, u32, AccessSize) {
    // Boot ROM is read-only; writes are ignored.
}

}  // namespace wach
