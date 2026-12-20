#include "runtime/bus.hpp"

#include <algorithm>

namespace wach {

Bus::Bus()
    : wram_l_(addr::WRAM_L_SIZE, 0),
      wram_h_(addr::WRAM_H_SIZE, 0),
      sound_ram_(addr::SOUND_RAM_SIZE, 0),
      vdp1_vram_(addr::VDP1_VRAM_SIZE, 0),
      vdp1_fb_(addr::VDP1_FB_SIZE, 0),
      vdp2_vram_(addr::VDP2_VRAM_SIZE, 0),
      cram_(addr::VDP2_CRAM_SIZE, 0) {
    // WRAM-L: 1 MiB at 0x00200000-0x002FFFFF.
    storage_.push_back({addr::WRAM_L_BASE, addr::WRAM_L_SIZE, false, &wram_l_});
    // WRAM-H: 1 MiB mirrored across 0x06000000-0x07FFFFFF.
    storage_.push_back(
        {addr::WRAM_H_BASE, addr::WRAM_H_END - addr::WRAM_H_BASE + 1u, true, &wram_h_});
    // Sound RAM: 512 KiB.
    storage_.push_back({addr::SOUND_RAM_BASE, addr::SOUND_RAM_SIZE, false, &sound_ram_});
    // VDP1 VRAM and framebuffer draw window.
    storage_.push_back({addr::VDP1_VRAM_BASE, addr::VDP1_VRAM_SIZE, false, &vdp1_vram_});
    storage_.push_back({addr::VDP1_FB_BASE, addr::VDP1_FB_WINDOW_SIZE, true, &vdp1_fb_});
    // VDP2 VRAM: 512 KiB backing exposed through a 1 MiB SH-2 window
    // (0x05E00000-0x05EFFFFF) with mirroring, matching Yabause's 0x7FFFF mask.
    // CRAM: 4 KiB mirrored across the 0x05F00000-0x05F7FFFF window.
    storage_.push_back({addr::VDP2_VRAM_BASE, addr::VDP2_VRAM_WINDOW_SIZE, true, &vdp2_vram_});
    storage_.push_back({addr::VDP2_CRAM_BASE, 0x00080000u, true, &cram_});
}

void Bus::reset() {
    std::fill(wram_l_.begin(), wram_l_.end(), static_cast<u8>(0));
    std::fill(wram_h_.begin(), wram_h_.end(), static_cast<u8>(0));
    std::fill(sound_ram_.begin(), sound_ram_.end(), static_cast<u8>(0));
    std::fill(vdp1_vram_.begin(), vdp1_vram_.end(), static_cast<u8>(0));
    std::fill(vdp1_fb_.begin(), vdp1_fb_.end(), static_cast<u8>(0));
    std::fill(vdp2_vram_.begin(), vdp2_vram_.end(), static_cast<u8>(0));
    std::fill(cram_.begin(), cram_.end(), static_cast<u8>(0));
    unmapped_reads_ = 0;
    unmapped_writes_ = 0;
    last_unmapped_ = 0;
}

void Bus::attach(u32 base, u32 window_size, MmioDevice* device) {
    if (device == nullptr || window_size == 0) {
        return;
    }
    for (Region& region : regions_) {
        if (region.base == base && region.size == window_size) {
            region.device = device;
            return;
        }
    }
    regions_.push_back({base, window_size, device});
}

void Bus::detach_all() { regions_.clear(); }

bool Bus::read_storage(u32 physical, std::size_t n, u32& out) const {
    for (const StorageWindow& window : storage_) {
        if (physical < window.base) {
            continue;
        }
        const u32 relative = physical - window.base;
        if (relative >= window.size) {
            continue;
        }
        const std::size_t bytes_size = window.bytes->size();
        if (!window.mirrored && static_cast<std::size_t>(relative) + n > bytes_size) {
            // Access runs past the end of a non-mirrored RAM: treat as unmapped.
            return false;
        }
        u32 value = 0;
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t index = static_cast<std::size_t>(relative) + i;
            if (window.mirrored) {
                index &= (bytes_size - 1u);
            }
            value = (value << 8) | (*window.bytes)[index];
        }
        out = value;
        return true;
    }
    return false;
}

bool Bus::write_storage(u32 physical, std::size_t n, u32 value) {
    for (const StorageWindow& window : storage_) {
        if (physical < window.base) {
            continue;
        }
        const u32 relative = physical - window.base;
        if (relative >= window.size) {
            continue;
        }
        const std::size_t bytes_size = window.bytes->size();
        if (!window.mirrored && static_cast<std::size_t>(relative) + n > bytes_size) {
            return false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t shift = 8u * (n - 1u - i);
            std::size_t index = static_cast<std::size_t>(relative) + i;
            if (window.mirrored) {
                index &= (bytes_size - 1u);
            }
            (*window.bytes)[index] = static_cast<u8>((value >> shift) & 0xFFu);
        }
        return true;
    }
    return false;
}

MmioDevice* Bus::find_device(u32 physical, u32& offset) const {
    for (const Region& region : regions_) {
        if (physical < region.base) {
            continue;
        }
        const u32 relative = physical - region.base;
        if (relative < region.size) {
            offset = relative;
            return region.device;
        }
    }
    return nullptr;
}

void Bus::notify_wram_h_write(u32 physical, u32 size) {
    if (wram_h_write_hook_ != nullptr && physical >= addr::WRAM_H_BASE && physical <= addr::WRAM_H_END) {
        const u32 offset = (physical - addr::WRAM_H_BASE) & (addr::WRAM_H_SIZE - 1u);
        wram_h_write_hook_(wram_h_write_hook_context_, offset, size);
    }
}

u8 Bus::read8(u32 address) {
    const u32 physical = addr::canonical(address);
    u32 value = 0;
    u8 result = 0;
    if (read_storage(physical, 1, value)) {
        result = static_cast<u8>(value);
    } else {
        u32 offset = 0;
        if (MmioDevice* device = find_device(physical, offset)) {
            result = static_cast<u8>(device->read(offset, AccessSize::Byte) & 0xFFu);
        } else {
            ++unmapped_reads_;
            last_unmapped_ = physical;
        }
    }
    if (access_hook_ != nullptr) access_hook_(access_hook_context_, false, address, 1, result);
    return result;
}

u16 Bus::read16(u32 address) {
    const u32 physical = addr::canonical(address);
    u32 value = 0;
    u16 result = 0;
    if (read_storage(physical, 2, value)) {
        result = static_cast<u16>(value);
    } else {
        u32 offset = 0;
        if (MmioDevice* device = find_device(physical, offset)) {
            result = static_cast<u16>(device->read(offset, AccessSize::Word) & 0xFFFFu);
        } else {
            ++unmapped_reads_;
            last_unmapped_ = physical;
        }
    }
    if (access_hook_ != nullptr) access_hook_(access_hook_context_, false, address, 2, result);
    return result;
}

u32 Bus::read32(u32 address) {
    const u32 physical = addr::canonical(address);
    u32 value = 0;
    u32 result = 0;
    if (read_storage(physical, 4, value)) {
        result = value;
    } else {
        u32 offset = 0;
        if (MmioDevice* device = find_device(physical, offset)) {
            // Devices receive the full access size and decide whether the
            // hardware would split it into narrower bus cycles.
            result = device->read(offset, AccessSize::Long);
        } else {
            ++unmapped_reads_;
            last_unmapped_ = physical;
        }
    }
    if (access_hook_ != nullptr) access_hook_(access_hook_context_, false, address, 4, result);
    return result;
}

void Bus::write8(u32 address, u8 value) {
    const u32 physical = addr::canonical(address);
    if (write_storage(physical, 1, value)) {
        notify_wram_h_write(physical, 1);
    } else {
        u32 offset = 0;
        if (MmioDevice* device = find_device(physical, offset)) {
            device->write(offset, value, AccessSize::Byte);
        } else {
            ++unmapped_writes_;
            last_unmapped_ = physical;
        }
    }
    if (access_hook_ != nullptr) access_hook_(access_hook_context_, true, address, 1, value);
}

void Bus::write16(u32 address, u16 value) {
    const u32 physical = addr::canonical(address);
    if (write_storage(physical, 2, value)) {
        notify_wram_h_write(physical, 2);
    } else {
        u32 offset = 0;
        if (MmioDevice* device = find_device(physical, offset)) {
            device->write(offset, value, AccessSize::Word);
        } else {
            ++unmapped_writes_;
            last_unmapped_ = physical;
        }
    }
    if (access_hook_ != nullptr) access_hook_(access_hook_context_, true, address, 2, value);
}

void Bus::write32(u32 address, u32 value) {
    const u32 physical = addr::canonical(address);
    if (write_storage(physical, 4, value)) {
        notify_wram_h_write(physical, 4);
    } else {
        u32 offset = 0;
        if (MmioDevice* device = find_device(physical, offset)) {
            device->write(offset, value, AccessSize::Long);
        } else {
            ++unmapped_writes_;
            last_unmapped_ = physical;
        }
    }
    if (access_hook_ != nullptr) access_hook_(access_hook_context_, true, address, 4, value);
}

void Bus::read_bytes(u32 address, std::span<u8> out) {
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = read8(address + static_cast<u32>(i));
    }
}

void Bus::write_bytes(u32 address, std::span<const u8> in) {
    for (std::size_t i = 0; i < in.size(); ++i) {
        write8(address + static_cast<u32>(i), in[i]);
    }
}

}  // namespace wach
