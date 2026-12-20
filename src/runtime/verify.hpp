// verify.hpp - deterministic state hashing and checkpoint traces (M0 format, M2 harness).
//
// Checkpoint JSONL format (one object per line, mirrors tools/recomp/verify_trace.py):
//   {"frame": 120, "hashes": {"master": "<16 hex digits>", "slave": "...",
//                             "wram_h": "...", "vram": "...", "cram": "...", "sound_ram": "..."}}
//
// Hashes are 64-bit FNV-1a. Every field is emitted in a fixed order so two runs
// (and the Python comparison tooling) see byte-identical trace files.
#pragma once

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "runtime/types.hpp"

namespace wach::verify {

inline constexpr u64 kFnvOffsetBasis = 14695981039346656037ull;
inline constexpr u64 kFnvPrime = 1099511628211ull;

constexpr u64 fnv1a64_update(u64 hash, std::span<const u8> data) {
    for (u8 byte : data) {
        hash ^= static_cast<u64>(byte);
        hash *= kFnvPrime;
    }
    return hash;
}

constexpr u64 fnv1a64_update_u32(u64 hash, u32 value) {
    const u8 bytes[4] = {
        static_cast<u8>((value >> 24) & 0xFFu),
        static_cast<u8>((value >> 16) & 0xFFu),
        static_cast<u8>((value >> 8) & 0xFFu),
        static_cast<u8>(value & 0xFFu),
    };
    return fnv1a64_update(hash, std::span<const u8>(bytes, 4));
}

constexpr u64 fnv1a64_update_u16(u64 hash, u16 value) {
    const u8 bytes[2] = {
        static_cast<u8>((value >> 8) & 0xFFu),
        static_cast<u8>(value & 0xFFu),
    };
    return fnv1a64_update(hash, std::span<const u8>(bytes, 2));
}

inline u64 fnv1a64(std::span<const u8> data) {
    return fnv1a64_update(kFnvOffsetBasis, data);
}

// Lower-case hex, zero padded to 16 digits (matches the trace format).
inline std::string hex64(u64 value) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kDigits[value & 0xFu];
        value >>= 4;
    }
    return out;
}

struct Checkpoint {
    u32 frame = 0;
    // Ordered (name, hash) pairs; written in this exact order.
    std::vector<std::pair<std::string, u64>> hashes;
};

// Serialises one checkpoint as a single JSONL line (no trailing newline).
inline std::string format_checkpoint(const Checkpoint& checkpoint) {
    std::string line = "{\"frame\":";
    line += std::to_string(checkpoint.frame);
    line += ",\"hashes\":{";
    for (std::size_t i = 0; i < checkpoint.hashes.size(); ++i) {
        if (i != 0) {
            line += ',';
        }
        line += '"';
        line += checkpoint.hashes[i].first;  // field names are fixed ASCII identifiers
        line += "\":\"";
        line += hex64(checkpoint.hashes[i].second);
        line += '"';
    }
    line += "}}";
    return line;
}

// One JSONL checkpoint per completed frame.
class TraceWriter {
public:
    explicit TraceWriter(std::ostream& out) : out_(&out) {}

    void write(const Checkpoint& checkpoint) {
        (*out_) << format_checkpoint(checkpoint) << '\n';
        ++written_;
    }

    std::size_t written() const { return written_; }

private:
    std::ostream* out_;
    std::size_t written_ = 0;
};

// Field names emitted by the runtime. Keep in sync with tools/recomp/verify_trace.py.
inline constexpr const char* kFieldMaster = "master";
inline constexpr const char* kFieldSlave = "slave";
inline constexpr const char* kFieldWramH = "wram_h";
inline constexpr const char* kFieldVram = "vram";
inline constexpr const char* kFieldCram = "cram";
inline constexpr const char* kFieldSoundRam = "sound_ram";

}  // namespace wach::verify
