// smpc.hpp - System Manager & Peripheral Control.
//
// The SMPC is an 8-bit device on the A-bus (0x00100000-0x0017FFFF, 128-byte
// window). Registers sit at odd byte addresses; the register index is
// (offset & 0x7F) >> 1:
//   0x00-0x06 IREG0..IREG6 (byte offsets 0x01,0x03,...,0x0D)
//   0x0F      COMREG (byte offset 0x1F)
//   0x10-0x2F OREG0..OREG30 (0x21..0x5F)
//   0x30      SR (0x61)    0x31 SF (0x63)
//   0x3A-0x3D PDR0/1, DDR0/1 (0x75..0x7B)
//
// M1 scope: the system commands SGL and the boot path rely on (SSHON/SSHOFF,
// SNDON/SNDOFF, clock change, INTBACK status/peripheral, SETSMEM, NMIREQ,
// RESENAB/RESDISA) plus register storage. Peripherals themselves are not
// emulated yet: INTBACK reports both controller ports as disconnected.
#pragma once

#include <array>
#include <functional>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Smpc final : public MmioDevice {
    friend class StateArchive;
public:
    static constexpr u32 kComregOffset = 0x1Fu;  // byte offset in the 128-byte window
    static constexpr u32 kRegisterCount = 0x40;  // 64 byte-wide registers
    static constexpr u32 kOregBase = 0x10;       // register indices
    static constexpr u32 kSrIndex = 0x30;
    static constexpr u32 kSfIndex = 0x31;

    // Command codes (COMREG values).
    enum : u8 {
        kCmdMshon = 0x00,
        kCmdSshon = 0x02,
        kCmdSshoff = 0x03,
        kCmdSndon = 0x06,
        kCmdSndoff = 0x07,
        kCmdCdon = 0x08,
        kCmdCdoff = 0x09,
        kCmdSysres = 0x0D,
        kCmdCkchg352 = 0x0E,
        kCmdCkchg320 = 0x0F,
        kCmdIntback = 0x10,
        kCmdSetsmem = 0x17,
        kCmdNmireq = 0x18,
        kCmdResenab = 0x19,
        kCmdResdisa = 0x1A,
    };

    Smpc();

    void reset() override;
    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;

    // State consumed by the dual-CPU scheduler / HLE BIOS.
    bool slave_enabled() const { return slave_enabled_; }
    u32 clock_mode() const { return clock_mode_; }  // 320 or 352 dots
    void set_clock_mode(u32 dots) { clock_mode_ = (dots == 352) ? 352u : 320u; }
    bool sound_enabled() const { return sound_enabled_; }

    u64 command_count() const { return command_count_; }
    u32 last_command() const { return last_command_; }

    // Digital pad 1 state (active-high pressed bits). Exposed to the host
    // (input backend, tests) and reported through INTBACK peripheral data in
    // the Saturn Digital Device Standard Format (peripheral ID 0x02).
    enum PadButton : u16 {
        kPadUp = 1u << 0,
        kPadRight = 1u << 1,
        kPadDown = 1u << 2,
        kPadLeft = 1u << 3,
        kPadR = 1u << 4,
        kPadL = 1u << 5,
        kPadStart = 1u << 6,
        kPadA = 1u << 7,
        kPadB = 1u << 8,
        kPadC = 1u << 9,
        kPadX = 1u << 10,
        kPadY = 1u << 11,
        kPadZ = 1u << 12,
    };
    void set_pad1(u16 buttons) { pad1_ = buttons; }
    u16 pad1() const { return pad1_; }

    // Clock change request (SMPC CKCHG320 / CKCHG352 or BIOS ChangeSystemClock).
    void change_clock(u32 dots);

    // Host integration hooks, wired by System.
    std::function<void(u32)> on_clock_change;  // dots; resets SCU/VDP/SCSP, stops slave, NMI
    std::function<void(u8, u8)> on_interrupt;  // (vector, level) to master (NMI)
    std::function<void()> on_system_manager;   // SCU System Manager interrupt
    std::function<void()> on_sound_start;      // SNDON: reset/release the 68EC000
    std::function<void()> on_sound_stop;       // SNDOFF: stop the 68EC000

private:
    u8 reg(u32 index) const { return regs_[index & (kRegisterCount - 1u)]; }
    void set_reg(u32 index, u8 value) { regs_[index & (kRegisterCount - 1u)] = value; }
    u8* oreg() { return &regs_[kOregBase]; }

    void byte_write(u32 offset, u8 value);
    void execute_command(u8 command);
    void fill_intback_status();
    void fill_intback_peripheral();

    std::array<u8, kRegisterCount> regs_{};
    bool slave_enabled_ = false;
    bool sound_enabled_ = false;
    bool resd_ = true;  // RESDISA state (1 = reset disabled)
    bool intback_ = false;
    bool first_peri_ = false;
    std::array<u8, 4> smem_{};
    u16 pad1_ = 0;
    u32 clock_mode_ = 320;
    u64 command_count_ = 0;
    u32 last_command_ = 0;
};

}  // namespace wach
