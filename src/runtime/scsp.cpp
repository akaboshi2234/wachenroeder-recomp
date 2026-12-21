#include "runtime/scsp.hpp"

#include <utility>
#include <cmath>
#include <algorithm>
#include <vector>

namespace wach {

namespace {

constexpr u32 kSamplesPerSecond = 44100u;
constexpr u32 kLinesPerSecond = 60u * 263u;  // NTSC 263 lines at 60 Hz
constexpr u32 kTimerThreshold = 0xFF00u;

}  // namespace

Scsp::Scsp() = default;

void Scsp::render(std::span<std::int16_t> out, u32 rate, u32 channels) {
    std::fill(out.begin(), out.end(), std::int16_t{0});
    if (!rate || (channels != 1 && channels != 2) || sound_ram_.size() < 0x80000) return;
    std::vector<double> mix(out.size());
    for (u32 i = 0; i < voices_.size(); ++i) {
        auto& v = voices_[i];
        if (!v.keyed) continue;
        auto reg = [&](u32 n) { return read_reg_word(i * 32 + n); };
        const u32 control = reg(0), start = ((control & 15) << 16) | reg(2);
        const u32 loop = reg(4), end = reg(6), pitch = reg(0x10), send = reg(0x16);
        const bool narrow = (control & 16) != 0;
        const int octave = static_cast<int>((pitch >> 11) & 15) - 8;
        const double step = std::ldexp(1.0 + (pitch & 1023) / 1024.0, octave) * 44100 / rate;
        // No DSP interpreter yet. Monitor the input mix dry when direct send
        // is disabled; never double the signal for slots feeding both buses.
        const int level = (send >> 13) ? static_cast<int>(send >> 13) : (reg(0x14) & 7);
        const double volume = mvol_ && level ? std::exp2((static_cast<int>(mvol_) - 15) / 2.0 +
            level - 7 - (reg(0x0c) & 255) / 16.0) : 0;
        const double pan = static_cast<double>((send >> 8) & 31) * 3.14159265358979323846 / 62.0;
        const double left = std::cos(pan), right = std::sin(pan);
        for (std::size_t j = 0; j + channels <= out.size(); j += channels) {
            if (v.phase >= end) {
                if (((control >> 5) & 3) == 1 && loop < end) v.phase = loop + std::fmod(v.phase - end, end - loop);
                else { v.keyed = false; break; }
            }
            const u32 a = (start + static_cast<u32>(v.phase) * (narrow ? 1u : 2u)) & 0x7ffff;
            const auto sample = static_cast<std::int16_t>((sound_ram_[a] << 8) |
                (narrow ? 0 : sound_ram_[(a + 1) & 0x7ffff]));
            const double value = sample * volume;
            if (channels == 1) mix[j] += value * (left + right) / 2;
            else {
                mix[j] += value * left;
                mix[j+1] += value * right;
            }
            v.phase += step;
        }
    }
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<std::int16_t>(std::clamp(mix[i], -32768., 32767.));
}

void Scsp::reset() {
    regs_.clear();
    voices_.fill({});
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
        if ((offset & 31) == 0 && (value & 0x1000)) {
            for (u32 i = 0; i < voices_.size(); ++i) {
                const bool key = (read_reg_word(i * 32) & 0x800) != 0;
                if (key != voices_[i].keyed) voices_[i] = {key, 0};
            }
            regs_.write(offset, value & 0xefffu, AccessSize::Word);
        }
        return;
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
            refresh_irq();
            return;
        case 0x20:
            if ((value & 0x20u) != 0u) {
                sound_interrupt(0x20u);
            }
            return;
        case 0x22:
            scipd_ = static_cast<u16>(scipd_ & static_cast<u16>(~value));
            refresh_irq();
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
    refresh_irq();
}

void Scsp::main_interrupt(u32 id) {
    mcipd_ = static_cast<u16>(mcipd_ | (id & 0xFFFFu));
    if ((static_cast<u32>(mcieb_) & (id & 0xFFFFu)) != 0u) {
        if (on_main_irq) {
            on_main_irq();
        }
    }
}

void Scsp::refresh_irq() {
    const u32 pending = scieb_ & scipd_;
    u32 id = pending & (0u - pending);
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
