#include "runtime/scu.hpp"

#include <algorithm>

#include "runtime/bus.hpp"
#include "runtime/sh2.hpp"

namespace wach {

namespace {

constexpr u32 reg_index(u32 offset) { return (offset & 0xFCu) >> 2; }

}  // namespace

const Scu::SlotInfo& Scu::slot_info(int source) {
    static constexpr SlotInfo kTable[kSourceCount] = {
        {0x40, 0x0F, 0x0001, 0x00000001u},  // VBlank IN
        {0x41, 0x0E, 0x0002, 0x00000002u},  // VBlank OUT
        {0x42, 0x0D, 0x0004, 0x00000004u},  // HBlank IN
        {0x43, 0x0C, 0x0008, 0x00000008u},  // Timer 0
        {0x44, 0x0B, 0x0010, 0x00000010u},  // Timer 1
        {0x45, 0x0A, 0x0020, 0x00000020u},  // SCU DSP end
        {0x46, 0x09, 0x0040, 0x00000040u},  // Sound request
        {0x47, 0x08, 0x0080, 0x00000080u},  // System manager (SMPC)
        {0x48, 0x08, 0x0100, 0x00000100u},  // Pad interrupt
        {0x49, 0x06, 0x0200, 0x00000200u},  // Level 2 DMA end
        {0x4A, 0x06, 0x0400, 0x00000400u},  // Level 1 DMA end
        {0x4B, 0x05, 0x0800, 0x00000800u},  // Level 0 DMA end
        {0x4C, 0x03, 0x1000, 0x00001000u},  // DMA illegal
        {0x4D, 0x02, 0x2000, 0x00002000u},  // Draw end (VDP1)
        {0x50, 0x07, 0x8000, 0x00010000u},  // External 0
        {0x51, 0x07, 0x8000, 0x00020000u},
        {0x52, 0x07, 0x8000, 0x00040000u},
        {0x53, 0x07, 0x8000, 0x00080000u},
        {0x54, 0x04, 0x8000, 0x00100000u},
        {0x55, 0x04, 0x8000, 0x00200000u},
        {0x56, 0x04, 0x8000, 0x00400000u},
        {0x57, 0x04, 0x8000, 0x00800000u},
        {0x58, 0x01, 0x8000, 0x01000000u},
        {0x59, 0x01, 0x8000, 0x02000000u},
        {0x5A, 0x01, 0x8000, 0x04000000u},
        {0x5B, 0x01, 0x8000, 0x08000000u},
        {0x5C, 0x01, 0x8000, 0x10000000u},
        {0x5D, 0x01, 0x8000, 0x20000000u},
        {0x5E, 0x01, 0x8000, 0x40000000u},
        {0x5F, 0x01, 0x8000, 0x80000000u},
    };
    if (source < 0) source = 0;
    if (source >= kSourceCount) source = kSourceCount - 1;
    return kTable[source];
}

Scu::Scu() { reset(); }

void Scu::reset() {
    regs_.fill(0);
    regs_[reg_index(0x0C)] = 0x101;  // D0AD
    regs_[reg_index(0x2C)] = 0x101;  // D1AD
    regs_[reg_index(0x4C)] = 0x101;  // D2AD
    regs_[reg_index(0x14)] = 0x7;    // D0MD
    regs_[reg_index(0x34)] = 0x7;    // D1MD
    regs_[reg_index(0x54)] = 0x7;    // D2MD
    regs_[reg_index(0xA0)] = 0xBFFF; // IMS
    regs_[reg_index(0xA4)] = 0x0000; // IST
    regs_[reg_index(0xC8)] = 0x04;   // VER
    timer0_ = 0;
    pending_.clear();
}

u32 Scu::read(u32 offset, AccessSize size) {
    if (size == AccessSize::Long) {
        const u32 o = offset & 0xFCu;
        // Registers without side effects on read follow the stored values;
        // a few are explicitly aliased by the hardware.
        switch (o) {
            case 0x7C: return regs_[reg_index(o)];  // DSTA
            case 0xA4: return regs_[reg_index(o)];  // IST
            case 0xA8: return regs_[reg_index(o)];  // AIACK
            case 0xC4: return regs_[reg_index(o)];  // RSEL
            case 0xC8: return regs_[reg_index(o)];  // VER
            default: return regs_[reg_index(o)];
        }
    }
    // 8/16-bit accesses read the addressed lane of the 32-bit register.
    const u32 full = read(offset & 0xFCu, AccessSize::Long);
    if (size == AccessSize::Word) {
        return (offset & 2u) != 0 ? (full & 0xFFFFu) : ((full >> 16) & 0xFFFFu);
    }
    const u32 shift = (3u - (offset & 3u)) * 8u;
    return (full >> shift) & 0xFFu;
}

void Scu::write(u32 offset, u32 value, AccessSize size) {
    if (size == AccessSize::Long) {
        write_long(offset & 0xFCu, value);
    } else if (size == AccessSize::Word) {
        write_word(offset & 0xFEu, value);
    } else {
        // Byte write: merge into the register (no side effect triggered).
        const u32 o = offset & 0xFCu;
        const u32 shift = (3u - (offset & 3u)) * 8u;
        u32& r = regs_[reg_index(o)];
        r = (r & ~(0xFFu << shift)) | ((value & 0xFFu) << shift);
    }
}

void Scu::write_word(u32 offset, u32 value) {
    const u32 o = offset & 0xFCu;
    if ((offset & 2u) == 0) {
        regs_[reg_index(o)] = (regs_[reg_index(o)] & 0x0000FFFFu) | ((value & 0xFFFFu) << 16);
    } else {
        const u32 full = (regs_[reg_index(o)] & 0xFFFF0000u) | (value & 0xFFFFu);
        write_long(o, full);
    }
}

void Scu::write_long(u32 offset, u32 value) {
    regs_[reg_index(offset)] = value;
    switch (offset) {
        case 0x10:  // D0EN
            if ((value & 1u) != 0 && (regs_[reg_index(0x14)] & 0x7u) == 0x7u) {
                run_dma(0);
            }
            break;
        case 0x30:  // D1EN
            if ((value & 1u) != 0 && (regs_[reg_index(0x34)] & 0x7u) == 0x7u) {
                run_dma(1);
            }
            break;
        case 0x50:  // D2EN
            if ((value & 1u) != 0 && (regs_[reg_index(0x54)] & 0x7u) == 0x7u) {
                run_dma(2);
            }
            break;
        case 0xA0:  // IMS: writing the mask may unblock queued interrupts
            check_interrupt_mask();
            break;
        case 0xA4:  // IST: write-0-to-clear
            regs_[reg_index(0xA4)] &= value;
            break;
        default:
            break;
    }
}

void Scu::queue_or_send(int source) {
    if (source < 0 || source >= kSourceCount) {
        return;
    }
    const SlotInfo& info = slot_info(source);
    if ((regs_[reg_index(0xA0)] & info.ims_mask) == 0) {
        // Unmasked: deliver directly to the master SH-2.
        if (master_ != nullptr) {
            master_->request_interrupt(info.vector, info.level);
            ++interrupts_delivered_;
        }
        return;
    }
    // Masked: remember the source and set its IST bit.
    regs_[reg_index(0xA4)] |= info.ist_bit;
    if (std::find(pending_.begin(), pending_.end(), source) == pending_.end()) {
        pending_.push_back(source);
        std::stable_sort(pending_.begin(), pending_.end(), [](int a, int b) {
            return slot_info(a).level < slot_info(b).level;
        });
    }
}

void Scu::check_interrupt_mask() {
    // Deliver the highest-priority pending source whose IMS bit is clear.
    bool delivered = true;
    while (delivered && !pending_.empty()) {
        delivered = false;
        for (auto it = pending_.rbegin(); it != pending_.rend(); ++it) {
            const SlotInfo& info = slot_info(*it);
            if ((regs_[reg_index(0xA0)] & info.ims_mask) == 0) {
                if (master_ != nullptr) {
                    master_->request_interrupt(info.vector, info.level);
                    ++interrupts_delivered_;
                }
                regs_[reg_index(0xA4)] &= ~info.ist_bit;
                pending_.erase(std::next(it).base());
                delivered = true;
                break;
            }
        }
    }
}

void Scu::raise(int source) {
    queue_or_send(source);
    // DMA start factors: VBlankIn=0, VBlankOut=1, HBlankIn=2, Timer0=3,
    // Timer1=4, SoundRequest=5, DrawEnd=6 (software start = 7).
    switch (source) {
        case kVBlankIn: check_dma_start(0); break;
        case kVBlankOut: check_dma_start(1); break;
        case kHBlankIn: check_dma_start(2); break;
        case kTimer0: check_dma_start(3); break;
        case kTimer1: check_dma_start(4); break;
        case kSoundRequest: check_dma_start(5); break;
        case kDrawEnd: check_dma_start(6); break;
        default: break;
    }
}

void Scu::raise_external(int line) {
    if (line < 0 || line > 15) {
        return;
    }
    raise(kExternal0 + line);
}

void Scu::vblank_in() { raise(kVBlankIn); }

void Scu::vblank_out() {
    raise(kVBlankOut);
    timer0_ = 0;
}

void Scu::hblank_in() {
    raise(kHBlankIn);
    const u32 t1md = regs_[reg_index(0x98)];
    if ((t1md & 0x1u) != 0) {
        ++timer0_;
        if (timer0_ == regs_[reg_index(0x90)]) {  // T0C compare
            raise(kTimer0);
        }
    }
}

void Scu::check_dma_start(int factor) {
    const u32 ch_en_offset = 0x10;
    const u32 ch_md_offset = 0x14;
    for (int ch = 0; ch < 3; ++ch) {
        const u32 en = regs_[reg_index(ch_en_offset + static_cast<u32>(ch) * 0x10u)];
        const u32 md = regs_[reg_index(ch_md_offset + static_cast<u32>(ch) * 0x10u)];
        if ((en & 0x100u) != 0 && static_cast<int>(md & 0x7u) == factor) {
            run_dma(ch);
            regs_[reg_index(ch_en_offset + static_cast<u32>(ch) * 0x10u)] = 0;
        }
    }
}

void Scu::run_dma(int channel) {
    if (bus_ == nullptr) {
        return;
    }
    const u32 base = static_cast<u32>(channel) * 0x20u;
    u32 read_address = regs_[reg_index(base + 0x00u)];
    const u32 write_address_start = regs_[reg_index(base + 0x04u)];
    const u32 transfer_number = regs_[reg_index(base + 0x08u)];
    const u32 add_value = regs_[reg_index(base + 0x0Cu)];
    const u32 mode_update = regs_[reg_index(base + 0x14u)];

    const u32 read_add = (add_value & 0x100u) != 0 ? 4u : 0u;
    static constexpr u32 kWriteAdds[8] = {0, 2, 4, 8, 16, 32, 64, 128};
    const u32 write_add = kWriteAdds[add_value & 0x7u];

    if ((mode_update & 0x01000000u) != 0) {
        // Indirect DMA: table of 12-byte entries at the write address:
        //   +0 transfer size, +4 destination address, +8 source address
        // The high bit of the source address marks the last entry.
        u32 entry_address = write_address_start;
        for (;;) {
            const u32 size = bus_->read32(entry_address);
            const u32 dst = bus_->read32(entry_address + 4u);
            const u32 src = bus_->read32(entry_address + 8u);
            do_dma(src & 0x7FFFFFFFu, read_add, dst, write_add, size);
            if ((src & 0x80000000u) != 0) {
                break;
            }
            entry_address += 0x0Cu;
        }
    } else {
        u32 size = transfer_number;
        if (channel > 0) {
            size &= 0xFFFu;
            if (size == 0) {
                size = 0x1000u;
            }
        } else if (size == 0) {
            size = 0x100000u;
        }
        do_dma(read_address, read_add, write_address_start, write_add, size);
    }
    (void)read_address;
    ++dma_transfers_;

    switch (channel) {
        case 2: raise(kLevel2DmaEnd); break;
        case 1: raise(kLevel1DmaEnd); break;
        default: raise(kLevel0DmaEnd); break;
    }
}

void Scu::do_dma(u32 read_address, u32 read_add, u32 write_address, u32 write_add, u32 transfer_size) {
    if (bus_ == nullptr) {
        return;
    }
    const u32 dst_physical = addr::canonical(write_address);
    const bool dest_is_16bit = dst_physical >= 0x05800000u && dst_physical < 0x05F00000u;

    if (read_add == 0) {
        // Fill: the source address stays constant.
        if (dest_is_16bit) {
            u32 counter = 0;
            while (counter < transfer_size) {
                const u32 value = bus_->read32(read_address);
                bus_->write16(write_address, static_cast<u16>(value >> 16));
                write_address += write_add;
                bus_->write16(write_address, static_cast<u16>(value & 0xFFFFu));
                write_address += write_add;
                counter += 4;
            }
        } else {
            const u32 value = bus_->read32(read_address);
            u32 counter = 0;
            while (counter < transfer_size) {
                bus_->write32(write_address, value);
                write_address += write_add;
                counter += 4;
            }
        }
        return;
    }

    // Copy: source advances by 4 bytes per longword.
    if (dest_is_16bit) {
        u32 counter = 0;
        if ((read_address & 2u) != 0) {
            bus_->write16(write_address, bus_->read16(read_address));
            write_address += write_add;
            read_address += 2;
            counter += 2;
        }
        if (transfer_size >= 3) {
            while (counter < transfer_size - 2) {
                const u32 tmp = bus_->read32(read_address);
                bus_->write16(write_address, static_cast<u16>(tmp >> 16));
                write_address += write_add;
                bus_->write16(write_address, static_cast<u16>(tmp & 0xFFFFu));
                write_address += write_add;
                read_address += 4;
                counter += 4;
            }
        }
        if (counter < transfer_size) {
            bus_->write16(write_address, bus_->read16(read_address));
            write_address += write_add;
            read_address += 2;
            counter += 2;
        }
    } else {
        u32 counter = 0;
        while (counter < transfer_size) {
            bus_->write32(write_address, bus_->read32(read_address));
            read_address += 4;
            write_address += write_add;
            counter += 4;
        }
    }
}

}  // namespace wach
