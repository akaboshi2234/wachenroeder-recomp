// types.hpp - shared primitive types, Saturn address map and clock constants.
//
// Hardware facts below come from public Saturn documentation and community
// reference notes (see docs/credits.md, docs/architecture.md §2 and
// docs/re-notes.md). Items marked TODO(hw)/TODO(re) are not yet pinned.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wach {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

// ---------------------------------------------------------------------------
// CPU roles (used by the block registry and verification traces)
// ---------------------------------------------------------------------------
enum class CpuRole : u8 {
    Master = 0,
    Slave = 1,
    M68k = 2,
};

constexpr std::string_view cpu_role_name(CpuRole role) {
    switch (role) {
        case CpuRole::Master: return "master";
        case CpuRole::Slave: return "slave";
        case CpuRole::M68k: return "m68k";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// Saturn physical address map (SH-2 view; bits 31-29 are cache attributes)
// ---------------------------------------------------------------------------
namespace addr {

// A-bus
inline constexpr u32 BIOS_BASE = 0x00000000u;
inline constexpr u32 BIOS_SIZE = 0x00080000u;  // 512 KiB boot ROM

inline constexpr u32 SMPC_BASE = 0x00100000u;
inline constexpr u32 SMPC_WINDOW_SIZE = 0x00080000u;  // 0x00100000-0x0017FFFF (128 B mirrored)
inline constexpr u32 SMPC_REG_BYTES = 0x00000080u;

inline constexpr u32 BACKUP_BASE = 0x00180000u;
inline constexpr u32 BACKUP_SIZE = 0x00008000u;  // 32 KiB battery-backed RAM

inline constexpr u32 WRAM_L_BASE = 0x00200000u;
inline constexpr u32 WRAM_L_SIZE = 0x00100000u;  // 1 MiB low work RAM
// TODO(hw): confirm mirroring at 0x00300000-0x003FFFFF against an emulator.
inline constexpr u32 WRAM_L_END = 0x002FFFFFu;

// B-bus / A-bus CS2
inline constexpr u32 A_BUS_CS2_BASE = 0x05800000u;
inline constexpr u32 A_BUS_CS2_SIZE = 0x00100000u;  // 0x05800000-0x058FFFFF
// CD block registers live at 0x05890000 and its data ports at 0x05818000 /
// 0x05898000 inside the 1 MiB A-bus CS2 window (cache-through 0x258xxxxx).
inline constexpr u32 CD_BLOCK_BASE = 0x05800000u;
inline constexpr u32 CD_BLOCK_SIZE = 0x00100000u;

inline constexpr u32 SOUND_RAM_BASE = 0x05A00000u;
inline constexpr u32 SOUND_RAM_SIZE = 0x00080000u;  // 512 KiB (68EC000 + SCSP)

inline constexpr u32 SCSP_BASE = 0x05B00000u;
inline constexpr u32 SCSP_WINDOW_SIZE = 0x00100000u;  // 0x05B00000-0x05BFFFFF
inline constexpr u32 SCSP_REG_BYTES = 0x00001000u;    // 4 KiB mirrored

inline constexpr u32 VDP1_VRAM_BASE = 0x05C00000u;
inline constexpr u32 VDP1_VRAM_SIZE = 0x00080000u;  // 512 KiB

inline constexpr u32 VDP1_FB_BASE = 0x05C80000u;
inline constexpr u32 VDP1_FB_SIZE = 0x00040000u;         // 256 KiB backing draw buffer
inline constexpr u32 VDP1_FB_WINDOW_SIZE = 0x00080000u;  // SH-2 window 0x05C80000-0x05CFFFFF (mirrored)

inline constexpr u32 VDP1_REGS_BASE = 0x05D00000u;
inline constexpr u32 VDP1_REGS_WINDOW_SIZE = 0x00080000u;  // 0x05D00000-0x05D7FFFF
inline constexpr u32 VDP1_REG_BYTES = 0x00000018u;         // 24 bytes

inline constexpr u32 VDP2_VRAM_BASE = 0x05E00000u;
inline constexpr u32 VDP2_VRAM_SIZE = 0x00080000u;          // 512 KiB populated
inline constexpr u32 VDP2_VRAM_WINDOW_SIZE = 0x00100000u;  // 1 MiB SH-2 window (mirrored)

inline constexpr u32 VDP2_CRAM_BASE = 0x05F00000u;
inline constexpr u32 VDP2_CRAM_SIZE = 0x00001000u;  // 4 KiB

inline constexpr u32 VDP2_REGS_BASE = 0x05F80000u;
inline constexpr u32 VDP2_REGS_WINDOW_SIZE = 0x00040000u;  // 0x05F80000-0x05FBFFFF
inline constexpr u32 VDP2_REG_BYTES = 0x00000200u;         // 512 bytes

inline constexpr u32 SCU_BASE = 0x05FE0000u;
inline constexpr u32 SCU_WINDOW_SIZE = 0x00010000u;  // 0x05FE0000-0x05FEFFFF
inline constexpr u32 SCU_REG_BYTES = 0x00000100u;    // 256 bytes

inline constexpr u32 WRAM_H_BASE = 0x06000000u;
inline constexpr u32 WRAM_H_SIZE = 0x00100000u;  // 1 MiB mirrored x32
inline constexpr u32 WRAM_H_END = 0x07FFFFFFu;

// Cache-through bit (add 0x20000000 to a physical device address).
inline constexpr u32 CACHE_THROUGH_BIT = 0x20000000u;

// Canonical physical address: the SH-2 uses bits 31-29 for cache control,
// so the Saturn address space repeats every 512 MiB (A28..A0). On-chip SH-2
// registers (0xFFFFFE00+) are intercepted by the CPU core before the bus.
inline constexpr u32 canonical(u32 address) { return address & 0x1FFFFFFFu; }

}  // namespace addr

// ---------------------------------------------------------------------------
// Clocks (SaturnRecomp HARDWARE.md; NTSC)
// ---------------------------------------------------------------------------
namespace clocks {
inline constexpr u32 MASTER_CLOCK_NTSC_HZ = 53693175u;
// SH-2 core clocks in the two video modes (SMPC CKCHG320 / CKCHG352).
inline constexpr u32 SH2_CLOCK_320_HZ = 26874100u;  // 26.8741 MHz
inline constexpr u32 SH2_CLOCK_352_HZ = 28636360u;  // 28.63636 MHz
}  // namespace clocks

// ---------------------------------------------------------------------------
// Explicit big-endian helpers (SH-2 and MC68000 are big-endian on Saturn)
// ---------------------------------------------------------------------------
namespace endian {

inline constexpr u16 swap16(u16 value) {
    return static_cast<u16>((value >> 8) | (value << 8));
}

inline constexpr u32 swap32(u32 value) {
    return ((value & 0x000000FFu) << 24) | ((value & 0x0000FF00u) << 8) |
           ((value & 0x00FF0000u) >> 8) | ((value & 0xFF000000u) >> 24);
}

inline constexpr u16 load_be16(const u8* p) {
    return static_cast<u16>((static_cast<u16>(p[0]) << 8) | static_cast<u16>(p[1]));
}

inline constexpr u32 load_be32(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

inline constexpr void store_be16(u8* p, u16 value) {
    p[0] = static_cast<u8>(value >> 8);
    p[1] = static_cast<u8>(value & 0xFFu);
}

inline constexpr void store_be32(u8* p, u32 value) {
    p[0] = static_cast<u8>(value >> 24);
    p[1] = static_cast<u8>((value >> 16) & 0xFFu);
    p[2] = static_cast<u8>((value >> 8) & 0xFFu);
    p[3] = static_cast<u8>(value & 0xFFu);
}

}  // namespace endian

}  // namespace wach
