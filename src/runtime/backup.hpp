// backup.hpp - 32 KiB battery-backed backup RAM at 0x00180000.
//
// The backup RAM image format (save file directory inside the 32 KiB) is
// TODO(re); M0 provides the raw 32 KiB storage and local file load/save.
#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Backup final : public MmioDevice {
public:
    static constexpr std::size_t kSize = addr::BACKUP_SIZE;  // 32 KiB

    Backup();

    // Raw 32 KiB image <-> local file (in paths.saves_dir, never committed).
    bool load_file(const std::string& path, std::string* error = nullptr);
    bool save_file(const std::string& path, std::string* error = nullptr) const;

    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;
    // Battery-backed contents survive a soft reset; only dirty tracking resets.
    void reset() override {}

    void clear();  // zeroes the whole backup RAM and marks it dirty
    bool dirty() const { return dirty_; }
    void clear_dirty() { dirty_ = false; }
    bool loaded_from_file() const { return loaded_; }

    std::span<u8> bytes() { return data_; }
    std::span<const u8> bytes() const { return data_; }

private:
    std::vector<u8> data_;
    bool dirty_ = false;
    bool loaded_ = false;
};

}  // namespace wach
