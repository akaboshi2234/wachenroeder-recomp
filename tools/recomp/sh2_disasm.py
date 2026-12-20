#!/usr/bin/env python3
"""SH-2 (SH7604) disassembler for the recompilation pipeline.

Coverage (M0): integer SH-2 instruction set as documented in the Hitachi SH-2 Software
Manual — data transfer, arithmetic, logic, shifts/rotates, branches, system control,
MAC/MUL/DIV. Undefined encodings and the SH-2E FPU opcodes (0xFxxx, not present on the
Saturn's SH-2) are emitted as ``.word 0x....`` and counted as unknown. Decode every opcode
against an independent reference (e.g. capstone SH-2 mode) before the M2 lifter relies on it.

Delay slots: branch/jump/return instructions are marked ``(delayed)`` and the following
instruction is annotated ``; delay slot``. PC-relative targets are computed using the SH-2
rules: MOV.W/MOV.L/MOVA use (PC & ~3) + 4 + disp*size for MOV.L/MOVA and PC + 4 + disp*2
for MOV.W; branches use PC + 4 + disp*2.

Examples:
    python tools/recomp/sh2_disasm.py --binary extracted/0.bin --base 0x06004000 --count 32
    python tools/recomp/sh2_disasm.py --hex "d408 df06 0009 000b" --base 0x06004000
    python tools/recomp/sh2_disasm.py --binary 0.bin --base 0x06004000 --start 0x06004000 --count 8 --symbols symbols.json
"""
from __future__ import annotations

import argparse
import json
import sys
from dataclasses import dataclass
from pathlib import Path

DELAYED_MNEMONICS = {"BRA", "BSR", "BRAF", "BSRF", "BT/S", "BF/S", "JMP", "JSR", "RTS", "RTE"}


def _sext(value: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (value ^ sign) - sign


@dataclass
class Instruction:
    address: int
    word: int
    text: str
    size: int = 2
    control: str = "normal"     # normal | branch | jump | call | return | system
    target: int | None = None
    delayed: bool = False
    known: bool = True
    comment: str = ""

    def format(self, symbols: dict[int, str] | None = None, *, delay_slot: bool = False) -> str:
        notes: list[str] = []
        if delay_slot:
            notes.append("delay slot")
        if self.delayed:
            notes.append("delayed")
        if self.target is not None:
            label = symbols.get(self.target) if symbols else None
            notes.append(f"-> {label} (0x{self.target:08X})" if label else f"-> 0x{self.target:08X}")
        if self.comment:
            notes.append(self.comment)
        suffix = f"  ; {'; '.join(notes)}" if notes else ""
        return f"{self.address:08X}  {self.word:04X}  {self.text:<32s}{suffix}"


def _target_pc(pc: int, disp: int) -> int:
    return (pc + 4 + disp) & 0xFFFFFFFF


def decode(word: int, pc: int) -> Instruction:
    """Decode one 16-bit SH-2 instruction located at *pc*."""
    w = word & 0xFFFF
    t = w >> 12
    n = (w >> 8) & 0xF
    m = (w >> 4) & 0xF
    lo = w & 0xF
    imm8 = w & 0xFF
    disp8 = w & 0xFF
    rn, rm = f"R{n}", f"R{m}"

    def mk(text: str, **kw) -> Instruction:
        return Instruction(address=pc, word=w, text=text, **kw)

    def unknown() -> Instruction:
        return Instruction(address=pc, word=w, text=f".word 0x{w:04X}", known=False)

    if t == 0x0:
        if w == 0x0008:
            return mk("SETT", control="system")
        if w == 0x0018:
            return mk("CLRT", control="system")
        if w == 0x0009:
            return mk("NOP")
        if w == 0x000B:
            return mk("RTS", control="return", delayed=True)
        if w == 0x001B:
            return mk("SLEEP", control="system")
        if w == 0x002B:
            return mk("RTE", control="return", delayed=True)
        if w == 0x0019:
            return mk("DIV0U")
        if (w & 0xF0FF) == 0x0003:
            return mk(f"BSRF {rn}", control="call", delayed=True, comment="target = PC + 4 + Rn")
        if (w & 0xF0FF) == 0x0023:
            return mk(f"BRAF {rn}", control="branch", delayed=True, comment="target = PC + 4 + Rn")
        if (w & 0xF0FF) == 0x0002:
            return mk(f"STC SR,{rn}", control="system")
        if (w & 0xF0FF) == 0x0012:
            return mk(f"STC GBR,{rn}", control="system")
        if (w & 0xF0FF) == 0x0022:
            return mk(f"STC VBR,{rn}", control="system")
        if (w & 0xF0FF) == 0x000A:
            return mk(f"STS MACH,{rn}", control="system")
        if (w & 0xF0FF) == 0x001A:
            return mk(f"STS MACL,{rn}", control="system")
        if (w & 0xF0FF) == 0x002A:
            return mk(f"STS PR,{rn}", control="system")
        if (w & 0xF0FF) == 0x0029:
            return mk(f"MOVT {rn}")
        if (w & 0xF00F) == 0x0007:
            return mk(f"MUL.L {rm},{rn}")
        if (w & 0xF00F) == 0x0004:
            return mk(f"MOV.B {rm},@(R0,{rn})")
        if (w & 0xF00F) == 0x0005:
            return mk(f"MOV.W {rm},@(R0,{rn})")
        if (w & 0xF00F) == 0x0006:
            return mk(f"MOV.L {rm},@(R0,{rn})")
        if (w & 0xF00F) == 0x000C:
            return mk(f"MOV.B @(R0,{rm}),{rn}")
        if (w & 0xF00F) == 0x000D:
            return mk(f"MOV.W @(R0,{rm}),{rn}")
        if (w & 0xF00F) == 0x000E:
            return mk(f"MOV.L @(R0,{rm}),{rn}")
        if (w & 0xF00F) == 0x000F:
            return mk(f"MAC.L @{rm}+,@{rn}+")
        return unknown()

    if t == 0x1:
        return mk(f"MOV.L {rm},@({lo * 4},{rn})")

    if t == 0x2:
        if lo == 0x0:
            return mk(f"MOV.B {rm},@{rn}")
        if lo == 0x1:
            return mk(f"MOV.W {rm},@{rn}")
        if lo == 0x2:
            return mk(f"MOV.L {rm},@{rn}")
        if lo == 0x4:
            return mk(f"MOV.B {rm},@-{rn}")
        if lo == 0x5:
            return mk(f"MOV.W {rm},@-{rn}")
        if lo == 0x6:
            return mk(f"MOV.L {rm},@-{rn}")
        if lo == 0x7:
            return mk(f"DIV0S {rm},{rn}")
        if lo == 0x8:
            return mk(f"TST {rm},{rn}")
        if lo == 0x9:
            return mk(f"AND {rm},{rn}")
        if lo == 0xA:
            return mk(f"XOR {rm},{rn}")
        if lo == 0xB:
            return mk(f"OR {rm},{rn}")
        if lo == 0xC:
            return mk(f"CMP/STR {rm},{rn}")
        if lo == 0xD:
            return mk(f"XTRCT {rm},{rn}")
        if lo == 0xE:
            return mk(f"MULU.W {rm},{rn}")
        if lo == 0xF:
            return mk(f"MULS.W {rm},{rn}")
        return unknown()

    if t == 0x3:
        table = {
            0x0: ("CMP/EQ", "cmp"), 0x2: ("CMP/HS", "cmp"), 0x3: ("CMP/GE", "cmp"), 0x4: ("DIV1", "alu"),
            0x5: ("DMULU.L", "mul"), 0x6: ("CMP/HI", "cmp"), 0x7: ("CMP/GT", "cmp"), 0x8: ("SUB", "alu"),
            0xA: ("SUBC", "alu"), 0xB: ("SUBV", "alu"), 0xC: ("ADD", "alu"), 0xD: ("DMULS.L", "mul"),
            0xE: ("ADDC", "alu"), 0xF: ("ADDV", "alu"),
        }
        if lo in table:
            name = table[lo][0]
            return mk(f"{name} {rm},{rn}")
        return unknown()

    if t == 0x4:
        # Single-operand instructions encode the register in bits 11..8 (mask 0xF0FF).
        single = {
            0x4000: "SHLL", 0x4001: "SHLR", 0x4004: "ROTL", 0x4005: "ROTR",
            0x4008: "SHLL2", 0x4009: "SHLR2", 0x4018: "SHLL8", 0x4019: "SHLR8",
            0x4020: "SHAL", 0x4021: "SHAR", 0x4024: "ROTCL", 0x4025: "ROTCR",
            0x4028: "SHLL16", 0x4029: "SHLR16", 0x4010: "DT", 0x4011: "CMP/PZ", 0x4015: "CMP/PL",
        }
        key = w & 0xF0FF
        if key in single:
            return mk(f"{single[key]} {rn}")
        if key == 0x4002:
            return mk("STS.L MACH,@-R15", control="system")
        if key == 0x4012:
            return mk("STS.L MACL,@-R15", control="system")
        if key == 0x4022:
            return mk("STS.L PR,@-R15", control="system")
        if key == 0x4003:
            return mk("STC.L SR,@-R15", control="system")
        if key == 0x4013:
            return mk("STC.L GBR,@-R15", control="system")
        if key == 0x4023:
            return mk("STC.L VBR,@-R15", control="system")
        if key == 0x4006:
            return mk(f"LDS.L @{rn}+,MACH", control="system")
        if key == 0x4016:
            return mk(f"LDS.L @{rn}+,MACL", control="system")
        if key == 0x4026:
            return mk(f"LDS.L @{rn}+,PR", control="system")
        if key == 0x4007:
            return mk(f"LDC.L @{rn}+,SR", control="system")
        if key == 0x4017:
            return mk(f"LDC.L @{rn}+,GBR", control="system")
        if key == 0x4027:
            return mk(f"LDC.L @{rn}+,VBR", control="system")
        if key == 0x400A:
            return mk(f"LDS {rn},MACH", control="system")
        if key == 0x401A:
            return mk(f"LDS {rn},MACL", control="system")
        if key == 0x402A:
            return mk(f"LDS {rn},PR", control="system")
        if key == 0x400E:
            return mk(f"LDC {rn},SR", control="system")
        if key == 0x401E:
            return mk(f"LDC {rn},GBR", control="system")
        if key == 0x402E:
            return mk(f"LDC {rn},VBR", control="system")
        if key == 0x400B:
            return mk(f"JSR @{rn}", control="call", delayed=True)
        if key == 0x402B:
            return mk(f"JMP @{rn}", control="jump", delayed=True)
        if key == 0x401B:
            return mk(f"TAS.B @{rn}")
        if (w & 0xF00F) == 0x400F:
            return mk(f"MAC.W @{rn}+,@{rm}+")
        return unknown()

    if t == 0x5:
        return mk(f"MOV.L @({lo * 4},{rm}),{rn}")

    if t == 0x6:
        table = {
            0x0: f"MOV.B @{rm},{rn}", 0x1: f"MOV.W @{rm},{rn}", 0x2: f"MOV.L @{rm},{rn}",
            0x3: f"MOV {rm},{rn}",
            0x4: f"MOV.B @{rm}+,{rn}", 0x5: f"MOV.W @{rm}+,{rn}", 0x6: f"MOV.L @{rm}+,{rn}",
            0x7: f"NOT {rm},{rn}", 0x8: f"SWAP.B {rm},{rn}", 0x9: f"SWAP.W {rm},{rn}",
            0xA: f"NEG {rm},{rn}", 0xB: f"NEGC {rm},{rn}", 0xC: f"EXTU.B {rm},{rn}",
            0xD: f"EXTU.W {rm},{rn}", 0xE: f"EXTS.B {rm},{rn}", 0xF: f"EXTS.W {rm},{rn}",
        }
        return mk(table[lo])

    if t == 0x7:
        return mk(f"ADD #{_sext(imm8, 8)},R{n}")

    if t == 0x8:
        # MOV.B/W R0,@(disp,Rm) and MOV.B/W @(disp,Rm),R0: bits 7..4 hold the
        # register operand (Rm), bits 11..8 are the sub-opcode, and the
        # displacement is the low nibble scaled by 1 or 2. CMP/EQ and the
        # branches below use the full 8-bit immediate.
        if w & 0xFF00 == 0x8000:
            return mk(f"MOV.B R0,@({lo},{rm})")
        if w & 0xFF00 == 0x8100:
            return mk(f"MOV.W R0,@({lo * 2},{rm})")
        if w & 0xFF00 == 0x8400:
            return mk(f"MOV.B @({lo},{rm}),R0")
        if w & 0xFF00 == 0x8500:
            return mk(f"MOV.W @({lo * 2},{rm}),R0")
        if w & 0xFF00 == 0x8800:
            return mk(f"CMP/EQ #{_sext(imm8, 8)},R0")
        if w & 0xFF00 in (0x8900, 0x8B00, 0x8D00, 0x8F00):
            name = {0x8900: "BT", 0x8B00: "BF", 0x8D00: "BT/S", 0x8F00: "BF/S"}[w & 0xFF00]
            target = _target_pc(pc, _sext(disp8, 8) * 2)
            delayed = name.endswith("/S")
            return mk(f"{name} 0x{target:08X}", control="branch", target=target, delayed=delayed)
        return unknown()

    if t == 0x9:
        addr = _target_pc(pc, disp8 * 2)
        return mk(f"MOV.W @(0x{addr:08X}),{rn}", comment="PC-relative literal")

    if t == 0xA:
        disp = _sext(w & 0xFFF, 12) * 2
        target = _target_pc(pc, disp)
        return mk(f"BRA 0x{target:08X}", control="branch", target=target, delayed=True)

    if t == 0xB:
        disp = _sext(w & 0xFFF, 12) * 2
        target = _target_pc(pc, disp)
        return mk(f"BSR 0x{target:08X}", control="call", target=target, delayed=True)

    if t == 0xC:
        if w & 0xFF00 == 0xC000:
            return mk(f"MOV.B R0,@({disp8},GBR)")
        if w & 0xFF00 == 0xC100:
            return mk(f"MOV.W R0,@({disp8 * 2},GBR)")
        if w & 0xFF00 == 0xC200:
            return mk(f"MOV.L R0,@({disp8 * 4},GBR)")
        if w & 0xFF00 == 0xC300:
            return mk(f"TRAPA #{imm8}", control="system")
        if w & 0xFF00 == 0xC400:
            return mk(f"MOV.B @({disp8},GBR),R0")
        if w & 0xFF00 == 0xC500:
            return mk(f"MOV.W @({disp8 * 2},GBR),R0")
        if w & 0xFF00 == 0xC600:
            return mk(f"MOV.L @({disp8 * 4},GBR),R0")
        if w & 0xFF00 == 0xC700:
            addr = (((pc & ~3) + 4) + disp8 * 4) & 0xFFFFFFFF
            return mk(f"MOVA @(0x{addr:08X}),R0", comment="PC-relative address")
        if w & 0xFF00 == 0xC800:
            return mk(f"TST #{imm8},R0")
        if w & 0xFF00 == 0xC900:
            return mk(f"AND #{imm8},R0")
        if w & 0xFF00 == 0xCA00:
            return mk(f"XOR #{imm8},R0")
        if w & 0xFF00 == 0xCB00:
            return mk(f"OR #{imm8},R0")
        if w & 0xFF00 == 0xCC00:
            return mk(f"TST.B #{imm8},@(R0,GBR)")
        return unknown()

    if t == 0xD:
        addr = (((pc & ~3) + 4) + disp8 * 4) & 0xFFFFFFFF
        return mk(f"MOV.L @(0x{addr:08X}),{rn}", comment="PC-relative literal")

    if t == 0xE:
        return mk(f"MOV #{_sext(imm8, 8)},R{n}")

    # 0xFxxx: FPU on SH-2E, not present on the Saturn's SH7604.
    return unknown()


def disassemble(
    data: bytes,
    base: int,
    *,
    count: int | None = None,
    start: int = 0,
    offset: int = 0,
) -> list[Instruction]:
    """Disassemble *data* loaded at *base*. *offset* is the byte offset to start from;
    *start* (absolute address) overrides it. *count* limits the number of instructions."""
    if start:
        offset = start - base
    if offset < 0 or offset % 2 != 0:
        raise ValueError("start offset must be non-negative and 2-byte aligned")
    out: list[Instruction] = []
    pos = offset
    limit = len(data)
    while pos + 2 <= limit and (count is None or len(out) < count):
        word = int.from_bytes(data[pos : pos + 2], "big")
        pc = (base + pos) & 0xFFFFFFFF
        insn = decode(word, pc)
        out.append(insn)
        pos += 2
    return out


def format_listing(insns: list[Instruction], symbols: dict[int, str] | None = None) -> str:
    lines: list[str] = []
    prev_delayed = False
    for insn in insns:
        lines.append(insn.format(symbols, delay_slot=prev_delayed))
        prev_delayed = insn.delayed
    return "\n".join(lines)


def _load_symbols(path: str | None) -> dict[int, str] | None:
    if not path:
        return None
    raw = json.loads(Path(path).read_text(encoding="utf-8-sig"))
    out: dict[int, str] = {}
    for k, v in raw.items():
        try:
            out[int(k, 0)] = str(v)
        except ValueError:
            continue
    return out


def main(argv: list[str] | None = None) -> int:
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")  # type: ignore[attr-defined]
        except (AttributeError, ValueError):
            pass
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--binary", help="raw binary file (e.g. the extracted boot executable '0;1')")
    src.add_argument("--hex", help="hex string of big-endian 16-bit instruction words (spaces optional)")
    parser.add_argument("--base", default="0x06004000", help="load address of the binary (default 0x06004000, IP.BIN first-read address)")
    parser.add_argument("--start", help="absolute address to start disassembling (default: base + --offset)")
    parser.add_argument("--offset", default="0", help="byte offset inside the binary (default 0)")
    parser.add_argument("--count", type=int, default=32, help="number of instructions (default 32; 0 = until end of data)")
    parser.add_argument("--symbols", help="JSON map {address: name} for target annotation")
    args = parser.parse_args(argv)

    try:
        base = int(args.base, 0)
        offset = int(args.offset, 0)
        start = int(args.start, 0) if args.start else 0
        if args.binary:
            data = Path(args.binary).read_bytes()
        else:
            hex_text = "".join(args.hex.split())
            data = bytes.fromhex(hex_text)
        symbols = _load_symbols(args.symbols)
        insns = disassemble(data, base, count=args.count or None, start=start, offset=offset)
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    prev_delayed = False
    known = sum(1 for i in insns if i.known)
    for insn in insns:
        print(insn.format(symbols, delay_slot=prev_delayed))
        prev_delayed = insn.delayed
    if not args.hex:
        print(f"; {len(insns)} instruction(s), {known} decoded, {len(insns) - known} unknown encoding(s)", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
