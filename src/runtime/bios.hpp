// bios.hpp - optional user-supplied Saturn IPL boot ROM (512 KiB).
//
// BYOA: this project never ships a BIOS. The ROM is read from a path supplied
// by the user in config.toml / --bios. Clean-room HLE boot is TODO(M1).
#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Bios final : public MmioDevice {
public:
    static constexpr std::size_t kRomSize = addr::BIOS_SIZE;  // 512 KiB
    static constexpr std::size_t kSignatureLength = 16;

    // Reads exactly 512 KiB from *path*. Fails with a descriptive error when
    // the file is missing, unreadable or has the wrong size.
    bool load_file(const std::string& path, std::string* error = nullptr);
    bool load_bytes(std::span<const u8> data, std::string* error = nullptr);
    void clear();

    bool loaded() const { return loaded_; }
    // True when the dump starts with the standard "SEGA SEGASATURN " signature.
    bool looks_like_saturn_ipl() const;
    const std::string& source_path() const { return source_path_; }

    // MmioDevice: reads return the masked ROM bytes (0 when no BIOS is loaded);
    // writes are ignored because the IPL is read-only.
    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;
    void reset() override {}

private:
    std::vector<u8> rom_;
    bool loaded_ = false;
    std::string source_path_;
};

}  // namespace wach
