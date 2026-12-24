#include "runtime/scsp.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <vector>
#include <cstdio>
#include <cstdlib>

static bool scsp_diag_on() { static int v = -1; if (v < 0) v = std::getenv("WACH_SCSP_DIAG") ? 1 : 0; return v == 1; }
static int scsp_render_calls = 0;

namespace wach {

namespace {

constexpr u32 kSamplesPerSecond = 44100u;
constexpr u32 kLinesPerSecond = 60u * 263u;  // NTSC 263 lines at 60 Hz
constexpr u32 kTimerThreshold = 0xFF00u;
constexpr u32 kSoundRamBytes = 0x80000u;
constexpr u32 kSlotRegisters = 0x400u;
constexpr u32 kControlRegisters = 0x430u;  // common control block ends at 0x42F

// SDL (DISDL/EFSDL) and IMXL attenuation steps (SCSP manual tables 4.19/4.20).
double send_level_gain(u32 level) {
    static constexpr double kDb[8] = {0.0, -36.0, -30.0, -24.0, -18.0, -12.0, -6.0, 0.0};
    level &= 7u;
    return level == 0u ? 0.0 : std::pow(10.0, kDb[level] / 20.0);
}

// TL is an 8-bit binary-weighted attenuation (SCSP manual table 4.18).
double total_level_gain(u32 tl) {
    static constexpr double kDb[8] = {-0.4, -0.8, -1.5, -3.0, -6.0, -12.0, -24.0, -48.0};
    double db = 0.0;
    for (u32 bit = 0; bit < 8u; ++bit) {
        if ((tl & (1u << bit)) != 0u) db += kDb[bit];
    }
    return std::pow(10.0, db / 20.0);
}

// DIPAN/EFPAN: 0x00 and 0x10 are centre. Bit 4 selects the side that is
// attenuated, the low nibble moves in 3 dB steps toward that side; 0x0F and
// 0x1F silence it completely (SCSP manual table 4.28).
void pan_gain(u32 pan, double& left, double& right) {
    pan &= 31u;
    const u32 steps = pan & 15u;
    const double atten = steps == 15u ? 0.0 : std::pow(10.0, (-3.0 * steps) / 20.0);
    if ((pan & 16u) != 0u) {
        left = 1.0;
        right = atten;
    } else {
        left = atten;
        right = 1.0;
    }
}

// MVOL: 0 is silent; 1..15 attenuate the final mix by 3 dB per step below 15.
double master_gain(u32 mvol) {
    mvol &= 15u;
    return mvol == 0u ? 0.0 : std::pow(10.0, (-3.0 * (15u - mvol)) / 20.0);
}

// OCT is a 4-bit field where 0 = 1x, 1..7 = 2x..128x and 8..15 = 1/256..1/2
// (manual figure 4.51); FNS adds a 1024-step interpolation between octaves.
double pitch_ratio(u32 pitch) {
    const int octave = static_cast<int>((pitch >> 11) & 15u);
    const int shift = (octave ^ 8) - 8;
    const u32 fns = pitch & 0x3FFu;
    return std::ldexp((1024.0 + static_cast<double>(fns)) / 1024.0, shift);
}

std::int16_t to_pcm16(double value) {
    return static_cast<std::int16_t>(
        std::clamp<long long>(std::llround(value), -32768LL, 32767LL));
}

}  // namespace

Scsp::Scsp() = default;

void Scsp::render(std::span<std::int16_t> out, u32 rate, u32 channels) {
    std::fill(out.begin(), out.end(), std::int16_t{0});
    ++scsp_render_calls;
    if (scsp_diag_on()) {
        int kc = 0;
        for (auto& vv : voices_) if (vv.keyed) ++kc;
        if (kc) {
            std::fprintf(stderr, "DIAG render n=%d mvol=%u keyed=%d", scsp_render_calls, mvol_, kc);
            for (u32 i = 0; i < voices_.size(); ++i) if (voices_[i].keyed) {
                const u32 base = i * 32u;
                const u32 ctrl = regs_.read(base, AccessSize::Word);
                const u32 sa = ((ctrl & 0xFu) << 16) | regs_.read(base + 2u, AccessSize::Word);
                const u32 lea = regs_.read(base + 6u, AccessSize::Word);
                const bool pcm8 = (ctrl & 0x10u) != 0;
                u32 nz = 0;
                for (u32 k = 0; k < lea && k < 65536u; ++k) {
                    const u32 a = (sa + (pcm8 ? k : k * 2u)) & 0x7FFFFu;
                    if (sound_ram_[a] || (!pcm8 && sound_ram_[(a + 1u) & 0x7FFFFu])) ++nz;
                }
                std::fprintf(stderr, " [slot=%u ctrl=%04x sa=%05x lea=%04x pcm8=%d datanz=%u phase=%.2f]", i, ctrl, sa, lea, pcm8 ? 1 : 0, nz, voices_[i].phase);
            }
            std::fprintf(stderr, "\n");
        }
    }
    if (!rate || (channels != 1 && channels != 2) || sound_ram_.size() < kSoundRamBytes) return;
    bool any_voice = false;
    for (const auto& v : voices_) {
        if (v.keyed) {
            any_voice = true;
            break;
        }
    }
    if (!any_voice) return;
    const std::size_t frames = out.size() / channels;
    if (frames == 0u) return;

    std::vector<double> mix(frames * 2u, 0.0);
    const double rate_scale = static_cast<double>(kSamplesPerSecond) / static_cast<double>(rate);

    for (u32 i = 0; i < voices_.size(); ++i) {
        Voice& v = voices_[i];
        if (!v.keyed) continue;
        const u32 base = i * 32u;
        const u32 control = regs_.read(base, AccessSize::Word);
        const u32 sa = ((control & 0xFu) << 16) | regs_.read(base + 2u, AccessSize::Word);
        const u32 lsa = regs_.read(base + 4u, AccessSize::Word);
        const u32 lea = regs_.read(base + 6u, AccessSize::Word);
        const u32 tlreg = regs_.read(base + 0x0Cu, AccessSize::Word);
        const u32 pitch = regs_.read(base + 0x10u, AccessSize::Word);
        const u32 input = regs_.read(base + 0x14u, AccessSize::Word);
        const u32 send = regs_.read(base + 0x16u, AccessSize::Word);

        const bool pcm8 = (control & 0x0010u) != 0u;
        const u32 lpctl = (control >> 5) & 3u;
        const u32 ssctl = (control >> 7) & 3u;
        const u32 sbctl = (control >> 9) & 3u;
        const bool sdir = (tlreg & 0x0100u) != 0u;
        const u32 tl = tlreg & 0xFFu;
        const u32 disdl = (send >> 13) & 7u;
        const u32 dipan = (send >> 8) & 31u;
        const u32 imxl = input & 7u;

        // Direct path. Until the DSP microprogram is executed, slots that only
        // feed the DSP mix stack (DISDL=0, IMXL>0) are monitored dry at their
        // IMXL level; a slot never takes both paths at once.
        const u32 level = disdl != 0u ? disdl : imxl;
        double gain_left = 0.0;
        double gain_right = 0.0;
        if (level != 0u && ssctl == 0u) {
            double pan_left = 1.0;
            double pan_right = 1.0;
            pan_gain(dipan, pan_left, pan_right);
            const double gain = send_level_gain(level) * (sdir ? 1.0 : total_level_gain(tl));
            gain_left = pan_left * gain;
            gain_right = pan_right * gain;
        }

        const double step = pitch_ratio(pitch) * rate_scale;
        const u32 mem_mask = kSoundRamBytes - 1u;
        const u32 sa_base = pcm8 ? sa : (sa & ~1u);

        auto apply_sbctl = [&](int value) -> int {
            u32 u = static_cast<u16>(static_cast<std::int16_t>(value));
            if ((sbctl & 1u) != 0u) u ^= 0x7FFFu;
            if ((sbctl & 2u) != 0u) u ^= 0x8000u;
            return static_cast<int>(std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(u)));
        };
        auto raw_sample = [&](long long index) -> int {
            if (index < 0) index = 0;
            if (pcm8) {
                const u32 a = (sa_base + static_cast<u32>(index)) & mem_mask;
                const int sample =
                    static_cast<int>(std::bit_cast<std::int8_t>(sound_ram_[a])) * 256;
                return apply_sbctl(sample);
            }
            const u32 a = (sa_base + static_cast<u32>(index) * 2u) & mem_mask;
            const u32 word = (static_cast<u32>(sound_ram_[a]) << 8) |
                             static_cast<u32>(sound_ram_[(a + 1u) & mem_mask]);
            return apply_sbctl(
                static_cast<int>(std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(word))));
        };
        auto sample_at = [&](double position) -> int {
            const double floor_pos = std::floor(position);
            const long long index = static_cast<long long>(floor_pos);
            const double frac = position - floor_pos;
            const int s0 = raw_sample(index);
            if (frac <= 0.0) return s0;
            const int s1 = raw_sample(index + 1);
            return static_cast<int>(
                std::llround(static_cast<double>(s0) +
                             (static_cast<double>(s1) - static_cast<double>(s0)) * frac));
        };

        for (std::size_t j = 0; j < frames; ++j) {
            if (ssctl == 0u) {
                const int sample = sample_at(v.phase);
                if (gain_left != 0.0) mix[j * 2u] += static_cast<double>(sample) * gain_left;
                if (gain_right != 0.0) mix[j * 2u + 1u] += static_cast<double>(sample) * gain_right;
            }
            v.phase += v.backward ? -step : step;

            bool stop = false;
            switch (lpctl) {
                case 0u:  // loop off: stop once the read point reaches LEA
                    if (lea == 0u || v.phase >= static_cast<double>(lea)) stop = true;
                    break;
                case 1u:  // normal loop: wrap from LEA back to LSA
                    if (lea <= lsa) {
                        stop = true;
                        break;
                    }
                    if (v.phase >= static_cast<double>(lea)) {
                        const double span = static_cast<double>(lea - lsa);
                        v.phase = static_cast<double>(lsa) +
                                  std::fmod(v.phase - static_cast<double>(lea), span);
                    }
                    break;
                case 2u:  // reverse loop: play attack forward, then the loop region backwards
                    if (lea <= lsa) {
                        stop = true;
                        break;
                    }
                    if (!v.backward && v.phase >= static_cast<double>(lsa)) {
                        v.phase = static_cast<double>(lea) - (v.phase - static_cast<double>(lsa));
                        v.backward = true;
                    } else if (v.backward && v.phase < static_cast<double>(lsa)) {
                        v.phase = static_cast<double>(lea) - (static_cast<double>(lsa) - v.phase);
                    }
                    if (v.phase < 0.0) v.phase = 0.0;
                    if (v.phase > static_cast<double>(lea)) v.phase = static_cast<double>(lea);
                    break;
                case 3u:  // alternating loop: bounce between LSA and LEA
                    if (lea <= lsa) {
                        stop = true;
                        break;
                    }
                    if (v.phase >= static_cast<double>(lea)) {
                        v.phase = static_cast<double>(lea) - (v.phase - static_cast<double>(lea));
                        v.backward = true;
                    } else if (v.backward && v.phase < static_cast<double>(lsa)) {
                        v.phase = static_cast<double>(lsa) + (static_cast<double>(lsa) - v.phase);
                        v.backward = false;
                    }
                    if (v.phase < 0.0) v.phase = 0.0;
                    if (v.phase > static_cast<double>(lea)) v.phase = static_cast<double>(lea);
                    break;
            }
            if (stop) {
                v.keyed = false;
                v.ended = true;
                v.backward = false;
                v.phase = 0.0;
                break;
            }
        }
    }

    if (scsp_diag_on()) {
        u32 nz = 0;
        for (double val : mix) if (val != 0.0) ++nz;
        if (nz) std::fprintf(stderr, "DIAG mix n=%d mvol=%u nonzero=%u\n", scsp_render_calls, mvol_, nz);
    }
    const double master = master_gain(mvol_);
    for (std::size_t j = 0; j < frames; ++j) {
        const double left = mix[j * 2u] * master;
        const double right = mix[j * 2u + 1u] * master;
        if (channels == 1) {
            out[j] = to_pcm16((left + right) * 0.5);
        } else {
            out[j * 2u] = to_pcm16(left);
            out[j * 2u + 1u] = to_pcm16(right);
        }
    }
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
    if (offset < kSlotRegisters || offset >= kControlRegisters) {
        // Slot registers and the DSP/ring-buffer/EXTS area (0x600..0xFFF);
        // the latter is plain storage until the DSP engine is implemented.
        return static_cast<u16>(regs_.read(offset, AccessSize::Word));
    }
    switch (offset - 0x400u) {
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
    if (offset < kSlotRegisters) {
        return static_cast<u8>(regs_.read(offset, AccessSize::Byte));
    }
    const u32 aligned = offset & 0xFFEu;
    const u16 word = read_reg_word(aligned);
    return (offset & 1u) != 0u ? static_cast<u8>(word & 0xFFu)
                               : static_cast<u8>((word >> 8) & 0xFFu);
}

void Scsp::execute_key_on() {
    // KYONEX applies KYONB of every slot: 1 starts a released slot, 0 keys it off.
    for (u32 i = 0; i < voices_.size(); ++i) {
        if (scsp_diag_on()) {
            const u32 c = regs_.read(i * 32u, AccessSize::Word);
            const bool onv = (c & 0x0800u) != 0u;
            if (onv != voices_[i].keyed) std::fprintf(stderr, "DIAG kx slot=%u on=%d ctrl=%04x rcall=%d\n", i, onv ? 1 : 0, c, scsp_render_calls);
        }
        const u32 control = regs_.read(i * 32u, AccessSize::Word);
        const bool on = (control & 0x0800u) != 0u;
        Voice& v = voices_[i];
        if (on) {
            if (!v.keyed && !v.ended) {
                v.keyed = true;
                v.backward = false;
                v.phase = 0.0;
            }
        } else {
            v.keyed = false;
            v.ended = false;
            v.backward = false;
            v.phase = 0.0;
        }
    }
}

void Scsp::write_reg_word(u32 offset, u16 value) {
    offset &= 0xFFEu;
    if (offset < kSlotRegisters) {
        if ((offset & 31u) == 0u) {
            // Slot control word: KYONEX (bit 12) is write-only and reads 0.
            const bool key_execute = (value & 0x1000u) != 0u;
            regs_.write(offset, static_cast<u16>(value & 0xEFFFu), AccessSize::Word);
            if (key_execute) execute_key_on();
        } else {
            regs_.write(offset, value, AccessSize::Word);
        }
        return;
    }
    regs_.write(offset, value, AccessSize::Word);
    if (offset >= kControlRegisters) {
        return;  // DSP area (0x600+), ring buffer, EXTS: stored, not executed
    }
    if (scsp_diag_on() && offset == 0x400u && ((value & 0xFu) != mvol_ || scsp_render_calls < 3))
        std::fprintf(stderr, "DIAG mvol=%u rcall=%d val=%04x\n", value & 0xFu, scsp_render_calls, value);
    switch (offset - 0x400u) {
        case 0x00:
            mem4b_ = (static_cast<u32>(value) >> 9) & 1u;
            mvol_ = static_cast<u32>(value) & 0x0Fu;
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
            refresh_irq();
            return;
        case 0x26:
            scilv1_ = value;
            refresh_irq();
            return;
        case 0x28:
            scilv2_ = value;
            refresh_irq();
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
            return;  // RBP/RBL, MSLC, DMA registers, MIDI: stored only
    }
}

void Scsp::write_reg_byte(u32 offset, u8 value) {
    offset &= 0xFFFu;
    const u32 aligned = offset & 0xFFEu;
    const u16 current = read_reg_word(aligned);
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
