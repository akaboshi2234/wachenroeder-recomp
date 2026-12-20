// sh2_lift.cpp - C++ port of tools/recomp/sh2_disasm.py, discover.py and
// lift.py used by the portable launcher to recompile the user's own module
// image locally (no Python needed). See sh2_lift.hpp.
#include "recomp/sh2_lift.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "platform/fs.hpp"

namespace wach::recomp {

namespace {

constexpr u32 kMask29 = 0x1FFFFFFFu;

i64 sext_bits(i64 value, int bits) {
    const i64 sign = static_cast<i64>(1) << (bits - 1);
    return (value ^ sign) - sign;
}

std::string hex_upper(u32 value, int digits) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(static_cast<std::size_t>(digits));
    for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4) {
        out.push_back(kHex[(value >> static_cast<unsigned>(shift)) & 0xFu]);
    }
    return out;
}

std::string u32lit(u32 value) { return "0x" + hex_upper(value, 8) + "u"; }

std::string first_token(const std::string& text) {
    const std::size_t space = text.find(' ');
    return space == std::string::npos ? text : text.substr(0, space);
}

std::string lower_ascii(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string replace_byte(std::string text, char from, char to) {
    for (char& ch : text) {
        if (ch == from) {
            ch = to;
        }
    }
    return text;
}

// ---------------------------------------------------------------------------
// SH-2 disassembler (port of sh2_disasm.decode)
// ---------------------------------------------------------------------------

struct MkOptions {
    bool delayed = false;
    bool has_target = false;
    u32 target = 0;
    bool known = true;
};

DecodedInsn make_insn(const std::string& text, const MkOptions& opts = MkOptions{}) {
    DecodedInsn out;
    out.text = text;
    out.known = opts.known;
    out.delayed = opts.delayed;
    out.has_target = opts.has_target;
    out.target = opts.target;
    return out;
}

}  // namespace

DecodedInsn decode_sh2(u16 word_in, u32 pc) {
    const u32 w = word_in;
    const u32 t = w >> 12;
    const u32 n = (w >> 8) & 0xFu;
    const u32 m = (w >> 4) & 0xFu;
    const u32 lo = w & 0xFu;
    const u32 imm8 = w & 0xFFu;
    const u32 disp8 = w & 0xFFu;
    const std::string rn = "R" + std::to_string(n);
    const std::string rm = "R" + std::to_string(m);

    auto mk = [&](const std::string& text, const MkOptions& opts = MkOptions{}) { return make_insn(text, opts); };
    auto unknown = [&]() {
        MkOptions o;
        o.known = false;
        return mk(".word 0x" + hex_upper(w, 4), o);
    };
    auto target_pc = [&](i64 disp) -> u32 { return static_cast<u32>((static_cast<u64>(pc) + 4u + static_cast<u64>(disp)) & 0xFFFFFFFFu); };

    if (t == 0x0) {
        if (w == 0x0008) return mk("SETT");
        if (w == 0x0018) return mk("CLRT");
        if (w == 0x0009) return mk("NOP");
        if (w == 0x000B) { MkOptions o; o.delayed = true; return mk("RTS", o); }
        if (w == 0x001B) return mk("SLEEP");
        if (w == 0x002B) { MkOptions o; o.delayed = true; return mk("RTE", o); }
        if (w == 0x0019) return mk("DIV0U");
        const u32 key = w & 0xF0FFu;
        if (key == 0x0003) { MkOptions o; o.delayed = true; return mk("BSRF " + rn, o); }
        if (key == 0x0023) { MkOptions o; o.delayed = true; return mk("BRAF " + rn, o); }
        if (key == 0x0002) return mk("STC SR," + rn);
        if (key == 0x0012) return mk("STC GBR," + rn);
        if (key == 0x0022) return mk("STC VBR," + rn);
        if (key == 0x000A) return mk("STS MACH," + rn);
        if (key == 0x001A) return mk("STS MACL," + rn);
        if (key == 0x002A) return mk("STS PR," + rn);
        if (key == 0x0029) return mk("MOVT " + rn);
        const u32 key2 = w & 0xF00Fu;
        if (key2 == 0x0007) return mk("MUL.L " + rm + "," + rn);
        if (key2 == 0x0004) return mk("MOV.B " + rm + ",@(R0," + rn + ")");
        if (key2 == 0x0005) return mk("MOV.W " + rm + ",@(R0," + rn + ")");
        if (key2 == 0x0006) return mk("MOV.L " + rm + ",@(R0," + rn + ")");
        if (key2 == 0x000C) return mk("MOV.B @(R0," + rm + ")," + rn);
        if (key2 == 0x000D) return mk("MOV.W @(R0," + rm + ")," + rn);
        if (key2 == 0x000E) return mk("MOV.L @(R0," + rm + ")," + rn);
        if (key2 == 0x000F) return mk("MAC.L @" + rm + "+,@" + rn + "+");
        return unknown();
    }

    if (t == 0x1) {
        return mk("MOV.L " + rm + ",@(" + std::to_string(lo * 4) + "," + rn + ")");
    }

    if (t == 0x2) {
        switch (lo) {
            case 0x0: return mk("MOV.B " + rm + ",@" + rn);
            case 0x1: return mk("MOV.W " + rm + ",@" + rn);
            case 0x2: return mk("MOV.L " + rm + ",@" + rn);
            case 0x4: return mk("MOV.B " + rm + ",@-" + rn);
            case 0x5: return mk("MOV.W " + rm + ",@-" + rn);
            case 0x6: return mk("MOV.L " + rm + ",@-" + rn);
            case 0x7: return mk("DIV0S " + rm + "," + rn);
            case 0x8: return mk("TST " + rm + "," + rn);
            case 0x9: return mk("AND " + rm + "," + rn);
            case 0xA: return mk("XOR " + rm + "," + rn);
            case 0xB: return mk("OR " + rm + "," + rn);
            case 0xC: return mk("CMP/STR " + rm + "," + rn);
            case 0xD: return mk("XTRCT " + rm + "," + rn);
            case 0xE: return mk("MULU.W " + rm + "," + rn);
            case 0xF: return mk("MULS.W " + rm + "," + rn);
            default: return unknown();
        }
    }

    if (t == 0x3) {
        const char* name = nullptr;
        switch (lo) {
            case 0x0: name = "CMP/EQ"; break;
            case 0x2: name = "CMP/HS"; break;
            case 0x3: name = "CMP/GE"; break;
            case 0x4: name = "DIV1"; break;
            case 0x5: name = "DMULU.L"; break;
            case 0x6: name = "CMP/HI"; break;
            case 0x7: name = "CMP/GT"; break;
            case 0x8: name = "SUB"; break;
            case 0xA: name = "SUBC"; break;
            case 0xB: name = "SUBV"; break;
            case 0xC: name = "ADD"; break;
            case 0xD: name = "DMULS.L"; break;
            case 0xE: name = "ADDC"; break;
            case 0xF: name = "ADDV"; break;
            default: break;
        }
        if (name != nullptr) {
            return mk(std::string(name) + " " + rm + "," + rn);
        }
        return unknown();
    }

    if (t == 0x4) {
        const u32 key = w & 0xF0FFu;
        switch (key) {
            case 0x4000: return mk("SHLL " + rn);
            case 0x4001: return mk("SHLR " + rn);
            case 0x4004: return mk("ROTL " + rn);
            case 0x4005: return mk("ROTR " + rn);
            case 0x4008: return mk("SHLL2 " + rn);
            case 0x4009: return mk("SHLR2 " + rn);
            case 0x4018: return mk("SHLL8 " + rn);
            case 0x4019: return mk("SHLR8 " + rn);
            case 0x4020: return mk("SHAL " + rn);
            case 0x4021: return mk("SHAR " + rn);
            case 0x4024: return mk("ROTCL " + rn);
            case 0x4025: return mk("ROTCR " + rn);
            case 0x4028: return mk("SHLL16 " + rn);
            case 0x4029: return mk("SHLR16 " + rn);
            case 0x4010: return mk("DT " + rn);
            case 0x4011: return mk("CMP/PZ " + rn);
            case 0x4015: return mk("CMP/PL " + rn);
            case 0x4002: return mk("STS.L MACH,@-R15");
            case 0x4012: return mk("STS.L MACL,@-R15");
            case 0x4022: return mk("STS.L PR,@-R15");
            case 0x4003: return mk("STC.L SR,@-R15");
            case 0x4013: return mk("STC.L GBR,@-R15");
            case 0x4023: return mk("STC.L VBR,@-R15");
            case 0x4006: return mk("LDS.L @" + rn + "+,MACH");
            case 0x4016: return mk("LDS.L @" + rn + "+,MACL");
            case 0x4026: return mk("LDS.L @" + rn + "+,PR");
            case 0x4007: return mk("LDC.L @" + rn + "+,SR");
            case 0x4017: return mk("LDC.L @" + rn + "+,GBR");
            case 0x4027: return mk("LDC.L @" + rn + "+,VBR");
            case 0x400A: return mk("LDS " + rn + ",MACH");
            case 0x401A: return mk("LDS " + rn + ",MACL");
            case 0x402A: return mk("LDS " + rn + ",PR");
            case 0x400E: return mk("LDC " + rn + ",SR");
            case 0x401E: return mk("LDC " + rn + ",GBR");
            case 0x402E: return mk("LDC " + rn + ",VBR");
            case 0x400B: { MkOptions o; o.delayed = true; return mk("JSR @" + rn, o); }
            case 0x402B: { MkOptions o; o.delayed = true; return mk("JMP @" + rn, o); }
            case 0x401B: return mk("TAS.B @" + rn);
            default: break;
        }
        if ((w & 0xF00Fu) == 0x400Fu) {
            return mk("MAC.W @" + rn + "+,@" + rm + "+");
        }
        return unknown();
    }

    if (t == 0x5) {
        return mk("MOV.L @(" + std::to_string(lo * 4) + "," + rm + ")," + rn);
    }

    if (t == 0x6) {
        switch (lo) {
            case 0x0: return mk("MOV.B @" + rm + "," + rn);
            case 0x1: return mk("MOV.W @" + rm + "," + rn);
            case 0x2: return mk("MOV.L @" + rm + "," + rn);
            case 0x3: return mk("MOV " + rm + "," + rn);
            case 0x4: return mk("MOV.B @" + rm + "+," + rn);
            case 0x5: return mk("MOV.W @" + rm + "+," + rn);
            case 0x6: return mk("MOV.L @" + rm + "+," + rn);
            case 0x7: return mk("NOT " + rm + "," + rn);
            case 0x8: return mk("SWAP.B " + rm + "," + rn);
            case 0x9: return mk("SWAP.W " + rm + "," + rn);
            case 0xA: return mk("NEG " + rm + "," + rn);
            case 0xB: return mk("NEGC " + rm + "," + rn);
            case 0xC: return mk("EXTU.B " + rm + "," + rn);
            case 0xD: return mk("EXTU.W " + rm + "," + rn);
            case 0xE: return mk("EXTS.B " + rm + "," + rn);
            case 0xF: return mk("EXTS.W " + rm + "," + rn);
            default: return unknown();
        }
    }

    if (t == 0x7) {
        return mk("ADD #" + std::to_string(sext_bits(imm8, 8)) + "," + rn);
    }

    if (t == 0x8) {
        const u32 hi = w & 0xFF00u;
        if (hi == 0x8000u) return mk("MOV.B R0,@(" + std::to_string(lo) + "," + rm + ")");
        if (hi == 0x8100u) return mk("MOV.W R0,@(" + std::to_string(lo * 2) + "," + rm + ")");
        if (hi == 0x8400u) return mk("MOV.B @(" + std::to_string(lo) + "," + rm + "),R0");
        if (hi == 0x8500u) return mk("MOV.W @(" + std::to_string(lo * 2) + "," + rm + "),R0");
        if (hi == 0x8800u) return mk("CMP/EQ #" + std::to_string(sext_bits(imm8, 8)) + ",R0");
        if (hi == 0x8900u || hi == 0x8B00u || hi == 0x8D00u || hi == 0x8F00u) {
            const char* name = hi == 0x8900u ? "BT" : hi == 0x8B00u ? "BF" : hi == 0x8D00u ? "BT/S" : "BF/S";
            const u32 target = target_pc(sext_bits(disp8, 8) * 2);
            MkOptions o;
            o.has_target = true;
            o.target = target;
            o.delayed = hi == 0x8D00u || hi == 0x8F00u;
            return mk(std::string(name) + " 0x" + hex_upper(target, 8), o);
        }
        return unknown();
    }

    if (t == 0x9) {
        const u32 addr = target_pc(static_cast<i64>(disp8) * 2);
        return mk("MOV.W @(0x" + hex_upper(addr, 8) + ")," + rn);
    }

    if (t == 0xA) {
        const u32 target = target_pc(sext_bits(w & 0xFFFu, 12) * 2);
        MkOptions o;
        o.has_target = true;
        o.target = target;
        o.delayed = true;
        return mk("BRA 0x" + hex_upper(target, 8), o);
    }

    if (t == 0xB) {
        const u32 target = target_pc(sext_bits(w & 0xFFFu, 12) * 2);
        MkOptions o;
        o.has_target = true;
        o.target = target;
        o.delayed = true;
        return mk("BSR 0x" + hex_upper(target, 8), o);
    }

    if (t == 0xC) {
        const u32 hi = w & 0xFF00u;
        if (hi == 0xC000u) return mk("MOV.B R0,@(" + std::to_string(disp8) + ",GBR)");
        if (hi == 0xC100u) return mk("MOV.W R0,@(" + std::to_string(disp8 * 2) + ",GBR)");
        if (hi == 0xC200u) return mk("MOV.L R0,@(" + std::to_string(disp8 * 4) + ",GBR)");
        if (hi == 0xC300u) return mk("TRAPA #" + std::to_string(imm8));
        if (hi == 0xC400u) return mk("MOV.B @(" + std::to_string(disp8) + ",GBR),R0");
        if (hi == 0xC500u) return mk("MOV.W @(" + std::to_string(disp8 * 2) + ",GBR),R0");
        if (hi == 0xC600u) return mk("MOV.L @(" + std::to_string(disp8 * 4) + ",GBR),R0");
        if (hi == 0xC700u) {
            const u32 addr = static_cast<u32>((((pc & ~3u) + 4u) + disp8 * 4u) & 0xFFFFFFFFu);
            return mk("MOVA @(0x" + hex_upper(addr, 8) + "),R0");
        }
        if (hi == 0xC800u) return mk("TST #" + std::to_string(imm8) + ",R0");
        if (hi == 0xC900u) return mk("AND #" + std::to_string(imm8) + ",R0");
        if (hi == 0xCA00u) return mk("XOR #" + std::to_string(imm8) + ",R0");
        if (hi == 0xCB00u) return mk("OR #" + std::to_string(imm8) + ",R0");
        if (hi == 0xCC00u) return mk("TST.B #" + std::to_string(imm8) + ",@(R0,GBR)");
        return unknown();
    }

    if (t == 0xD) {
        const u32 addr = static_cast<u32>((((pc & ~3u) + 4u) + disp8 * 4u) & 0xFFFFFFFFu);
        return mk("MOV.L @(0x" + hex_upper(addr, 8) + ")," + rn);
    }

    if (t == 0xE) {
        return mk("MOV #" + std::to_string(sext_bits(imm8, 8)) + "," + rn);
    }

    return unknown();
}

// ---------------------------------------------------------------------------
// Lifter (port of lift.py)
// ---------------------------------------------------------------------------

namespace {

u32 instruction_max_cycles(u32 word) {
    const u32 w = word & 0xFFFFu;
    const u32 t = w >> 12;
    const u32 m = (w >> 4) & 0xFu;
    const u32 d = w & 0xFu;
    const u32 b = (w >> 8) & 0xFu;
    if (t == 0x0) {
        if (d == 0x3 || d == 0x7) return 2;
        if (d == 0xB) {
            if (m == 0) return 2;
            if (m == 1) return 3;
            if (m == 2) return 4;
            return 1;
        }
        if (d == 0xF) return 3;
        return 1;
    }
    if (t == 0x3) {
        return (d == 0x5 || d == 0xD) ? 2 : 1;
    }
    if (t == 0x4) {
        if ((w & 0xF00Fu) == 0x400Fu) return 3;
        const u32 key = w & 0xF0FFu;
        if (key == 0x4002 || key == 0x4012 || key == 0x4022 || key == 0x4003 || key == 0x4013 || key == 0x4023) return 2;
        if (key == 0x4006 || key == 0x4016 || key == 0x4026 || key == 0x4007 || key == 0x4017 || key == 0x4027) return 2;
        if (key == 0x400B || key == 0x402B) return 2;
        if (key == 0x401B) return 3;
        return 1;
    }
    if (t == 0x8) {
        return (b == 0xD || b == 0xF) ? 2 : 1;
    }
    if (t == 0xA || t == 0xB) return 2;
    if (t == 0xC) {
        if (b == 0x3) return 8;
        if (b == 0xC || b == 0xD || b == 0xE || b == 0xF) return 3;
        return 1;
    }
    return 1;
}

bool emit_instruction(u16 word_in, u32 pc, std::vector<std::string>& out, bool is_slot, bool slot_conditional,
                      std::string* error) {
    const u32 w = word_in & 0xFFFFu;
    const u32 t = w >> 12;
    const u32 n = (w >> 8) & 0xFu;
    const u32 m = (w >> 4) & 0xFu;
    const u32 d = w & 0xFu;
    const u32 b = (w >> 8) & 0xFu;
    const u32 imm8 = w & 0xFFu;
    const DecodedInsn insn = decode_sh2(word_in, pc);
    std::vector<std::string> body;
    std::string special;

    auto R = [](u32 i) { return "s.r[" + std::to_string(i) + "]"; };
    auto illegal = [&]() { body.emplace_back("cpu.aot_illegal();"); };
    auto branch_cond8 = [&](bool taken_on_t) {
        const std::string disp = u32lit(static_cast<u32>(sext_bits(imm8, 8) * 2));
        if (taken_on_t) {
            body.push_back("if (cpu.t()) new_pc = pc + 4u + " + disp + ";");
        } else {
            body.push_back("if (!cpu.t()) new_pc = pc + 4u + " + disp + ";");
        }
    };

    if (t == 0x0) {
        if (d == 0x2) {
            if (m == 0) body.push_back(R(n) + " = s.sr;");
            else if (m == 1) body.push_back(R(n) + " = s.gbr;");
            else if (m == 2) body.push_back(R(n) + " = s.vbr;");
            else illegal();
        } else if (d == 0x3) {
            if (m == 0) {
                body.push_back("s.pr = pc + 4u;");
                body.push_back("delayed = true; delayed_target = pc + 4u + " + R(n) + "; cycles = 2u;");
            } else if (m == 2) {
                body.push_back("delayed = true; delayed_target = pc + 4u + " + R(n) + "; cycles = 2u;");
            } else {
                illegal();
            }
        } else if (d == 0x4) {
            body.push_back("aot::write8(cpu, bus, " + R(n) + " + " + R(0) + ", static_cast<u8>(" + R(m) + "));");
        } else if (d == 0x5) {
            body.push_back("aot::write16(cpu, bus, " + R(n) + " + " + R(0) + ", static_cast<u16>(" + R(m) + "));");
        } else if (d == 0x6) {
            body.push_back("aot::write32(cpu, bus, " + R(n) + " + " + R(0) + ", " + R(m) + ");");
        } else if (d == 0x7) {
            body.push_back("s.macl = static_cast<u32>(static_cast<u64>(" + R(n) + ") * static_cast<u64>(" + R(m) + "));");
            body.push_back("cycles = 2u;");
        } else if (d == 0x8) {
            if (m == 0) body.push_back("cpu.set_t(false);");
            else if (m == 1) body.push_back("cpu.set_t(true);");
            else if (m == 2) body.push_back("s.mach = 0u; s.macl = 0u;");
            else illegal();
        } else if (d == 0x9) {
            if (m == 0) {
                // NOP
            } else if (m == 1) {
                body.push_back("s.sr &= ~(kSrM | kSrQ | kSrT);");
            } else if (m == 2) {
                body.push_back(R(n) + " = cpu.t() ? 1u : 0u;");
            } else {
                illegal();
            }
        } else if (d == 0xA) {
            if (m == 0) body.push_back(R(n) + " = s.mach;");
            else if (m == 1) body.push_back(R(n) + " = s.macl;");
            else if (m == 2) body.push_back(R(n) + " = s.pr;");
            else illegal();
        } else if (d == 0xB) {
            if (m == 0) {
                body.push_back("delayed = true; delayed_target = s.pr; cycles = 2u;");
            } else if (m == 1) {
                special = "sleep";
            } else if (m == 2) {
                body.push_back("const u32 rte_pc = aot::read32(cpu, bus, s.r[15]);");
                body.push_back("s.r[15] += 4u;");
                body.push_back("s.sr = aot::read32(cpu, bus, s.r[15]) & kSrValidBits;");
                body.push_back("s.r[15] += 4u;");
                body.push_back("delayed = true; delayed_target = rte_pc; cycles = 4u;");
            } else {
                illegal();
            }
        } else if (d == 0xC) {
            body.push_back(R(n) + " = aot::load_s8(aot::read8(cpu, bus, " + R(m) + " + " + R(0) + "));");
        } else if (d == 0xD) {
            body.push_back(R(n) + " = aot::load_s16(aot::read16(cpu, bus, " + R(m) + " + " + R(0) + "));");
        } else if (d == 0xE) {
            body.push_back(R(n) + " = aot::read32(cpu, bus, " + R(m) + " + " + R(0) + ");");
        } else if (d == 0xF) {
            body.push_back("const i32 a = static_cast<i32>(aot::read32(cpu, bus, " + R(n) + "));");
            body.push_back(R(n) + " += 4u;");
            body.push_back("const i32 bb = static_cast<i32>(aot::read32(cpu, bus, " + R(m) + "));");
            body.push_back(R(m) + " += 4u;");
            body.push_back("const i64 product = static_cast<i64>(a) * static_cast<i64>(bb);");
            body.push_back("const i64 acc = static_cast<i64>((static_cast<u64>(s.mach) << 32) | static_cast<u64>(s.macl)) + product;");
            body.push_back("if ((s.sr & kSrS) != 0u) {");
            body.push_back("    i64 clamped = acc;");
            body.push_back("    if (clamped > static_cast<i64>(std::numeric_limits<i32>::max())) clamped = static_cast<i64>(std::numeric_limits<i32>::max());");
            body.push_back("    if (clamped < static_cast<i64>(std::numeric_limits<i32>::min())) clamped = static_cast<i64>(std::numeric_limits<i32>::min());");
            body.push_back("    s.macl = static_cast<u32>(clamped);");
            body.push_back("    s.mach = (clamped < 0) ? 0xFFFFFFFFu : 0u;");
            body.push_back("} else {");
            body.push_back("    s.macl = static_cast<u32>(acc);");
            body.push_back("    s.mach = static_cast<u32>(static_cast<u64>(acc) >> 32);");
            body.push_back("}");
            body.push_back("cycles = 3u;");
        } else {
            illegal();
        }
    } else if (t == 0x1) {
        body.push_back("aot::write32(cpu, bus, " + R(n) + " + " + std::to_string(d * 4) + "u, " + R(m) + ");");
    } else if (t == 0x2) {
        if (d == 0x0) {
            body.push_back("aot::write8(cpu, bus, " + R(n) + ", static_cast<u8>(" + R(m) + "));");
        } else if (d == 0x1) {
            body.push_back("aot::write16(cpu, bus, " + R(n) + ", static_cast<u16>(" + R(m) + "));");
        } else if (d == 0x2) {
            body.push_back("aot::write32(cpu, bus, " + R(n) + ", " + R(m) + ");");
        } else if (d == 0x4) {
            body.push_back(R(n) + " -= 1u; aot::write8(cpu, bus, " + R(n) + ", static_cast<u8>(" + R(m) + "));");
        } else if (d == 0x5) {
            body.push_back(R(n) + " -= 2u; aot::write16(cpu, bus, " + R(n) + ", static_cast<u16>(" + R(m) + "));");
        } else if (d == 0x6) {
            body.push_back(R(n) + " -= 4u; aot::write32(cpu, bus, " + R(n) + ", " + R(m) + ");");
        } else if (d == 0x7) {
            body.push_back("s.sr = (s.sr & ~(kSrQ | kSrM | kSrT)) |");
            body.push_back("       (((" + R(n) + " & 0x80000000u) != 0u) ? kSrQ : 0u) |");
            body.push_back("       (((" + R(m) + " & 0x80000000u) != 0u) ? kSrM : 0u);");
            body.push_back("if (((" + R(n) + " & 0x80000000u) != 0u) != ((" + R(m) + " & 0x80000000u) != 0u)) s.sr |= kSrT;");
        } else if (d == 0x8) {
            body.push_back("cpu.set_t((" + R(n) + " & " + R(m) + ") == 0u);");
        } else if (d == 0x9) {
            body.push_back(R(n) + " &= " + R(m) + ";");
        } else if (d == 0xA) {
            body.push_back(R(n) + " ^= " + R(m) + ";");
        } else if (d == 0xB) {
            body.push_back(R(n) + " |= " + R(m) + ";");
        } else if (d == 0xC) {
            body.push_back("const u32 diff = " + R(n) + " ^ " + R(m) + ";");
            body.push_back("cpu.set_t(((diff & 0xFFu) == 0u) || ((diff & 0xFF00u) == 0u) ||");
            body.push_back("           ((diff & 0xFF0000u) == 0u) || ((diff & 0xFF000000u) == 0u));");
        } else if (d == 0xD) {
            body.push_back("const u32 temp = (" + R(m) + " << 16) & 0xFFFF0000u;");
            body.push_back(R(n) + " = ((" + R(n) + " >> 16) & 0x0000FFFFu) | temp;");
        } else if (d == 0xE) {
            body.push_back("s.macl = static_cast<u32>(" + R(n) + " & 0xFFFFu) * static_cast<u32>(" + R(m) + " & 0xFFFFu);");
        } else if (d == 0xF) {
            body.push_back("s.macl = static_cast<u32>(static_cast<i32>(static_cast<i16>(" + R(n) + " & 0xFFFFu)) * " +
                           "static_cast<i32>(static_cast<i16>(" + R(m) + " & 0xFFFFu)));");
        } else {
            illegal();
        }
    } else if (t == 0x3) {
        if (d == 0x0) {
            body.push_back("cpu.set_t(" + R(n) + " == " + R(m) + ");");
        } else if (d == 0x2) {
            body.push_back("cpu.set_t(" + R(n) + " >= " + R(m) + ");");
        } else if (d == 0x3) {
            body.push_back("cpu.set_t(static_cast<i32>(" + R(n) + ") >= static_cast<i32>(" + R(m) + "));");
        } else if (d == 0x4) {
            body.push_back("const bool old_q = (s.sr & kSrQ) != 0u;");
            body.push_back("const bool m_bit = (s.sr & kSrM) != 0u;");
            body.push_back("bool q_bit = (" + R(n) + " & 0x80000000u) != 0u;");
            body.push_back(R(n) + " = (" + R(n) + " << 1) | (cpu.t() ? 1u : 0u);");
            body.push_back("if (!old_q) {");
            body.push_back("    if (!m_bit) {");
            body.push_back("        const u32 tmp0 = " + R(n) + ";");
            body.push_back("        " + R(n) + " -= " + R(m) + ";");
            body.push_back("        const bool tmp1 = " + R(n) + " > tmp0;");
            body.push_back("        q_bit = q_bit ? !tmp1 : tmp1;");
            body.push_back("    } else {");
            body.push_back("        const u32 tmp0 = " + R(n) + ";");
            body.push_back("        " + R(n) + " += " + R(m) + ";");
            body.push_back("        const bool tmp1 = " + R(n) + " < tmp0;");
            body.push_back("        q_bit = q_bit ? tmp1 : !tmp1;");
            body.push_back("    }");
            body.push_back("} else {");
            body.push_back("    if (!m_bit) {");
            body.push_back("        const u32 tmp0 = " + R(n) + ";");
            body.push_back("        " + R(n) + " += " + R(m) + ";");
            body.push_back("        const bool tmp1 = " + R(n) + " < tmp0;");
            body.push_back("        q_bit = q_bit ? !tmp1 : tmp1;");
            body.push_back("    } else {");
            body.push_back("        const u32 tmp0 = " + R(n) + ";");
            body.push_back("        " + R(n) + " -= " + R(m) + ";");
            body.push_back("        const bool tmp1 = " + R(n) + " > tmp0;");
            body.push_back("        q_bit = q_bit ? tmp1 : !tmp1;");
            body.push_back("    }");
            body.push_back("}");
            body.push_back("s.sr = (s.sr & ~kSrQ) | (q_bit ? kSrQ : 0u);");
            body.push_back("cpu.set_t(q_bit == m_bit);");
            body.push_back("cycles = 1u;");
        } else if (d == 0x5) {
            body.push_back("const u64 result = static_cast<u64>(" + R(n) + ") * static_cast<u64>(" + R(m) + ");");
            body.push_back("s.macl = static_cast<u32>(result);");
            body.push_back("s.mach = static_cast<u32>(result >> 32);");
            body.push_back("cycles = 2u;");
        } else if (d == 0x6) {
            body.push_back("cpu.set_t(" + R(n) + " > " + R(m) + ");");
        } else if (d == 0x7) {
            body.push_back("cpu.set_t(static_cast<i32>(" + R(n) + ") > static_cast<i32>(" + R(m) + "));");
        } else if (d == 0x8) {
            body.push_back(R(n) + " -= " + R(m) + ";");
        } else if (d == 0xA) {
            body.push_back("const u32 tmp1 = " + R(n) + " - " + R(m) + ";");
            body.push_back("const u32 tmp0 = " + R(n) + ";");
            body.push_back("const u32 result = tmp1 - (cpu.t() ? 1u : 0u);");
            body.push_back("bool borrow = tmp0 < tmp1;");
            body.push_back("if (tmp1 < result) borrow = true;");
            body.push_back(R(n) + " = result;");
            body.push_back("cpu.set_t(borrow);");
        } else if (d == 0xB) {
            body.push_back("const u32 result = " + R(n) + " - " + R(m) + ";");
            body.push_back("cpu.set_t(aot::sub_overflow(" + R(n) + ", " + R(m) + ", result));");
            body.push_back(R(n) + " = result;");
        } else if (d == 0xC) {
            body.push_back(R(n) + " += " + R(m) + ";");
        } else if (d == 0xD) {
            body.push_back("const i64 result = static_cast<i64>(static_cast<i32>(" + R(n) + ")) * static_cast<i64>(static_cast<i32>(" + R(m) + "));");
            body.push_back("s.macl = static_cast<u32>(static_cast<u64>(result));");
            body.push_back("s.mach = static_cast<u32>(static_cast<u64>(result) >> 32);");
            body.push_back("cycles = 2u;");
        } else if (d == 0xE) {
            body.push_back("const u32 tmp1 = " + R(n) + " + " + R(m) + ";");
            body.push_back("const u32 tmp0 = " + R(n) + ";");
            body.push_back("const u32 result = tmp1 + (cpu.t() ? 1u : 0u);");
            body.push_back("bool carry = tmp0 > tmp1;");
            body.push_back("if (tmp1 > result) carry = true;");
            body.push_back(R(n) + " = result;");
            body.push_back("cpu.set_t(carry);");
        } else if (d == 0xF) {
            body.push_back("const u32 result = " + R(n) + " + " + R(m) + ";");
            body.push_back("cpu.set_t(aot::add_overflow(" + R(n) + ", " + R(m) + ", result));");
            body.push_back(R(n) + " = result;");
        } else {
            illegal();
        }
    } else if (t == 0x4) {
        const u32 key = w & 0xF0FFu;
        if ((w & 0xF00Fu) == 0x400Fu) {
            body.push_back("const i16 a = static_cast<i16>(aot::read16(cpu, bus, " + R(n) + "));");
            body.push_back(R(n) + " += 2u;");
            body.push_back("const i16 bb = static_cast<i16>(aot::read16(cpu, bus, " + R(m) + "));");
            body.push_back(R(m) + " += 2u;");
            body.push_back("const i32 product = static_cast<i32>(a) * static_cast<i32>(bb);");
            body.push_back("if ((s.sr & kSrS) != 0u) {");
            body.push_back("    const i64 sum = static_cast<i64>(static_cast<i32>(s.macl)) + product;");
            body.push_back("    if (sum > static_cast<i64>(std::numeric_limits<i32>::max())) s.macl = 0x7FFFFFFFu;");
            body.push_back("    else if (sum < static_cast<i64>(std::numeric_limits<i32>::min())) s.macl = 0x80000000u;");
            body.push_back("    else s.macl = static_cast<u32>(sum);");
            body.push_back("} else {");
            body.push_back("    const i64 sum = static_cast<i64>((static_cast<u64>(s.mach) << 32) | static_cast<u64>(s.macl)) + product;");
            body.push_back("    s.macl = static_cast<u32>(static_cast<u64>(sum));");
            body.push_back("    s.mach = static_cast<u32>(static_cast<u64>(sum) >> 32);");
            body.push_back("}");
            body.push_back("cycles = 3u;");
        } else {
            const bool shift_group =
                key == 0x4000 || key == 0x4001 || key == 0x4004 || key == 0x4005 || key == 0x4008 || key == 0x4009 ||
                key == 0x4010 || key == 0x4011 || key == 0x4015 || key == 0x4018 || key == 0x4019 || key == 0x4020 ||
                key == 0x4021 || key == 0x4024 || key == 0x4025 || key == 0x4028 || key == 0x4029;
            const bool push_group =
                key == 0x4002 || key == 0x4012 || key == 0x4022 || key == 0x4003 || key == 0x4013 || key == 0x4023;
            const bool pop_group =
                key == 0x4006 || key == 0x4016 || key == 0x4026 || key == 0x4007 || key == 0x4017 || key == 0x4027;
            const bool lds_group = key == 0x400A || key == 0x401A || key == 0x402A || key == 0x400E || key == 0x401E || key == 0x402E;
            if (shift_group) {
                if (key == 0x4000) body.push_back("cpu.set_t((" + R(n) + " & 0x80000000u) != 0u); " + R(n) + " <<= 1;");
                else if (key == 0x4001) body.push_back("cpu.set_t((" + R(n) + " & 1u) != 0u); " + R(n) + " >>= 1;");
                else if (key == 0x4004) {
                    body.push_back("const bool t_bit = (" + R(n) + " & 0x80000000u) != 0u;");
                    body.push_back(R(n) + " = (" + R(n) + " << 1) | (t_bit ? 1u : 0u);");
                    body.push_back("cpu.set_t(t_bit);");
                } else if (key == 0x4005) {
                    body.push_back("const bool t_bit = (" + R(n) + " & 1u) != 0u;");
                    body.push_back(R(n) + " = (" + R(n) + " >> 1) | (t_bit ? 0x80000000u : 0u);");
                    body.push_back("cpu.set_t(t_bit);");
                } else if (key == 0x4008) body.push_back(R(n) + " <<= 2;");
                else if (key == 0x4009) body.push_back(R(n) + " >>= 2;");
                else if (key == 0x4010) body.push_back("--" + R(n) + "; cpu.set_t(" + R(n) + " == 0u);");
                else if (key == 0x4011) body.push_back("cpu.set_t(static_cast<i32>(" + R(n) + ") >= 0);");
                else if (key == 0x4015) body.push_back("cpu.set_t(static_cast<i32>(" + R(n) + ") > 0);");
                else if (key == 0x4018) body.push_back(R(n) + " <<= 8;");
                else if (key == 0x4019) body.push_back(R(n) + " >>= 8;");
                else if (key == 0x4020) body.push_back("cpu.set_t((" + R(n) + " & 0x80000000u) != 0u); " + R(n) + " <<= 1;");
                else if (key == 0x4021) body.push_back("cpu.set_t((" + R(n) + " & 1u) != 0u); " + R(n) + " = static_cast<u32>(static_cast<i32>(" + R(n) + ") >> 1);");
                else if (key == 0x4024) {
                    body.push_back("const bool t_bit = (" + R(n) + " & 0x80000000u) != 0u;");
                    body.push_back(R(n) + " = (" + R(n) + " << 1) | (cpu.t() ? 1u : 0u);");
                    body.push_back("cpu.set_t(t_bit);");
                } else if (key == 0x4025) {
                    body.push_back("const bool t_bit = (" + R(n) + " & 1u) != 0u;");
                    body.push_back(R(n) + " = (" + R(n) + " >> 1) | (cpu.t() ? 0x80000000u : 0u);");
                    body.push_back("cpu.set_t(t_bit);");
                } else if (key == 0x4028) body.push_back(R(n) + " <<= 16;");
                else if (key == 0x4029) body.push_back(R(n) + " >>= 16;");
            } else if (push_group) {
                const std::string reg_name = key == 0x4002 ? "s.mach"
                                             : key == 0x4012 ? "s.macl"
                                             : key == 0x4022 ? "s.pr"
                                             : key == 0x4003 ? "s.sr"
                                             : key == 0x4013 ? "s.gbr"
                                                             : "s.vbr";
                body.push_back("s.r[15] -= 4u; aot::write32(cpu, bus, s.r[15], " + reg_name + "); cycles = 2u;");
            } else if (pop_group) {
                const std::string dst = key == 0x4006 ? "s.mach"
                                        : key == 0x4016 ? "s.macl"
                                        : key == 0x4026 ? "s.pr"
                                        : key == 0x4007 ? "s.sr"
                                        : key == 0x4017 ? "s.gbr"
                                                        : "s.vbr";
                if (key == 0x4007) {
                    body.push_back("s.sr = aot::read32(cpu, bus, " + R(n) + ") & kSrValidBits; " + R(n) + " += 4u; cycles = 2u;");
                } else {
                    body.push_back(dst + " = aot::read32(cpu, bus, " + R(n) + "); " + R(n) + " += 4u; cycles = 2u;");
                }
            } else if (lds_group) {
                const std::string dst = key == 0x400A ? "s.mach"
                                        : key == 0x401A ? "s.macl"
                                        : key == 0x402A ? "s.pr"
                                        : key == 0x400E ? "s.sr"
                                        : key == 0x401E ? "s.gbr"
                                                        : "s.vbr";
                if (key == 0x400E) {
                    body.push_back("s.sr = " + R(n) + " & kSrValidBits;");
                } else {
                    body.push_back(dst + " = " + R(n) + ";");
                }
            } else if (key == 0x400B) {
                body.push_back("s.pr = pc + 4u; delayed = true; delayed_target = " + R(n) + "; cycles = 2u;");
            } else if (key == 0x402B) {
                body.push_back("delayed = true; delayed_target = " + R(n) + "; cycles = 2u;");
            } else if (key == 0x401B) {
                body.push_back("const u8 value = aot::read8(cpu, bus, " + R(n) + ");");
                body.push_back("cpu.set_t(value == 0u);");
                body.push_back("aot::write8(cpu, bus, " + R(n) + ", static_cast<u8>(value | 0x80u));");
                body.push_back("cycles = 3u;");
            } else {
                illegal();
            }
        }
    } else if (t == 0x5) {
        body.push_back(R(n) + " = aot::read32(cpu, bus, " + R(m) + " + " + std::to_string(d * 4) + "u);");
    } else if (t == 0x6) {
        if (d == 0x0) {
            body.push_back(R(n) + " = aot::load_s8(aot::read8(cpu, bus, " + R(m) + "));");
        } else if (d == 0x1) {
            body.push_back(R(n) + " = aot::load_s16(aot::read16(cpu, bus, " + R(m) + "));");
        } else if (d == 0x2) {
            body.push_back(R(n) + " = aot::read32(cpu, bus, " + R(m) + ");");
        } else if (d == 0x3) {
            body.push_back(R(n) + " = " + R(m) + ";");
        } else if (d == 0x4) {
            body.push_back("const u8 value = aot::read8(cpu, bus, " + R(m) + ");");
            body.push_back("if (" + std::to_string(n) + " != " + std::to_string(m) + ") " + R(m) + " += 1u;");
            body.push_back(R(n) + " = aot::load_s8(value);");
        } else if (d == 0x5) {
            body.push_back("const u16 value = aot::read16(cpu, bus, " + R(m) + ");");
            body.push_back("if (" + std::to_string(n) + " != " + std::to_string(m) + ") " + R(m) + " += 2u;");
            body.push_back(R(n) + " = aot::load_s16(value);");
        } else if (d == 0x6) {
            body.push_back("const u32 value = aot::read32(cpu, bus, " + R(m) + ");");
            body.push_back("if (" + std::to_string(n) + " != " + std::to_string(m) + ") " + R(m) + " += 4u;");
            body.push_back(R(n) + " = value;");
        } else if (d == 0x7) {
            body.push_back(R(n) + " = ~" + R(m) + ";");
        } else if (d == 0x8) {
            body.push_back(R(n) + " = (" + R(m) + " & 0xFFFF0000u) | ((" + R(m) + " & 0x000000FFu) << 8) | ((" + R(m) +
                           " >> 8) & 0x000000FFu);");
        } else if (d == 0x9) {
            body.push_back(R(n) + " = (" + R(m) + " << 16) | (" + R(m) + " >> 16);");
        } else if (d == 0xA) {
            body.push_back(R(n) + " = 0u - " + R(m) + ";");
        } else if (d == 0xB) {
            body.push_back("const u32 temp = 0u - " + R(m) + ";");
            body.push_back("const u32 result = temp - (cpu.t() ? 1u : 0u);");
            body.push_back("bool borrow = (" + R(m) + " != 0u) || cpu.t();");
            body.push_back("if (temp < result) borrow = true;");
            body.push_back(R(n) + " = result;");
            body.push_back("cpu.set_t(borrow);");
        } else if (d == 0xC) {
            body.push_back(R(n) + " = " + R(m) + " & 0xFFu;");
        } else if (d == 0xD) {
            body.push_back(R(n) + " = " + R(m) + " & 0xFFFFu;");
        } else if (d == 0xE) {
            body.push_back(R(n) + " = static_cast<u32>(static_cast<i32>(static_cast<i8>(" + R(m) + " & 0xFFu)));");
        } else if (d == 0xF) {
            body.push_back(R(n) + " = static_cast<u32>(static_cast<i32>(static_cast<i16>(" + R(m) + " & 0xFFFFu)));");
        }
    } else if (t == 0x7) {
        body.push_back(R(n) + " += " + u32lit(static_cast<u32>(sext_bits(imm8, 8))) + ";");
    } else if (t == 0x8) {
        if (b == 0x0) {
            body.push_back("aot::write8(cpu, bus, " + R(m) + " + " + std::to_string(d) + "u, static_cast<u8>(" + R(0) + "));");
        } else if (b == 0x1) {
            body.push_back("aot::write16(cpu, bus, " + R(m) + " + " + std::to_string(d * 2) + "u, static_cast<u16>(" + R(0) + "));");
        } else if (b == 0x4) {
            body.push_back(R(0) + " = aot::load_s8(aot::read8(cpu, bus, " + R(m) + " + " + std::to_string(d) + "u));");
        } else if (b == 0x5) {
            body.push_back(R(0) + " = aot::load_s16(aot::read16(cpu, bus, " + R(m) + " + " + std::to_string(d * 2) + "u));");
        } else if (b == 0x8) {
            body.push_back("cpu.set_t(" + R(0) + " == " + u32lit(static_cast<u32>(sext_bits(imm8, 8))) + ");");
        } else if (b == 0x9) {
            branch_cond8(true);
        } else if (b == 0xB) {
            branch_cond8(false);
        } else if (b == 0xD) {
            const std::string disp = u32lit(static_cast<u32>(sext_bits(imm8, 8) * 2));
            body.push_back("if (cpu.t()) { delayed = true; delayed_target = pc + 4u + " + disp + "; cycles = 2u; }");
        } else if (b == 0xF) {
            const std::string disp = u32lit(static_cast<u32>(sext_bits(imm8, 8) * 2));
            body.push_back("if (!cpu.t()) { delayed = true; delayed_target = pc + 4u + " + disp + "; cycles = 2u; }");
        } else {
            illegal();
        }
    } else if (t == 0x9) {
        body.push_back(R(n) + " = aot::load_s16(aot::read16(cpu, bus, pc + 4u + " + std::to_string(imm8 * 2) + "u));");
    } else if (t == 0xA) {
        const std::string disp = u32lit(static_cast<u32>(sext_bits(w & 0xFFFu, 12) * 2));
        body.push_back("delayed = true; delayed_target = pc + 4u + " + disp + "; cycles = 2u;");
    } else if (t == 0xB) {
        const std::string disp = u32lit(static_cast<u32>(sext_bits(w & 0xFFFu, 12) * 2));
        body.push_back("s.pr = pc + 4u; delayed = true; delayed_target = pc + 4u + " + disp + "; cycles = 2u;");
    } else if (t == 0xC) {
        if (b == 0x0) {
            body.push_back("aot::write8(cpu, bus, s.gbr + " + std::to_string(imm8) + "u, static_cast<u8>(" + R(0) + "));");
        } else if (b == 0x1) {
            body.push_back("aot::write16(cpu, bus, s.gbr + " + std::to_string(imm8 * 2) + "u, static_cast<u16>(" + R(0) + "));");
        } else if (b == 0x2) {
            body.push_back("aot::write32(cpu, bus, s.gbr + " + std::to_string(imm8 * 4) + "u, " + R(0) + ");");
        } else if (b == 0x3) {
            body.push_back("s.r[15] -= 4u;");
            body.push_back("aot::write32(cpu, bus, s.r[15], s.sr);");
            body.push_back("s.r[15] -= 4u;");
            body.push_back("aot::write32(cpu, bus, s.r[15], pc + 2u);");
            body.push_back("new_pc = aot::read32(cpu, bus, s.vbr + " + std::to_string(imm8 * 4) + "u);");
            body.push_back("cycles = 8u;");
        } else if (b == 0x4) {
            body.push_back(R(0) + " = aot::load_s8(aot::read8(cpu, bus, s.gbr + " + std::to_string(imm8) + "u));");
        } else if (b == 0x5) {
            body.push_back(R(0) + " = aot::load_s16(aot::read16(cpu, bus, s.gbr + " + std::to_string(imm8 * 2) + "u));");
        } else if (b == 0x6) {
            body.push_back(R(0) + " = aot::read32(cpu, bus, s.gbr + " + std::to_string(imm8 * 4) + "u);");
        } else if (b == 0x7) {
            body.push_back(R(0) + " = ((pc + 4u) & ~3u) + " + std::to_string(imm8 * 4) + "u;");
        } else if (b == 0x8) {
            body.push_back("cpu.set_t((" + R(0) + " & " + std::to_string(imm8) + "u) == 0u);");
        } else if (b == 0x9) {
            body.push_back(R(0) + " &= " + std::to_string(imm8) + "u;");
        } else if (b == 0xA) {
            body.push_back(R(0) + " ^= " + std::to_string(imm8) + "u;");
        } else if (b == 0xB) {
            body.push_back(R(0) + " |= " + std::to_string(imm8) + "u;");
        } else if (b == 0xC) {
            body.push_back("const u8 value = aot::read8(cpu, bus, s.gbr + " + R(0) + ");");
            body.push_back("cpu.set_t((value & " + std::to_string(imm8) + "u) == 0u);");
            body.push_back("cycles = 3u;");
        } else if (b == 0xD || b == 0xE || b == 0xF) {
            const char* op = b == 0xD ? "&" : b == 0xE ? "^" : "|";
            body.push_back("const u32 address = s.gbr + " + R(0) + ";");
            body.push_back("const u8 value = aot::read8(cpu, bus, address);");
            body.push_back("aot::write8(cpu, bus, address, static_cast<u8>(value " + std::string(op) + " " + std::to_string(imm8) + "u));");
            body.push_back("cycles = 3u;");
        } else {
            illegal();
        }
    } else if (t == 0xD) {
        body.push_back(R(n) + " = aot::read32(cpu, bus, ((pc + 4u) & ~3u) + " + std::to_string(imm8 * 4) + "u);");
    } else if (t == 0xE) {
        body.push_back(R(n) + " = " + u32lit(static_cast<u32>(sext_bits(imm8, 8))) + ";");
    } else {
        illegal();
    }

    // Emit the complete instruction block (mirrors lift.py).
    out.push_back("    // " + hex_upper(pc, 8) + ": " + insn.text);
    out.push_back("    {");
    const std::string mnem = insn.known ? first_token(insn.text) : ".word";
    const std::string pc_line = "        const u32 pc = " + u32lit(pc) + ";";
    if (special == "sleep") {
        out.push_back(pc_line);
        out.push_back("        s.in_delay_slot = false;");
        out.push_back("        s.pc = pc + 2u;");
        out.push_back("        cpu.aot_finish_instruction(3u);");
        out.push_back("        cpu.aot_set_sleeping(true);");
        out.push_back("        return;");
        out.push_back("    }");
        return false;
    }
    if (insn.delayed) {
        out.push_back(pc_line);
        out.push_back("        bool delayed = false;");
        out.push_back("        u32 delayed_target = 0u;");
        out.push_back("        u32 cycles = 1u;");
        for (const std::string& line : body) out.push_back("        " + line);
        out.push_back("        if (delayed) {");
        out.push_back("            s.in_delay_slot = true;");
        out.push_back("            s.delay_target = delayed_target;");
        out.push_back("        } else {");
        out.push_back("            s.in_delay_slot = false;");
        out.push_back("        }");
        out.push_back("        s.pc = pc + 2u;");
        out.push_back("        cpu.aot_finish_instruction(cycles);");
    } else if (mnem == "BT" || mnem == "BF") {
        out.push_back(pc_line);
        out.push_back("        u32 new_pc = pc + 2u;");
        for (const std::string& line : body) out.push_back("        " + line);
        out.push_back("        s.in_delay_slot = false;");
        out.push_back("        s.pc = new_pc;");
        out.push_back("        cpu.aot_finish_instruction(1u);");
    } else if (mnem == "TRAPA") {
        out.push_back(pc_line);
        out.push_back("        u32 new_pc = pc + 2u;");
        out.push_back("        u32 cycles = 1u;");
        for (const std::string& line : body) out.push_back("        " + line);
        out.push_back("        s.in_delay_slot = false;");
        out.push_back("        s.pc = new_pc;");
        out.push_back("        cpu.aot_finish_instruction(cycles);");
    } else {
        bool need_pc = !is_slot || slot_conditional;
        if (!need_pc) {
            for (const std::string& line : body) {
                std::size_t pos = 0;
                while ((pos = line.find("pc", pos)) != std::string::npos) {
                    const bool left_ok =
                        pos == 0 || (!std::isalnum(static_cast<unsigned char>(line[pos - 1])) && line[pos - 1] != '_');
                    const bool right_ok = pos + 2 >= line.size() ||
                                          (!std::isalnum(static_cast<unsigned char>(line[pos + 2])) && line[pos + 2] != '_');
                    if (left_ok && right_ok) {
                        need_pc = true;
                        break;
                    }
                    pos += 2;
                }
                if (need_pc) break;
            }
        }
        if (need_pc) out.push_back(pc_line);
        out.push_back("        u32 cycles = 1u;");
        for (const std::string& line : body) out.push_back("        " + line);
        if (is_slot) {
            if (slot_conditional) {
                out.push_back("        s.pc = s.in_delay_slot ? s.delay_target : (pc + 2u);");
                out.push_back("        s.in_delay_slot = false;");
            } else {
                out.push_back("        s.pc = s.delay_target;");
                out.push_back("        s.in_delay_slot = false;");
            }
        } else {
            out.push_back("        s.in_delay_slot = false;");
            out.push_back("        s.pc = pc + 2u;");
        }
        out.push_back("        cpu.aot_finish_instruction(cycles);");
    }
    out.push_back("    }");
    (void)error;
    return true;
}

bool in_image(u32 pc, u32 base, std::size_t size) {
    const i64 off = static_cast<i64>(pc & kMask29) - static_cast<i64>(base & kMask29);
    return off >= 0 && static_cast<std::size_t>(off) + 2 <= size;
}

u16 read_word(const std::vector<u8>& image, u32 pc, u32 base) {
    const i64 off = static_cast<i64>(pc & kMask29) - static_cast<i64>(base & kMask29);
    const std::size_t index = static_cast<std::size_t>(off);
    return static_cast<u16>((static_cast<u32>(image[index]) << 8) | static_cast<u32>(image[index + 1]));
}

}  // namespace

std::vector<LiftBlock> discover_blocks(const std::vector<u8>& image, u32 base, const std::vector<Seed>& all_seeds,
                                       int max_block_insns, std::string* error) {
    std::vector<LiftBlock> out;
    const std::size_t image_size = image.size();
    if (max_block_insns < 1) {
        max_block_insns = 1;
    }
    const char* cpus[2] = {"master", "slave"};
    for (int cpu_index = 0; cpu_index < 2; ++cpu_index) {
        const CpuRole role = cpu_index == 0 ? CpuRole::Master : CpuRole::Slave;
        std::set<u32> seeds;
        for (const Seed& seed : all_seeds) {
            if (seed.cpu == role && in_image(seed.pc, base, image_size)) {
                seeds.insert(seed.pc);
            }
        }
        // collect_starts (mirrors discover.py)
        std::set<u32> starts = seeds;
        std::deque<u32> worklist(seeds.begin(), seeds.end());
        std::set<u32> scanned;
        auto add_start = [&](u32 addr) {
            if (in_image(addr, base, image_size) && starts.find(addr) == starts.end()) {
                starts.insert(addr);
                worklist.push_back(addr);
            }
        };
        while (!worklist.empty()) {
            const u32 start = worklist.front();
            worklist.pop_front();
            if (scanned.find(start) != scanned.end() || !in_image(start, base, image_size)) {
                continue;
            }
            scanned.insert(start);
            u32 cur = start;
            for (int i = 0; i < max_block_insns; ++i) {
                if (!in_image(cur, base, image_size)) {
                    break;
                }
                const DecodedInsn insn = decode_sh2(read_word(image, cur, base), cur);
                const std::string mnem = insn.known ? first_token(insn.text) : ".word";
                if (insn.delayed) {
                    if (insn.has_target) {
                        add_start(insn.target);
                    }
                    if (mnem == "BRA" || mnem == "BSR") {
                        if (mnem == "BSR") {
                            add_start((cur + 4) & 0xFFFFFFFFu);
                        }
                    } else if (mnem == "BT/S" || mnem == "BF/S") {
                        add_start((cur + 4) & 0xFFFFFFFFu);
                    } else if (mnem == "JSR" || mnem == "BSRF") {
                        add_start((cur + 4) & 0xFFFFFFFFu);
                    }
                    break;
                }
                if (mnem == "SLEEP") {
                    add_start((cur + 2) & 0xFFFFFFFFu);
                    break;
                }
                if (mnem == "TRAPA") {
                    break;
                }
                if (mnem == "BT" || mnem == "BF") {
                    if (insn.has_target) {
                        add_start(insn.target);
                    }
                    add_start((cur + 2) & 0xFFFFFFFFu);
                    break;
                }
                cur = (cur + 2) & 0xFFFFFFFFu;
            }
        }
        // build_blocks (mirrors discover.py)
        for (u32 start : starts) {
            if (!in_image(start, base, image_size)) {
                continue;
            }
            u32 cur = start;
            u32 size = 0;
            bool liftable = true;
            std::string end_kind = "max_instructions";
            while (size / 2 < static_cast<u32>(max_block_insns)) {
                if (!in_image(cur, base, image_size)) {
                    end_kind = "out_of_image";
                    liftable = false;
                    break;
                }
                if (cur != start && starts.find(cur) != starts.end()) {
                    end_kind = "split";
                    break;
                }
                const DecodedInsn insn = decode_sh2(read_word(image, cur, base), cur);
                const std::string mnem = insn.known ? first_token(insn.text) : ".word";
                size += 2;
                if (mnem == "SLEEP" || mnem == "TRAPA") {
                    end_kind = lower_ascii(mnem);
                    break;
                }
                if (insn.delayed) {
                    const u32 slot = (cur + 2) & 0xFFFFFFFFu;
                    if (!in_image(slot, base, image_size)) {
                        end_kind = "delay_out_of_image";
                        liftable = false;
                        break;
                    }
                    size += 2;
                    end_kind = "delayed_" + replace_byte(lower_ascii(mnem), '/', '_');
                    break;
                }
                if (mnem == "BT" || mnem == "BF") {
                    end_kind = lower_ascii(mnem);
                    break;
                }
                cur = (cur + 2) & 0xFFFFFFFFu;
            }
            if (size < 2) {
                liftable = false;
            }
            LiftBlock block;
            block.cpu = cpus[cpu_index];
            block.pc = start;
            block.size = size;
            block.liftable = liftable;
            block.end = end_kind;
            out.push_back(block);
        }
    }
    (void)error;
    return out;
}

std::string emit_block_source(const std::vector<u8>& image, u32 base, const LiftBlock& block, u32& max_cycles,
                              std::string* error) {
    max_cycles = 0;
    const i64 off = static_cast<i64>(block.pc & kMask29) - static_cast<i64>(base & kMask29);
    if (off < 0 || static_cast<std::size_t>(off) + block.size > image.size()) {
        if (error != nullptr) {
            *error = "block 0x" + hex_upper(block.pc, 8) + " outside module image";
        }
        return {};
    }
    std::vector<std::string> lines;
    std::string lower_fname = "block_" + block.cpu + "_" + hex_upper(block.pc, 8);
    for (char& ch : lower_fname) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    lines.push_back("// " + block.cpu + " block 0x" + hex_upper(block.pc, 8) + " (" + std::to_string(block.size) +
                    " bytes, module 0;1)");
    lines.push_back("void " + lower_fname + "(::wach::Sh2& cpu, ::wach::Bus& bus) {");
    lines.push_back("    (void)bus;");
    lines.push_back("    ::wach::Sh2State& s = cpu.state();");
    const u32 count = block.size / 2;
    std::vector<u32> words(count);
    std::vector<DecodedInsn> insns(count);
    for (u32 i = 0; i < count; ++i) {
        const std::size_t index = static_cast<std::size_t>(off) + i * 2;
        words[i] = (static_cast<u32>(image[index]) << 8) | static_cast<u32>(image[index + 1]);
        insns[i] = decode_sh2(static_cast<u16>(words[i]), (block.pc + i * 2) & 0xFFFFFFFFu);
    }
    for (u32 i = 0; i < count; ++i) {
        const bool is_slot = i > 0 && insns[i - 1].delayed;
        bool slot_cond = false;
        if (is_slot) {
            const std::string prev_mnem = insns[i - 1].known ? first_token(insns[i - 1].text) : ".word";
            slot_cond = prev_mnem == "BT/S" || prev_mnem == "BF/S";
            const std::string cur_mnem = insns[i].known ? first_token(insns[i].text) : ".word";
            if (insns[i].delayed || cur_mnem == "BT" || cur_mnem == "BF" || cur_mnem == "TRAPA" || cur_mnem == "SLEEP") {
                if (error != nullptr) {
                    *error = "unsupported control instruction in delay slot at 0x" +
                             hex_upper((block.pc + i * 2) & 0xFFFFFFFFu, 8);
                }
                return {};
            }
        }
        const bool cont = emit_instruction(static_cast<u16>(words[i]), (block.pc + i * 2) & 0xFFFFFFFFu, lines, is_slot,
                                           slot_cond, error);
        max_cycles += instruction_max_cycles(words[i]);
        if (!cont || is_slot) {
            if (i + 1 != count) {
                lines.push_back("    // note: " + std::to_string(count - i - 1) + " trailing instruction(s) omitted");
            }
            break;
        }
    }
    lines.push_back("}");
    std::string text;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i != 0) text += "\n";
        text += lines[i];
    }
    return text;
}

bool lift_blocks_to_dir(const std::vector<u8>& image, u32 base, const std::vector<LiftBlock>& blocks_in,
                        u32 chunk_size, const std::string& out_dir, int* written_files, std::string* error) {
    std::vector<const LiftBlock*> blocks;
    for (const LiftBlock& block : blocks_in) {
        if (block.liftable) {
            blocks.push_back(&block);
        }
    }
    std::sort(blocks.begin(), blocks.end(), [](const LiftBlock* a, const LiftBlock* b) {
        const int ca = a->cpu == "master" ? 0 : 1;
        const int cb = b->cpu == "master" ? 0 : 1;
        if (ca != cb) return ca < cb;
        return a->pc < b->pc;
    });
    if (blocks.empty()) {
        if (error != nullptr) *error = "no liftable blocks selected";
        return false;
    }
    const std::vector<std::string> header = {
        "// Generated by tools/recomp/lift.py from a local disc dump. DO NOT COMMIT.",
        "// This file contains recompiled code derived from the user's own game image.",
        "#include \"runtime/aot_helpers.hpp\"",
        "",
        "using namespace wach;",
        "",
        "namespace {",
        "",
    };
    auto render_chunk = [&](std::size_t begin, std::size_t end, std::string& text, std::string& err) -> bool {
        std::vector<std::string> parts = header;
        std::vector<std::string> registrations;
        for (std::size_t idx = begin; idx < end; ++idx) {
            const LiftBlock& block = *blocks[idx];
            if (block.cpu != "master" && block.cpu != "slave") {
                err = "unsupported cpu role in blocks file: " + block.cpu;
                return false;
            }
            if (block.size == 0 || block.size % 2 != 0) {
                err = "invalid block size " + std::to_string(block.size) + " at 0x" + hex_upper(block.pc, 8);
                return false;
            }
            u32 max_cycles = 0;
            std::string block_error;
            const std::string block_text = emit_block_source(image, base, block, max_cycles, &block_error);
            if (!block_error.empty()) {
                err = block_error;
                return false;
            }
            parts.push_back(block_text);
            parts.push_back("");
            const std::string role = block.cpu == "master" ? "CpuRole::Master" : "CpuRole::Slave";
            const std::string upper_fn = [&]() {
                std::string f = "block_" + block.cpu + "_" + hex_upper(block.pc, 8);
                for (char& ch : f) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                return f;
            }();
            registrations.push_back("WACH_REGISTER_BLOCK_META(" + role + ", " + u32lit(block.pc) + ", &" + upper_fn + ", " +
                                    std::to_string(block.size) + "u, " + std::to_string(max_cycles) + "u);");
        }
        parts.push_back("}  // namespace");
        parts.push_back("");
        for (const std::string& reg : registrations) {
            parts.push_back(reg);
        }
        parts.push_back("");
        text.clear();
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (i != 0) text += "\n";
            text += parts[i];
        }
        return true;
    };

    std::error_code ec;
    const std::filesystem::path dir = fs::path_from_utf8(out_dir);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        if (error != nullptr) *error = "cannot create generated directory: " + out_dir + " (" + ec.message() + ")";
        return false;
    }
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        const std::string name = fs::utf8_from_path(entry.path().filename());
        if (name.rfind("blocks_gen_", 0) == 0 && entry.path().extension() == ".cpp") {
            std::error_code rm_ec;
            std::filesystem::remove(entry.path(), rm_ec);
        }
    }
    const std::size_t chunk = std::max<u32>(1u, chunk_size);
    int written = 0;
    for (std::size_t begin = 0; begin < blocks.size(); begin += chunk) {
        const std::size_t end = std::min(blocks.size(), begin + chunk);
        std::string text;
        std::string err;
        if (!render_chunk(begin, end, text, err)) {
            if (error != nullptr) *error = err;
            return false;
        }
        char suffix[32];
        std::snprintf(suffix, sizeof(suffix), "blocks_gen_%03d.cpp", static_cast<int>(begin / chunk));
        const std::filesystem::path target = dir / suffix;
        const std::filesystem::path tmp = dir / (std::string(suffix) + ".tmp");
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) {
                if (error != nullptr) *error = "cannot write generated source: " + fs::utf8_from_path(target);
                return false;
            }
            out << text;
            if (!out) {
                if (error != nullptr) *error = "failed while writing generated source: " + fs::utf8_from_path(target);
                return false;
            }
        }
        std::error_code rename_ec;
        std::filesystem::rename(tmp, target, rename_ec);
        if (rename_ec) {
            if (error != nullptr) *error = "cannot replace generated source: " + fs::utf8_from_path(target);
            return false;
        }
        ++written;
    }
    if (written_files != nullptr) *written_files = written;
    return true;
}

bool write_blocks_json(const std::vector<LiftBlock>& blocks, u32 base, std::size_t image_size, const std::string& path,
                       std::string* error) {
    std::ostringstream out;
    out << "{\n";
    out << " \"format\": \"wach-recomp-blocks-v1\",\n";
    out << " \"base\": \"0x" << hex_upper(base, 8) << "\",\n";
    out << " \"binary_size\": " << image_size << ",\n";
    out << " \"blocks\": [\n";
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const LiftBlock& b = blocks[i];
        out << "  {\n";
        out << "   \"cpu\": \"" << b.cpu << "\",\n";
        out << "   \"pc\": \"0x" << hex_upper(b.pc, 8) << "\",\n";
        out << "   \"size\": " << b.size << ",\n";
        out << "   \"instructions\": " << (b.size / 2) << ",\n";
        out << "   \"liftable\": " << (b.liftable ? "true" : "false") << ",\n";
        out << "   \"end\": \"" << b.end << "\"\n";
        out << "  }" << (i + 1 < blocks.size() ? "," : "") << "\n";
    }
    out << " ]\n";
    out << "}\n";
    if (!fs::write_text_file(path, out.str(), error)) {
        return false;
    }
    return true;
}

}  // namespace wach::recomp
