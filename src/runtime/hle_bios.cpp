#include "runtime/hle_bios.hpp"

#include "runtime/bus.hpp"
#include "runtime/scu.hpp"
#include "runtime/sh2.hpp"
#include "runtime/smpc.hpp"

namespace wach {

namespace {

// Service entry addresses in the low BIOS window (vector/pointer targets
// stored in the work-area table at 0x06000210..0x06000358).
enum ServicePc : u32 {
    kPcPowerOnMemoryClear = 0x210,
    kPcExecuteCdPlayer = 0x26C,
    kPcCheckMpegCard = 0x274,
    kPcChangeScuInterruptPriority = 0x280,
    kPcCdInit2 = 0x29C,
    kPcCdInit1 = 0x2DC,
    kPcSetScuInterrupt = 0x300,
    kPcGetScuInterrupt = 0x304,
    kPcSetSh2Interrupt = 0x310,
    kPcGetSh2Interrupt = 0x314,
    kPcChangeSystemClock = 0x320,
    kPcGetSemaphore = 0x330,
    kPcClearSemaphore = 0x334,
    kPcSetScuInterruptMask = 0x340,
    kPcChangeScuInterruptMask = 0x344,
    kPcBupInit = 0x358,
    kPcBupEntryFirst = 0x380,
    kPcBupEntryLast = 0x3AC,
};

void wram_write32(Bus& bus, u32 address, u32 value) {
    const u32 offset = (address - HleBios::kWorkAreaBase) & 0xFFFFFu;
    std::span<u8> wram = bus.wram_h();
    if (static_cast<std::size_t>(offset) + 4u <= wram.size()) {
        endian::store_be32(wram.data() + offset, value);
    }
}

u32 read32(Bus& bus, u32 address) { return bus.read32(address); }
void write32(Bus& bus, u32 address, u32 value) { bus.write32(address, value); }
u8 read8(Bus& bus, u32 address) { return bus.read8(address); }
void write8(Bus& bus, u32 address, u8 value) { bus.write8(address, value); }

inline void return_to_caller(Sh2& cpu) { cpu.state().pc = cpu.state().pr; }

}  // namespace

HleBios::HleBios() { reset(); }

void HleBios::reset() {
    // Default SCU interrupt priority table (BIOS defaults): mask words and
    // the SR value installed while each SCU interrupt handler runs.
    static constexpr u32 kDefaultScuMasks[0x20] = {
        0xFFFFFFFFu, 0xFFFFFFFEu, 0xFFFFFFFCu, 0xFFFFFFF8u,
        0xFFFFFFF0u, 0xFFFFFFE0u, 0xFFFFFFC0u, 0xFFFFFF80u,
        0xFFFFFF80u, 0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u,
        0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u,
        0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u,
        0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u,
        0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u,
        0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u, 0xFFFFFE00u,
    };
    static constexpr u8 kDefaultSh2Masks[0x20] = {
        0xF0, 0xE0, 0xD0, 0xC0, 0xB0, 0xA0, 0x90, 0x80,
        0x80, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70,
        0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70,
        0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70,
    };
    for (int i = 0; i < 0x20; ++i) {
        scu_masks_[static_cast<std::size_t>(i)] = kDefaultScuMasks[i];
        sh2_masks_[static_cast<std::size_t>(i)] = kDefaultSh2Masks[i];
    }
    clock_352_ = false;
    service_calls_ = 0;
    scu_interrupt_calls_ = 0;
    unhandled_calls_ = 0;
    last_unhandled_pc_ = 0;
    bup_calls_ = 0;
    service_hits_.fill(0);
}

u32 HleBios::default_sh2_vector(u32 vector) const {
    if (vector >= 0x80u) {
        return kDefaultHandler;
    }
    switch (vector) {
        case 4:   // general illegal instruction
        case 6:   // slot illegal instruction
        case 9:   // CPU address error
        case 10:  // DMA address error
            return kDefaultStopHandler;
        default:
            return kDefaultHandler;
    }
}

void HleBios::init_work_area(Bus& bus) {
    // Default handler stubs (executed in WRAM-H when an interrupt has no
    // user handler installed):
    //   0x06000600: RTE ; NOP
    //   0x06000604: MOV #-16,R0 ; EXTU.B R0,R0 ; LDC R0,SR ; BRA self
    //   0x06000610: RTS ; NOP
    wram_write32(bus, 0x06000600u, 0x002B0009u);  // RTE; NOP
    wram_write32(bus, 0x06000604u, 0xE0F0600Cu);  // MOV #-16,R0; EXTU.B R0,R0
    wram_write32(bus, 0x06000608u, 0x400E8BFEu);  // LDC R0,SR; BF self
    wram_write32(bus, 0x0600060Cu, 0x00090009u);  // NOP; NOP
    wram_write32(bus, 0x06000610u, 0x000B0009u);  // RTS; NOP

    // Exception vector tables: master at 0x06000000, slave at 0x06000400
    // (128 vectors each), all defaulting to the return-from-exception stub.
    for (u32 i = 0; i < 0x200u; i += 4u) {
        wram_write32(bus, kWorkAreaBase + i, kDefaultHandler);
        wram_write32(bus, kSlaveVectorBase + i, kDefaultHandler);
    }
    for (u32 offset : {0x10u, 0x18u, 0x24u, 0x28u}) {
        wram_write32(bus, kWorkAreaBase + offset, kDefaultStopHandler);
        wram_write32(bus, kSlaveVectorBase + offset, kDefaultStopHandler);
    }

    // SCU interrupts: vectors 0x40..0x4D land on BIOS stubs 0x400..0x434,
    // vectors 0x50..0x5F land on BIOS starts 0x440..0x47C. The stubs run the
    // user handler registered in the SCU handler table (0x06000900 + vec*4).
    for (u32 i = 0; i < 0x38u; i += 4u) {
        wram_write32(bus, 0x06000100u + i, 0x00000400u + i);
    }
    for (u32 i = 0; i < 0x40u; i += 4u) {
        wram_write32(bus, 0x06000140u + i, 0x00000440u + i);
    }
    // User SCU handlers default to the BIOS return stub (the handler table
    // entry for vector V lives at 0x06000900 + V*4, i.e. 0x06000A00..A7C for
    // vectors 0x40..0x5F).
    for (u32 vector = 0x40u; vector <= 0x5Fu; ++vector) {
        wram_write32(bus, kScuHandlerTable + (vector << 2), kDefaultReturnHandler);
    }

    // BIOS service pointer table: SGL loads these pointers and calls them.
    const struct {
        u32 slot;
        u32 target;
    } kServiceTable[] = {
        {0x06000210u, kPcPowerOnMemoryClear},
        {0x0600026Cu, kPcExecuteCdPlayer},
        {0x06000274u, kPcCheckMpegCard},
        {0x06000280u, kPcChangeScuInterruptPriority},
        {0x0600029Cu, kPcCdInit2},
        {0x060002DCu, kPcCdInit1},
        {0x06000300u, kPcSetScuInterrupt},
        {0x06000304u, kPcGetScuInterrupt},
        {0x06000310u, kPcSetSh2Interrupt},
        {0x06000314u, kPcGetSh2Interrupt},
        {0x06000320u, kPcChangeSystemClock},
        {0x06000324u, 0x00000000u},
        {0x06000330u, kPcGetSemaphore},
        {0x06000334u, kPcClearSemaphore},
        {0x06000340u, kPcSetScuInterruptMask},
        {0x06000344u, kPcChangeScuInterruptMask},
        {0x06000348u, 0xFFFFFFFFu},
        {0x06000354u, 0x00000000u},
        {0x06000358u, kPcBupInit},
    };
    for (const auto& entry : kServiceTable) {
        wram_write32(bus, entry.slot, entry.target);
    }
}

bool HleBios::handle(Sh2& cpu, Bus& bus, bool is_slave) {
    const u32 pc = cpu.state().pc;
    if (pc >= 0x400u && pc < 0x480u) {
        const int vector = 0x40 + static_cast<int>((pc - 0x400u) >> 2);
        handle_scu_interrupt(cpu, bus, vector);
        return true;
    }
    if (pc == kScuReturnStub) {
        handle_scu_interrupt_return(cpu, bus);
        return true;
    }
    if (pc < 0x200u || pc >= 0x400u || (pc & 3u) != 0u) {
        return false;
    }
    Sh2State& s = cpu.state();
    u32* r = s.r.data();
    ++service_calls_;
    ++service_hits_[(pc & 0x3FFu) >> 2];
    switch (pc) {
        case kPcPowerOnMemoryClear:
            return_to_caller(cpu);
            return true;
        case kPcExecuteCdPlayer:
            // CD player UI: nothing to do in headless gameplay.
            return_to_caller(cpu);
            return true;
        case kPcCheckMpegCard:
            return_to_caller(cpu);
            return true;
        case kPcCdInit2:
        case kPcCdInit1:
            return_to_caller(cpu);
            return true;
        case kPcChangeScuInterruptPriority: {
            const u32 table = r[4];
            for (u32 i = 0; i < 0x20u; ++i) {
                const u32 value = read32(bus, table + (i << 2));
                scu_masks_[i] = value;
                sh2_masks_[i] = static_cast<u8>(value >> 16);
                if ((value & 0x8000u) != 0) {
                    scu_masks_[i] |= 0xFFFF0000u;
                } else {
                    scu_masks_[i] &= 0x0000FFFFu;
                }
            }
            cpu.add_cycles(186);
            return_to_caller(cpu);
            return true;
        }
        case kPcSetScuInterrupt:
            if (r[5] == 0) {
                write32(bus, kScuHandlerTable + (r[4] << 2), kDefaultReturnHandler);
                cpu.add_cycles(8);
            } else {
                write32(bus, kScuHandlerTable + (r[4] << 2), r[5]);
                cpu.add_cycles(9);
            }
            return_to_caller(cpu);
            return true;
        case kPcGetScuInterrupt:
            r[0] = read32(bus, kScuHandlerTable + (r[4] << 2));
            cpu.add_cycles(5);
            return_to_caller(cpu);
            return true;
        case kPcSetSh2Interrupt:
            if (r[5] == 0) {
                write32(bus, s.vbr + (r[4] << 2), default_sh2_vector(r[4]));
                cpu.add_cycles(8);
            } else {
                write32(bus, s.vbr + (r[4] << 2), r[5]);
                cpu.add_cycles(9);
            }
            (void)is_slave;
            return_to_caller(cpu);
            return true;
        case kPcGetSh2Interrupt:
            r[0] = read32(bus, s.vbr + (r[4] << 2));
            cpu.add_cycles(5);
            return_to_caller(cpu);
            return true;
        case kPcChangeSystemClock: {
            const u32 mode = r[4];
            write32(bus, kClockStorage, mode);
            // Clear A-bus interrupt acknowledge and refresh, then switch the
            // clock through the SMPC (which resets VDP1/VDP2/SCU/SCSP, stops
            // the slave SH-2 and raises an NMI on the master).
            write32(bus, 0x25FE00A8u, 0);
            write32(bus, 0x25FE00B8u, 0);
            clock_352_ = mode != 0;
            if (smpc_ != nullptr) {
                smpc_->change_clock(clock_352_ ? 352u : 320u);
            }
            // Re-initialise SCU DMA/DSP/A-bus/timer registers after the reset
            // performed by the clock change.
            for (u32 ch = 0; ch < 3; ++ch) {
                for (u32 reg = 0; reg < 7; ++reg) {
                    write32(bus, 0x25FE0000u + ch * 0x0Cu + reg * 4u, 0);
                }
            }
            write32(bus, 0x25FE0060u, 0);           // DSTP
            write32(bus, 0x25FE0080u, 0);           // DSP control port
            write32(bus, 0x25FE00B0u, 0x1FF01FF0u); // ASR0
            write32(bus, 0x25FE00B4u, 0x1FF01FF0u); // ASR1
            write32(bus, 0x25FE00B8u, 0x1Fu);       // AREF
            write32(bus, 0x25FE00A8u, 1u);          // AIACK
            write32(bus, 0x25FE0090u, 0x3FFu);      // T0C
            write32(bus, 0x25FE0094u, 0x1FFu);      // T1S
            write32(bus, 0x25FE0098u, 0u);          // T1MD
            const u32 mask = read32(bus, kScuMaskStorage);
            write32(bus, 0x25FE00A0u, mask);        // IMS
            if ((mask & 0x8000u) == 0) {
                write32(bus, 0x25FE00A8u, 1u);
            }
            return_to_caller(cpu);
            return true;
        }
        case kPcGetSemaphore: {
            const u32 address = kSemaphoreBase + r[4];
            const u8 temp = read8(bus, address);
            r[0] = temp == 0 ? 1u : 0u;
            write8(bus, address, static_cast<u8>(temp | 0x80u));
            cpu.add_cycles(11);
            return_to_caller(cpu);
            return true;
        }
        case kPcClearSemaphore:
            write8(bus, kSemaphoreBase + r[4], 0);
            cpu.add_cycles(5);
            return_to_caller(cpu);
            return true;
        case kPcSetScuInterruptMask:
            if (!is_slave) {
                write32(bus, kScuMaskStorage, r[4]);
                write32(bus, 0x25FE00A0u, r[4]);
            }
            if ((r[4] & 0x8000u) == 0) {
                write32(bus, 0x25FE00A8u, 1u);
            }
            cpu.add_cycles(17);
            return_to_caller(cpu);
            return true;
        case kPcChangeScuInterruptMask: {
            const u32 newmask = (read32(bus, kScuMaskStorage) & r[4]) | r[5];
            if (!is_slave) {
                write32(bus, kScuMaskStorage, newmask);
                write32(bus, 0x25FE00A0u, newmask);
                const u32 low = r[4] & 0xFFFFu;
                write32(bus, 0x25FE00A4u, (low & 0x8000u) != 0 ? (low | 0xFFFF0000u) : low);
            }
            if ((r[4] & 0x8000u) == 0) {
                write32(bus, 0x25FE00A8u, 1u);
            }
            cpu.add_cycles(20);
            return_to_caller(cpu);
            return true;
        }
        case kPcBupInit: {
            // The BIOS library exposes the backup-RAM calls through a function
            // table supplied by the caller (R5); SGL caches the table address
            // in the work area at 0x06000354. R6 receives the device list:
            // internal backup RAM first, then two empty cartridge slots.
            const u32 table = r[5];
            for (u32 i = 0; i < 12; ++i) {
                write32(bus, table + i * 4u, kPcBupEntryFirst + i * 4u);
            }
            write32(bus, 0x06000354u, table);
            bus.write16(r[6] + 0u, 1u);
            bus.write16(r[6] + 2u, 1u);
            bus.write16(r[6] + 4u, 0u);
            bus.write16(r[6] + 6u, 0u);
            bus.write16(r[6] + 8u, 0u);
            bus.write16(r[6] + 10u, 0u);
            return_to_caller(cpu);
            return true;
        }
        default:
            if (pc >= kPcBupEntryFirst && pc <= kPcBupEntryLast) {
                ++bup_calls_;
                switch (pc) {
                    case kPcBupEntryFirst + 0x04u:  // SelectPartition
                        r[0] = 0;
                        break;
                    case kPcBupEntryFirst + 0x08u:  // Format
                        for (u32 a = 0; a < addr::BACKUP_SIZE; a += 4u) {
                            write32(bus, addr::BACKUP_BASE + a, 0);
                        }
                        r[0] = 0;
                        break;
                    case kPcBupEntryFirst + 0x0Cu: {  // Status
                        if (r[4] != 0u) {
                            r[0] = 1;
                            break;
                        }
                        constexpr u32 kSize = 0x8000u;
                        constexpr u32 kBlock = 0x40u;
                        constexpr u32 kBlocks = kSize / kBlock;
                        // Blocks 0 and 1 hold the directory header; treat the
                        // remaining blocks as free unless a save header marks
                        // them used (directory format TODO(re) for M3).
                        u32 free_blocks = kBlocks - 2u;
                        for (u32 i = 0; i < kBlocks; ++i) {
                            const u32 off = addr::BACKUP_BASE + i * kBlock * 2u + 1u;
                            const u8 marker = bus.read8(off);
                            if ((marker & 0x80u) != 0u && i >= 2u) {
                                --free_blocks;
                            }
                        }
                        const u32 free_bytes = (kBlock - 6u) * free_blocks - 30u;
                        const u32 need = r[5];
                        const u32 after = free_bytes > need ? free_bytes - need : 0u;
                        write32(bus, r[6] + 0x00u, kSize);
                        write32(bus, r[6] + 0x04u, kBlocks);
                        write32(bus, r[6] + 0x08u, kBlock);
                        write32(bus, r[6] + 0x0Cu, free_bytes);
                        write32(bus, r[6] + 0x10u, free_blocks);
                        write32(bus, r[6] + 0x14u, after / kBlock);
                        r[0] = 0;
                        break;
                    }
                    case kPcBupEntryFirst + 0x1Cu:  // Directory
                        // Empty (or unformatted) backup RAM has no entries.
                        r[0] = 0;
                        break;
                    case kPcBupEntryFirst + 0x24u: {  // GetDate
                        const u32 date = r[4];
                        write8(bus, r[5] + 3u, static_cast<u8>((date % 0x5A0u) / 0x3Cu));
                        write8(bus, r[5] + 4u, static_cast<u8>(date % 0x3Cu));
                        write8(bus, r[5] + 0u, 0);
                        write8(bus, r[5] + 1u, 1);
                        write8(bus, r[5] + 2u, 1);
                        break;
                    }
                    default:
                        r[0] = 0;
                        break;
                }
                return_to_caller(cpu);
                return true;
            }
            ++unhandled_calls_;
            last_unhandled_pc_ = pc;
            return false;
    }
}

void HleBios::handle_scu_interrupt(Sh2& cpu, Bus& bus, int vector) {
    ++scu_interrupt_calls_;
    Sh2State& s = cpu.state();
    u32* r = s.r.data();
    const int index = (vector - 0x40) & 0x1F;
    const u32 oldmask = read32(bus, kScuMaskStorage);

    // Save R0-R7, the SCU mask, PR and GBR on the stack (GBR on top).
    for (u32 value : {r[0], r[1], r[2], r[3], oldmask, r[4], r[5], r[6], r[7], s.pr, s.gbr}) {
        r[15] -= 4;
        write32(bus, r[15], value);
    }

    // SR becomes the per-vector mask from the BIOS priority table; the SCU
    // interrupt mask accumulates the vector's mask bits.
    s.sr = sh2_masks_[static_cast<std::size_t>(index)];
    const u32 newmask = oldmask | scu_masks_[static_cast<std::size_t>(index)];
    write32(bus, kScuMaskStorage, newmask);
    write32(bus, 0x25FE00A0u, newmask);

    s.pr = kScuReturnStub;
    s.pc = read32(bus, kScuHandlerTable + (static_cast<u32>(vector) << 2));
    s.in_delay_slot = false;
    cpu.add_cycles(33);
}

void HleBios::handle_scu_interrupt_return(Sh2& cpu, Bus& bus) {
    Sh2State& s = cpu.state();
    u32* r = s.r.data();
    auto pop = [&]() -> u32 {
        const u32 value = read32(bus, r[15]);
        r[15] += 4;
        return value;
    };
    s.gbr = pop();
    s.pr = pop();
    r[7] = pop();
    r[6] = pop();
    r[5] = pop();
    r[4] = pop();
    s.sr = 0xF0u;
    const u32 oldmask = pop();
    write32(bus, kScuMaskStorage, oldmask);
    write32(bus, 0x25FE00A0u, oldmask);
    r[3] = pop();
    r[2] = pop();
    r[1] = pop();
    r[0] = pop();
    const u32 resume_pc = pop();
    s.sr = pop() & kSrValidBits;
    s.pc = resume_pc;
    s.in_delay_slot = false;
    cpu.add_cycles(24);
}

}  // namespace wach
