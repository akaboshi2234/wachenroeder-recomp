#pragma once
#include "runtime/bus.hpp"
#include <vector>

namespace wach {
// HLE-only packed directory, not a physical Saturn block chain. Never modify
// an unknown image. Two reserved blocks, then 36-byte entries + payloads.
inline u32 bup_store(Bus& bus, u32 op, u32 device, u32 arg, u32 buffer, u32 limit) {
    if (device != 0) return 1;
    constexpr u32 base = addr::BACKUP_BASE, end = base + addr::BACKUP_SIZE;
    constexpr u32 magic = 0x57425031; // WBP1
    constexpr u32 first = base + 128;
    const auto id = bus.read32(base);
    if (id != 0 && id != magic) return 2;
    struct Entry { u32 ptr, size, blocks; bool matches; };
    std::vector<Entry> entries;
    u32 used = 0, ptr = first;
    const auto count = bus.read32(base + 4);
    for (u32 n = 0; n < count; ++n) {
        if (id != magic || end - ptr < 36) return 2;
        const u32 size = bus.read32(ptr + 28);
        if (size > end - ptr - 36) return 2;
        const u32 blocks = (size + 30 + 57) / 58;
        used += blocks;
        if (used > 510) return 2;
        bool match = op != 12;
        for (u32 i = 0; match && i < 11; ++i) {
            const u8 ch = bus.read8(arg + i);
            if (op == 28 && ch == '*') break;
            match = ch == bus.read8(ptr + i);
            if (!ch) break;
        }
        entries.push_back({ptr, size, blocks, match});
        ptr += blocks * 64;
    }
    if (op == 12) {
        const u32 free = 510 - used;
        bus.write32(buffer, addr::BACKUP_SIZE);
        bus.write32(buffer + 4, 512);
        bus.write32(buffer + 8, 64);
        bus.write32(buffer + 12, free ? free * 58 - 30 : 0);
        bus.write32(buffer + 16, free);
        bus.write32(buffer + 20, arg <= addr::BACKUP_SIZE ? free / ((arg + 87) / 58) : 0);
        return 0;
    }
    u32 matches = 0;
    for (const auto& e : entries) {
        if (!e.matches) continue;
        if (op == 28) {
            if (matches < buffer) {
                for (u32 i = 0; i < 36; ++i) bus.write8(limit + matches * 36 + i, bus.read8(e.ptr + i));
            }
            ++matches;
            continue;
        }
        if (op == 20 || op == 32) {
            for (u32 i = 0; i < e.size; ++i) {
                const auto byte = bus.read8(e.ptr + 36 + i);
                if (op == 20) bus.write8(buffer + i, byte);
                else if (bus.read8(buffer + i) != byte) return 7;
            }
            return 0;
        }
        if (op == 16 && limit) return 6;
        used -= e.blocks;
        ++matches;
    }
    if (op == 28) return matches > buffer ? 0u - matches : matches;
    if (op != 16 && (op != 24 || !matches)) return 5;
    const u32 size = op == 16 ? bus.read32(arg + 28) : 0;
    if (size > addr::BACKUP_SIZE) return 4;
    const u32 blocks = (size + 87) / 58;
    if (op == 16 && used + blocks > 510) return 4;
    if (!id) {
        for (u32 i = base; i < end; ++i) if (bus.read8(i)) return 2;
    }
    ptr = first;
    for (const auto& e : entries) {
        if (e.matches) continue;
        if (ptr != e.ptr) {
            for (u32 i = 0; i < e.blocks * 64; ++i) bus.write8(ptr + i, bus.read8(e.ptr + i));
        }
        ptr += e.blocks * 64;
    }
    if (op == 16) {
        for (u32 i = 0; i < 32; ++i) bus.write8(ptr + i, bus.read8(arg + i));
        bus.write16(ptr + 32, static_cast<u16>(blocks));
        bus.write16(ptr + 34, 0);
        for (u32 i = 0; i < size; ++i) bus.write8(ptr + 36 + i, bus.read8(buffer + i));
        ptr += blocks * 64;
    }
    for (; ptr < end; ++ptr) bus.write8(ptr, 0);
    bus.write32(base, magic);
    bus.write32(base + 4, count - matches + (op == 16 ? 1u : 0u));
    return 0;
}
} // namespace wach
