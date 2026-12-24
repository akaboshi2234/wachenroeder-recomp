// scsp.hpp - Saturn Sound Communication System Processor (registers 0x05B00000).
//
// M1 brings up the 68EC000 sound CPU bootstrap: the register window is mirrored
// from the SH-2 side, the sound RAM (512 KiB) is owned by the Bus, MIDI status
// and the three SCSP timers are modelled so SOUND.HED can initialise and talk
// to the main program through its sound RAM command queue.
//
// The dry PCM path is modelled per slot following the SCSP User's Manual:
// KYONB/KYONEX key on/off, PCM8B 8/16-bit samples, SA/LSA/LEA, OCT/FNS pitch,
// loop modes, TL/DISDL/DIPAN and MVOL. Envelopes (ADSR), FM, LFO, the DSP
// microprogram and SCSP DMA are not modelled yet. Until the DSP exists, slots
// that only feed the DSP mix stack (DISDL=0, IMXL>0) are monitored dry so the
// game's PCM is audible through the dry mixer.
#pragma once

#include <array>
#include <functional>
#include <span>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Scsp final : public MmioDevice {
    friend class StateArchive;
public:
    Scsp();

    void reset() override;
    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;

    // 68EC000 view: registers live at 0x100000 + offset on the sound bus with
    // the same 12-bit register index as the SH-2 0x05B00000 window.
    u8 read_m68k8(u32 offset);
    u16 read_m68k16(u32 offset);
    void write_m68k8(u32 offset, u8 value);
    void write_m68k16(u32 offset, u16 value);

    // Advances SCSP timers by n 44.1 kHz samples. System calls tick_scanline()
    // once per NTSC scanline so timer A/B/C pending flags stay deterministic.
    void tick_scanline();
    void tick_samples(u32 samples);
    void render(std::span<std::int16_t> output, u32 rate, u32 channels);

    // Sound CPU interrupt line level (0..7) for the 68EC000.
    int sound_irq_level() const { return sound_irq_level_; }

    // Memory is owned by the Bus; the span must stay valid for the Scsp lifetime.
    void bind_memory(std::span<u8> sound_ram_512k) { sound_ram_ = sound_ram_512k; }
    std::span<u8> sound_ram() const { return sound_ram_; }

    const RegisterFile& registers() const { return regs_; }

    // Host integration hooks, wired by System.
    std::function<void()> on_main_irq;  // SCSP -> SCU Sound Request (MCIEB/MCIPD)

private:
    u16 read_reg_word(u32 offset);
    u8 read_reg_byte(u32 offset);
    void write_reg_word(u32 offset, u16 value);
    void write_reg_byte(u32 offset, u8 value);

    void execute_key_on();
    void sound_interrupt(u32 id);
    void main_interrupt(u32 id);
    void refresh_irq();
    void tick_timer(u32& count, u8 step, u32 threshold, u32 bit, u32 samples);

    RegisterFile regs_{addr::SCSP_REG_BYTES};
    struct Voice {
        bool keyed = false;    // key-on executed and the slot is still sounding
        bool ended = false;    // loop-off sample reached LEA; needs key-off to restart
        bool backward = false; // reverse / alternating loop direction
        double phase = 0.0;    // fractional sample position from SA
    };
    std::array<Voice, 32> voices_{};
    std::span<u8> sound_ram_;

    // Control registers (offset 0x400..0x42F on both buses).
    u16 scieb_ = 0;
    u16 scipd_ = 0;
    u16 mcieb_ = 0;
    u16 mcipd_ = 0;
    u16 scilv0_ = 0;
    u16 scilv1_ = 0;
    u16 scilv2_ = 0;
    u32 mem4b_ = 0;
    u32 mvol_ = 0;

    // Timers A/B/C (count up to 0xFF00; step divider 0..7).
    u32 timacnt_ = 0xFF00;
    u32 timbcnt_ = 0xFF00;
    u32 timccnt_ = 0xFF00;
    u8 timasd_ = 0;
    u8 timbsd_ = 0;
    u8 timcsd_ = 0;

    // MIDI flags: in/out empty bits set after reset (0x01 | 0x08).
    u8 midflag_ = 0x09;

    int sound_irq_level_ = 0;
    u32 sample_accum_ = 0;
};

}  // namespace wach
