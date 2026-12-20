#!/usr/bin/env python3
"""SH-2 -> C++20 block lifter/emitter (static recompilation, locally run).

Reads the block description produced by tools/recomp/discover.py plus the
user's locally extracted module image, lowers every liftable basic block to a
readable C++ function against the runtime ABI (src/runtime/recomp.hpp) and
writes a generated translation unit (normally inside the local cache, never
tracked by git).

The emitted code mirrors the reference interpreter (src/runtime/sh2.cpp)
instruction by instruction: architectural state is updated in Sh2State,
memory accesses go through Sh2::aot_* (on-chip peripheral + bus paths), delay
slots are included in their block and SLEEP returns to the dispatcher.

Example:
    python tools/recomp/lift.py --binary cache/0.bin --base 0x06004000 \
        --blocks cache/blocks.json --out cache/blocks_gen.cpp
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import sh2_disasm  # noqa: E402

FORMAT = "wach-recomp-blocks-v1"
CPU_ROLE = {"master": "CpuRole::Master", "slave": "CpuRole::Slave"}


def sext8(value: int) -> int:
    value &= 0xFF
    return value - 0x100 if value & 0x80 else value


def sext12(value: int) -> int:
    value &= 0xFFF
    return value - 0x1000 if value & 0x800 else value


def u32lit(value: int) -> str:
    return f"0x{value & 0xFFFFFFFF:08X}u"


def parse_pc(value) -> int:
    if isinstance(value, int) and not isinstance(value, bool):
        return value & 0xFFFFFFFF
    return int(str(value).strip(), 0) & 0xFFFFFFFF


def instruction_max_cycles(word: int) -> int:
    """Worst-case SH-2 cycle cost of one instruction (mirrors sh2.cpp)."""
    w = word & 0xFFFF
    t = w >> 12
    m = (w >> 4) & 0xF
    d = w & 0xF
    b = (w >> 8) & 0xF
    if t == 0x0:
        if d in (0x3, 0x7):
            return 2
        if d == 0xB:
            if m == 0:
                return 2
            if m == 1:
                return 3
            if m == 2:
                return 4
            return 1
        if d == 0xF:
            return 3
        return 1
    if t == 0x3:
        return 2 if d in (0x5, 0xD) else 1
    if t == 0x4:
        if (w & 0xF00F) == 0x400F:
            return 3
        key = w & 0xF0FF
        if key in (0x4002, 0x4012, 0x4022, 0x4003, 0x4013, 0x4023):
            return 2
        if key in (0x4006, 0x4016, 0x4026, 0x4007, 0x4017, 0x4027):
            return 2
        if key in (0x400B, 0x402B):
            return 2
        if key == 0x401B:
            return 3
        return 1
    if t == 0x8:
        return 2 if b in (0xD, 0xF) else 1
    if t in (0xA, 0xB):
        return 2
    if t == 0xC:
        if b == 0x3:
            return 8
        if b in (0xC, 0xD, 0xE, 0xF):
            return 3
        return 1
    return 1


def emit_instruction(word: int, pc: int, out: list[str], is_slot: bool = False, slot_conditional: bool = False) -> bool:
    """Appends C++ statements for one SH-2 instruction. Returns False when the
    block must stop after this instruction (SLEEP sets PC and returns)."""
    w = word & 0xFFFF
    t = w >> 12
    n = (w >> 8) & 0xF
    m = (w >> 4) & 0xF
    d = w & 0xF
    b = (w >> 8) & 0xF
    imm8 = w & 0xFF
    insn = sh2_disasm.decode(w, pc)
    body: list[str] = []
    special: str | None = None

    def R(i: int) -> str:
        return f"s.r[{i}]"

    def pc_disp(disp_u32: int) -> str:
        return f"pc + 4u + {u32lit(disp_u32)}"

    def illegal() -> None:
        body.append("cpu.aot_illegal();")

    # ---- helpers for the 0x8/0xC sub-opcode branches -----------------------
    def branch_cond8(taken_on_t: bool) -> None:
        disp = u32lit((sext8(imm8) * 2) & 0xFFFFFFFF)
        if taken_on_t:
            body.append(f"if (cpu.t()) new_pc = pc + 4u + {disp};")
        else:
            body.append(f"if (!cpu.t()) new_pc = pc + 4u + {disp};")

    if t == 0x0:
        if d == 0x2:
            if m == 0:
                body.append(f"{R(n)} = s.sr;")
            elif m == 1:
                body.append(f"{R(n)} = s.gbr;")
            elif m == 2:
                body.append(f"{R(n)} = s.vbr;")
            else:
                illegal()
        elif d == 0x3:
            if m == 0:  # BSRF Rn
                body.append(f"s.pr = pc + 4u;")
                body.append(f"delayed = true; delayed_target = pc + 4u + {R(n)}; cycles = 2u;")
            elif m == 2:  # BRAF Rn
                body.append(f"delayed = true; delayed_target = pc + 4u + {R(n)}; cycles = 2u;")
            else:
                illegal()
        elif d == 0x4:
            body.append(f"aot::write8(cpu, bus, {R(n)} + {R(0)}, static_cast<u8>({R(m)}));")
        elif d == 0x5:
            body.append(f"aot::write16(cpu, bus, {R(n)} + {R(0)}, static_cast<u16>({R(m)}));")
        elif d == 0x6:
            body.append(f"aot::write32(cpu, bus, {R(n)} + {R(0)}, {R(m)});")
        elif d == 0x7:
            body.append(f"s.macl = static_cast<u32>(static_cast<u64>({R(n)}) * static_cast<u64>({R(m)}));")
            body.append("cycles = 2u;")
        elif d == 0x8:
            if m == 0:
                body.append("cpu.set_t(false);")
            elif m == 1:
                body.append("cpu.set_t(true);")
            elif m == 2:
                body.append("s.mach = 0u; s.macl = 0u;")
            else:
                illegal()
        elif d == 0x9:
            if m == 0:
                pass  # NOP
            elif m == 1:
                body.append("s.sr &= ~(kSrM | kSrQ | kSrT);")
            elif m == 2:
                body.append(f"{R(n)} = cpu.t() ? 1u : 0u;")
            else:
                illegal()
        elif d == 0xA:
            if m == 0:
                body.append(f"{R(n)} = s.mach;")
            elif m == 1:
                body.append(f"{R(n)} = s.macl;")
            elif m == 2:
                body.append(f"{R(n)} = s.pr;")
            else:
                illegal()
        elif d == 0xB:
            if m == 0:  # RTS
                body.append("delayed = true; delayed_target = s.pr; cycles = 2u;")
            elif m == 1:  # SLEEP (handled specially)
                special = "sleep"
            elif m == 2:  # RTE
                body.append("const u32 rte_pc = aot::read32(cpu, bus, s.r[15]);")
                body.append("s.r[15] += 4u;")
                body.append("s.sr = aot::read32(cpu, bus, s.r[15]) & kSrValidBits;")
                body.append("s.r[15] += 4u;")
                body.append("delayed = true; delayed_target = rte_pc; cycles = 4u;")
            else:
                illegal()
        elif d == 0xC:
            body.append(f"{R(n)} = aot::load_s8(aot::read8(cpu, bus, {R(m)} + {R(0)}));")
        elif d == 0xD:
            body.append(f"{R(n)} = aot::load_s16(aot::read16(cpu, bus, {R(m)} + {R(0)}));")
        elif d == 0xE:
            body.append(f"{R(n)} = aot::read32(cpu, bus, {R(m)} + {R(0)});")
        elif d == 0xF:  # MAC.L @Rm+,@Rn+
            body.extend(
                [
                    f"const i32 a = static_cast<i32>(aot::read32(cpu, bus, {R(n)}));",
                    f"{R(n)} += 4u;",
                    f"const i32 bb = static_cast<i32>(aot::read32(cpu, bus, {R(m)}));",
                    f"{R(m)} += 4u;",
                    "const i64 product = static_cast<i64>(a) * static_cast<i64>(bb);",
                    "const i64 acc = static_cast<i64>((static_cast<u64>(s.mach) << 32) | static_cast<u64>(s.macl)) + product;",
                    "if ((s.sr & kSrS) != 0u) {",
                    "    i64 clamped = acc;",
                    "    if (clamped > static_cast<i64>(std::numeric_limits<i32>::max())) clamped = static_cast<i64>(std::numeric_limits<i32>::max());",
                    "    if (clamped < static_cast<i64>(std::numeric_limits<i32>::min())) clamped = static_cast<i64>(std::numeric_limits<i32>::min());",
                    "    s.macl = static_cast<u32>(clamped);",
                    "    s.mach = (clamped < 0) ? 0xFFFFFFFFu : 0u;",
                    "} else {",
                    "    s.macl = static_cast<u32>(acc);",
                    "    s.mach = static_cast<u32>(static_cast<u64>(acc) >> 32);",
                    "}",
                    "cycles = 3u;",
                ]
            )
        else:
            illegal()
    elif t == 0x1:
        body.append(f"aot::write32(cpu, bus, {R(n)} + {d * 4}u, {R(m)});")
    elif t == 0x2:
        if d == 0x0:
            body.append(f"aot::write8(cpu, bus, {R(n)}, static_cast<u8>({R(m)}));")
        elif d == 0x1:
            body.append(f"aot::write16(cpu, bus, {R(n)}, static_cast<u16>({R(m)}));")
        elif d == 0x2:
            body.append(f"aot::write32(cpu, bus, {R(n)}, {R(m)});")
        elif d == 0x4:
            body.append(f"{R(n)} -= 1u; aot::write8(cpu, bus, {R(n)}, static_cast<u8>({R(m)}));")
        elif d == 0x5:
            body.append(f"{R(n)} -= 2u; aot::write16(cpu, bus, {R(n)}, static_cast<u16>({R(m)}));")
        elif d == 0x6:
            body.append(f"{R(n)} -= 4u; aot::write32(cpu, bus, {R(n)}, {R(m)});")
        elif d == 0x7:  # DIV0S
            body.extend(
                [
                    "s.sr = (s.sr & ~(kSrQ | kSrM | kSrT)) |",
                    f"       ((({R(n)} & 0x80000000u) != 0u) ? kSrQ : 0u) |",
                    f"       ((({R(m)} & 0x80000000u) != 0u) ? kSrM : 0u);",
                    f"if ((({R(n)} & 0x80000000u) != 0u) != (({R(m)} & 0x80000000u) != 0u)) s.sr |= kSrT;",
                ]
            )
        elif d == 0x8:
            body.append(f"cpu.set_t(({R(n)} & {R(m)}) == 0u);")
        elif d == 0x9:
            body.append(f"{R(n)} &= {R(m)};")
        elif d == 0xA:
            body.append(f"{R(n)} ^= {R(m)};")
        elif d == 0xB:
            body.append(f"{R(n)} |= {R(m)};")
        elif d == 0xC:
            body.extend(
                [
                    f"const u32 diff = {R(n)} ^ {R(m)};",
                    "cpu.set_t(((diff & 0xFFu) == 0u) || ((diff & 0xFF00u) == 0u) ||",
                    "           ((diff & 0xFF0000u) == 0u) || ((diff & 0xFF000000u) == 0u));",
                ]
            )
        elif d == 0xD:
            body.extend(
                [
                    f"const u32 temp = ({R(m)} << 16) & 0xFFFF0000u;",
                    f"{R(n)} = (({R(n)} >> 16) & 0x0000FFFFu) | temp;",
                ]
            )
        elif d == 0xE:
            body.append(f"s.macl = static_cast<u32>({R(n)} & 0xFFFFu) * static_cast<u32>({R(m)} & 0xFFFFu);")
        elif d == 0xF:
            body.append(
                f"s.macl = static_cast<u32>(static_cast<i32>(static_cast<i16>({R(n)} & 0xFFFFu)) * "
                f"static_cast<i32>(static_cast<i16>({R(m)} & 0xFFFFu)));"
            )
        else:
            illegal()
    elif t == 0x3:
        if d == 0x0:
            body.append(f"cpu.set_t({R(n)} == {R(m)});")
        elif d == 0x2:
            body.append(f"cpu.set_t({R(n)} >= {R(m)});")
        elif d == 0x3:
            body.append(f"cpu.set_t(static_cast<i32>({R(n)}) >= static_cast<i32>({R(m)}));")
        elif d == 0x4:  # DIV1
            body.extend(
                [
                    "const bool old_q = (s.sr & kSrQ) != 0u;",
                    "const bool m_bit = (s.sr & kSrM) != 0u;",
                    f"bool q_bit = ({R(n)} & 0x80000000u) != 0u;",
                    f"{R(n)} = ({R(n)} << 1) | (cpu.t() ? 1u : 0u);",
                    "if (!old_q) {",
                    "    if (!m_bit) {",
                    f"        const u32 tmp0 = {R(n)};",
                    f"        {R(n)} -= {R(m)};",
                    f"        const bool tmp1 = {R(n)} > tmp0;",
                    "        q_bit = q_bit ? !tmp1 : tmp1;",
                    "    } else {",
                    f"        const u32 tmp0 = {R(n)};",
                    f"        {R(n)} += {R(m)};",
                    f"        const bool tmp1 = {R(n)} < tmp0;",
                    "        q_bit = q_bit ? tmp1 : !tmp1;",
                    "    }",
                    "} else {",
                    "    if (!m_bit) {",
                    f"        const u32 tmp0 = {R(n)};",
                    f"        {R(n)} += {R(m)};",
                    f"        const bool tmp1 = {R(n)} < tmp0;",
                    "        q_bit = q_bit ? !tmp1 : tmp1;",
                    "    } else {",
                    f"        const u32 tmp0 = {R(n)};",
                    f"        {R(n)} -= {R(m)};",
                    f"        const bool tmp1 = {R(n)} > tmp0;",
                    "        q_bit = q_bit ? tmp1 : !tmp1;",
                    "    }",
                    "}",
                    "s.sr = (s.sr & ~kSrQ) | (q_bit ? kSrQ : 0u);",
                    "cpu.set_t(q_bit == m_bit);",
                    "cycles = 1u;",
                ]
            )
        elif d == 0x5:  # DMULU.L
            body.extend(
                [
                    f"const u64 result = static_cast<u64>({R(n)}) * static_cast<u64>({R(m)});",
                    "s.macl = static_cast<u32>(result);",
                    "s.mach = static_cast<u32>(result >> 32);",
                    "cycles = 2u;",
                ]
            )
        elif d == 0x6:
            body.append(f"cpu.set_t({R(n)} > {R(m)});")
        elif d == 0x7:
            body.append(f"cpu.set_t(static_cast<i32>({R(n)}) > static_cast<i32>({R(m)}));")
        elif d == 0x8:
            body.append(f"{R(n)} -= {R(m)};")
        elif d == 0xA:  # SUBC
            body.extend(
                [
                    f"const u32 tmp1 = {R(n)} - {R(m)};",
                    f"const u32 tmp0 = {R(n)};",
                    "const u32 result = tmp1 - (cpu.t() ? 1u : 0u);",
                    "bool borrow = tmp0 < tmp1;",
                    "if (tmp1 < result) borrow = true;",
                    f"{R(n)} = result;",
                    "cpu.set_t(borrow);",
                ]
            )
        elif d == 0xB:  # SUBV
            body.extend(
                [
                    f"const u32 result = {R(n)} - {R(m)};",
                    f"cpu.set_t(aot::sub_overflow({R(n)}, {R(m)}, result));",
                    f"{R(n)} = result;",
                ]
            )
        elif d == 0xC:
            body.append(f"{R(n)} += {R(m)};")
        elif d == 0xD:  # DMULS.L
            body.extend(
                [
                    f"const i64 result = static_cast<i64>(static_cast<i32>({R(n)})) * static_cast<i64>(static_cast<i32>({R(m)}));",
                    "s.macl = static_cast<u32>(static_cast<u64>(result));",
                    "s.mach = static_cast<u32>(static_cast<u64>(result) >> 32);",
                    "cycles = 2u;",
                ]
            )
        elif d == 0xE:  # ADDC
            body.extend(
                [
                    f"const u32 tmp1 = {R(n)} + {R(m)};",
                    f"const u32 tmp0 = {R(n)};",
                    "const u32 result = tmp1 + (cpu.t() ? 1u : 0u);",
                    "bool carry = tmp0 > tmp1;",
                    "if (tmp1 > result) carry = true;",
                    f"{R(n)} = result;",
                    "cpu.set_t(carry);",
                ]
            )
        elif d == 0xF:  # ADDV
            body.extend(
                [
                    f"const u32 result = {R(n)} + {R(m)};",
                    f"cpu.set_t(aot::add_overflow({R(n)}, {R(m)}, result));",
                    f"{R(n)} = result;",
                ]
            )
        else:
            illegal()
    elif t == 0x4:
        key = w & 0xF0FF
        if (w & 0xF00F) == 0x400F:  # MAC.W @Rm+,@Rn+
            body.extend(
                [
                    f"const i16 a = static_cast<i16>(aot::read16(cpu, bus, {R(n)}));",
                    f"{R(n)} += 2u;",
                    f"const i16 bb = static_cast<i16>(aot::read16(cpu, bus, {R(m)}));",
                    f"{R(m)} += 2u;",
                    "const i32 product = static_cast<i32>(a) * static_cast<i32>(bb);",
                    "if ((s.sr & kSrS) != 0u) {",
                    "    const i64 sum = static_cast<i64>(static_cast<i32>(s.macl)) + product;",
                    "    if (sum > static_cast<i64>(std::numeric_limits<i32>::max())) s.macl = 0x7FFFFFFFu;",
                    "    else if (sum < static_cast<i64>(std::numeric_limits<i32>::min())) s.macl = 0x80000000u;",
                    "    else s.macl = static_cast<u32>(sum);",
                    "} else {",
                    "    const i64 sum = static_cast<i64>((static_cast<u64>(s.mach) << 32) | static_cast<u64>(s.macl)) + product;",
                    "    s.macl = static_cast<u32>(static_cast<u64>(sum));",
                    "    s.mach = static_cast<u32>(static_cast<u64>(sum) >> 32);",
                    "}",
                    "cycles = 3u;",
                ]
            )
        elif key in (0x4000, 0x4001, 0x4004, 0x4005, 0x4008, 0x4009, 0x4010, 0x4011, 0x4015, 0x4018, 0x4019,
                     0x4020, 0x4021, 0x4024, 0x4025, 0x4028, 0x4029):
            if key == 0x4000:  # SHLL
                body.append(f"cpu.set_t(({R(n)} & 0x80000000u) != 0u); {R(n)} <<= 1;")
            elif key == 0x4001:  # SHLR
                body.append(f"cpu.set_t(({R(n)} & 1u) != 0u); {R(n)} >>= 1;")
            elif key == 0x4004:  # ROTL
                body.extend(
                    [
                        f"const bool t_bit = ({R(n)} & 0x80000000u) != 0u;",
                        f"{R(n)} = ({R(n)} << 1) | (t_bit ? 1u : 0u);",
                        "cpu.set_t(t_bit);",
                    ]
                )
            elif key == 0x4005:  # ROTR
                body.extend(
                    [
                        f"const bool t_bit = ({R(n)} & 1u) != 0u;",
                        f"{R(n)} = ({R(n)} >> 1) | (t_bit ? 0x80000000u : 0u);",
                        "cpu.set_t(t_bit);",
                    ]
                )
            elif key == 0x4008:
                body.append(f"{R(n)} <<= 2;")
            elif key == 0x4009:
                body.append(f"{R(n)} >>= 2;")
            elif key == 0x4010:
                body.append(f"--{R(n)}; cpu.set_t({R(n)} == 0u);")
            elif key == 0x4011:
                body.append(f"cpu.set_t(static_cast<i32>({R(n)}) >= 0);")
            elif key == 0x4015:
                body.append(f"cpu.set_t(static_cast<i32>({R(n)}) > 0);")
            elif key == 0x4018:
                body.append(f"{R(n)} <<= 8;")
            elif key == 0x4019:
                body.append(f"{R(n)} >>= 8;")
            elif key == 0x4020:  # SHAL
                body.append(f"cpu.set_t(({R(n)} & 0x80000000u) != 0u); {R(n)} <<= 1;")
            elif key == 0x4021:  # SHAR
                body.append(f"cpu.set_t(({R(n)} & 1u) != 0u); {R(n)} = static_cast<u32>(static_cast<i32>({R(n)}) >> 1);")
            elif key == 0x4024:  # ROTCL
                body.extend(
                    [
                        f"const bool t_bit = ({R(n)} & 0x80000000u) != 0u;",
                        f"{R(n)} = ({R(n)} << 1) | (cpu.t() ? 1u : 0u);",
                        "cpu.set_t(t_bit);",
                    ]
                )
            elif key == 0x4025:  # ROTCR
                body.extend(
                    [
                        f"const bool t_bit = ({R(n)} & 1u) != 0u;",
                        f"{R(n)} = ({R(n)} >> 1) | (cpu.t() ? 0x80000000u : 0u);",
                        "cpu.set_t(t_bit);",
                    ]
                )
            elif key == 0x4028:
                body.append(f"{R(n)} <<= 16;")
            elif key == 0x4029:
                body.append(f"{R(n)} >>= 16;")
        elif key in (0x4002, 0x4012, 0x4022, 0x4003, 0x4013, 0x4023):
            reg_name = {0x4002: "s.mach", 0x4012: "s.macl", 0x4022: "s.pr", 0x4003: "s.sr", 0x4013: "s.gbr",
                        0x4023: "s.vbr"}[key]
            body.append(f"s.r[15] -= 4u; aot::write32(cpu, bus, s.r[15], {reg_name}); cycles = 2u;")
        elif key in (0x4006, 0x4016, 0x4026, 0x4007, 0x4017, 0x4027):
            dst = {0x4006: "s.mach", 0x4016: "s.macl", 0x4026: "s.pr", 0x4007: "s.sr", 0x4017: "s.gbr",
                   0x4027: "s.vbr"}[key]
            if key == 0x4007:
                body.append(f"s.sr = aot::read32(cpu, bus, {R(n)}) & kSrValidBits; {R(n)} += 4u; cycles = 2u;")
            else:
                body.append(f"{dst} = aot::read32(cpu, bus, {R(n)}); {R(n)} += 4u; cycles = 2u;")
        elif key in (0x400A, 0x401A, 0x402A, 0x400E, 0x401E, 0x402E):
            dst = {0x400A: "s.mach", 0x401A: "s.macl", 0x402A: "s.pr", 0x400E: "s.sr", 0x401E: "s.gbr",
                   0x402E: "s.vbr"}[key]
            if key == 0x400E:
                body.append(f"s.sr = {R(n)} & kSrValidBits;")
            else:
                body.append(f"{dst} = {R(n)};")
        elif key == 0x400B:  # JSR @Rn
            body.append(f"s.pr = pc + 4u; delayed = true; delayed_target = {R(n)}; cycles = 2u;")
        elif key == 0x402B:  # JMP @Rn
            body.append(f"delayed = true; delayed_target = {R(n)}; cycles = 2u;")
        elif key == 0x401B:  # TAS.B @Rn
            body.extend(
                [
                    f"const u8 value = aot::read8(cpu, bus, {R(n)});",
                    "cpu.set_t(value == 0u);",
                    f"aot::write8(cpu, bus, {R(n)}, static_cast<u8>(value | 0x80u));",
                    "cycles = 3u;",
                ]
            )
        else:
            illegal()
    elif t == 0x5:
        body.append(f"{R(n)} = aot::read32(cpu, bus, {R(m)} + {d * 4}u);")
    elif t == 0x6:
        if d == 0x0:
            body.append(f"{R(n)} = aot::load_s8(aot::read8(cpu, bus, {R(m)}));")
        elif d == 0x1:
            body.append(f"{R(n)} = aot::load_s16(aot::read16(cpu, bus, {R(m)}));")
        elif d == 0x2:
            body.append(f"{R(n)} = aot::read32(cpu, bus, {R(m)});")
        elif d == 0x3:
            body.append(f"{R(n)} = {R(m)};")
        elif d == 0x4:
            body.extend(
                [
                    f"const u8 value = aot::read8(cpu, bus, {R(m)});",
                    f"if ({n} != {m}) {R(m)} += 1u;",
                    f"{R(n)} = aot::load_s8(value);",
                ]
            )
        elif d == 0x5:
            body.extend(
                [
                    f"const u16 value = aot::read16(cpu, bus, {R(m)});",
                    f"if ({n} != {m}) {R(m)} += 2u;",
                    f"{R(n)} = aot::load_s16(value);",
                ]
            )
        elif d == 0x6:
            body.extend(
                [
                    f"const u32 value = aot::read32(cpu, bus, {R(m)});",
                    f"if ({n} != {m}) {R(m)} += 4u;",
                    f"{R(n)} = value;",
                ]
            )
        elif d == 0x7:
            body.append(f"{R(n)} = ~{R(m)};")
        elif d == 0x8:
            body.append(
                f"{R(n)} = ({R(m)} & 0xFFFF0000u) | (({R(m)} & 0x000000FFu) << 8) | (({R(m)} >> 8) & 0x000000FFu);"
            )
        elif d == 0x9:
            body.append(f"{R(n)} = ({R(m)} << 16) | ({R(m)} >> 16);")
        elif d == 0xA:
            body.append(f"{R(n)} = 0u - {R(m)};")
        elif d == 0xB:  # NEGC
            body.extend(
                [
                    f"const u32 temp = 0u - {R(m)};",
                    "const u32 result = temp - (cpu.t() ? 1u : 0u);",
                    f"bool borrow = ({R(m)} != 0u) || cpu.t();",
                    "if (temp < result) borrow = true;",
                    f"{R(n)} = result;",
                    "cpu.set_t(borrow);",
                ]
            )
        elif d == 0xC:
            body.append(f"{R(n)} = {R(m)} & 0xFFu;")
        elif d == 0xD:
            body.append(f"{R(n)} = {R(m)} & 0xFFFFu;")
        elif d == 0xE:
            body.append(f"{R(n)} = static_cast<u32>(static_cast<i32>(static_cast<i8>({R(m)} & 0xFFu)));")
        elif d == 0xF:
            body.append(f"{R(n)} = static_cast<u32>(static_cast<i32>(static_cast<i16>({R(m)} & 0xFFFFu)));")
    elif t == 0x7:
        body.append(f"{R(n)} += {u32lit(sext8(imm8))};")
    elif t == 0x8:
        if b == 0x0:
            body.append(f"aot::write8(cpu, bus, {R(m)} + {d}u, static_cast<u8>({R(0)}));")
        elif b == 0x1:
            body.append(f"aot::write16(cpu, bus, {R(m)} + {d * 2}u, static_cast<u16>({R(0)}));")
        elif b == 0x4:
            body.append(f"{R(0)} = aot::load_s8(aot::read8(cpu, bus, {R(m)} + {d}u));")
        elif b == 0x5:
            body.append(f"{R(0)} = aot::load_s16(aot::read16(cpu, bus, {R(m)} + {d * 2}u));")
        elif b == 0x8:
            body.append(f"cpu.set_t({R(0)} == {u32lit(sext8(imm8))});")
        elif b == 0x9:
            branch_cond8(True)
        elif b == 0xB:
            branch_cond8(False)
        elif b == 0xD:
            disp = u32lit((sext8(imm8) * 2) & 0xFFFFFFFF)
            body.append(f"if (cpu.t()) {{ delayed = true; delayed_target = pc + 4u + {disp}; cycles = 2u; }}")
        elif b == 0xF:
            disp = u32lit((sext8(imm8) * 2) & 0xFFFFFFFF)
            body.append(f"if (!cpu.t()) {{ delayed = true; delayed_target = pc + 4u + {disp}; cycles = 2u; }}")
        else:
            illegal()
    elif t == 0x9:
        body.append(f"{R(n)} = aot::load_s16(aot::read16(cpu, bus, pc + 4u + {imm8 * 2}u));")
    elif t == 0xA:  # BRA
        disp = u32lit((sext12(w & 0xFFF) * 2) & 0xFFFFFFFF)
        body.append(f"delayed = true; delayed_target = pc + 4u + {disp}; cycles = 2u;")
    elif t == 0xB:  # BSR
        disp = u32lit((sext12(w & 0xFFF) * 2) & 0xFFFFFFFF)
        body.append(f"s.pr = pc + 4u; delayed = true; delayed_target = pc + 4u + {disp}; cycles = 2u;")
    elif t == 0xC:
        if b == 0x0:
            body.append(f"aot::write8(cpu, bus, s.gbr + {imm8}u, static_cast<u8>({R(0)}));")
        elif b == 0x1:
            body.append(f"aot::write16(cpu, bus, s.gbr + {imm8 * 2}u, static_cast<u16>({R(0)}));")
        elif b == 0x2:
            body.append(f"aot::write32(cpu, bus, s.gbr + {imm8 * 4}u, {R(0)});")
        elif b == 0x3:  # TRAPA
            body.extend(
                [
                    "s.r[15] -= 4u;",
                    "aot::write32(cpu, bus, s.r[15], s.sr);",
                    "s.r[15] -= 4u;",
                    "aot::write32(cpu, bus, s.r[15], pc + 2u);",
                    f"new_pc = aot::read32(cpu, bus, s.vbr + {imm8 * 4}u);",
                    "cycles = 8u;",
                ]
            )
        elif b == 0x4:
            body.append(f"{R(0)} = aot::load_s8(aot::read8(cpu, bus, s.gbr + {imm8}u));")
        elif b == 0x5:
            body.append(f"{R(0)} = aot::load_s16(aot::read16(cpu, bus, s.gbr + {imm8 * 2}u));")
        elif b == 0x6:
            body.append(f"{R(0)} = aot::read32(cpu, bus, s.gbr + {imm8 * 4}u);")
        elif b == 0x7:  # MOVA
            body.append(f"{R(0)} = ((pc + 4u) & ~3u) + {imm8 * 4}u;")
        elif b == 0x8:
            body.append(f"cpu.set_t(({R(0)} & {imm8}u) == 0u);")
        elif b == 0x9:
            body.append(f"{R(0)} &= {imm8}u;")
        elif b == 0xA:
            body.append(f"{R(0)} ^= {imm8}u;")
        elif b == 0xB:
            body.append(f"{R(0)} |= {imm8}u;")
        elif b == 0xC:
            body.extend(
                [
                    f"const u8 value = aot::read8(cpu, bus, s.gbr + {R(0)});",
                    f"cpu.set_t((value & {imm8}u) == 0u);",
                    "cycles = 3u;",
                ]
            )
        elif b in (0xD, 0xE, 0xF):
            op = {0xD: "&", 0xE: "^", 0xF: "|"}[b]
            body.extend(
                [
                    f"const u32 address = s.gbr + {R(0)};",
                    "const u8 value = aot::read8(cpu, bus, address);",
                    f"aot::write8(cpu, bus, address, static_cast<u8>(value {op} {imm8}u));",
                    "cycles = 3u;",
                ]
            )
        else:
            illegal()
    elif t == 0xD:
        body.append(f"{R(n)} = aot::read32(cpu, bus, ((pc + 4u) & ~3u) + {imm8 * 4}u);")
    elif t == 0xE:
        body.append(f"{R(n)} = {u32lit(sext8(imm8))};")
    else:
        illegal()

    # Emit the complete instruction block.
    out.append(f"    // {pc:08X}: {insn.text}")
    out.append("    {")
    mnem = insn.text.split()[0]
    pc_line = f"        const u32 pc = {u32lit(pc)};"
    if special == "sleep":
        out.append(pc_line)
        out.append("        s.in_delay_slot = false;")
        out.append("        s.pc = pc + 2u;")
        out.append("        cpu.aot_finish_instruction(3u);")
        out.append("        cpu.aot_set_sleeping(true);")
        out.append("        return;")
        out.append("    }")
        return False
    if insn.delayed:
        # Delayed branch/jump/return: records a pending delay target; the
        # following (delay slot) instruction inside the same block consumes it.
        out.append(pc_line)
        out.append("        bool delayed = false;")
        out.append("        u32 delayed_target = 0u;")
        out.append("        u32 cycles = 1u;")
        for line in body:
            out.append("        " + line)
        out.append("        if (delayed) {")
        out.append("            s.in_delay_slot = true;")
        out.append("            s.delay_target = delayed_target;")
        out.append("        } else {")
        out.append("            s.in_delay_slot = false;")
        out.append("        }")
        out.append("        s.pc = pc + 2u;")
        out.append("        cpu.aot_finish_instruction(cycles);")
    elif mnem in ("BT", "BF"):
        out.append(pc_line)
        out.append("        u32 new_pc = pc + 2u;")
        for line in body:
            out.append("        " + line)
        out.append("        s.in_delay_slot = false;")
        out.append("        s.pc = new_pc;")
        out.append("        cpu.aot_finish_instruction(1u);")
    elif mnem == "TRAPA":
        out.append(pc_line)
        out.append("        u32 new_pc = pc + 2u;")
        out.append("        u32 cycles = 1u;")
        for line in body:
            out.append("        " + line)
        out.append("        s.in_delay_slot = false;")
        out.append("        s.pc = new_pc;")
        out.append("        cpu.aot_finish_instruction(cycles);")
    else:
        # Normal instruction (possibly the delay slot of a branch above).
        need_pc = (not is_slot) or slot_conditional or any(re.search(r"\bpc\b", line) for line in body)
        if need_pc:
            out.append(pc_line)
        out.append("        u32 cycles = 1u;")
        for line in body:
            out.append("        " + line)
        if is_slot:
            if slot_conditional:
                out.append("        s.pc = s.in_delay_slot ? s.delay_target : (pc + 2u);")
                out.append("        s.in_delay_slot = false;")
            else:
                out.append("        s.pc = s.delay_target;")
                out.append("        s.in_delay_slot = false;")
        else:
            out.append("        s.in_delay_slot = false;")
            out.append("        s.pc = pc + 2u;")
        out.append("        cpu.aot_finish_instruction(cycles);")
    out.append("    }")
    return True


def emit_block(binary: bytes, base: int, cpu: str, pc: int, size: int) -> tuple[str, int]:
    off = (pc & 0x1FFFFFFF) - (base & 0x1FFFFFFF)
    if off < 0 or off + size > len(binary):
        raise ValueError(f"block 0x{pc:08X} outside module image")
    lines: list[str] = []
    fname = f"block_{cpu}_{pc:08x}"
    lines.append(f"// {cpu} block 0x{pc:08X} ({size} bytes, module 0;1)")
    lines.append(f"void {fname}(::wach::Sh2& cpu, ::wach::Bus& bus) {{")
    lines.append("    (void)bus;")
    lines.append("    ::wach::Sh2State& s = cpu.state();")
    count = size // 2
    words: list[int] = []
    insns: list[sh2_disasm.Instruction] = []
    for i in range(count):
        w = int.from_bytes(binary[off + i * 2 : off + i * 2 + 2], "big")
        words.append(w)
        insns.append(sh2_disasm.decode(w, (pc + i * 2) & 0xFFFFFFFF))
    max_cycles = 0
    for i in range(count):
        is_slot = i > 0 and insns[i - 1].delayed
        slot_cond = False
        if is_slot:
            prev_mnem = insns[i - 1].text.split()[0]
            slot_cond = prev_mnem in ("BT/S", "BF/S")
            if insns[i].delayed or insns[i].text.split()[0] in ("BT", "BF", "TRAPA", "SLEEP"):
                raise ValueError(f"unsupported control instruction in delay slot at 0x{(pc + i * 2) & 0xFFFFFFFF:08X}")
        cont = emit_instruction(words[i], (pc + i * 2) & 0xFFFFFFFF, lines, is_slot=is_slot, slot_conditional=slot_cond)
        max_cycles += instruction_max_cycles(words[i])
        if not cont or is_slot:
            if i + 1 != count:
                lines.append(f"    // note: {count - i - 1} trailing instruction(s) omitted")
            break
    lines.append("}")
    return "\n".join(lines), max_cycles


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", required=True, help="extracted module image (e.g. 0;1)")
    parser.add_argument("--base", default="0x06004000", help="load address of the module (default 0x06004000)")
    parser.add_argument("--blocks", required=True, help="blocks JSON produced by tools/recomp/discover.py")
    out_group = parser.add_mutually_exclusive_group(required=True)
    out_group.add_argument("--out", help="write one generated C++ source here (never commit)")
    out_group.add_argument("--out-dir", help="write chunked blocks_gen_NNN.cpp files into this directory (never commit)")
    parser.add_argument("--chunk-size", type=int, default=400, help="blocks per generated file with --out-dir (default 400)")
    parser.add_argument("--cpu", choices=("master", "slave", "all"), default="all", help="filter CPU role")
    parser.add_argument("--limit", type=int, default=0, help="lift at most N blocks (0 = all liftable)")
    args = parser.parse_args(argv)

    try:
        base = int(args.base, 0)
        binary = Path(args.binary).read_bytes()
        doc = json.loads(Path(args.blocks).read_text(encoding="utf-8-sig"))
        if doc.get("format") != FORMAT:
            raise ValueError(f"unsupported blocks file format: {doc.get('format')!r}")
        blocks = [b for b in doc.get("blocks", []) if b.get("liftable", True)]
        if args.cpu != "all":
            blocks = [b for b in blocks if b.get("cpu") == args.cpu]
        blocks.sort(key=lambda b: (0 if b.get("cpu") == "master" else 1, parse_pc(b["pc"])))
        if args.limit > 0:
            blocks = blocks[: args.limit]
        if not blocks:
            raise ValueError("no liftable blocks selected")

        header = [
            "// Generated by tools/recomp/lift.py from a local disc dump. DO NOT COMMIT.",
            "// This file contains recompiled code derived from the user's own game image.",
            '#include "runtime/aot_helpers.hpp"',
            "",
            "using namespace wach;",
            "",
            "namespace {",
            "",
        ]

        def render_chunk(chunk_blocks: list[dict]) -> str:
            parts: list[str] = list(header)
            registrations: list[str] = []
            for b in chunk_blocks:
                cpu = b.get("cpu")
                if cpu not in CPU_ROLE:
                    raise ValueError(f"unsupported cpu role in blocks file: {cpu!r}")
                pc = parse_pc(b["pc"])
                size = int(b["size"])
                if size <= 0 or size % 2 != 0:
                    raise ValueError(f"invalid block size {size} at 0x{pc:08X}")
                block_text, max_cycles = emit_block(binary, base, cpu, pc, size)
                parts.append(block_text)
                parts.append("")
                registrations.append(
                    f"WACH_REGISTER_BLOCK_META({CPU_ROLE[cpu]}, {u32lit(pc)}, &block_{cpu}_{pc:08x}, {size}u, {max_cycles}u);"
                )
            parts.append("}  // namespace")
            parts.append("")
            parts.extend(registrations)
            parts.append("")
            return "\n".join(parts)

        chunk_size = max(1, args.chunk_size)
        written: list[str] = []
        if args.out:
            out_path = Path(args.out)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            tmp = out_path.with_name(out_path.name + ".tmp")
            tmp.write_text(render_chunk(blocks), encoding="utf-8", newline="\n")
            tmp.replace(out_path)
            written.append(str(out_path))
        else:
            out_dir = Path(args.out_dir)
            out_dir.mkdir(parents=True, exist_ok=True)
            for old in out_dir.glob("blocks_gen_*.cpp"):
                old.unlink()
            for chunk_index in range(0, len(blocks), chunk_size):
                chunk = blocks[chunk_index : chunk_index + chunk_size]
                out_path = out_dir / f"blocks_gen_{chunk_index // chunk_size:03d}.cpp"
                tmp = out_path.with_name(out_path.name + ".tmp")
                tmp.write_text(render_chunk(chunk), encoding="utf-8", newline="\n")
                tmp.replace(out_path)
                written.append(str(out_path))
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    total_bytes = sum(int(b["size"]) for b in blocks)
    dest = args.out if args.out else f"{args.out_dir} ({len(written)} file(s))"
    print(f"lifted {len(blocks)} block(s) ({total_bytes} bytes) -> {dest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
