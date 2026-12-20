#include "runtime/sh2.hpp"

#include <algorithm>
#include <limits>

#include "runtime/bus.hpp"
#include "runtime/verify.hpp"

namespace wach {

// Local signed aliases (types.hpp exposes i8/i16/i32/i64).
using s8 = i8;
using s16 = i16;
using s32 = i32;
using s64 = i64;

namespace {

inline s32 sext8(u32 v) { return static_cast<s32>(static_cast<s8>(v & 0xFFu)); }
inline s32 sext12(u32 v) { return static_cast<s32>(static_cast<s16>((v & 0xFFFu) << 4)) >> 4; }

}  // namespace

Sh2::Sh2(CpuRole role) : role_(role) { onchip_reset(); }

void Sh2::onchip_reset() {
    onchip_ = Sh2OnChip{};
    onchip_.tier = 0x01;
    onchip_.ocra = 0xFFFF;
    onchip_.ocrb = 0xFFFF;
    onchip_.tocr = 0xE0;
    onchip_.wtcsr = 0x18;
    onchip_.rstcsr = 0x1F;
    onchip_.sbycr = 0x60;
    const u16 master_bit = role_ == CpuRole::Slave ? 0x8000u : 0x0000u;
    onchip_.bcr1 = static_cast<u16>(master_bit | 0x03F0u);
    onchip_.bcr2 = 0x00FC;
    onchip_.wcr = 0xAAFF;
}

void Sh2::reset(u32 start_pc) {
    state_ = Sh2State{};
    state_.pc = start_pc;
    state_.sr = 0x000000F0u;  // interrupt mask 15, T/S/Q/M clear (SH7604 reset value)
    interrupts_.clear();
    cycles_ = 0;
    sleeping_ = false;
    onchip_reset();
}

void Sh2::request_interrupt(u8 vector, u8 level) {
    if (level == 0) {
        return;
    }
    for (const PendingInterrupt& p : interrupts_) {
        if (p.vector == vector) {
            return;  // duplicate pending vector: ignored by the INTC
        }
    }
    interrupts_.push_back({vector, level});
}

bool Sh2::interrupt_pending_for(u8 vector) const {
    for (const PendingInterrupt& p : interrupts_) {
        if (p.vector == vector) {
            return true;
        }
    }
    return false;
}

bool Sh2::interrupt_deliverable() const {
    const u8 mask = interrupt_mask();
    for (const PendingInterrupt& p : interrupts_) {
        if (p.level > mask) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Memory access helpers: SH-2 on-chip peripheral registers live at
// 0xFFFFFE00-0xFFFFFFFF (and cache-through aliases); everything else goes to
// the shared bus.
// ---------------------------------------------------------------------------
u8 Sh2::read8(Bus& bus, u32 address) {
    if (is_onchip(address)) {
        return onchip_read8(address & 0x1FFu);
    }
    return bus.read8(address);
}

u16 Sh2::read16(Bus& bus, u32 address) {
    if (is_onchip(address)) {
        return onchip_read16(address & 0x1FEu);
    }
    return bus.read16(address);
}

u32 Sh2::read32(Bus& bus, u32 address) {
    if (is_onchip(address)) {
        return onchip_read32(address & 0x1FCu);
    }
    return bus.read32(address);
}

void Sh2::write8(Bus& bus, u32 address, u8 value) {
    if (is_onchip(address)) {
        onchip_write8(bus, address & 0x1FFu, value);
        return;
    }
    bus.write8(address, value);
}

void Sh2::write16(Bus& bus, u32 address, u16 value) {
    if (is_onchip(address)) {
        onchip_write16(bus, address & 0x1FEu, value);
        return;
    }
    bus.write16(address, value);
}

void Sh2::write32(Bus& bus, u32 address, u32 value) {
    if (is_onchip(address)) {
        onchip_write32(bus, address & 0x1FCu, value);
        return;
    }
    bus.write32(address, value);
}

u8 Sh2::onchip_read8(u32 o) {
    switch (o) {
        // SCI (not connected on Saturn; register storage only)
        case 0x000: return 0x00;  // SMR
        case 0x001: return 0xFF;  // BRR
        case 0x002: return 0x00;  // SCR
        case 0x003: return 0xFF;  // TDR
        case 0x004: return 0x84;  // SSR
        case 0x005: return 0x00;  // RDR
        // FRT
        case 0x010: return onchip_.tier;
        case 0x011: return onchip_.ftcsr;
        case 0x012: return static_cast<u8>(onchip_.frc >> 8);
        case 0x013: return static_cast<u8>(onchip_.frc & 0xFF);
        case 0x014:
            return static_cast<u8>((onchip_.tocr & 0x10 ? onchip_.ocrb : onchip_.ocra) >> 8);
        case 0x015:
            return static_cast<u8>((onchip_.tocr & 0x10 ? onchip_.ocrb : onchip_.ocra) & 0xFF);
        case 0x016: return onchip_.tcr;
        case 0x017: return onchip_.tocr;
        case 0x018: return static_cast<u8>(onchip_.ficr >> 8);
        case 0x019: return static_cast<u8>(onchip_.ficr & 0xFF);
        case 0x060: return static_cast<u8>(onchip_.iprb >> 8);
        case 0x061: return 0;
        case 0x062: return static_cast<u8>(onchip_.vcra >> 8);
        case 0x063: return static_cast<u8>(onchip_.vcra & 0xFF);
        case 0x064: return static_cast<u8>(onchip_.vcrb >> 8);
        case 0x065: return static_cast<u8>(onchip_.vcrb & 0xFF);
        case 0x066: return static_cast<u8>(onchip_.vcrc >> 8);
        case 0x067: return static_cast<u8>(onchip_.vcrc & 0xFF);
        case 0x068: return static_cast<u8>(onchip_.vcrd >> 8);
        case 0x069: return 0;
        // WDT
        case 0x080: return onchip_.wtcsr;
        case 0x081: return onchip_.wtcnt;
        case 0x083: return onchip_.rstcsr;
        // Standby / cache
        case 0x091: return onchip_.sbycr;
        case 0x092: return onchip_.ccr;
        // INTC
        case 0x0E0: return static_cast<u8>(onchip_.icr >> 8);
        case 0x0E1: return static_cast<u8>(onchip_.icr & 0xFF);
        case 0x0E2: return static_cast<u8>(onchip_.ipra >> 8);
        case 0x0E3: return static_cast<u8>(onchip_.ipra & 0xFF);
        case 0x0E4: return static_cast<u8>(onchip_.vcrwdt >> 8);
        case 0x0E5: return static_cast<u8>(onchip_.vcrwdt & 0xFF);
        default:
            return 0;
    }
}

u16 Sh2::onchip_read16(u32 o) {
    switch (o) {
        case 0x010: return static_cast<u16>((onchip_.tier << 8) | onchip_.ftcsr);
        case 0x012: return onchip_.frc;
        case 0x014: return (onchip_.tocr & 0x10) ? onchip_.ocrb : onchip_.ocra;
        case 0x018: return onchip_.ficr;
        case 0x060: return onchip_.iprb;
        case 0x062: return onchip_.vcra;
        case 0x064: return onchip_.vcrb;
        case 0x066: return onchip_.vcrc;
        case 0x068: return onchip_.vcrd;
        case 0x0E0: return onchip_.icr;
        case 0x0E2: return onchip_.ipra;
        case 0x0E4: return onchip_.vcrwdt;
        case 0x1E0: return onchip_.bcr1;
        case 0x1E2: return onchip_.bcr1;
        case 0x1E4: return onchip_.bcr2;
        case 0x1E6: return onchip_.bcr2;
        case 0x1E8: return onchip_.wcr;
        case 0x1EA: return onchip_.wcr;
        case 0x1EC: return onchip_.mcr;
        case 0x1EE: return onchip_.mcr;
        case 0x1F0: return onchip_.rtcsr;
        case 0x1F2: return onchip_.rtcsr;
        case 0x1F4: return onchip_.rtcnt;
        case 0x1F6: return onchip_.rtcnt;
        case 0x1F8: return onchip_.rtcor;
        case 0x1FA: return onchip_.rtcor;
        default: return 0;
    }
}

u32 Sh2::onchip_read32(u32 o) {
    switch (o) {
        case 0x100: return onchip_.dvsr;
        case 0x104: return onchip_.dvdntl;
        case 0x108: return onchip_.dvcr;
        case 0x10C: return onchip_.vcrdiv;
        case 0x110: return onchip_.dvdnth;
        case 0x114: return onchip_.dvdntl;
        case 0x118: return onchip_.dvdntuh;
        case 0x11C: return onchip_.dvdntul;
        case 0x120: return onchip_.dvsr;
        case 0x124: return onchip_.dvdntl;
        case 0x128: return onchip_.dvcr;
        case 0x12C: return onchip_.vcrdiv;
        case 0x130: return onchip_.dvdnth;
        case 0x134: return onchip_.dvdntl;
        case 0x138: return onchip_.dvdntuh;
        case 0x13C: return onchip_.dvdntul;
        case 0x180: return onchip_.sar0;
        case 0x184: return onchip_.dar0;
        case 0x188: return onchip_.tcr0;
        case 0x18C: return onchip_.chcr0;
        case 0x190: return onchip_.sar1;
        case 0x194: return onchip_.dar1;
        case 0x198: return onchip_.tcr1;
        case 0x19C: return onchip_.chcr1;
        case 0x1A0: return onchip_.vcrdma0;
        case 0x1A8: return onchip_.vcrdma1;
        case 0x1B0: return onchip_.dmaor;
        case 0x1E0: return onchip_.bcr1;
        case 0x1E4: return onchip_.bcr2;
        case 0x1E8: return onchip_.wcr;
        case 0x1EC: return onchip_.mcr;
        case 0x1F0: return onchip_.rtcsr;
        case 0x1F4: return onchip_.rtcnt;
        case 0x1F8: return onchip_.rtcor;
        default: return 0;
    }
}

void Sh2::onchip_write8(Bus& /*bus*/, u32 o, u8 v) {
    switch (o) {
        case 0x010: onchip_.tier = static_cast<u8>((v & 0x8E) | 0x01); break;
        case 0x011:
            // FTCSR flags (ICF, OCFA, OCFB, OVI) are cleared by writing 0;
            // writing 1 leaves them unchanged. CCLRA (bit 0) is read/write.
            onchip_.ftcsr = static_cast<u8>((onchip_.ftcsr & (v & 0xFEu)) | (v & 0x01u));
            break;
        case 0x012: onchip_.frc = static_cast<u16>((v << 8) | (onchip_.frc & 0xFF)); break;
        case 0x013: onchip_.frc = static_cast<u16>((onchip_.frc & 0xFF00) | v); break;
        case 0x014:
            if (onchip_.tocr & 0x10) {
                onchip_.ocrb = static_cast<u16>((v << 8) | (onchip_.ocrb & 0xFF));
            } else {
                onchip_.ocra = static_cast<u16>((v << 8) | (onchip_.ocra & 0xFF));
            }
            break;
        case 0x015:
            if (onchip_.tocr & 0x10) {
                onchip_.ocrb = static_cast<u16>((onchip_.ocrb & 0xFF00) | v);
            } else {
                onchip_.ocra = static_cast<u16>((onchip_.ocra & 0xFF00) | v);
            }
            break;
        case 0x016: onchip_.tcr = static_cast<u8>(v & 0x83); break;
        case 0x017: onchip_.tocr = static_cast<u8>(0xE0 | (v & 0x13)); break;
        case 0x060: onchip_.iprb = static_cast<u16>((v << 8) | (onchip_.iprb & 0x00FF)); break;
        case 0x061: break;
        case 0x062: onchip_.vcra = static_cast<u16>((onchip_.vcra & 0x00FF) | ((v & 0x7F) << 8)); break;
        case 0x063: onchip_.vcra = static_cast<u16>((onchip_.vcra & 0xFF00) | (v & 0x7F)); break;
        case 0x064: onchip_.vcrb = static_cast<u16>((onchip_.vcrb & 0x00FF) | ((v & 0x7F) << 8)); break;
        case 0x065: onchip_.vcrb = static_cast<u16>((onchip_.vcrb & 0xFF00) | (v & 0x7F)); break;
        case 0x066: onchip_.vcrc = static_cast<u16>((onchip_.vcrc & 0x00FF) | ((v & 0x7F) << 8)); break;
        case 0x067: onchip_.vcrc = static_cast<u16>((onchip_.vcrc & 0xFF00) | (v & 0x7F)); break;
        case 0x068: onchip_.vcrd = static_cast<u16>((v & 0x7F) << 8); break;
        case 0x080: onchip_.wtcsr = v; break;
        case 0x081: onchip_.wtcnt = v; break;
        case 0x083: onchip_.rstcsr = static_cast<u8>((v & 0x60) | ((onchip_.rstcsr & 0x1F)) | ((v & 0x07) == 0 ? 0x1F : 0)); break;
        case 0x091: onchip_.sbycr = static_cast<u8>(v & 0xDF); break;
        case 0x092:
            onchip_.ccr = static_cast<u8>(v & 0xCF);
            break;
        case 0x0E0: onchip_.icr = static_cast<u16>((onchip_.icr & 0xFEFF) | ((v & 0x01) << 8)); break;
        case 0x0E1: onchip_.icr = static_cast<u16>((onchip_.icr & 0xFFFE) | (v & 0x01)); break;
        case 0x0E2: onchip_.ipra = static_cast<u16>((v << 8) | (onchip_.ipra & 0x00FF)); break;
        case 0x0E3: onchip_.ipra = static_cast<u16>((onchip_.ipra & 0xFF00) | (v & 0xF0)); break;
        case 0x0E4: onchip_.vcrwdt = static_cast<u16>((v << 8) | (onchip_.vcrwdt & 0x00FF)); break;
        case 0x0E5: onchip_.vcrwdt = static_cast<u16>((onchip_.vcrwdt & 0xFF00) | (v & 0x7F)); break;
        default: break;
    }
}

void Sh2::onchip_write16(Bus& bus, u32 o, u16 v) {
    switch (o) {
        case 0x010: {
            const u16 old = onchip_.frc;
            onchip_write8(bus, 0x010, static_cast<u8>(v >> 8));
            onchip_write8(bus, 0x011, static_cast<u8>(v & 0xFF));
            onchip_write8(bus, 0x012, static_cast<u8>(old >> 8));
            break;
        }
        case 0x060: onchip_.iprb = v; break;
        case 0x062: onchip_.vcra = static_cast<u16>(v & 0x7F7F); break;
        case 0x064: onchip_.vcrb = static_cast<u16>(v & 0x7F7F); break;
        case 0x066: onchip_.vcrc = static_cast<u16>(v & 0x7F7F); break;
        case 0x068: onchip_.vcrd = static_cast<u16>(v & 0x7F00); break;
        case 0x0E0: onchip_.icr = v; break;
        case 0x0E2: onchip_.ipra = v; break;
        case 0x0E4: onchip_.vcrwdt = static_cast<u16>(v & 0x7F7F); break;
        default: break;
    }
}

void Sh2::onchip_write32(Bus& bus, u32 o, u32 v) {
    switch (o) {
        case 0x100:
        case 0x120: onchip_.dvsr = v; break;
        case 0x104:
        case 0x124: {
            // 32-bit / 32-bit signed division.
            const s32 divisor = static_cast<s32>(onchip_.dvsr);
            const s32 dividend = static_cast<s32>(v);
            onchip_.dvcr |= 1u;
            if (divisor == 0) {
                if (dividend < 0) {
                    onchip_.dvdntl = 0x80000000u;
                    onchip_.dvdnth = 0xFFFFFFFCu | ((v >> 29) & 0x3u);
                } else {
                    onchip_.dvdntl = 0x7FFFFFFFu;
                    onchip_.dvdnth = (v >> 29) & 0x3u;
                }
            } else {
                const s32 q = dividend / divisor;
                const s32 r = dividend % divisor;
                onchip_.dvdntl = static_cast<u32>(q);
                onchip_.dvdnth = static_cast<u32>(r);
            }
            onchip_.dvdntul = onchip_.dvdntl;
            onchip_.dvdntuh = onchip_.dvdnth;
            if (onchip_.dvcr & 0x2u) {
                request_interrupt(static_cast<u8>(onchip_.vcrdiv & 0x7Fu),
                                  static_cast<u8>((onchip_.ipra >> 12) & 0x0Fu));
            }
            break;
        }
        case 0x108:
        case 0x128: onchip_.dvcr = v & 0x3u; break;
        case 0x10C:
        case 0x12C: onchip_.vcrdiv = v & 0x7Fu; break;
        case 0x110:
        case 0x130: onchip_.dvdnth = v; break;
        case 0x114:
        case 0x134: {
            // 64-bit / 32-bit signed division.
            const s32 divisor = static_cast<s32>(onchip_.dvsr);
            const s64 dividend = static_cast<s64>((static_cast<u64>(onchip_.dvdnth) << 32) | onchip_.dvdntl);
            bool overflow = false;
            s64 q = 0;
            s64 r = 0;
            if (divisor == 0) {
                overflow = true;
                q = dividend < 0 ? -0x80000000LL : 0x7FFFFFFFLL;
            } else {
                q = dividend / divisor;
                r = dividend % divisor;
                overflow = q > std::numeric_limits<s32>::max() || q < std::numeric_limits<s32>::min();
            }
            onchip_.dvcr |= 1u;
            onchip_.dvdntl = static_cast<u32>(q);
            onchip_.dvdnth = static_cast<u32>(r);
            onchip_.dvdntul = onchip_.dvdntl;
            onchip_.dvdntuh = onchip_.dvdnth;
            if (overflow) {
                onchip_.dvcr |= 4u;
            }
            if (onchip_.dvcr & 0x2u) {
                request_interrupt(static_cast<u8>(onchip_.vcrdiv & 0x7Fu),
                                  static_cast<u8>((onchip_.ipra >> 12) & 0x0Fu));
            }
            break;
        }
        case 0x118:
        case 0x138: onchip_.dvdntuh = v; break;
        case 0x11C:
        case 0x13C: onchip_.dvdntul = v; break;
        case 0x180: onchip_.sar0 = v; break;
        case 0x184: onchip_.dar0 = v; break;
        case 0x188: onchip_.tcr0 = v & 0xFFFFFFu; break;
        case 0x18C:
            onchip_.chcr0 = v & 0xFFFFu;
            if ((onchip_.dmaor & 0x7u) == 0x1u && (onchip_.chcr0 & 0x3u) == 0x1u) {
                run_dma(bus, 0);
            }
            break;
        case 0x190: onchip_.sar1 = v; break;
        case 0x194: onchip_.dar1 = v; break;
        case 0x198: onchip_.tcr1 = v & 0xFFFFFFu; break;
        case 0x19C:
            onchip_.chcr1 = v & 0xFFFFu;
            if ((onchip_.dmaor & 0x7u) == 0x1u && (onchip_.chcr1 & 0x3u) == 0x1u) {
                run_dma(bus, 1);
            }
            break;
        case 0x1A0: onchip_.vcrdma0 = v & 0xFFFFu; break;
        case 0x1A8: onchip_.vcrdma1 = v & 0xFFFFu; break;
        case 0x1B0:
            onchip_.dmaor = v & 0xFu;
            if ((onchip_.dmaor & 0x7u) == 0x1u) {
                // Channel 0 has priority over channel 1 when both are pending.
                if ((onchip_.chcr0 & 0x3u) == 0x1u) {
                    run_dma(bus, 0);
                }
                if ((onchip_.chcr1 & 0x3u) == 0x1u) {
                    run_dma(bus, 1);
                }
            }
            break;
        case 0x1E0: onchip_.bcr1 = static_cast<u16>((onchip_.bcr1 & 0x8000u) | (v & 0x1FF7u)); break;
        case 0x1E4: onchip_.bcr2 = static_cast<u16>(v & 0xFCu); break;
        case 0x1E8: onchip_.wcr = static_cast<u16>(v); break;
        case 0x1EC: onchip_.mcr = static_cast<u16>(v); break;
        case 0x1F0: onchip_.rtcsr = static_cast<u16>(v); break;
        case 0x1F4: onchip_.rtcnt = static_cast<u16>(v); break;
        case 0x1F8: onchip_.rtcor = static_cast<u16>(v); break;
        default: break;
    }
}

void Sh2::run_dma(Bus& bus, int channel) {
    u32& sar = channel == 0 ? onchip_.sar0 : onchip_.sar1;
    u32& dar = channel == 0 ? onchip_.dar0 : onchip_.dar1;
    u32& tcr = channel == 0 ? onchip_.tcr0 : onchip_.tcr1;
    u32& chcr = channel == 0 ? onchip_.chcr0 : onchip_.chcr1;
    const u32 vcr = channel == 0 ? onchip_.vcrdma0 : onchip_.vcrdma1;

    if ((onchip_.dmaor & 0x7u) != 0x1u || (chcr & 0x3u) != 0x1u) {
        return;
    }
    const u32 size_code = (chcr >> 10) & 0x3u;
    const s32 src_mode = static_cast<s32>((chcr >> 12) & 0x3u);
    const s32 dst_mode = static_cast<s32>((chcr >> 14) & 0x3u);
    s32 src_step = (src_mode == 1) ? 1 : (src_mode == 2 ? -1 : 0);
    s32 dst_step = (dst_mode == 1) ? 1 : (dst_mode == 2 ? -1 : 0);
    u32 unit = 1;
    switch (size_code) {
        case 0: unit = 1; break;
        case 1: unit = 2; break;
        case 2: unit = 4; break;
        case 3: unit = 16; break;  // 4 longwords per transfer
    }
    src_step *= static_cast<s32>(std::min(unit, 4u));
    dst_step *= static_cast<s32>(std::min(unit, 4u));
    u32 remaining = tcr;
    while (remaining != 0 && (remaining & 0xFFFFFFu) != 0) {
        if (size_code == 3) {
            for (int i = 0; i < 4; ++i) {
                write32(bus, dar, read32(bus, sar));
                sar += static_cast<u32>(src_step);
                dar += static_cast<u32>(dst_step);
            }
            --remaining;
        } else if (size_code == 2) {
            write32(bus, dar, read32(bus, sar));
            sar += static_cast<u32>(src_step);
            dar += static_cast<u32>(dst_step);
            --remaining;
        } else if (size_code == 1) {
            write16(bus, dar, read16(bus, sar));
            sar += static_cast<u32>(src_step);
            dar += static_cast<u32>(dst_step);
            --remaining;
        } else {
            write8(bus, dar, read8(bus, sar));
            sar += static_cast<u32>(src_step);
            dar += static_cast<u32>(dst_step);
            --remaining;
        }
        if (remaining == 0xFFFFFFFFu) {
            break;
        }
    }
    tcr = 0;
    chcr |= 0x2u;  // TE
    if (chcr & 0x4u) {
        request_interrupt(static_cast<u8>(vcr & 0x7Fu), static_cast<u8>((onchip_.ipra >> 8) & 0x0Fu));
    }
}

void Sh2::frt_input_capture() {
    onchip_.ftcsr |= 0x80u;  // ICF
    onchip_.ficr = onchip_.frc;
    if ((onchip_.tier & 0x80u) != 0) {
        request_interrupt(static_cast<u8>(onchip_.vcrc & 0x7Fu),
                          static_cast<u8>((onchip_.iprb >> 8) & 0x0Fu));
    }
}

void Sh2::tick_peripherals(Bus& /*bus*/, u32 cycles) {
    if (cycles == 0) {
        return;
    }
    // -----------------------------------------------------------------
    // FRT: free-running timer clocked at SH-2 clock / 8, /32 or /128.
    // -----------------------------------------------------------------
    const u32 cks = onchip_.tcr & 0x03u;
    if (cks != 0x03u) {
        const u32 shift = cks == 0 ? 3u : (cks == 1 ? 5u : 7u);
        const u32 total = cycles + onchip_.frc_leftover;
        const u32 inc = total >> shift;
        onchip_.frc_leftover = total & ((1u << shift) - 1u);
        if (inc != 0) {
            const u32 old = onchip_.frc;
            u32 now = old + inc;
            if (old < onchip_.ocra && now >= onchip_.ocra) {
                if (onchip_.tier & 0x08u) {
                    request_interrupt(static_cast<u8>(onchip_.vcrc & 0x7Fu),
                                      static_cast<u8>((onchip_.iprb >> 8) & 0x0Fu));
                }
                if (onchip_.ftcsr & 0x01u) {  // CCLRA: clear FRC on compare match A
                    now = 0;
                    onchip_.frc_leftover = 0;
                }
                onchip_.ftcsr |= 0x08u;
            }
            if (old < onchip_.ocrb && now >= onchip_.ocrb) {
                if (onchip_.tier & 0x04u) {
                    request_interrupt(static_cast<u8>(onchip_.vcrc & 0x7Fu),
                                      static_cast<u8>((onchip_.iprb >> 8) & 0x0Fu));
                }
                onchip_.ftcsr |= 0x04u;
            }
            if (now > 0xFFFFu) {
                if (onchip_.tier & 0x02u) {
                    request_interrupt(static_cast<u8>((onchip_.vcrd >> 8) & 0x7Fu),
                                      static_cast<u8>((onchip_.iprb >> 8) & 0x0Fu));
                }
                onchip_.ftcsr |= 0x02u;
            }
            onchip_.frc = static_cast<u16>(now & 0xFFFFu);
        }
    }

    // -----------------------------------------------------------------
    // WDT interval timer (clock = SH-2 clock / 2^(CKS+1)).
    // WTCSR: bit 7 OVF, bit 5 TME, bits 0-2 CKS.
    // -----------------------------------------------------------------
    if ((onchip_.wtcsr & 0x20u) != 0 && (onchip_.wtcsr & 0x80u) == 0) {
        const u32 shift = (onchip_.wtcsr & 0x07u) + 1u;
        const u32 total = cycles + onchip_.wdt_leftover;
        const u32 inc = total >> shift;
        onchip_.wdt_leftover = total & ((1u << shift) - 1u);
        if (inc != 0) {
            u32 now = static_cast<u32>(onchip_.wtcnt) + inc;
            if (now > 0xFFu) {
                // Interval timer mode raises the ITI interrupt (vector VCRWDT).
                onchip_.wtcsr |= 0x80u;
                request_interrupt(static_cast<u8>((onchip_.vcrwdt >> 8) & 0x7Fu),
                                  static_cast<u8>((onchip_.ipra >> 4) & 0x0Fu));
            }
            onchip_.wtcnt = static_cast<u8>(now & 0xFFu);
        }
    }
}

namespace {

// Helper used by ADDV/SUBV to compute signed overflow.
inline bool add_overflow(u32 a, u32 b, u32 result) {
    return ((~(a ^ b)) & (a ^ result) & 0x80000000u) != 0;
}
inline bool sub_overflow(u32 a, u32 b, u32 result) {
    return (((a ^ b)) & (a ^ result) & 0x80000000u) != 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// Interrupt delivery
// ---------------------------------------------------------------------------
bool Sh2::take_interrupt(Bus& bus) {
    if (interrupts_.empty()) {
        return false;
    }
    const u8 mask = interrupt_mask();
    std::size_t best = interrupts_.size();
    u8 best_level = mask;
    for (std::size_t i = 0; i < interrupts_.size(); ++i) {
        if (interrupts_[i].level > best_level) {
            best_level = interrupts_[i].level;
            best = i;
        }
    }
    if (best == interrupts_.size()) {
        return false;
    }
    const u8 vector = interrupts_[best].vector;
    interrupts_.erase(interrupts_.begin() + static_cast<std::ptrdiff_t>(best));

    // Push SR then PC; update I3-I0; fetch the vector from VBR + vector*4.
    state_.r[15] -= 4;
    write32(bus, state_.r[15], state_.sr);
    state_.r[15] -= 4;
    write32(bus, state_.r[15], state_.pc);
    state_.sr = (state_.sr & ~kSrInterruptMaskField) | ((static_cast<u32>(best_level) & 0x0Fu) << 4);
    state_.in_delay_slot = false;
    state_.pc = read32(bus, state_.vbr + (static_cast<u32>(vector) << 2));
    sleeping_ = false;
    cycles_ += 5;
    return true;
}

Sh2::StepStatus Sh2::step(Bus& bus) {
    ++step_attempts_;
    sleeping_ = false;
    if (!state_.in_delay_slot && take_interrupt(bus)) {
        return StepStatus::Exception;
    }
    return execute(bus);
}

Sh2::StepStatus Sh2::execute(Bus& bus) {
    u32* r = state_.r.data();
    const u32 pc = state_.pc;
    const bool was_slot = state_.in_delay_slot;
    const u32 sequential = was_slot ? state_.delay_target : pc + 2u;
    state_.in_delay_slot = false;

    const u16 w = read16(bus, pc);
    u32 new_pc = sequential;
    bool delayed = false;
    u32 delayed_target = 0;
    u32 cycles = 1;

    const u32 t = w >> 12;
    const u32 n = (w >> 8) & 0x0Fu;
    const u32 m = (w >> 4) & 0x0Fu;
    const u32 d = w & 0x0Fu;

    auto set_t = [&](bool value) {
        state_.sr = value ? (state_.sr | kSrT) : (state_.sr & ~kSrT);
    };
    auto get_t = [&]() -> bool { return (state_.sr & kSrT) != 0; };

    auto branch_delayed = [&](u32 target, u32 cost) {
        delayed = true;
        delayed_target = target;
        cycles = cost;
    };

    switch (t) {
        case 0x0: {
            switch (d) {
                case 0x2:
                    switch (m) {
                        case 0: r[n] = state_.sr; break;   // STC SR,Rn
                        case 1: r[n] = state_.gbr; break;  // STC GBR,Rn
                        case 2: r[n] = state_.vbr; break;  // STC VBR,Rn
                        default: ++illegal_instructions_; break;
                    }
                    break;
                case 0x3:
                    if (m == 0) {  // BSRF Rn
                        state_.pr = pc + 4u;
                        branch_delayed(pc + 4u + r[n], 2);
                    } else if (m == 2) {  // BRAF Rn
                        branch_delayed(pc + 4u + r[n], 2);
                    } else {
                        ++illegal_instructions_;
                    }
                    break;
                case 0x4: write8(bus, r[n] + r[0], static_cast<u8>(r[m])); break;   // MOV.B Rm,@(R0,Rn)
                case 0x5: write16(bus, r[n] + r[0], static_cast<u16>(r[m])); break;  // MOV.W
                case 0x6: write32(bus, r[n] + r[0], r[m]); break;                    // MOV.L
                case 0x7:  // MUL.L Rm,Rn
                    state_.macl = static_cast<u32>(static_cast<u64>(r[n]) * static_cast<u64>(r[m]));
                    cycles = 2;
                    break;
                case 0x8:
                    if (m == 0) {
                        set_t(false);  // CLRT
                    } else if (m == 1) {
                        set_t(true);  // SETT
                    } else if (m == 2) {
                        state_.mach = 0;
                        state_.macl = 0;  // CLRMAC
                    } else {
                        ++illegal_instructions_;
                    }
                    break;
                case 0x9:
                    if (m == 0) {
                        // NOP
                    } else if (m == 1) {
                        // DIV0U
                        state_.sr &= ~(kSrM | kSrQ | kSrT);
                    } else if (m == 2) {
                        r[n] = get_t() ? 1u : 0u;  // MOVT Rn
                    } else {
                        ++illegal_instructions_;
                    }
                    break;
                case 0xA:
                    switch (m) {
                        case 0: r[n] = state_.mach; break;  // STS MACH,Rn
                        case 1: r[n] = state_.macl; break;  // STS MACL,Rn
                        case 2: r[n] = state_.pr; break;    // STS PR,Rn
                        default: ++illegal_instructions_; break;
                    }
                    break;
                case 0xB:
                    if (m == 0) {  // RTS
                        branch_delayed(state_.pr, 2);
                    } else if (m == 1) {  // SLEEP
                        sleeping_ = true;
                        cycles = 3;
                    } else if (m == 2) {  // RTE
                        const u32 new_pc_rte = read32(bus, r[15]);
                        r[15] += 4;
                        state_.sr = read32(bus, r[15]) & kSrValidBits;
                        r[15] += 4;
                        branch_delayed(new_pc_rte, 4);
                    } else {
                        ++illegal_instructions_;
                    }
                    break;
                case 0xC: r[n] = static_cast<s32>(static_cast<s8>(read8(bus, r[m] + r[0]))); break;  // MOV.B @(R0,Rm),Rn
                case 0xD: r[n] = static_cast<s32>(static_cast<s16>(read16(bus, r[m] + r[0]))); break;  // MOV.W
                case 0xE: r[n] = read32(bus, r[m] + r[0]); break;  // MOV.L
                case 0xF: {  // MAC.L @Rm+,@Rn+
                    const s32 a = static_cast<s32>(read32(bus, r[n]));
                    r[n] += 4;
                    const s32 b = static_cast<s32>(read32(bus, r[m]));
                    r[m] += 4;
                    const s64 product = static_cast<s64>(a) * static_cast<s64>(b);
                    const s64 acc = static_cast<s64>((static_cast<u64>(state_.mach) << 32) | state_.macl) + product;
                    if (state_.sr & kSrS) {
                        // Saturation mode: clamp the 64-bit sum to signed 32 bits.
                        s64 clamped = acc;
                        if (clamped > std::numeric_limits<s32>::max()) clamped = std::numeric_limits<s32>::max();
                        if (clamped < std::numeric_limits<s32>::min()) clamped = std::numeric_limits<s32>::min();
                        state_.macl = static_cast<u32>(clamped);
                        state_.mach = clamped < 0 ? 0xFFFFFFFFu : 0u;
                    } else {
                        state_.macl = static_cast<u32>(acc & 0xFFFFFFFFLL);
                        state_.mach = static_cast<u32>(static_cast<u64>(acc) >> 32);
                    }
                    cycles = 3;
                    break;
                }
                default:
                    ++illegal_instructions_;
                    break;
            }
            break;
        }
        case 0x1:  // MOV.L Rm,@(disp*4,Rn)  (4-bit displacement, scaled by 4)
            write32(bus, r[n] + d * 4u, r[m]);
            break;
        case 0x2: {
            switch (d) {
                case 0x0: write8(bus, r[n], static_cast<u8>(r[m])); break;
                case 0x1: write16(bus, r[n], static_cast<u16>(r[m])); break;
                case 0x2: write32(bus, r[n], r[m]); break;
                case 0x4: r[n] -= 1; write8(bus, r[n], static_cast<u8>(r[m])); break;
                case 0x5: r[n] -= 2; write16(bus, r[n], static_cast<u16>(r[m])); break;
                case 0x6: r[n] -= 4; write32(bus, r[n], r[m]); break;
                case 0x7:  // DIV0S Rm,Rn
                    state_.sr = (state_.sr & ~(kSrQ | kSrM | kSrT)) |
                                ((r[n] & 0x80000000u) ? kSrQ : 0u) |
                                ((r[m] & 0x80000000u) ? kSrM : 0u);
                    if (static_cast<bool>(r[n] & 0x80000000u) != static_cast<bool>(r[m] & 0x80000000u)) {
                        state_.sr |= kSrT;
                    }
                    break;
                case 0x8: set_t((r[n] & r[m]) == 0); break;  // TST
                case 0x9: r[n] &= r[m]; break;               // AND
                case 0xA: r[n] ^= r[m]; break;               // XOR
                case 0xB: r[n] |= r[m]; break;               // OR
                case 0xC: {  // CMP/STR: T=1 if any byte is equal
                    const u32 diff = r[n] ^ r[m];
                    set_t(((diff & 0xFFu) == 0) || ((diff & 0xFF00u) == 0) || ((diff & 0xFF0000u) == 0) ||
                          ((diff & 0xFF000000u) == 0));
                    break;
                }
                case 0xD: {  // XTRCT Rm,Rn
                    const u32 temp = (r[m] << 16) & 0xFFFF0000u;
                    r[n] = ((r[n] >> 16) & 0x0000FFFFu) | temp;
                    break;
                }
                case 0xE:  // MULU.W Rm,Rn
                    state_.macl = static_cast<u32>(r[n] & 0xFFFFu) * static_cast<u32>(r[m] & 0xFFFFu);
                    break;
                case 0xF:  // MULS.W Rm,Rn
                    state_.macl = static_cast<u32>(static_cast<s32>(static_cast<s16>(r[n] & 0xFFFFu)) *
                                                   static_cast<s32>(static_cast<s16>(r[m] & 0xFFFFu)));
                    break;
                default: ++illegal_instructions_; break;
            }
            break;
        }
        case 0x3: {
            switch (d) {
                case 0x0: set_t(r[n] == r[m]); break;                                    // CMP/EQ
                case 0x2: set_t(r[n] >= r[m]); break;                                    // CMP/HS
                case 0x3: set_t(static_cast<s32>(r[n]) >= static_cast<s32>(r[m])); break;  // CMP/GE
                case 0x4: {  // DIV1 Rm,Rn
                    const bool old_q = (state_.sr & kSrQ) != 0;
                    const bool m_bit = (state_.sr & kSrM) != 0;
                    bool q_bit = (r[n] & 0x80000000u) != 0;
                    r[n] = (r[n] << 1) | (get_t() ? 1u : 0u);
                    if (!old_q) {
                        if (!m_bit) {
                            const u32 tmp0 = r[n];
                            r[n] -= r[m];
                            const bool tmp1 = r[n] > tmp0;
                            q_bit = q_bit ? !tmp1 : tmp1;
                        } else {
                            const u32 tmp0 = r[n];
                            r[n] += r[m];
                            const bool tmp1 = r[n] < tmp0;
                            q_bit = q_bit ? tmp1 : !tmp1;
                        }
                    } else {
                        if (!m_bit) {
                            const u32 tmp0 = r[n];
                            r[n] += r[m];
                            const bool tmp1 = r[n] < tmp0;
                            q_bit = q_bit ? !tmp1 : tmp1;
                        } else {
                            const u32 tmp0 = r[n];
                            r[n] -= r[m];
                            const bool tmp1 = r[n] > tmp0;
                            q_bit = q_bit ? tmp1 : !tmp1;
                        }
                    }
                    state_.sr = (state_.sr & ~kSrQ) | (q_bit ? kSrQ : 0u);
                    set_t(q_bit == m_bit);
                    cycles = 1;
                    break;
                }
                case 0x5: {  // DMULU.L Rm,Rn: unsigned 32x32 -> 64 (MACH:MACL)
                    const u64 result = static_cast<u64>(r[n]) * static_cast<u64>(r[m]);
                    state_.macl = static_cast<u32>(result);
                    state_.mach = static_cast<u32>(result >> 32);
                    cycles = 2;
                    break;
                }
                case 0x6: set_t(r[n] > r[m]); break;                                    // CMP/HI
                case 0x7: set_t(static_cast<s32>(r[n]) > static_cast<s32>(r[m])); break;  // CMP/GT
                case 0x8: r[n] -= r[m]; break;                                          // SUB
                case 0xA: {  // SUBC Rm,Rn
                    const u32 tmp1 = r[n] - r[m];
                    const u32 tmp0 = r[n];
                    const u32 result = tmp1 - (get_t() ? 1u : 0u);
                    bool borrow = tmp0 < tmp1;
                    if (tmp1 < result) borrow = true;
                    r[n] = result;
                    set_t(borrow);
                    break;
                }
                case 0xB: {  // SUBV Rm,Rn
                    const u32 result = r[n] - r[m];
                    set_t(sub_overflow(r[n], r[m], result));
                    r[n] = result;
                    break;
                }
                case 0xC: r[n] += r[m]; break;  // ADD
                case 0xD: {  // DMULS.L Rm,Rn: signed 32x32 -> 64 (MACH:MACL)
                    const s64 result = static_cast<s64>(static_cast<s32>(r[n])) *
                                       static_cast<s64>(static_cast<s32>(r[m]));
                    state_.macl = static_cast<u32>(static_cast<u64>(result));
                    state_.mach = static_cast<u32>(static_cast<u64>(result) >> 32);
                    cycles = 2;
                    break;
                }
                case 0xE: {  // ADDC Rm,Rn
                    const u32 tmp1 = r[n] + r[m];
                    const u32 tmp0 = r[n];
                    const u32 result = tmp1 + (get_t() ? 1u : 0u);
                    bool carry = tmp0 > tmp1;
                    if (tmp1 > result) carry = true;
                    r[n] = result;
                    set_t(carry);
                    break;
                }
                case 0xF: {  // ADDV Rm,Rn
                    const u32 result = r[n] + r[m];
                    set_t(add_overflow(r[n], r[m], result));
                    r[n] = result;
                    break;
                }
                default: ++illegal_instructions_; break;
            }
            break;
        }
        case 0x4: {
            const u32 key = w & 0xF0FFu;
            if ((w & 0xF00Fu) == 0x400Fu) {  // MAC.W @Rm+,@Rn+
                const s16 a = static_cast<s16>(read16(bus, r[n]));
                r[n] += 2;
                const s16 b = static_cast<s16>(read16(bus, r[m]));
                r[m] += 2;
                const s32 product = static_cast<s32>(a) * static_cast<s32>(b);
                if (state_.sr & kSrS) {
                    const s64 sum = static_cast<s64>(static_cast<s32>(state_.macl)) + product;
                    if (sum > std::numeric_limits<s32>::max()) {
                        state_.macl = 0x7FFFFFFFu;
                    } else if (sum < std::numeric_limits<s32>::min()) {
                        state_.macl = 0x80000000u;
                    } else {
                        state_.macl = static_cast<u32>(sum);
                    }
                } else {
                    const s64 sum = static_cast<s64>((static_cast<u64>(state_.mach) << 32) | state_.macl) + product;
                    state_.macl = static_cast<u32>(static_cast<u64>(sum));
                    state_.mach = static_cast<u32>(static_cast<u64>(sum) >> 32);
                }
                cycles = 3;
                break;
            }
            switch (key) {
                case 0x4000: set_t((r[n] & 0x80000000u) != 0); r[n] <<= 1; break;  // SHLL
                case 0x4001: set_t((r[n] & 1u) != 0); r[n] >>= 1; break;           // SHLR
                case 0x4004: {  // ROTL
                    const bool t_bit = (r[n] & 0x80000000u) != 0;
                    r[n] = (r[n] << 1) | (t_bit ? 1u : 0u);
                    set_t(t_bit);
                    break;
                }
                case 0x4005: {  // ROTR
                    const bool t_bit = (r[n] & 1u) != 0;
                    r[n] = (r[n] >> 1) | (t_bit ? 0x80000000u : 0u);
                    set_t(t_bit);
                    break;
                }
                case 0x4008: r[n] <<= 2; break;   // SHLL2
                case 0x4009: r[n] >>= 2; break;   // SHLR2
                case 0x4010: --r[n]; set_t(r[n] == 0); break;                     // DT
                case 0x4011: set_t(static_cast<s32>(r[n]) >= 0); break;           // CMP/PZ
                case 0x4015: set_t(static_cast<s32>(r[n]) > 0); break;            // CMP/PL
                case 0x4018: r[n] <<= 8; break;   // SHLL8
                case 0x4019: r[n] >>= 8; break;   // SHLR8
                case 0x4020: set_t((r[n] & 0x80000000u) != 0); r[n] <<= 1; break;  // SHAL
                case 0x4021: set_t((r[n] & 1u) != 0); r[n] = static_cast<u32>(static_cast<s32>(r[n]) >> 1); break;  // SHAR
                case 0x4024: {  // ROTCL
                    const bool t_bit = (r[n] & 0x80000000u) != 0;
                    r[n] = (r[n] << 1) | (get_t() ? 1u : 0u);
                    set_t(t_bit);
                    break;
                }
                case 0x4025: {  // ROTCR
                    const bool t_bit = (r[n] & 1u) != 0;
                    r[n] = (r[n] >> 1) | (get_t() ? 0x80000000u : 0u);
                    set_t(t_bit);
                    break;
                }
                case 0x4028: r[n] <<= 16; break;  // SHLL16
                case 0x4029: r[n] >>= 16; break;  // SHLR16
                case 0x4002: r[15] -= 4; write32(bus, r[15], state_.mach); cycles = 2; break;  // STS.L MACH,@-R15
                case 0x4012: r[15] -= 4; write32(bus, r[15], state_.macl); cycles = 2; break;
                case 0x4022: r[15] -= 4; write32(bus, r[15], state_.pr); cycles = 2; break;
                case 0x4003: r[15] -= 4; write32(bus, r[15], state_.sr); cycles = 2; break;
                case 0x4013: r[15] -= 4; write32(bus, r[15], state_.gbr); cycles = 2; break;
                case 0x4023: r[15] -= 4; write32(bus, r[15], state_.vbr); cycles = 2; break;
                case 0x4006: state_.mach = read32(bus, r[n]); r[n] += 4; cycles = 2; break;  // LDS.L @Rn+,MACH
                case 0x4016: state_.macl = read32(bus, r[n]); r[n] += 4; cycles = 2; break;
                case 0x4026: state_.pr = read32(bus, r[n]); r[n] += 4; cycles = 2; break;
                case 0x4007: state_.sr = read32(bus, r[n]) & kSrValidBits; r[n] += 4; cycles = 2; break;  // LDC.L @Rn+,SR
                case 0x4017: state_.gbr = read32(bus, r[n]); r[n] += 4; cycles = 2; break;
                case 0x4027: state_.vbr = read32(bus, r[n]); r[n] += 4; cycles = 2; break;
                case 0x400A: state_.mach = r[n]; break;  // LDS Rn,MACH
                case 0x401A: state_.macl = r[n]; break;
                case 0x402A: state_.pr = r[n]; break;
                case 0x400E: state_.sr = r[n] & kSrValidBits; break;  // LDC Rn,SR
                case 0x401E: state_.gbr = r[n]; break;
                case 0x402E: state_.vbr = r[n]; break;
                case 0x400B: state_.pr = pc + 4u; branch_delayed(r[n], 2); break;  // JSR @Rn
                case 0x402B: branch_delayed(r[n], 2); break;                       // JMP @Rn
                case 0x401B: {  // TAS.B @Rn
                    const u8 value = read8(bus, r[n]);
                    set_t(value == 0);
                    write8(bus, r[n], static_cast<u8>(value | 0x80u));
                    cycles = 3;
                    break;
                }
                default: ++illegal_instructions_; break;
            }
            break;
        }
        case 0x5:  // MOV.L @(disp*4,Rm),Rn  (4-bit displacement, scaled by 4)
            r[n] = read32(bus, r[m] + d * 4u);
            break;
        case 0x6: {
            switch (d) {
                case 0x0: r[n] = static_cast<s32>(static_cast<s8>(read8(bus, r[m]))); break;
                case 0x1: r[n] = static_cast<s32>(static_cast<s16>(read16(bus, r[m]))); break;
                case 0x2: r[n] = read32(bus, r[m]); break;
                case 0x3: r[n] = r[m]; break;
                case 0x4: {
                    const u8 value = read8(bus, r[m]);
                    if (n != m) r[m] += 1;
                    r[n] = static_cast<s32>(static_cast<s8>(value));
                    break;
                }
                case 0x5: {
                    const u16 value = read16(bus, r[m]);
                    if (n != m) r[m] += 2;
                    r[n] = static_cast<s32>(static_cast<s16>(value));
                    break;
                }
                case 0x6: {
                    const u32 value = read32(bus, r[m]);
                    if (n != m) r[m] += 4;
                    r[n] = value;
                    break;
                }
                case 0x7: r[n] = ~r[m]; break;  // NOT
                case 0x8:  // SWAP.B
                    r[n] = (r[m] & 0xFFFF0000u) | ((r[m] & 0x000000FFu) << 8) | ((r[m] >> 8) & 0x000000FFu);
                    break;
                case 0x9: r[n] = (r[m] << 16) | (r[m] >> 16); break;  // SWAP.W
                case 0xA: r[n] = 0u - r[m]; break;                     // NEG
                case 0xB: {  // NEGC
                    const u32 temp = 0u - r[m];
                    const u32 result = temp - (get_t() ? 1u : 0u);
                    bool borrow = (r[m] != 0) || get_t();
                    if (temp < result) borrow = true;
                    r[n] = result;
                    set_t(borrow);
                    break;
                }
                case 0xC: r[n] = r[m] & 0xFFu; break;         // EXTU.B
                case 0xD: r[n] = r[m] & 0xFFFFu; break;       // EXTU.W
                case 0xE: r[n] = static_cast<s32>(static_cast<s8>(r[m] & 0xFFu)); break;    // EXTS.B
                case 0xF: r[n] = static_cast<s32>(static_cast<s16>(r[m] & 0xFFFFu)); break;  // EXTS.W
            }
            break;
        }
        case 0x7:  // ADD #imm,Rn
            r[n] += static_cast<u32>(sext8(w));
            break;
        case 0x8: {
            const u32 b = (w >> 8) & 0x0Fu;
            switch (b) {
                // The register operand is bits 7..4 (Rm); bits 11..8 hold the
                // sub-opcode. MOV.B/W R0,@(disp,Rm) / @(disp,Rm),R0 use a
                // 4-bit displacement (low nibble) scaled by 1 or 2; CMP/EQ and
                // the branches use the full 8-bit immediate.
                case 0x0: write8(bus, r[m] + d, static_cast<u8>(r[0])); break;        // MOV.B R0,@(disp,Rm)
                case 0x1: write16(bus, r[m] + d * 2u, static_cast<u16>(r[0])); break;  // MOV.W R0,@(disp*2,Rm)
                case 0x4: r[0] = static_cast<s32>(static_cast<s8>(read8(bus, r[m] + d))); break;
                case 0x5: r[0] = static_cast<s32>(static_cast<s16>(read16(bus, r[m] + d * 2u))); break;
                case 0x8: set_t(r[0] == static_cast<u32>(sext8(w))); break;  // CMP/EQ #imm,R0
                case 0x9:  // BT
                    if (get_t()) new_pc = pc + 4u + static_cast<u32>(sext8(w) * 2);
                    break;
                case 0xB:  // BF
                    if (!get_t()) new_pc = pc + 4u + static_cast<u32>(sext8(w) * 2);
                    break;
                case 0xD:  // BT/S
                    if (get_t()) branch_delayed(pc + 4u + static_cast<u32>(sext8(w) * 2), 2);
                    break;
                case 0xF:  // BF/S
                    if (!get_t()) branch_delayed(pc + 4u + static_cast<u32>(sext8(w) * 2), 2);
                    break;
                default: ++illegal_instructions_; break;
            }
            break;
        }
        case 0x9:  // MOV.W @(disp*2,PC),Rn
            r[n] = static_cast<s32>(static_cast<s16>(read16(bus, pc + 4u + (w & 0xFFu) * 2u)));
            break;
        case 0xA:  // BRA
            branch_delayed(pc + 4u + static_cast<u32>(sext12(w) * 2), 2);
            break;
        case 0xB:  // BSR
            state_.pr = pc + 4u;
            branch_delayed(pc + 4u + static_cast<u32>(sext12(w) * 2), 2);
            break;
        case 0xC: {
            const u32 b = (w >> 8) & 0x0Fu;
            switch (b) {
                case 0x0: write8(bus, state_.gbr + (w & 0xFFu), static_cast<u8>(r[0])); break;
                case 0x1: write16(bus, state_.gbr + (w & 0xFFu) * 2u, static_cast<u16>(r[0])); break;
                case 0x2: write32(bus, state_.gbr + (w & 0xFFu) * 4u, r[0]); break;
                case 0x3: {  // TRAPA #imm
                    r[15] -= 4;
                    write32(bus, r[15], state_.sr);
                    r[15] -= 4;
                    write32(bus, r[15], pc + 2u);
                    new_pc = read32(bus, state_.vbr + ((w & 0xFFu) << 2));
                    cycles = 8;
                    break;
                }
                case 0x4: r[0] = static_cast<s32>(static_cast<s8>(read8(bus, state_.gbr + (w & 0xFFu)))); break;
                case 0x5: r[0] = static_cast<s32>(static_cast<s16>(read16(bus, state_.gbr + (w & 0xFFu) * 2u))); break;
                case 0x6: r[0] = read32(bus, state_.gbr + (w & 0xFFu) * 4u); break;
                case 0x7:  // MOVA @(disp*4,PC),R0
                    r[0] = ((pc + 4u) & ~3u) + ((w & 0xFFu) << 2);
                    break;
                case 0x8: set_t((r[0] & (w & 0xFFu)) == 0); break;  // TST #imm,R0
                case 0x9: r[0] &= (w & 0xFFu); break;               // AND #imm,R0
                case 0xA: r[0] ^= (w & 0xFFu); break;               // XOR #imm,R0
                case 0xB: r[0] |= (w & 0xFFu); break;               // OR #imm,R0
                case 0xC: {  // TST.B #imm,@(R0,GBR)
                    const u8 value = read8(bus, state_.gbr + r[0]);
                    set_t((value & (w & 0xFFu)) == 0);
                    cycles = 3;
                    break;
                }
                case 0xD: {  // AND.B #imm,@(R0,GBR)
                    const u32 address = state_.gbr + r[0];
                    const u8 value = read8(bus, address);
                    write8(bus, address, static_cast<u8>(value & (w & 0xFFu)));
                    cycles = 3;
                    break;
                }
                case 0xE: {  // XOR.B #imm,@(R0,GBR)
                    const u32 address = state_.gbr + r[0];
                    const u8 value = read8(bus, address);
                    write8(bus, address, static_cast<u8>(value ^ (w & 0xFFu)));
                    cycles = 3;
                    break;
                }
                case 0xF: {  // OR.B #imm,@(R0,GBR)
                    const u32 address = state_.gbr + r[0];
                    const u8 value = read8(bus, address);
                    write8(bus, address, static_cast<u8>(value | (w & 0xFFu)));
                    cycles = 3;
                    break;
                }
            }
            break;
        }
        case 0xD:  // MOV.L @(disp*4,PC),Rn
            r[n] = read32(bus, ((pc + 4u) & ~3u) + ((w & 0xFFu) << 2));
            break;
        case 0xE:  // MOV #imm,Rn
            r[n] = static_cast<u32>(sext8(w));
            break;
        default:  // 0xFxxx: no FPU on SH7604
            ++illegal_instructions_;
            break;
    }

    if (delayed) {
        state_.in_delay_slot = true;
        state_.delay_target = delayed_target;
        state_.pc = pc + 2u;
    } else {
        state_.pc = new_pc;
    }
    cycles_ += cycles;
    ++instructions_;
    return StepStatus::Ok;
}

u64 Sh2::state_hash() const {
    u64 hash = verify::kFnvOffsetBasis;
    for (u32 value : state_.r) {
        hash = verify::fnv1a64_update_u32(hash, value);
    }
    hash = verify::fnv1a64_update_u32(hash, state_.pc);
    hash = verify::fnv1a64_update_u32(hash, state_.pr);
    hash = verify::fnv1a64_update_u32(hash, state_.gbr);
    hash = verify::fnv1a64_update_u32(hash, state_.vbr);
    hash = verify::fnv1a64_update_u32(hash, state_.mach);
    hash = verify::fnv1a64_update_u32(hash, state_.macl);
    hash = verify::fnv1a64_update_u32(hash, state_.macs);
    hash = verify::fnv1a64_update_u32(hash, state_.sr);
    hash = verify::fnv1a64_update_u32(hash, state_.in_delay_slot ? 1u : 0u);
    hash = verify::fnv1a64_update_u32(hash, state_.delay_target);
    return hash;
}

}  // namespace wach
