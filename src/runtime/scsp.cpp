#include "runtime/scsp.hpp"

#include <utility>

namespace wach {

namespace {

constexpr u32 kSamplesPerSecond = 44100u;
constexpr u32 kLinesPerSecond = 60u * 263u;  // NTSC 263 lines at 60 Hz
constexpr u32 kTimerThreshold = 0xFF00u;

}  // namespace

Scsp::Scsp() = default;

void Scsp::reset() {
    regs_.clear();
    scieb_ = 0;
    scipd_ = 0;
    mcieb_ = 0;
    mcipd_ = 0;
    scilv0_ = 0;
    scilv1_ = 0;
    scilv2_ = 0;
    mem4b_ = 0;
    mvol_ = 0;
    timacnt_ = kTimerThreshold;
    timbcnt_ = kTimerThreshold;
    timccnt_ = kTimerThreshold;
    timasd_ = 0;
    timbsd_ = 0;
    timcsd_ = 0;
    midflag_ = 0x09;
    sound_irq_level_ = 0;
    sample_accum_ = 0;
}

u32 Scsp::read(u32 offset, AccessSize size) {
    offset &= 0xFFFu;
    switch (size) {
        case AccessSize::Byte:
            return read_reg_byte(offset);
        case AccessSize::Word:
            return read_reg_word(offset);
        case AccessSize::Long: {
            const u32 hi = read_reg_word(offset);
            const u32 lo = read_reg_word(offset + 2u);
            return (hi << 16) | lo;
        }
    }
    return 0;
}

void Scsp::write(u32 offset, u32 value, AccessSize size) {
    offset &= 0xFFFu;
    switch (size) {
        case AccessSize::Byte:
            write_reg_byte(offset, static_cast<u8>(value & 0xFFu));
            break;
        case AccessSize::Word:
            write_reg_word(offset, static_cast<u16>(value & 0xFFFFu));
            break;
        case AccessSize::Long:
            write_reg_word(offset, static_cast<u16>((value >> 16) & 0xFFFFu));
            write_reg_word(offset + 2u, static_cast<u16>(value & 0xFFFFu));
            break;
    }
}

u8 Scsp::read_m68k8(u32 offset) { return read_reg_byte(offset); }

u16 Scsp::read_m68k16(u32 offset) { return read_reg_word(offset); }

void Scsp::write_m68k8(u32 offset, u8 value) { write_reg_byte(offset, value); }

void Scsp::write_m68k16(u32 offset, u16 value) { write_reg_word(offset, value); }

u16 Scsp::read_reg_word(u32 offset) {
    offset &= 0xFFEu;
    if (offset < 0x400u) {
        return static_cast<u16>(regs_.read(offset, AccessSize::Word));
    }
    switch (offset & 0x3Fu) {
        case 0x00:
            // MEM4MB/DAC18B/VER/MVOL: version nibble reads back as zero.
            return static_cast<u16>(regs_.read(offset, AccessSize::Word) & 0xFF0Fu);
        case 0x04:
            // MIDI flags (high byte) / MIBUF (low byte, empty = 0).
            return static_cast<u16>(static_cast<u16>(midflag_) << 8);
        case 0x06:
            // MOBUF read port.
            return 0;
        case 0x18:
            return static_cast<u16>(static_cast<u16>(timasd_ & 7u) << 8);
        case 0x1A:
            return static_cast<u16>(static_cast<u16>(timbsd_ & 7u) << 8);
        case 0x1C:
            return static_cast<u16>(static_cast<u16>(timcsd_ & 7u) << 8);
        case 0x1E:
            return scieb_;
        case 0x20:
            return scipd_;
        case 0x24:
            return scilv0_;
        case 0x26:
            return scilv1_;
        case 0x28:
            return scilv2_;
        case 0x2A:
            return mcieb_;
        case 0x2C:
            return mcipd_;
        default:
            return static_cast<u16>(regs_.read(offset, AccessSize::Word));
    }
}

u8 Scsp::read_reg_byte(u32 offset) {
    offset &= 0xFFFu;
    if (offset < 0x400u) {
        return static_cast<u8>(regs_.read(offset, AccessSize::Byte));
    }
    const u32 aligned = offset & 0xFFEu;
    const u16 word = read_reg_word(aligned);
    return (offset & 1u) != 0u ? static_cast<u8>(word & 0xFFu)
                               : static_cast<u8>((word >> 8) & 0xFFu);
}

void Scsp::write_reg_word(u32 offset, u16 value) {
    offset &= 0xFFEu;
    regs_.write(offset, value, AccessSize::Word);
    if (offset < 0x400u) {
        return;  // 32 sound slot register blocks; synthesis is TODO(M3).
    }
    switch (offset & 0x3Fu) {
        case 0x00:
            mem4b_ = (static_cast<u32>(value) >> 9) & 1u;
            mvol_ = static_cast<u32>(value) & 0x0Fu;
            return;
        case 0x0A:
        case 0x0C:
        case 0x0E:
        case 0x10:
        case 0x12:
        case 0x14:
        case 0x16:
            // DSP coefficient / MADRS / DMA fields: stored, not executed yet.
            return;
        case 0x18:
            timasd_ = static_cast<u8>((value >> 8) & 7u);
            timacnt_ = static_cast<u32>(value & 0xFFu) << 8;
            return;
        case 0x1A:
            timbsd_ = static_cast<u8>((value >> 8) & 7u);
            timbcnt_ = static_cast<u32>(value & 0xFFu) << 8;
            return;
        case 0x1C:
            timcsd_ = static_cast<u8>((value >> 8) & 7u);
            timccnt_ = static_cast<u32>(value & 0xFFu) << 8;
            return;
        case 0x1E:
            scieb_ = value;
            for (u32 i = 0; i < 11u; ++i) {
                const u32 bit = 1u << i;
                if ((scieb_ & bit) != 0u && (scipd_ & bit) != 0u) {
                    trigger_sound_interrupt(bit);
                }
            }
            return;
        case 0x20:
            if ((value & 0x20u) != 0u) {
                sound_interrupt(0x20u);
            }
            return;
        case 0x22:
            scipd_ = static_cast<u16>(scipd_ & static_cast<u16>(~value));
            return;
        case 0x24:
            scilv0_ = value;
            return;
        case 0x26:
            scilv1_ = value;
            return;
        case 0x28:
            scilv2_ = value;
            return;
        case 0x2A:
            mcieb_ = value;
            return;
        case 0x2C:
            if ((value & 0x20u) != 0u) {
                main_interrupt(0x20u);
            }
            return;
        case 0x2E:
            mcipd_ = static_cast<u16>(mcipd_ & static_cast<u16>(~value));
            return;
        default:
            return;
    }
}

void Scsp::write_reg_byte(u32 offset, u8 value) {
    offset &= 0xFFFu;
    if (offset < 0x400u) {
        regs_.write(offset, value, AccessSize::Byte);
        return;
    }
    const u32 aligned = offset & 0xFFEu;
    const u16 current = static_cast<u16>(regs_.read(aligned, AccessSize::Word));
    const u16 next = (offset & 1u) != 0u
                         ? static_cast<u16>((current & 0xFF00u) | value)
                         : static_cast<u16>((current & 0x00FFu) |
                                            (static_cast<u16>(value) << 8));
    write_reg_word(aligned, next);
}

void Scsp::sound_interrupt(u32 id) {
    scipd_ = static_cast<u16>(scipd_ | (id & 0xFFFFu));
    if ((static_cast<u32>(scieb_) & (id & 0xFFFFu)) != 0u) {
        trigger_sound_interrupt(id);
    }
}

void Scsp::main_interrupt(u32 id) {
    mcipd_ = static_cast<u16>(mcipd_ | (id & 0xFFFFu));
    if ((static_cast<u32>(mcieb_) & (id & 0xFFFFu)) != 0u) {
        if (on_main_irq) {
            on_main_irq();
        }
    }
}

void Scsp::trigger_sound_interrupt(u32 id) {
    if (id > 0x80u) {
        id = 0x80u;
    }
    u32 level = 0;
    if ((static_cast<u32>(scilv0_) & id) != 0u) level |= 1u;
    if ((static_cast<u32>(scilv1_) & id) != 0u) level |= 2u;
    if ((static_cast<u32>(scilv2_) & id) != 0u) level |= 4u;
    sound_irq_level_ = static_cast<int>(level);
}

void Scsp::tick_timer(u32& count, u8 step, u32 threshold, u32 bit, u32 samples) {
    if (samples == 0u) {
        return;
    }
    const u32 shift = 8u - static_cast<u32>(step & 7u);
    count += samples << shift;
    if (count >= threshold) {
        if ((static_cast<u32>(scipd_) & bit) == 0u) {
            sound_interrupt(bit);
        }
        if ((static_cast<u32>(mcipd_) & bit) == 0u) {
            main_interrupt(bit);
        }
        count -= threshold;
    }
}

void Scsp::tick_samples(u32 samples) {
    if (samples == 0u) {
        return;
    }
    tick_timer(timacnt_, timasd_, kTimerThreshold, 0x40u, samples);
    tick_timer(timbcnt_, timbsd_, kTimerThreshold, 0x80u, samples);
    tick_timer(timccnt_, timcsd_, kTimerThreshold, 0x100u, samples);
}

void Scsp::tick_scanline() {
    sample_accum_ += kSamplesPerSecond;
    const u32 samples = sample_accum_ / kLinesPerSecond;
    sample_accum_ %= kLinesPerSecond;
    tick_samples(samples);
}

}  // namespace wach
