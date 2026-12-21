// device.hpp - memory-mapped device interface and a byte-addressable register file.
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

#include "runtime/types.hpp"

namespace wach {

// Access width of a bus cycle. SH-2 longword cycles towards 16-bit B-bus
// devices are split into two word cycles by the bus (see bus.cpp).
enum class AccessSize : u8 { Byte = 1, Word = 2, Long = 4 };

// Base class for everything the bus dispatches to in an MMIO window.
class MmioDevice {
public:
    virtual ~MmioDevice() = default;
    // *offset* is relative to the window base registered with the bus and is
    // already canonicalised. Implementations mask it to their mirrored size.
    virtual u32 read(u32 offset, AccessSize size) = 0;
    virtual void write(u32 offset, u32 value, AccessSize size) = 0;
    virtual void reset() {}
};

// Powers-of-two-sized register block with big-endian byte order and mirroring.
// Stubs store bytes so that the bus behaves predictably during M0/M1 bring-up;
// real register semantics are implemented per device as they are reversed.
class RegisterFile {
    friend class StateArchive;
public:
    explicit RegisterFile(std::size_t bytes) : bytes_(bytes, 0) {}

    u32 read(u32 offset, AccessSize size) const {
        const std::size_t n = static_cast<std::size_t>(size);
        u32 value = 0;
        for (std::size_t i = 0; i < n; ++i) {
            value = (value << 8) | bytes_[index(offset + static_cast<u32>(i))];
        }
        return value;
    }

    void write(u32 offset, u32 value, AccessSize size) {
        const std::size_t n = static_cast<std::size_t>(size);
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t shift = 8u * (n - 1u - i);
            bytes_[index(offset + static_cast<u32>(i))] = static_cast<u8>((value >> shift) & 0xFFu);
        }
    }

    void clear() { std::fill(bytes_.begin(), bytes_.end(), static_cast<u8>(0)); }
    std::size_t size() const { return bytes_.size(); }
    const std::vector<u8>& bytes() const { return bytes_; }

private:
    std::size_t index(u32 offset) const {
        // Blocks are mirrored over their declared size; most are powers of
        // two, but VDP1's register file is 24 bytes so use modulo rather than
        // a power-of-two mask.
        return bytes_.empty() ? 0u : (static_cast<std::size_t>(offset) % bytes_.size());
    }

    std::vector<u8> bytes_;
};

}  // namespace wach
