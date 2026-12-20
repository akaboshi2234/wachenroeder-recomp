// bus.hpp - Saturn memory bus: address canonicalisation, RAM/VRAM storage, MMIO dispatch.
//
// M0 scope: storage regions and register-window dispatch. Bus-cycle accuracy
// (wait states, B-bus longword splitting side effects, cache-through semantics)
// is TODO(M1/M3).
#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Bus {
public:
    Bus();
    Bus(const Bus&) = delete;
    Bus& operator=(const Bus&) = delete;
    Bus(Bus&&) = delete;
    Bus& operator=(Bus&&) = delete;

    // Clears all storage and unmapped-access counters. Devices are reset by
    // their owner (System) so register resets stay explicit.
    void reset();

    // Registers an MMIO window. *device* must outlive the bus registration.
    void attach(u32 base, u32 window_size, MmioDevice* device);
    void detach_all();

    // SH-2 view. Address bits 31-29 (cache attributes) are ignored except for
    // device selection; canonical physical address = address & 0x07FFFFFF.
    u8 read8(u32 address);
    u16 read16(u32 address);
    u32 read32(u32 address);
    void write8(u32 address, u8 value);
    void write16(u32 address, u16 value);
    void write32(u32 address, u32 value);

    // Byte-wise helpers for debuggers, tests and future DMA fallback.
    void read_bytes(u32 address, std::span<u8> out);
    void write_bytes(u32 address, std::span<const u8> in);

    // Direct storage views (used by VDP1/VDP2/SCSP/68k/M68k wiring and hashing).
    std::span<u8> wram_l() { return wram_l_; }
    std::span<u8> wram_h() { return wram_h_; }
    std::span<u8> sound_ram() { return sound_ram_; }
    std::span<u8> vdp1_vram() { return vdp1_vram_; }
    std::span<u8> vdp1_fb() { return vdp1_fb_; }
    std::span<u8> vdp2_vram() { return vdp2_vram_; }
    std::span<u8> cram() { return cram_; }

    std::span<const u8> wram_l() const { return wram_l_; }
    std::span<const u8> wram_h() const { return wram_h_; }
    std::span<const u8> sound_ram() const { return sound_ram_; }
    std::span<const u8> vdp1_vram() const { return vdp1_vram_; }
    std::span<const u8> vdp1_fb() const { return vdp1_fb_; }
    std::span<const u8> vdp2_vram() const { return vdp2_vram_; }
    std::span<const u8> cram() const { return cram_; }

    // Diagnostics for unmapped accesses (deterministic counters, no logging).
    u64 unmapped_reads() const { return unmapped_reads_; }
    u64 unmapped_writes() const { return unmapped_writes_; }
    u32 last_unmapped_address() const { return last_unmapped_; }

    // Optional debug/IO-trace hook (called for every bus read/write, after the
    // access completes; *value* is the value read or written). Raw address.
    using AccessHook = void (*)(void* context, bool is_write, u32 address, u32 size, u32 value);
    void set_access_hook(AccessHook hook, void* context = nullptr) {
        access_hook_ = hook;
        access_hook_context_ = context;
    }

    // Optional storage-write observer: invoked after any write that lands in
    // WRAM-H storage, with the offset into the 1 MiB backing store and the
    // written byte count. Used by the recompiled-code path to detect
    // self-modifying code and invalidate stale AOT blocks.
    using WramHWriteHook = void (*)(void* context, u32 offset, u32 size);
    void set_wram_h_write_hook(WramHWriteHook hook, void* context = nullptr) {
        wram_h_write_hook_ = hook;
        wram_h_write_hook_context_ = context;
    }

private:
    struct StorageWindow {
        u32 base;
        u32 size;       // address window size (may be larger than the RAM, e.g. WRAM-H)
        bool mirrored;  // mask offsets to the backing store size
        std::vector<u8>* bytes;
    };

    struct Region {
        u32 base;
        u32 size;
        MmioDevice* device;
    };

    bool read_storage(u32 physical, std::size_t n, u32& out) const;
    bool write_storage(u32 physical, std::size_t n, u32 value);
    MmioDevice* find_device(u32 physical, u32& offset) const;

    std::vector<u8> wram_l_;
    std::vector<u8> wram_h_;
    std::vector<u8> sound_ram_;
    std::vector<u8> vdp1_vram_;
    std::vector<u8> vdp1_fb_;
    std::vector<u8> vdp2_vram_;
    std::vector<u8> cram_;

    std::vector<StorageWindow> storage_;
    std::vector<Region> regions_;

    u64 unmapped_reads_ = 0;
    u64 unmapped_writes_ = 0;
    u32 last_unmapped_ = 0;
    AccessHook access_hook_ = nullptr;
    void* access_hook_context_ = nullptr;
    WramHWriteHook wram_h_write_hook_ = nullptr;
    void* wram_h_write_hook_context_ = nullptr;

    void notify_wram_h_write(u32 physical, u32 size);
};

}  // namespace wach
