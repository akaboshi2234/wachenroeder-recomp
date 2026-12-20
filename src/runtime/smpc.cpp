#include "runtime/smpc.hpp"

#include <cstring>

namespace wach {

Smpc::Smpc() { reset(); }

void Smpc::reset() {
    regs_.fill(0);
    slave_enabled_ = false;
    sound_enabled_ = false;
    resd_ = true;
    intback_ = false;
    first_peri_ = false;
    smem_ = {0, 0, 0, 0};
    pad1_ = 0;
    clock_mode_ = 320;
    command_count_ = 0;
    last_command_ = 0;
}

u32 Smpc::read(u32 offset, AccessSize size) {
    // The SMPC sits on an 8-bit bus: each byte lane reads the register
    // selected by (offset >> 1).
    const std::size_t n = static_cast<std::size_t>(size);
    u32 value = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const u32 byte_offset = (offset + static_cast<u32>(i)) & 0x7Fu;
        value = (value << 8) | reg((byte_offset >> 1));
    }
    return value;
}

void Smpc::write(u32 offset, u32 value, AccessSize size) {
    const std::size_t n = static_cast<std::size_t>(size);
    for (std::size_t i = 0; i < n; ++i) {
        const u32 byte_offset = (offset + static_cast<u32>(i)) & 0x7Fu;
        const std::size_t shift = 8u * (n - 1u - i);
        byte_write(byte_offset, static_cast<u8>((value >> shift) & 0xFFu));
    }
}

void Smpc::byte_write(u32 offset, u8 value) {
    set_reg(offset >> 1, value);
    switch (offset) {
        case 0x01: {
            // IREG0 write while an INTBACK sequence is running: bit 6 breaks
            // the sequence, bit 7 requests the next part (peripheral data).
            if (intback_) {
                if ((value & 0x40u) != 0) {
                    intback_ = false;
                    first_peri_ = false;
                    set_reg(kSrIndex, static_cast<u8>(reg(kSrIndex) & 0x0Fu));
                } else if ((value & 0x80u) != 0) {
                    set_reg(0x0F, kCmdIntback);  // COMREG = continue INTBACK
                    ++command_count_;
                    last_command_ = kCmdIntback;
                    execute_command(kCmdIntback);
                }
            }
            break;
        }
        case kComregOffset: {
            last_command_ = value;
            ++command_count_;
            execute_command(value);
            break;
        }
        case 0x63:  // SF: only bit 0 is readable/writable
            set_reg(kSfIndex, static_cast<u8>(value & 1u));
            break;
        default:
            break;
    }
}

void Smpc::change_clock(u32 dots) {
    clock_mode_ = (dots == 352u) ? 352u : 320u;
    if (on_clock_change) {
        on_clock_change(clock_mode_);
    }
}

void Smpc::fill_intback_status() {
    u8* o = oreg();
    std::memset(o, 0, 32);
    o[0] = static_cast<u8>(0x80u | (resd_ ? 0x40u : 0u));  // normal startup
    // Deterministic clock: 1998-07-01 (Wednesday) 12:00:00.
    o[1] = 0x19;  // year: 1998 BCD
    o[2] = 0x98;
    o[3] = 0x37;  // weekday 3 (Wednesday), month 7
    o[4] = 0x01;  // day 01
    o[5] = 0x12;  // hour 12
    o[6] = 0x00;  // minute 00
    o[7] = 0x00;  // second 00
    o[8] = 0x00;  // cartridge code (none)
    o[9] = 0x01;  // area: Japan
    // System state: 0x34 | DOTSEL(6) | MSHNMI(3) | SYSRES(1) | SNDRES(0)
    o[10] = static_cast<u8>(0x34u | ((clock_mode_ == 352u) ? 0x40u : 0u));
    o[11] = 0x00;  // CDRES (bit 6) clear
    for (int i = 0; i < 4; ++i) {
        o[12 + i] = smem_[static_cast<std::size_t>(i)];
    }
    o[31] = 0x10;  // last command was INTBACK
}

void Smpc::fill_intback_peripheral() {
    // Port 1: standard Saturn digital pad in the Saturn Digital Device
    // Standard Format (port status 0xF1 directly connected, peripheral ID
    // 0x02 = digital device, data size 2). Buttons are active-low:
    //   byte 2: R L D U Start A C B
    //   byte 3: R-trig X Y Z L-trig 1 1 1
    // Port 2: nothing connected (single status byte 0xF0).
    u8* o = oreg();
    std::memset(o, 0, 32);
    o[0] = 0xF1;  // port 1: peripheral directly connected
    o[1] = 0x02;  // peripheral ID: digital device standard format
    u8 data1 = 0xFF;
    u8 data2 = 0xFF;
    const u16 b = pad1_;
    if ((b & kPadRight) != 0) data1 = static_cast<u8>(data1 & 0x7Fu);
    if ((b & kPadLeft) != 0) data1 = static_cast<u8>(data1 & 0xBFu);
    if ((b & kPadDown) != 0) data1 = static_cast<u8>(data1 & 0xDFu);
    if ((b & kPadUp) != 0) data1 = static_cast<u8>(data1 & 0xEFu);
    if ((b & kPadStart) != 0) data1 = static_cast<u8>(data1 & 0xF7u);
    if ((b & kPadA) != 0) data1 = static_cast<u8>(data1 & 0xFBu);
    if ((b & kPadC) != 0) data1 = static_cast<u8>(data1 & 0xFDu);
    if ((b & kPadB) != 0) data1 = static_cast<u8>(data1 & 0xFEu);
    if ((b & kPadR) != 0) data2 = static_cast<u8>(data2 & 0x7Fu);
    if ((b & kPadX) != 0) data2 = static_cast<u8>(data2 & 0xBFu);
    if ((b & kPadY) != 0) data2 = static_cast<u8>(data2 & 0xDFu);
    if ((b & kPadZ) != 0) data2 = static_cast<u8>(data2 & 0xEFu);
    if ((b & kPadL) != 0) data2 = static_cast<u8>(data2 & 0xF7u);
    o[2] = data1;
    o[3] = data2;
    o[4] = 0xF0;  // port 2: not connected
    o[31] = 0x10;
}

void Smpc::execute_command(u8 command) {
    const bool report_done = true;
    switch (command) {
        case kCmdMshon:
            break;
        case kCmdSshon:
            slave_enabled_ = true;
            break;
        case kCmdSshoff:
            slave_enabled_ = false;
            break;
        case kCmdSndon:
            sound_enabled_ = true;
            set_reg(kOregBase + 31, 0x06);
            if (on_sound_start) {
                on_sound_start();
            }
            break;
        case kCmdSndoff:
            sound_enabled_ = false;
            set_reg(kOregBase + 31, 0x07);
            if (on_sound_stop) {
                on_sound_stop();
            }
            break;
        case kCmdCdon:
            set_reg(kOregBase + 31, 0x08);
            break;
        case kCmdCdoff:
            set_reg(kOregBase + 31, 0x09);
            break;
        case kCmdSysres:
            // TODO(hw): <SYSRES> system reset. Games normally issue it via
            // the reset button flow; ignored in M1.
            break;
        case kCmdCkchg352:
        case kCmdCkchg320:
            change_clock(command == kCmdCkchg352 ? 352u : 320u);
            break;
        case kCmdIntback: {
            const u8 ireg0 = reg(0);
            const u8 ireg1 = reg(1);
            if (intback_) {
                // Second (or later) part of an INTBACK sequence: peripheral data.
                fill_intback_peripheral();
                set_reg(kSrIndex, static_cast<u8>((first_peri_ ? 0xC0u : 0x80u) | ((ireg1 >> 4) & 0x0Fu)));
                first_peri_ = false;
                if ((ireg1 & 0x03u) == 0) {
                    intback_ = false;
                }
                if (on_system_manager) {
                    on_system_manager();
                }
                break;
            }
            if ((ireg0 & 0x01u) != 0) {
                // Status (time/area/system state) requested.
                first_peri_ = true;
                intback_ = (ireg1 & 0x08u) != 0;
                fill_intback_status();
                set_reg(kSrIndex, static_cast<u8>(0x4Fu | (intback_ ? 0x20u : 0x00u)));
                if (on_system_manager) {
                    on_system_manager();
                }
            } else if ((ireg1 & 0x08u) != 0) {
                // Peripheral data only.
                first_peri_ = true;
                intback_ = true;
                set_reg(kSrIndex, 0x40);
                fill_intback_peripheral();
                if (on_system_manager) {
                    on_system_manager();
                }
            }
            break;
        }
        case kCmdSetsmem:
            for (int i = 0; i < 4; ++i) {
                smem_[static_cast<std::size_t>(i)] = reg(static_cast<u32>(i));
            }
            set_reg(kOregBase + 31, 0x17);
            break;
        case kCmdNmireq:
            if (on_interrupt) {
                on_interrupt(0x0Bu, 16);
            }
            set_reg(kOregBase + 31, 0x18);
            break;
        case kCmdResenab:
            resd_ = false;
            set_reg(kOregBase + 31, 0x19);
            break;
        case kCmdResdisa:
            resd_ = true;
            set_reg(kOregBase + 31, 0x1A);
            break;
        default:
            // Unknown command: report completion with SF cleared.
            break;
    }
    if (report_done) {
        set_reg(kSfIndex, static_cast<u8>(reg(kSfIndex) & 0xFEu));
    }
}

}  // namespace wach
