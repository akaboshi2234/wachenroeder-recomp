#include "runtime/m68k.hpp"

#include <cstdio>

#include "runtime/bus.hpp"
#include "runtime/scsp.hpp"

namespace wach {

namespace {

constexpr u16 kFlagC = 0x0001;
constexpr u16 kFlagV = 0x0002;
constexpr u16 kFlagZ = 0x0004;
constexpr u16 kFlagN = 0x0008;
constexpr u16 kFlagX = 0x0010;
constexpr u16 kSrSupervisor = 0x2000;
constexpr u16 kSrTrace = 0x8000;

constexpr u32 kSizeBytes[3] = {1u, 2u, 4u};
constexpr u32 kSizeMask[3] = {0xFFu, 0xFFFFu, 0xFFFFFFFFu};
constexpr u32 kSignBit[3] = {0x80u, 0x8000u, 0x80000000u};
constexpr u32 kSizeBits[3] = {8u, 16u, 32u};

inline u32 sign_extend8(u32 v) {
    return static_cast<u32>(static_cast<i32>(static_cast<i8>(static_cast<u8>(v & 0xFFu))));
}
inline u32 sign_extend16(u32 v) {
    return static_cast<u32>(static_cast<i32>(static_cast<i16>(static_cast<u16>(v & 0xFFFFu))));
}

}  // namespace

M68k::M68k() { reset(); }

void M68k::reset() {
    state_ = State{};
    usp_ = 0;
    ssp_ = 0;
    irq_line_ = 0;
    irq_pending_ = 0;
    stopped_ = false;
    step_attempts_ = 0;
    unknown_opcodes_ = 0;
    last_unknown_pc_ = 0;
    last_unknown_op_ = 0;
}

void M68k::reset_from_bus(Bus& bus) {
    reset();
    const auto ram = bus.sound_ram();
    u32 ssp = 0;
    u32 pc = 0;
    for (u32 i = 0; i < 4u; ++i) {
        ssp = (ssp << 8) | ram[i];
        pc = (pc << 8) | ram[4u + i];
    }
    set_reset_vector(ssp, pc);
}

void M68k::set_reset_vector(u32 initial_ssp, u32 initial_pc) {
    state_ = State{};
    state_.a[7] = initial_ssp;
    state_.pc = initial_pc & 0xFFFFFFu;
    state_.sr = 0x2700u;
    usp_ = 0;
    ssp_ = initial_ssp;
    stopped_ = false;
    irq_pending_ = 0;
}

void M68k::set_irq(int level) {
    const int clamped = level < 0 ? 0 : (level > 7 ? 7 : level);
    if (clamped != irq_line_) {
        irq_line_ = clamped;
        if (clamped > 0) {
            irq_pending_ = clamped;
        }
    }
}

// ---------------------------------------------------------------------------
// Memory interface
// ---------------------------------------------------------------------------

u8 M68k::mem_read8(Bus& bus, u32 address) {
    const u32 a = address & 0xFFFFFFu;
    if (a < 0x100000u) {
        const auto ram = bus.sound_ram();
        return ram[static_cast<std::size_t>(a & 0x7FFFFu)];
    }
    if (scsp_ != nullptr) {
        return scsp_->read_m68k8(a & 0xFFFu);
    }
    return 0;
}

u16 M68k::mem_read16(Bus& bus, u32 address) {
    const u32 a = address & 0xFFFFFFu;
    if (a < 0x100000u) {
        const auto ram = bus.sound_ram();
        const u32 i = a & 0x7FFFFu;
        const u32 j = (i + 1u) & 0x7FFFFu;
        return static_cast<u16>((static_cast<u16>(ram[i]) << 8) | ram[j]);
    }
    if (scsp_ != nullptr) {
        return scsp_->read_m68k16(a & 0xFFEu);
    }
    return 0;
}

u32 M68k::mem_read32(Bus& bus, u32 address) {
    const u32 a = address & 0xFFFFFFu;
    if (a < 0x100000u) {
        const auto ram = bus.sound_ram();
        const u32 i = a & 0x7FFFFu;
        u32 value = 0;
        for (u32 k = 0; k < 4u; ++k) {
            value = (value << 8) | ram[(i + k) & 0x7FFFFu];
        }
        return value;
    }
    if (scsp_ != nullptr) {
        const u32 hi = scsp_->read_m68k16(a & 0xFFEu);
        const u32 lo = scsp_->read_m68k16((a + 2u) & 0xFFEu);
        return (hi << 16) | lo;
    }
    return 0;
}

void M68k::mem_write8(Bus& bus, u32 address, u8 value) {
    const u32 a = address & 0xFFFFFFu;
    if (a < 0x100000u) {
        auto ram = bus.sound_ram();
        ram[static_cast<std::size_t>(a & 0x7FFFFu)] = value;
        return;
    }
    if (scsp_ != nullptr) {
        scsp_->write_m68k8(a & 0xFFFu, value);
    }
}

void M68k::mem_write16(Bus& bus, u32 address, u16 value) {
    const u32 a = address & 0xFFFFFFu;
    if (a < 0x100000u) {
        auto ram = bus.sound_ram();
        const u32 i = a & 0x7FFFFu;
        const u32 j = (i + 1u) & 0x7FFFFu;
        ram[i] = static_cast<u8>((value >> 8) & 0xFFu);
        ram[j] = static_cast<u8>(value & 0xFFu);
        return;
    }
    if (scsp_ != nullptr) {
        scsp_->write_m68k16(a & 0xFFEu, value);
    }
}

void M68k::mem_write32(Bus& bus, u32 address, u32 value) {
    const u32 a = address & 0xFFFFFFu;
    if (a < 0x100000u) {
        auto ram = bus.sound_ram();
        const u32 i = a & 0x7FFFFu;
        for (u32 k = 0; k < 4u; ++k) {
            const u32 shift = 8u * (3u - k);
            ram[(i + k) & 0x7FFFFu] = static_cast<u8>((value >> shift) & 0xFFu);
        }
        return;
    }
    if (scsp_ != nullptr) {
        scsp_->write_m68k16(a & 0xFFEu, static_cast<u16>((value >> 16) & 0xFFFFu));
        scsp_->write_m68k16((a + 2u) & 0xFFEu, static_cast<u16>(value & 0xFFFFu));
    }
}

u16 M68k::fetch16(Bus& bus) {
    const u16 value = mem_read16(bus, state_.pc);
    state_.pc = (state_.pc + 2u) & 0xFFFFFFu;
    return value;
}

u32 M68k::fetch32(Bus& bus) {
    const u32 hi = fetch16(bus);
    const u32 lo = fetch16(bus);
    return (hi << 16) | lo;
}

void M68k::push16(Bus& bus, u16 value) {
    state_.a[7] -= 2u;
    mem_write16(bus, state_.a[7], value);
}

void M68k::push32(Bus& bus, u32 value) {
    state_.a[7] -= 4u;
    mem_write32(bus, state_.a[7], value);
}

u16 M68k::pop16(Bus& bus) {
    const u16 value = mem_read16(bus, state_.a[7]);
    state_.a[7] += 2u;
    return value;
}

u32 M68k::pop32(Bus& bus) {
    const u32 value = mem_read32(bus, state_.a[7]);
    state_.a[7] += 4u;
    return value;
}

// ---------------------------------------------------------------------------
// Effective addresses
// ---------------------------------------------------------------------------

M68k::Ea M68k::decode_ea(u32 ea_field, Size size, Bus& bus) {
    Ea ea;
    ea.mode = static_cast<u8>((ea_field >> 3) & 7u);
    ea.reg = static_cast<u8>(ea_field & 7u);
    ea.size = static_cast<u8>(size);
    switch (ea.mode) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
            break;
        case 5:
            ea.disp = static_cast<i32>(static_cast<i16>(fetch16(bus)));
            break;
        case 6: {
            const u16 ext = fetch16(bus);
            const bool index_is_a = (ext & 0x8000u) != 0u;
            const u32 index_reg = (static_cast<u32>(ext) >> 12) & 7u;
            const bool index_long = (ext & 0x0800u) != 0u;
            u32 index_value = index_is_a ? state_.a[index_reg] : state_.d[index_reg];
            if (!index_long) {
                index_value = sign_extend16(index_value);
            }
            ea.index_value = index_value;
            ea.disp = static_cast<i32>(static_cast<i8>(static_cast<u8>(ext & 0xFFu)));
            break;
        }
        case 7:
            switch (ea.reg) {
                case 0: {  // (xxx).W
                    const u16 ext = fetch16(bus);
                    ea.addr = sign_extend16(ext) & 0xFFFFFFu;
                    ea.resolved = true;
                    break;
                }
                case 1:  // (xxx).L
                    ea.addr = fetch32(bus) & 0xFFFFFFu;
                    ea.resolved = true;
                    break;
                case 2: {  // (d16,PC)
                    ea.base = state_.pc;
                    ea.disp = static_cast<i32>(static_cast<i16>(fetch16(bus)));
                    ea.addr = (ea.base + static_cast<u32>(ea.disp)) & 0xFFFFFFu;
                    ea.resolved = true;
                    break;
                }
                case 3: {  // (d8,PC,Xn)
                    const u32 ext_addr = state_.pc;
                    const u16 ext = fetch16(bus);
                    const bool index_is_a = (ext & 0x8000u) != 0u;
                    const u32 index_reg = (static_cast<u32>(ext) >> 12) & 7u;
                    const bool index_long = (ext & 0x0800u) != 0u;
                    u32 index_value = index_is_a ? state_.a[index_reg] : state_.d[index_reg];
                    if (!index_long) {
                        index_value = sign_extend16(index_value);
                    }
                    ea.index_value = index_value;
                    ea.disp = static_cast<i32>(static_cast<i8>(static_cast<u8>(ext & 0xFFu)));
                    ea.addr = (ext_addr + index_value + static_cast<u32>(ea.disp)) & 0xFFFFFFu;
                    ea.resolved = true;
                    break;
                }
                case 4: {  // #imm
                    if (size == kLong) {
                        ea.imm = fetch32(bus);
                    } else {
                        const u16 word = fetch16(bus);
                        ea.imm = (size == kByte) ? (word & 0xFFu) : word;
                    }
                    ea.resolved = true;
                    break;
                }
                default:
                    break;
            }
            break;
        default:
            break;
    }
    return ea;
}

u32 M68k::resolve_ea(Ea& ea) {
    if (ea.resolved) {
        return ea.addr;
    }
    const Size size = static_cast<Size>(ea.size);
    const u32 bytes = kSizeBytes[size];
    switch (ea.mode) {
        case 2:
            ea.addr = state_.a[ea.reg] & 0xFFFFFFu;
            break;
        case 3: {
            const u32 step = (size == kByte && ea.reg == 7) ? 2u : bytes;
            ea.addr = state_.a[ea.reg] & 0xFFFFFFu;
            state_.a[ea.reg] += step;
            break;
        }
        case 4: {
            const u32 step = (size == kByte && ea.reg == 7) ? 2u : bytes;
            state_.a[ea.reg] -= step;
            ea.addr = state_.a[ea.reg] & 0xFFFFFFu;
            break;
        }
        case 5:
            ea.addr = (state_.a[ea.reg] + static_cast<u32>(ea.disp)) & 0xFFFFFFu;
            break;
        case 6:
            ea.addr = (state_.a[ea.reg] + ea.index_value + static_cast<u32>(ea.disp)) & 0xFFFFFFu;
            break;
        default:
            break;
    }
    ea.resolved = true;
    return ea.addr;
}

u32 M68k::ea_read(Bus& bus, Ea& ea, Size size) {
    if (ea.mode == 0) {
        return state_.d[ea.reg] & kSizeMask[size];
    }
    if (ea.mode == 1) {
        return state_.a[ea.reg] & kSizeMask[size];
    }
    if (ea.mode == 7 && ea.reg == 4) {
        return ea.imm & kSizeMask[size];
    }
    const u32 addr = resolve_ea(ea);
    switch (size) {
        case kByte: return mem_read8(bus, addr);
        case kWord: return mem_read16(bus, addr);
        case kLong: return mem_read32(bus, addr);
    }
    return 0;
}

void M68k::ea_write(Bus& bus, Ea& ea, Size size, u32 value) {
    if (ea.mode == 0) {
        alu_write_dn(ea.reg, size, value);
        return;
    }
    if (ea.mode == 1) {
        if (size == kWord) {
            state_.a[ea.reg] = (state_.a[ea.reg] & 0xFFFF0000u) | (value & 0xFFFFu);
        } else if (size == kLong) {
            state_.a[ea.reg] = value;
        }
        return;
    }
    if (ea.mode == 7 && ea.reg == 4) {
        return;
    }
    const u32 addr = resolve_ea(ea);
    switch (size) {
        case kByte: mem_write8(bus, addr, static_cast<u8>(value & 0xFFu)); break;
        case kWord: mem_write16(bus, addr, static_cast<u16>(value & 0xFFFFu)); break;
        case kLong: mem_write32(bus, addr, value); break;
    }
}

u32 M68k::ea_address(Ea& ea) { return resolve_ea(ea); }

// ---------------------------------------------------------------------------
// Flags, conditions, exceptions
// ---------------------------------------------------------------------------

u32 M68k::alu_read_dn(u32 reg, Size size) const {
    return state_.d[reg & 7u] & kSizeMask[size];
}

void M68k::alu_write_dn(u32 reg, Size size, u32 value) {
    u32& d = state_.d[reg & 7u];
    switch (size) {
        case kByte:
            d = (d & 0xFFFFFF00u) | (value & 0xFFu);
            break;
        case kWord:
            d = (d & 0xFFFF0000u) | (value & 0xFFFFu);
            break;
        case kLong:
            d = value;
            break;
    }
}

void M68k::set_nz(u32 value, Size size) {
    value &= kSizeMask[size];
    if ((value & kSignBit[size]) != 0u) {
        state_.sr = static_cast<u16>(state_.sr | kFlagN);
    } else {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagN));
    }
    if (value == 0u) {
        state_.sr = static_cast<u16>(state_.sr | kFlagZ);
    } else {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
    }
}

void M68k::clear_nzvc() {
    state_.sr = static_cast<u16>(state_.sr &
                                  static_cast<u16>(~(kFlagN | kFlagZ | kFlagV | kFlagC)));
}

u32 M68k::add_flags(u32 a, u32 b, u32 carry_in, Size size, bool affect_x, bool extend_z) {
    const u32 mask = kSizeMask[size];
    const u32 sign = kSignBit[size];
    a &= mask;
    b &= mask;
    carry_in &= 1u;
    const u64 sum = static_cast<u64>(a) + static_cast<u64>(b) + static_cast<u64>(carry_in);
    const u32 res = static_cast<u32>(sum) & mask;
    const bool carry = sum > static_cast<u64>(mask);
    const bool overflow = (((~(a ^ b)) & (a ^ res)) & sign) != 0u;

    if (carry) state_.sr = static_cast<u16>(state_.sr | kFlagC);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
    if (affect_x) {
        if (carry) state_.sr = static_cast<u16>(state_.sr | kFlagX);
        else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagX));
    }
    if (overflow) state_.sr = static_cast<u16>(state_.sr | kFlagV);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagV));
    if ((res & sign) != 0u) state_.sr = static_cast<u16>(state_.sr | kFlagN);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagN));
    if (res == 0u) {
        state_.sr = static_cast<u16>(state_.sr | kFlagZ);
    } else if (!extend_z) {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
    } else {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
    }
    return res;
}

u32 M68k::sub_flags(u32 a, u32 b, u32 carry_in, Size size, bool affect_x, bool extend_z) {
    const u32 mask = kSizeMask[size];
    const u32 sign = kSignBit[size];
    a &= mask;
    b &= mask;
    carry_in &= 1u;
    const u64 sub = static_cast<u64>(b) + static_cast<u64>(carry_in);
    const u32 res = (a - static_cast<u32>(sub)) & mask;
    const bool borrow = static_cast<u64>(a) < sub;
    const bool overflow = (((a ^ b) & (a ^ res)) & sign) != 0u;

    if (borrow) state_.sr = static_cast<u16>(state_.sr | kFlagC);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
    if (affect_x) {
        if (borrow) state_.sr = static_cast<u16>(state_.sr | kFlagX);
        else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagX));
    }
    if (overflow) state_.sr = static_cast<u16>(state_.sr | kFlagV);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagV));
    if ((res & sign) != 0u) state_.sr = static_cast<u16>(state_.sr | kFlagN);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagN));
    if (res == 0u) {
        state_.sr = static_cast<u16>(state_.sr | kFlagZ);
    } else if (!extend_z) {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
    } else {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
    }
    return res;
}

u32 M68k::shift_value(u32 value, Size size, u32 type, bool left, u32 count, bool& overflow,
                      u32& last_bit) {
    const u32 mask = kSizeMask[size];
    const u32 sign = kSignBit[size];
    value &= mask;
    overflow = false;
    last_bit = 0;
    for (u32 i = 0; i < count; ++i) {
        switch (type) {
            case 0:  // arithmetic shift
                if (left) {
                    const bool old_sign = (value & sign) != 0u;
                    last_bit = old_sign ? 1u : 0u;
                    value = (value << 1) & mask;
                    if (((value & sign) != 0u) != old_sign) {
                        overflow = true;
                    }
                } else {
                    last_bit = value & 1u;
                    value = (value >> 1) | (value & sign);
                }
                break;
            case 1:  // logical shift
                if (left) {
                    last_bit = (value & sign) != 0u ? 1u : 0u;
                    value = (value << 1) & mask;
                } else {
                    last_bit = value & 1u;
                    value >>= 1;
                }
                break;
            case 2: {  // rotate through extend
                const u32 old_x = (state_.sr & kFlagX) != 0u ? 1u : 0u;
                if (left) {
                    last_bit = (value & sign) != 0u ? 1u : 0u;
                    value = ((value << 1) & mask) | old_x;
                } else {
                    last_bit = value & 1u;
                    value = (value >> 1) | (old_x != 0u ? sign : 0u);
                }
                if (last_bit != 0u) {
                    state_.sr = static_cast<u16>(state_.sr | kFlagX);
                } else {
                    state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagX));
                }
                break;
            }
            default:  // rotate without extend
                if (left) {
                    last_bit = (value & sign) != 0u ? 1u : 0u;
                    value = ((value << 1) & mask) | last_bit;
                } else {
                    last_bit = value & 1u;
                    value = (value >> 1) | (last_bit != 0u ? sign : 0u);
                }
                break;
        }
    }
    return value & mask;
}

bool M68k::test_cc(u32 cc) const {
    const bool c = (state_.sr & kFlagC) != 0u;
    const bool v = (state_.sr & kFlagV) != 0u;
    const bool z = (state_.sr & kFlagZ) != 0u;
    const bool n = (state_.sr & kFlagN) != 0u;
    switch (cc & 0xFu) {
        case 0x0: return true;
        case 0x1: return false;
        case 0x2: return !c && !z;
        case 0x3: return c || z;
        case 0x4: return !c;
        case 0x5: return c;
        case 0x6: return !z;
        case 0x7: return z;
        case 0x8: return !v;
        case 0x9: return v;
        case 0xA: return !n;
        case 0xB: return n;
        case 0xC: return n == v;
        case 0xD: return n != v;
        case 0xE: return !z && (n == v);
        case 0xF: return z || (n != v);
    }
    return false;
}

void M68k::set_sr(u16 new_sr) {
    const bool old_s = (state_.sr & kSrSupervisor) != 0u;
    const bool new_s = (new_sr & kSrSupervisor) != 0u;
    if (old_s != new_s) {
        if (old_s) {
            ssp_ = state_.a[7];
            state_.a[7] = usp_;
        } else {
            usp_ = state_.a[7];
            state_.a[7] = ssp_;
        }
    }
    state_.sr = new_sr;
}

void M68k::exception(Bus& bus, u32 vector, int new_mask) {
    const u16 old_sr = state_.sr;
    const bool old_s = (old_sr & kSrSupervisor) != 0u;
    if (!old_s) {
        usp_ = state_.a[7];
        state_.a[7] = ssp_;
    }
    u16 new_sr = static_cast<u16>((old_sr | kSrSupervisor) & static_cast<u16>(~kSrTrace));
    if (new_mask >= 0) {
        new_sr = static_cast<u16>((new_sr & static_cast<u16>(~0x0700u)) |
                                  (static_cast<u16>(new_mask & 7) << 8));
    }
    state_.sr = new_sr;
    push32(bus, state_.pc);
    push16(bus, old_sr);
    const u32 vec_addr = (vector & 0xFFu) * 4u;
    state_.pc = mem_read32(bus, vec_addr) & 0xFFFFFFu;
}

void M68k::illegal(Bus& bus, u32 opcode) {
    ++unknown_opcodes_;
    last_unknown_pc_ = (state_.pc - 2u) & 0xFFFFFFu;
    last_unknown_op_ = static_cast<u16>(opcode & 0xFFFFu);
    if (unknown_opcodes_ <= 16u) {
        std::fprintf(stderr, "m68k: unimplemented opcode %04X at %06X\n",
                     static_cast<unsigned>(last_unknown_op_),
                     static_cast<unsigned>(last_unknown_pc_));
    }
    exception(bus, 4u);
}

// ---------------------------------------------------------------------------
// Top-level execution
// ---------------------------------------------------------------------------

u32 M68k::step(Bus& bus) {
    ++step_attempts_;
    if (irq_pending_ > 0) {
        const int mask = static_cast<int>((state_.sr >> 8) & 7u);
        const int level = irq_pending_;
        if (level > mask || level == 7) {
            irq_pending_ = 0;
            const u16 old_sr = state_.sr;
            const bool old_s = (old_sr & kSrSupervisor) != 0u;
            if (!old_s) {
                usp_ = state_.a[7];
                state_.a[7] = ssp_;
            }
            state_.sr = static_cast<u16>((old_sr | kSrSupervisor) &
                                         static_cast<u16>(~kSrTrace));
            state_.sr = static_cast<u16>((state_.sr & static_cast<u16>(~0x0700u)) |
                                         (static_cast<u16>(level) << 8));
            push32(bus, state_.pc);
            push16(bus, old_sr);
            const u32 vector = 24u + static_cast<u32>(level);
            state_.pc = mem_read32(bus, vector * 4u) & 0xFFFFFFu;
            return 34;
        }
    }
    if (stopped_) {
        return 4;
    }
    const u16 opcode = fetch16(bus);
    if (trace_hook_ != nullptr) {
        trace_hook_(trace_context_, *this, (state_.pc - 2u) & 0xFFFFFFu, opcode);
    }
    return execute(opcode, bus);
}

void M68k::exec(Bus& bus, u32 budget) {
    u32 used = 0;
    while (used < budget) {
        const u32 cycles = step(bus);
        used += cycles == 0u ? 4u : cycles;
    }
}

u32 M68k::execute(u16 opcode, Bus& bus) {
    const u32 top = static_cast<u32>(opcode) >> 12;
    switch (top) {
        case 0x0u: return exec_group0(opcode, bus);
        case 0x1u:
        case 0x2u:
        case 0x3u: return exec_move(opcode, bus, top);
        case 0x4u: return exec_group4(opcode, bus);
        case 0x5u: return exec_group5(opcode, bus);
        case 0x6u: return exec_branch(opcode, bus);
        case 0x7u:
            if ((opcode & 0x0100u) == 0u) {
                const u32 reg = (static_cast<u32>(opcode) >> 9) & 7u;
                const u32 value = sign_extend8(opcode & 0xFFu);
                state_.d[reg] = value;
                set_nz(value, kLong);
                state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
                return 4;
            }
            break;
        case 0x8u:
        case 0x9u:
        case 0xBu:
        case 0xCu:
        case 0xDu: return exec_alu(opcode, bus, top);
        case 0xEu: return exec_group_e(opcode, bus);
        default: break;
    }
    illegal(bus, opcode);
    return 34;
}

// ---------------------------------------------------------------------------
// Group 0: immediate operations and bit operations
// ---------------------------------------------------------------------------

u32 M68k::do_imm_op(u32 kind, u16 opcode, Bus& bus) {
    const u32 sbits = (static_cast<u32>(opcode) >> 6) & 3u;
    if (sbits == 3u) {
        illegal(bus, opcode);
        return 34;
    }
    const Size size = static_cast<Size>(sbits);
    u32 imm = 0;
    if (size == kLong) {
        imm = fetch32(bus);
    } else {
        const u16 word = fetch16(bus);
        imm = (size == kByte) ? (word & 0xFFu) : word;
    }
    Ea ea = decode_ea(opcode & 0x3Fu, size, bus);
    const u32 src = ea_read(bus, ea, size) & kSizeMask[size];
    switch (kind) {
        case 0: {  // ORI
            const u32 res = (src | imm) & kSizeMask[size];
            set_nz(res, size);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
            ea_write(bus, ea, size, res);
            return 16;
        }
        case 1: {  // ANDI
            const u32 res = (src & imm) & kSizeMask[size];
            set_nz(res, size);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
            ea_write(bus, ea, size, res);
            return 16;
        }
        case 2: {  // SUBI
            const u32 res = sub_flags(src, imm, 0u, size, true, false);
            ea_write(bus, ea, size, res);
            return 16;
        }
        case 3: {  // ADDI
            const u32 res = add_flags(src, imm, 0u, size, true, false);
            ea_write(bus, ea, size, res);
            return 16;
        }
        case 5: {  // EORI
            const u32 res = (src ^ imm) & kSizeMask[size];
            set_nz(res, size);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
            ea_write(bus, ea, size, res);
            return 16;
        }
        default: {  // CMPI
            sub_flags(src, imm, 0u, size, false, false);
            return 12;
        }
    }
}

u32 M68k::do_bitop(u32 bitop, Ea& ea, u32 bit_number, Bus& bus) {
    if (ea.mode == 0) {
        const u32 bit = bit_number & 31u;
        const u32 mask = 1u << bit;
        const u32 val = state_.d[ea.reg];
        const bool set = (val & mask) != 0u;
        if (set) {
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
        } else {
            state_.sr = static_cast<u16>(state_.sr | kFlagZ);
        }
        switch (bitop) {
            case 0: break;
            case 1: state_.d[ea.reg] = val ^ mask; break;
            case 2: state_.d[ea.reg] = val & ~mask; break;
            default: state_.d[ea.reg] = val | mask; break;
        }
        return 6;
    }
    if (ea.mode == 7 && ea.reg == 4) {
        return 4;
    }
    const u32 addr = resolve_ea(ea);
    u8 val = mem_read8(bus, addr);
    const u32 bit = bit_number & 7u;
    const u8 mask = static_cast<u8>(1u << bit);
    const bool set = (val & mask) != 0u;
    if (set) {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
    } else {
        state_.sr = static_cast<u16>(state_.sr | kFlagZ);
    }
    switch (bitop) {
        case 0: break;
        case 1: val = static_cast<u8>(val ^ mask); break;
        case 2: val = static_cast<u8>(val & static_cast<u8>(~mask)); break;
        default: val = static_cast<u8>(val | mask); break;
    }
    if (bitop != 0u) {
        mem_write8(bus, addr, val);
    }
    return 8;
}

u32 M68k::exec_group0(u16 opcode, Bus& bus) {
    const u32 op = opcode;
    // Immediate operations to CCR/SR.
    if (op == 0x003Cu || op == 0x023Cu || op == 0x0A3Cu) {
        const u16 imm = fetch16(bus);
        const u16 mask = static_cast<u16>(imm & 0x001Fu);
        const u16 low = static_cast<u16>(state_.sr & 0x001Fu);
        u16 next = low;
        if (op == 0x003Cu) next = static_cast<u16>(low | mask);
        else if (op == 0x023Cu) next = static_cast<u16>(low & mask);
        else next = static_cast<u16>(low ^ mask);
        state_.sr = static_cast<u16>((state_.sr & static_cast<u16>(~0x001Fu)) | next);
        return 8;
    }
    if (op == 0x007Cu || op == 0x027Cu || op == 0x0A7Cu) {
        const u16 imm = fetch16(bus);
        u16 next = state_.sr;
        if (op == 0x007Cu) next = static_cast<u16>(next | imm);
        else if (op == 0x027Cu) next = static_cast<u16>(next & imm);
        else next = static_cast<u16>(next ^ imm);
        set_sr(next);
        return 12;
    }
    // Dynamic bit operations.
    if ((op & 0x0100u) != 0u) {
        const u32 dn = (op >> 9) & 7u;
        const u32 bitop = (op >> 6) & 3u;
        Ea ea = decode_ea(op & 0x3Fu, kByte, bus);
        return do_bitop(bitop, ea, state_.d[dn], bus);
    }
    const u32 kind = (op >> 9) & 7u;
    if (kind == 4u) {  // static bit operations
        const u16 bit_number = fetch16(bus);
        const u32 bitop = (op >> 6) & 3u;
        if ((op & 0x3Fu) == 0x3Cu) {
            // BTST/BCHG/BCLR/BSET #imm,CCR
            const u32 bit = bit_number & 7u;
            const u32 mask = 1u << bit;
            const bool set = (state_.sr & mask) != 0u;
            if (set) state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
            else state_.sr = static_cast<u16>(state_.sr | kFlagZ);
            if (bitop == 1u) state_.sr = static_cast<u16>(state_.sr ^ static_cast<u16>(mask));
            else if (bitop == 2u) state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~mask));
            else if (bitop == 3u) state_.sr = static_cast<u16>(state_.sr | static_cast<u16>(mask));
            return 12;
        }
        Ea ea = decode_ea(op & 0x3Fu, kByte, bus);
        return do_bitop(bitop, ea, bit_number, bus);
    }
    if (kind == 7u) {
        illegal(bus, opcode);
        return 34;
    }
    static const u32 kMap[7] = {0u, 1u, 2u, 3u, 0u, 5u, 6u};
    return do_imm_op(kMap[kind], opcode, bus);
}

// ---------------------------------------------------------------------------
// MOVE family
// ---------------------------------------------------------------------------

u32 M68k::exec_move(u16 opcode, Bus& bus, u32 top) {
    const Size size = (top == 0x1u) ? kByte : ((top == 0x2u) ? kLong : kWord);
    const u32 op = opcode;
    const u32 src_field = op & 0x3Fu;
    const u32 dst_reg = (op >> 9) & 7u;
    const u32 dst_mode = (op >> 6) & 7u;
    const u32 dst_field = (dst_mode << 3) | dst_reg;

    Ea src = decode_ea(src_field, size, bus);
    const u32 value = ea_read(bus, src, size);
    Ea dst = decode_ea(dst_field, size, bus);
    if (dst_mode == 1u) {
        if (size == kByte) {
            illegal(bus, opcode);
            return 34;
        }
        if (size == kWord) {
            state_.a[dst_reg] = sign_extend16(value);
        } else {
            state_.a[dst_reg] = value;
        }
        return size == kLong ? 12 : 8;
    }
    set_nz(value, size);
    state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
    ea_write(bus, dst, size, value);
    return size == kLong ? 12 : 8;
}

// ---------------------------------------------------------------------------
// Group 4: misc
// ---------------------------------------------------------------------------

u32 M68k::do_movem(u32 opcode, Bus& bus, bool to_memory) {
    const bool is_long = (static_cast<u32>(opcode) & 0x0040u) != 0u;
    const Size size = is_long ? kLong : kWord;
    const u32 step = is_long ? 4u : 2u;
    const u16 mask = fetch16(bus);
    Ea ea = decode_ea(static_cast<u32>(opcode) & 0x3Fu, size, bus);

    auto read_reg = [this, is_long](u32 index) -> u32 {
        if (index < 8u) {
            return is_long ? state_.d[index] : (state_.d[index] & 0xFFFFu);
        }
        const u32 areg = index - 8u;
        return is_long ? state_.a[areg] : (state_.a[areg] & 0xFFFFu);
    };
    auto write_reg = [this, is_long](u32 index, u32 value) {
        const u32 extended = is_long ? value : sign_extend16(value & 0xFFFFu);
        if (index < 8u) {
            state_.d[index] = extended;
        } else {
            state_.a[index - 8u] = extended;
        }
    };

    if (to_memory) {
        if (ea.mode == 4u) {
            const u32 base_reg = ea.reg;
            const u32 original_base = state_.a[base_reg];
            u32 addr = state_.a[base_reg];
            for (i32 i = 15; i >= 0; --i) {
                // Predecrement MOVEM encodes A7 in bit 0 and D0 in bit 15.
                if ((mask & (1u << static_cast<u32>(15 - i))) == 0u) {
                    continue;
                }
                addr -= step;
                u32 value = read_reg(static_cast<u32>(i));
                if (i >= 8 && static_cast<u32>(i - 8) == base_reg) {
                    value = original_base;
                }
                if (is_long) {
                    mem_write32(bus, addr, value);
                } else {
                    mem_write16(bus, addr, static_cast<u16>(value & 0xFFFFu));
                }
            }
            state_.a[base_reg] = addr;
        } else {
            const u32 base = (ea.mode == 2u && !ea.resolved) ? state_.a[ea.reg] : ea_address(ea);
            u32 addr = base;
            for (u32 i = 0; i < 16u; ++i) {
                if ((mask & (1u << i)) == 0u) {
                    continue;
                }
                const u32 value = read_reg(i);
                if (is_long) {
                    mem_write32(bus, addr, value);
                } else {
                    mem_write16(bus, addr, static_cast<u16>(value & 0xFFFFu));
                }
                addr += step;
            }
        }
        return 8;
    }

    // Memory to registers.
    if (ea.mode == 3u) {
        const u32 base_reg = ea.reg;
        u32 addr = state_.a[base_reg];
        for (u32 i = 0; i < 16u; ++i) {
            if ((mask & (1u << i)) == 0u) {
                continue;
            }
            const u32 value = is_long ? mem_read32(bus, addr) : mem_read16(bus, addr);
            write_reg(i, value);
            addr += step;
        }
        state_.a[base_reg] = addr;
    } else {
        u32 addr = ea_address(ea);
        for (u32 i = 0; i < 16u; ++i) {
            if ((mask & (1u << i)) == 0u) {
                continue;
            }
            const u32 value = is_long ? mem_read32(bus, addr) : mem_read16(bus, addr);
            write_reg(i, value);
            addr += step;
        }
    }
    return 12;
}

u32 M68k::exec_group4(u16 opcode, Bus& bus) {
    const u32 op = opcode;
    if (op == 0x4E70u) {  // RESET
        return 132;
    }
    if (op == 0x4E71u) {  // NOP
        return 4;
    }
    if (op == 0x4E72u) {  // STOP
        const u16 imm = fetch16(bus);
        set_sr(imm);
        stopped_ = true;
        return 4;
    }
    if (op == 0x4E73u) {  // RTE
        const u16 new_sr = pop16(bus);
        const u32 new_pc = pop32(bus) & 0xFFFFFFu;
        set_sr(new_sr);
        state_.pc = new_pc;
        return 20;
    }
    if (op == 0x4E75u) {  // RTS
        state_.pc = pop32(bus) & 0xFFFFFFu;
        return 16;
    }
    if (op == 0x4E76u) {  // TRAPV
        if ((state_.sr & kFlagV) != 0u) {
            exception(bus, 7u);
            return 34;
        }
        return 4;
    }
    if (op == 0x4E77u) {  // RTR
        const u16 ccr = pop16(bus);
        const u32 new_pc = pop32(bus) & 0xFFFFFFu;
        state_.sr = static_cast<u16>((state_.sr & static_cast<u16>(~0x001Fu)) | (ccr & 0x001Fu));
        state_.pc = new_pc;
        return 20;
    }
    if ((op & 0xFFF0u) == 0x4E40u) {  // TRAP #n
        exception(bus, 32u + (op & 0x0Fu));
        return 34;
    }
    if ((op & 0xFFF8u) == 0x4E50u) {  // LINK An,#d16
        const u32 areg = op & 7u;
        const i32 disp = static_cast<i32>(static_cast<i16>(fetch16(bus)));
        push32(bus, state_.a[areg]);
        state_.a[areg] = state_.a[7];
        state_.a[7] = state_.a[7] + static_cast<u32>(disp);
        return 16;
    }
    if ((op & 0xFFF8u) == 0x4E58u) {  // UNLK An
        const u32 areg = op & 7u;
        state_.a[7] = state_.a[areg];
        state_.a[areg] = pop32(bus);
        return 12;
    }
    if ((op & 0xFFF0u) == 0x4E60u) {  // MOVE USP
        const u32 areg = op & 7u;
        if ((op & 0x0008u) != 0u) {
            state_.a[areg] = usp_;
        } else {
            usp_ = state_.a[areg];
        }
        return 4;
    }
    if ((op & 0xFFC0u) == 0x4E80u) {  // JSR
        Ea ea = decode_ea(op & 0x3Fu, kLong, bus);
        const u32 target = ea_address(ea);
        push32(bus, state_.pc);
        state_.pc = target;
        return 16;
    }
    if ((op & 0xFFC0u) == 0x4EC0u) {  // JMP
        Ea ea = decode_ea(op & 0x3Fu, kLong, bus);
        state_.pc = ea_address(ea);
        return 12;
    }
    if (op == 0x4AFCu) {  // ILLEGAL
        illegal(bus, opcode);
        return 34;
    }

    // MOVE from/to SR/CCR.
    if ((op & 0xFFC0u) == 0x40C0u) {  // MOVE SR,<ea>
        Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
        ea_write(bus, ea, kWord, state_.sr);
        return 6;
    }
    if ((op & 0xFFC0u) == 0x42C0u) {  // MOVE CCR,<ea>
        Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
        ea_write(bus, ea, kWord, state_.sr & 0x001Fu);
        return 6;
    }
    if ((op & 0xFFC0u) == 0x44C0u) {  // MOVE <ea>,CCR
        Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
        const u16 value = static_cast<u16>(ea_read(bus, ea, kWord) & 0x001Fu);
        state_.sr = static_cast<u16>((state_.sr & static_cast<u16>(~0x001Fu)) | value);
        return 12;
    }
    if ((op & 0xFFC0u) == 0x46C0u) {  // MOVE <ea>,SR
        Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
        set_sr(static_cast<u16>(ea_read(bus, ea, kWord)));
        return 12;
    }

    if ((op & 0xFFF8u) == 0x4880u) {  // EXT.W Dn
        const u32 reg = op & 7u;
        const u32 value = sign_extend8(state_.d[reg] & 0xFFu);
        state_.d[reg] = (state_.d[reg] & 0xFFFF0000u) | (value & 0xFFFFu);
        set_nz(value, kWord);
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
        return 4;
    }
    if ((op & 0xFFF8u) == 0x48C0u) {  // EXT.L Dn
        const u32 reg = op & 7u;
        const u32 value = sign_extend16(state_.d[reg] & 0xFFFFu);
        state_.d[reg] = value;
        set_nz(value, kLong);
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
        return 4;
    }
    if ((op & 0xFFC0u) == 0x4840u) {  // SWAP Dn or PEA <ea>
        const u32 low = op & 0x3Fu;
        if (((low >> 3) & 7u) == 0u) {
            const u32 reg = low & 7u;
            const u32 value = state_.d[reg];
            const u32 swapped = (value >> 16) | (value << 16);
            state_.d[reg] = swapped;
            set_nz(swapped, kLong);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
            return 4;
        }
        Ea ea = decode_ea(low, kLong, bus);
        const u32 addr = ea_address(ea);
        push32(bus, addr);
        return 12;
    }
    // MOVEM (EXT handled above).
    if ((op & 0xFF80u) == 0x4880u) {
        return do_movem(op, bus, true);
    }
    if ((op & 0xFF80u) == 0x4C80u) {
        return do_movem(op, bus, false);
    }

    // CHK.W <ea>,Dn
    if ((op & 0xF1C0u) == 0x4180u) {
        const u32 reg = (op >> 9) & 7u;
        Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
        const i32 bound = static_cast<i16>(static_cast<u16>(ea_read(bus, ea, kWord) & 0xFFFFu));
        const i32 value = static_cast<i16>(static_cast<u16>(state_.d[reg] & 0xFFFFu));
        if (value < 0 || value > bound) {
            exception(bus, 6u);
            return 34;
        }
        return 10;
    }
    // LEA <ea>,An
    if ((op & 0xF1C0u) == 0x41C0u) {
        const u32 areg = (op >> 9) & 7u;
        Ea ea = decode_ea(op & 0x3Fu, kLong, bus);
        state_.a[areg] = ea_address(ea);
        return 4;
    }

    // NBCD <ea>
    if ((op & 0xFFC0u) == 0x4800u) {
        Ea ea = decode_ea(op & 0x3Fu, kByte, bus);
        const u32 old_val = ea_read(bus, ea, kByte) & 0xFFu;
        const u32 x = (state_.sr & kFlagX) != 0u ? 1u : 0u;
        const u32 lo_raw = static_cast<i32>(0u) - static_cast<i32>(old_val & 0x0Fu) - static_cast<i32>(x);
        i32 lo = lo_raw;
        i32 hi = 0 - static_cast<i32>((old_val >> 4) & 0x0Fu);
        if (lo < 0) {
            lo -= 6;
            hi -= 1;
        }
        bool borrow = false;
        if (hi < 0) {
            hi -= 6;
            borrow = true;
        }
        const u32 res = ((static_cast<u32>(hi) & 0x0Fu) << 4) | (static_cast<u32>(lo) & 0x0Fu);
        ea_write(bus, ea, kByte, res);
        set_nz(res, kByte);
        if (borrow) state_.sr = static_cast<u16>(state_.sr | (kFlagC | kFlagX));
        else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagC | kFlagX)));
        if (old_val != 0u) {
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
        }
        return 6;
    }

    // TAS <ea>
    if ((op & 0xFFC0u) == 0x4AC0u) {
        Ea ea = decode_ea(op & 0x3Fu, kByte, bus);
        u32 value = ea_read(bus, ea, kByte) & 0xFFu;
        set_nz(value, kByte);
        value |= 0x80u;
        ea_write(bus, ea, kByte, value);
        return 4;
    }

    const u32 kind = op & 0xFF00u;
    if (kind == 0x4000u || kind == 0x4200u || kind == 0x4400u || kind == 0x4600u ||
        kind == 0x4A00u) {
        const u32 sbits = (op >> 6) & 3u;
        if (sbits == 3u) {
            illegal(bus, opcode);
            return 34;
        }
        const Size size = static_cast<Size>(sbits);
        Ea ea = decode_ea(op & 0x3Fu, size, bus);
        switch (kind) {
            case 0x4000u: {  // NEGX
                const u32 val = ea_read(bus, ea, size) & kSizeMask[size];
                const u32 x = (state_.sr & kFlagX) != 0u ? 1u : 0u;
                const u32 res = sub_flags(0u, val, x, size, true, true);
                ea_write(bus, ea, size, res);
                return 8;
            }
            case 0x4200u: {  // CLR
                set_nz(0u, size);
                state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
                ea_write(bus, ea, size, 0u);
                return 8;
            }
            case 0x4400u: {  // NEG
                const u32 val = ea_read(bus, ea, size) & kSizeMask[size];
                const u32 res = sub_flags(0u, val, 0u, size, true, false);
                ea_write(bus, ea, size, res);
                return 8;
            }
            case 0x4600u: {  // NOT
                const u32 val = ea_read(bus, ea, size) & kSizeMask[size];
                const u32 res = (~val) & kSizeMask[size];
                set_nz(res, size);
                state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
                ea_write(bus, ea, size, res);
                return 8;
            }
            default: {  // 0x4A00 TST
                const u32 val = ea_read(bus, ea, size) & kSizeMask[size];
                set_nz(val, size);
                state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
                return 4;
            }
        }
    }

    illegal(bus, opcode);
    return 34;
}

// ---------------------------------------------------------------------------
// Group 5: ADDQ/SUBQ/Scc/DBcc
// ---------------------------------------------------------------------------

u32 M68k::exec_group5(u16 opcode, Bus& bus) {
    const u32 op = opcode;
    const u32 cc = (op >> 8) & 0x0Fu;
    if ((op & 0x00C0u) == 0x00C0u) {
        if ((op & 0x0038u) == 0x0008u) {  // DBcc Dn,<label>
            const u32 reg = op & 7u;
            const u32 ext_addr = state_.pc;
            const i32 disp = static_cast<i32>(static_cast<i16>(fetch16(bus)));
            if (!test_cc(cc)) {
                const u32 low = (state_.d[reg] - 1u) & 0xFFFFu;
                state_.d[reg] = (state_.d[reg] & 0xFFFF0000u) | low;
                if (low != 0xFFFFu) {
                    state_.pc = (ext_addr + static_cast<u32>(disp)) & 0xFFFFFFu;
                }
            }
            return 10;
        }
        Ea ea = decode_ea(op & 0x3Fu, kByte, bus);
        ea_write(bus, ea, kByte, test_cc(cc) ? 0xFFu : 0x00u);
        return 8;
    }
    const bool subtract = (op & 0x0100u) != 0u;
    u32 q = (op >> 9) & 7u;
    if (q == 0u) {
        q = 8u;
    }
    const u32 sbits = (op >> 6) & 3u;
    if (sbits == 3u) {
        illegal(bus, opcode);
        return 34;
    }
    const Size size = static_cast<Size>(sbits);
    const u32 dest_mode = (op >> 3) & 7u;
    const u32 dest_reg = op & 7u;
    if (dest_mode == 1u) {  // ADDQ/SUBQ to An: full 32 bits, no flags
        if (subtract) {
            state_.a[dest_reg] -= q;
        } else {
            state_.a[dest_reg] += q;
        }
        return 8;
    }
    Ea ea = decode_ea(op & 0x3Fu, size, bus);
    const u32 value = ea_read(bus, ea, size) & kSizeMask[size];
    const u32 res = subtract ? sub_flags(value, q, 0u, size, true, false)
                             : add_flags(value, q, 0u, size, true, false);
    ea_write(bus, ea, size, res);
    return 8;
}

// ---------------------------------------------------------------------------
// Group 6: BRA/BSR/Bcc
// ---------------------------------------------------------------------------

u32 M68k::exec_branch(u16 opcode, Bus& bus) {
    const u32 cc = (static_cast<u32>(opcode) >> 8) & 0x0Fu;
    const u32 disp8 = static_cast<u32>(opcode) & 0xFFu;
    const u32 base = state_.pc;
    i32 disp = 0;
    if (disp8 == 0u) {
        disp = static_cast<i32>(static_cast<i16>(fetch16(bus)));
    } else {
        disp = static_cast<i32>(static_cast<i8>(static_cast<u8>(disp8)));
    }
    const u32 target = (base + static_cast<u32>(disp)) & 0xFFFFFFu;
    if (cc == 0u) {  // BRA
        state_.pc = target;
        return 10;
    }
    if (cc == 1u) {  // BSR
        push32(bus, state_.pc);
        state_.pc = target;
        return 18;
    }
    if (test_cc(cc)) {
        state_.pc = target;
        return 10;
    }
    return 8;
}

// ---------------------------------------------------------------------------
// Groups 8/9/B/C/D: OR/SUB/CMP/EOR/AND/ADD + MUL/DIV/BCD/EXG/ADDX/SUBX/CMPM
// ---------------------------------------------------------------------------

u32 M68k::do_bcd(u32 opcode, Bus& bus, bool subtract) {
    const u32 op = opcode;
    const u32 rx = (op >> 9) & 7u;
    const u32 ry = op & 7u;
    const u32 eamode = (op >> 3) & 7u;
    u32 src = 0;
    u32 dst = 0;
    u32 write_addr = 0;
    bool memory_form = false;
    if (eamode == 0u) {
        src = state_.d[ry] & 0xFFu;
        dst = state_.d[rx] & 0xFFu;
    } else {
        memory_form = true;
        const u32 xstep = (rx == 7u) ? 2u : 1u;
        const u32 ystep = (ry == 7u) ? 2u : 1u;
        state_.a[rx] -= xstep;
        state_.a[ry] -= ystep;
        write_addr = state_.a[rx] & 0xFFFFFFu;
        dst = mem_read8(bus, write_addr);
        src = mem_read8(bus, state_.a[ry]);
    }
    const u32 x = (state_.sr & kFlagX) != 0u ? 1u : 0u;
    u32 res = 0;
    bool carry = false;
    bool overflow = false;
    if (!subtract) {
        u32 lo = (dst & 0x0Fu) + (src & 0x0Fu) + x;
        u32 hi = ((dst >> 4) & 0x0Fu) + ((src >> 4) & 0x0Fu);
        if (lo > 9u) {
            lo += 6u;
        }
        if (lo > 0x0Fu) {
            lo &= 0x0Fu;
            hi += 1u;
        }
        const u32 bin_lo = lo;
        if (hi > 9u) {
            hi += 6u;
        }
        if (hi > 0x0Fu) {
            hi &= 0x0Fu;
            carry = true;
        }
        res = ((hi & 0x0Fu) << 4) | (bin_lo & 0x0Fu);
        // Decimal overflow: both operands negative and result positive or vice versa.
        overflow = (((~(dst ^ src)) & (dst ^ res)) & 0x80u) != 0u;
    } else {
        i32 lo = static_cast<i32>(dst & 0x0Fu) - static_cast<i32>(src & 0x0Fu) - static_cast<i32>(x);
        i32 hi = static_cast<i32>((dst >> 4) & 0x0Fu) - static_cast<i32>((src >> 4) & 0x0Fu);
        if (lo < 0) {
            lo -= 6;
            hi -= 1;
        }
        if (hi < 0) {
            hi -= 6;
            carry = true;
        }
        res = ((static_cast<u32>(hi) & 0x0Fu) << 4) | (static_cast<u32>(lo) & 0x0Fu);
        overflow = (((dst ^ src) & (dst ^ res)) & 0x80u) != 0u;
    }
    if (carry) state_.sr = static_cast<u16>(state_.sr | (kFlagC | kFlagX));
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagC | kFlagX)));
    if (overflow) state_.sr = static_cast<u16>(state_.sr | kFlagV);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagV));
    if ((res & 0x80u) != 0u) state_.sr = static_cast<u16>(state_.sr | kFlagN);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagN));
    if (res == 0u) {
        state_.sr = static_cast<u16>(state_.sr | kFlagZ);
    } else {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagZ));
    }
    if (memory_form) {
        mem_write8(bus, write_addr, static_cast<u8>(res));
    } else {
        state_.d[rx] = (state_.d[rx] & 0xFFFFFF00u) | res;
    }
    return 6;
}

u32 M68k::do_addx_subx(u32 opcode, Bus& bus, bool subtract, bool memory_form) {
    const u32 op = opcode;
    const Size size = static_cast<Size>((op >> 6) & 3u);
    const u32 rx = (op >> 9) & 7u;
    const u32 ry = op & 7u;
    const u32 x = (state_.sr & kFlagX) != 0u ? 1u : 0u;
    if (!memory_form) {
        const u32 src = alu_read_dn(ry, size);
        const u32 dst = alu_read_dn(rx, size);
        const u32 res = subtract ? sub_flags(dst, src, x, size, true, true)
                                 : add_flags(dst, src, x, size, true, true);
        alu_write_dn(rx, size, res);
        return 4;
    }
    const u32 bytes = kSizeBytes[size];
    const u32 xstep = (size == kByte && rx == 7u) ? 2u : bytes;
    const u32 ystep = (size == kByte && ry == 7u) ? 2u : bytes;
    state_.a[rx] -= xstep;
    state_.a[ry] -= ystep;
    const u32 daddr = state_.a[rx] & 0xFFFFFFu;
    const u32 saddr = state_.a[ry] & 0xFFFFFFu;
    u32 src = 0;
    u32 dst = 0;
    switch (size) {
        case kByte: src = mem_read8(bus, saddr); dst = mem_read8(bus, daddr); break;
        case kWord: src = mem_read16(bus, saddr); dst = mem_read16(bus, daddr); break;
        case kLong: src = mem_read32(bus, saddr); dst = mem_read32(bus, daddr); break;
    }
    const u32 res = subtract ? sub_flags(dst, src, x, size, true, true)
                             : add_flags(dst, src, x, size, true, true);
    switch (size) {
        case kByte: mem_write8(bus, daddr, static_cast<u8>(res)); break;
        case kWord: mem_write16(bus, daddr, static_cast<u16>(res)); break;
        case kLong: mem_write32(bus, daddr, res); break;
    }
    return 18;
}

u32 M68k::do_div(u32 opcode, Bus& bus, bool is_signed) {
    const u32 op = opcode;
    const u32 reg = (op >> 9) & 7u;
    Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
    const u32 divisor = ea_read(bus, ea, kWord) & 0xFFFFu;
    const u32 dividend = state_.d[reg];
    if (divisor == 0u) {
        exception(bus, 5u);
        return 40;
    }
    u32 quotient = 0;
    u32 remainder = 0;
    if (!is_signed) {
        quotient = dividend / divisor;
        remainder = dividend % divisor;
        if (quotient > 0xFFFFu) {
            state_.sr = static_cast<u16>(state_.sr | kFlagV);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
            return 10;
        }
    } else {
        const i32 sdividend = static_cast<i32>(dividend);
        const i32 sdivisor = static_cast<i32>(static_cast<i16>(static_cast<u16>(divisor)));
        if (sdivisor == 0) {
            exception(bus, 5u);
            return 40;
        }
        if (sdividend == static_cast<i32>(0x80000000u) && sdivisor == -1) {
            state_.sr = static_cast<u16>(state_.sr | kFlagV);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
            return 10;
        }
        const i32 q = sdividend / sdivisor;
        const i32 r = sdividend % sdivisor;
        if (q < -32768 || q > 32767) {
            state_.sr = static_cast<u16>(state_.sr | kFlagV);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
            return 10;
        }
        quotient = static_cast<u32>(q) & 0xFFFFu;
        remainder = static_cast<u32>(r) & 0xFFFFu;
    }
    state_.d[reg] = (remainder << 16) | (quotient & 0xFFFFu);
    set_nz(quotient & 0xFFFFu, kWord);
    state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
    return 10;
}

u32 M68k::do_mul(u32 opcode, Bus& bus, bool is_signed) {
    const u32 op = opcode;
    const u32 reg = (op >> 9) & 7u;
    Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
    const u32 src = ea_read(bus, ea, kWord) & 0xFFFFu;
    const u32 dst = state_.d[reg] & 0xFFFFu;
    u32 res = 0;
    if (is_signed) {
        const i32 a = static_cast<i32>(static_cast<i16>(static_cast<u16>(dst)));
        const i32 b = static_cast<i32>(static_cast<i16>(static_cast<u16>(src)));
        res = static_cast<u32>(a * b);
    } else {
        res = dst * src;
    }
    state_.d[reg] = res;
    set_nz(res, kLong);
    state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
    return 10;
}

u32 M68k::do_exg(u32 opcode) {
    const u32 op = opcode;
    const u32 rx = (op >> 9) & 7u;
    const u32 ry = op & 7u;
    const u32 kind = op & 0xF1F8u;
    if (kind == 0xC140u) {
        const u32 tmp = state_.d[rx];
        state_.d[rx] = state_.d[ry];
        state_.d[ry] = tmp;
    } else if (kind == 0xC148u) {
        const u32 tmp = state_.a[rx];
        state_.a[rx] = state_.a[ry];
        state_.a[ry] = tmp;
    } else {
        const u32 tmp = state_.d[rx];
        state_.d[rx] = state_.a[ry];
        state_.a[ry] = tmp;
    }
    return 6;
}

u32 M68k::exec_alu(u16 opcode, Bus& bus, u32 top) {
    const u32 op = opcode;
    const u32 reg = (op >> 9) & 7u;
    const u32 opmode = (op >> 6) & 7u;
    const u32 ea_field = op & 0x3Fu;

    // EXG overlaps the Dn,<ea> encodings with register-direct EA fields.
    if (top == 0xCu) {
        const u32 kind = op & 0xF1F8u;
        if (kind == 0xC140u || kind == 0xC148u || kind == 0xC188u) {
            return do_exg(op);
        }
    }

    if (opmode <= 2u) {  // <ea> op Dn -> Dn
        const Size size = static_cast<Size>(opmode);
        Ea ea = decode_ea(ea_field, size, bus);
        const u32 src = ea_read(bus, ea, size) & kSizeMask[size];
        const u32 dst = alu_read_dn(reg, size);
        if (top == 0xBu) {  // CMP
            sub_flags(dst, src, 0u, size, false, false);
            return 4;
        }
        u32 res = 0;
        switch (top) {
            case 0x8u:  // OR
                res = (dst | src) & kSizeMask[size];
                set_nz(res, size);
                state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
                break;
            case 0x9u:  // SUB
                res = sub_flags(dst, src, 0u, size, true, false);
                break;
            case 0xCu:  // AND
                res = (dst & src) & kSizeMask[size];
                set_nz(res, size);
                state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
                break;
            case 0xDu:  // ADD
                res = add_flags(dst, src, 0u, size, true, false);
                break;
            default:
                break;
        }
        alu_write_dn(reg, size, res);
        return 4;
    }

    if (opmode == 3u || opmode == 7u) {
        const bool is_long = (opmode == 7u);
        if (top == 0x8u) {  // DIVU/DIVS
            return do_div(op, bus, is_long);
        }
        if (top == 0xCu) {  // MULU/MULS
            return do_mul(op, bus, is_long);
        }
        const Size size = is_long ? kLong : kWord;
        Ea ea = decode_ea(ea_field, size, bus);
        u32 src = ea_read(bus, ea, size) & kSizeMask[size];
        if (!is_long) {
            src = sign_extend16(src);
        }
        if (top == 0x9u) {  // SUBA
            state_.a[reg] -= src;
            return 8;
        }
        if (top == 0xDu) {  // ADDA
            state_.a[reg] += src;
            return 8;
        }
        // CMPA
        sub_flags(state_.a[reg], src, 0u, kLong, false, false);
        return 6;
    }

    // opmode 4..6: Dn op <ea> -> <ea>, plus ADDX/SUBX/ABCD/SBCD/CMPM.
    const Size size = static_cast<Size>(opmode - 4u);
    const u32 eamode = (ea_field >> 3) & 7u;
    if (top == 0x8u && eamode <= 1u) {  // SBCD
        return do_bcd(op, bus, true);
    }
    if (top == 0xCu && eamode <= 1u) {  // ABCD
        return do_bcd(op, bus, false);
    }
    if ((top == 0x9u || top == 0xDu) && eamode <= 1u) {
        return do_addx_subx(op, bus, top == 0x9u, eamode == 1u);
    }
    if (top == 0xBu && eamode == 1u) {  // CMPM (Ax)+,(Ay)+
        const u32 axreg = reg;
        const u32 ayreg = ea_field & 7u;
        const u32 bytes = kSizeBytes[size];
        const u32 dst_step = (size == kByte && axreg == 7u) ? 2u : bytes;
        const u32 src_step = (size == kByte && ayreg == 7u) ? 2u : bytes;
        const u32 daddr = state_.a[axreg] & 0xFFFFFFu;
        state_.a[axreg] += dst_step;
        const u32 saddr = state_.a[ayreg] & 0xFFFFFFu;
        state_.a[ayreg] += src_step;
        u32 dst = 0;
        u32 src = 0;
        switch (size) {
            case kByte: dst = mem_read8(bus, daddr); src = mem_read8(bus, saddr); break;
            case kWord: dst = mem_read16(bus, daddr); src = mem_read16(bus, saddr); break;
            case kLong: dst = mem_read32(bus, daddr); src = mem_read32(bus, saddr); break;
        }
        sub_flags(dst, src, 0u, size, false, false);
        return 12;
    }

    Ea ea = decode_ea(ea_field, size, bus);
    const u32 dn = alu_read_dn(reg, size);
    const u32 mem = ea_read(bus, ea, size) & kSizeMask[size];
    u32 res = 0;
    switch (top) {
        case 0x8u:  // OR Dn,<ea>
            res = (mem | dn) & kSizeMask[size];
            set_nz(res, size);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
            break;
        case 0x9u:  // SUB Dn,<ea>
            res = sub_flags(mem, dn, 0u, size, true, false);
            break;
        case 0xBu:  // EOR Dn,<ea>
            res = (mem ^ dn) & kSizeMask[size];
            set_nz(res, size);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
            break;
        case 0xCu:  // AND Dn,<ea>
            res = (mem & dn) & kSizeMask[size];
            set_nz(res, size);
            state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~(kFlagV | kFlagC)));
            break;
        case 0xDu:  // ADD Dn,<ea>
            res = add_flags(mem, dn, 0u, size, true, false);
            break;
        default:
            break;
    }
    ea_write(bus, ea, size, res);
    return 8;
}

// ---------------------------------------------------------------------------
// Group E: shifts and rotates
// ---------------------------------------------------------------------------

u32 M68k::exec_group_e(u16 opcode, Bus& bus) {
    const u32 op = opcode;
    if ((op & 0x00C0u) == 0x00C0u) {  // memory shift/rotate (word, count 1)
        const u32 type = (op >> 9) & 3u;
        const bool left = (op & 0x0100u) != 0u;
        Ea ea = decode_ea(op & 0x3Fu, kWord, bus);
        const u32 value = ea_read(bus, ea, kWord) & 0xFFFFu;
        bool overflow = false;
        u32 last_bit = 0;
        const u32 res = shift_value(value, kWord, type, left, 1u, overflow, last_bit);
        set_nz(res, kWord);
        if (overflow) state_.sr = static_cast<u16>(state_.sr | kFlagV);
        else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagV));
        if (last_bit != 0u) state_.sr = static_cast<u16>(state_.sr | kFlagC);
        else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
        if (type == 0u || type == 1u) {
            if (last_bit != 0u) state_.sr = static_cast<u16>(state_.sr | kFlagX);
            else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagX));
        }
        ea_write(bus, ea, kWord, res & 0xFFFFu);
        return 8;
    }
    const u32 sbits = (op >> 6) & 3u;
    if (sbits == 3u) {
        illegal(bus, opcode);
        return 34;
    }
    const Size size = static_cast<Size>(sbits);
    const u32 type = (op >> 3) & 3u;
    const bool left = (op & 0x0100u) != 0u;
    const u32 reg = op & 7u;
    u32 count = 0;
    if ((op & 0x0020u) != 0u) {
        count = state_.d[(op >> 9) & 7u] & 63u;
    } else {
        count = (op >> 9) & 7u;
        if (count == 0u) {
            count = 8u;
        }
    }
    if (count == 0u) {
        state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
        return 4;
    }
    const u32 value = alu_read_dn(reg, size);
    bool overflow = false;
    u32 last_bit = 0;
    const u32 res = shift_value(value, size, type, left, count, overflow, last_bit);
    set_nz(res, size);
    if (overflow) state_.sr = static_cast<u16>(state_.sr | kFlagV);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagV));
    if (last_bit != 0u) state_.sr = static_cast<u16>(state_.sr | kFlagC);
    else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagC));
    if (type == 0u || type == 1u) {
        if (last_bit != 0u) state_.sr = static_cast<u16>(state_.sr | kFlagX);
        else state_.sr = static_cast<u16>(state_.sr & static_cast<u16>(~kFlagX));
    }
    alu_write_dn(reg, size, res);
    return 6;
}

}  // namespace wach
