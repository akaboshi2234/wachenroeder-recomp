// aot_helpers.hpp - small inline helpers shared by locally generated SH-2
// basic blocks (see tools/recomp/lift.py and src/runtime/recomp.hpp).
//
// Generated block sources are NEVER part of the repository: the launcher
// emits them from the user's own disc into a local cache and compiles them
// into the runtime. The helpers here keep the emitted C++ readable while
// routing memory traffic through Sh2::aot_* (on-chip registers + bus).
#pragma once

#include <limits>

#include "runtime/bus.hpp"
#include "runtime/recomp.hpp"
#include "runtime/sh2.hpp"

namespace wach::aot {

// Same signed-overflow tests as the reference interpreter (sh2.cpp).
inline bool add_overflow(u32 a, u32 b, u32 result) {
    return ((~(a ^ b)) & (a ^ result) & 0x80000000u) != 0;
}
inline bool sub_overflow(u32 a, u32 b, u32 result) {
    return ((a ^ b) & (a ^ result) & 0x80000000u) != 0;
}

inline u8 read8(Sh2& cpu, Bus& bus, u32 address) { return cpu.aot_read8(bus, address); }
inline u16 read16(Sh2& cpu, Bus& bus, u32 address) { return cpu.aot_read16(bus, address); }
inline u32 read32(Sh2& cpu, Bus& bus, u32 address) { return cpu.aot_read32(bus, address); }
inline void write8(Sh2& cpu, Bus& bus, u32 address, u8 value) { cpu.aot_write8(bus, address, value); }
inline void write16(Sh2& cpu, Bus& bus, u32 address, u16 value) { cpu.aot_write16(bus, address, value); }
inline void write32(Sh2& cpu, Bus& bus, u32 address, u32 value) { cpu.aot_write32(bus, address, value); }

// Zero/sign extend helpers for MOV.B / MOV.W loads.
inline u32 load_s8(u8 value) { return static_cast<u32>(static_cast<i32>(static_cast<i8>(value))); }
inline u32 load_s16(u16 value) { return static_cast<u32>(static_cast<i32>(static_cast<i16>(value))); }

}  // namespace wach::aot
