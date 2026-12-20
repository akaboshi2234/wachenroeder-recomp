#!/usr/bin/env python3
"""SH-2 basic-block discovery (CFG recovery) for the recompilation pipeline.

Inputs are local to the user's machine (BYOA):
  * an extracted module image (boot executable "0;1" from the user's disc,
    loaded at --base, typically 0x06004000);
  * one or more runtime fallback JSONL logs (written by wach --fallback-log)
    which provide executed block seeds and indirect-branch targets.

Worklist-driven recursive descent tracks SH-2 delay slots and splits blocks at
branch targets, fallthroughs and executed seeds. Writes a JSON description
consumed by tools/recomp/lift.py and can upsert sizes into the block DB.
"""
from __future__ import annotations

import argparse
import json
import sys
from collections import deque
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import sh2_disasm  # noqa: E402

FORMAT = "wach-recomp-blocks-v1"
CPUS = ("master", "slave")


def normalize_cpu(value: str) -> str:
    text = str(value).strip().lower()
    if text in ("master", "sh2-master", "sh2_master", "msh2", "master-sh2"):
        return "master"
    if text in ("slave", "sh2-slave", "sh2_slave", "ssh2", "slave-sh2"):
        return "slave"
    raise ValueError(f"unknown cpu {value!r}")


def parse_pc(value) -> int:
    if isinstance(value, int) and not isinstance(value, bool):
        return value & 0xFFFFFFFF
    return int(str(value).strip(), 0) & 0xFFFFFFFF


def in_image(pc: int, base: int, size: int) -> bool:
    off = (pc & 0x1FFFFFFF) - (base & 0x1FFFFFFF)
    return 0 <= off and off + 2 <= size


def read_word(binary: bytes, pc: int, base: int) -> int:
    off = (pc & 0x1FFFFFFF) - (base & 0x1FFFFFFF)
    return int.from_bytes(binary[off : off + 2], "big")


def load_seeds(fallback_logs: list[str], entries: list[str], base: int, size: int) -> dict[str, set[int]]:
    seeds: dict[str, set[int]] = {cpu: set() for cpu in CPUS}
    for path in fallback_logs:
        p = Path(path)
        if not p.is_file():
            raise FileNotFoundError(f"fallback log not found: {p}")
        with p.open("r", encoding="utf-8-sig") as fh:
            for line_no, raw in enumerate(fh, start=1):
                line = raw.strip()
                if not line:
                    continue
                try:
                    obj = json.loads(line)
                    cpu = normalize_cpu(obj.get("cpu", "master"))
                    seeds.setdefault(cpu, set()).add(parse_pc(obj["pc"]))
                    for edge in obj.get("edges", []):
                        ecpu = normalize_cpu(edge.get("cpu", cpu))
                        seeds.setdefault(ecpu, set()).add(parse_pc(edge["to"]))
                except (ValueError, KeyError, TypeError, json.JSONDecodeError) as exc:
                    raise ValueError(f"{p.name}:{line_no}: invalid fallback record: {exc}") from exc
    for text in entries:
        if ":" in text:
            cpu_text, pc_text = text.split(":", 1)
            cpu = normalize_cpu(cpu_text)
            pc = parse_pc(pc_text)
        else:
            cpu = "master"
            pc = parse_pc(text)
        seeds.setdefault(cpu, set()).add(pc)
    # Always include master in the output so an empty seed list is explicit.
    for cpu in CPUS:
        seeds.setdefault(cpu, set())
        seeds[cpu] = {pc for pc in seeds[cpu] if in_image(pc, base, size)}
    return seeds


def _decode(binary: bytes, base: int, pc: int) -> sh2_disasm.Instruction:
    return sh2_disasm.decode(read_word(binary, pc, base), pc)


def collect_starts(binary: bytes, base: int, seeds: set[int], max_block_insns: int) -> set[int]:
    size = len(binary)
    starts: set[int] = {pc for pc in seeds if in_image(pc, base, size)}
    worklist: deque[int] = deque(sorted(starts))
    scanned: set[int] = set()

    def add_start(addr: int) -> None:
        addr &= 0xFFFFFFFF
        if in_image(addr, base, size) and addr not in starts:
            starts.add(addr)
            worklist.append(addr)

    while worklist:
        start = worklist.popleft()
        if start in scanned or not in_image(start, base, size):
            continue
        scanned.add(start)
        cur = start
        for _ in range(max_block_insns):
            if not in_image(cur, base, size):
                break
            insn = _decode(binary, base, cur)
            mnem = insn.text.split()[0] if insn.known else ".word"
            if insn.delayed:
                # Include the next sequential instruction as the delay slot.
                slot = (cur + 2) & 0xFFFFFFFF
                if insn.target is not None:
                    add_start(insn.target)
                if mnem in ("BRA", "BSR"):
                    if mnem == "BSR":
                        add_start((cur + 4) & 0xFFFFFFFF)
                elif mnem in ("BT/S", "BF/S"):
                    add_start((cur + 4) & 0xFFFFFFFF)  # not-taken fallthrough
                elif mnem in ("JSR", "BSRF"):
                    add_start((cur + 4) & 0xFFFFFFFF)  # PR return address
                # JMP/RTS/RTE/BRAF targets are dynamic; fallback seeds cover them.
                _ = slot
                break
            if mnem == "SLEEP":
                add_start((cur + 2) & 0xFFFFFFFF)  # execution resumes after wakeup
                break
            if mnem == "TRAPA":
                break
            if mnem in ("BT", "BF"):
                if insn.target is not None:
                    add_start(insn.target)
                add_start((cur + 2) & 0xFFFFFFFF)
                break
            cur = (cur + 2) & 0xFFFFFFFF
    return starts


def build_blocks(binary: bytes, base: int, starts: set[int], max_block_insns: int) -> list[dict]:
    size_img = len(binary)
    blocks: list[dict] = []
    for start in sorted(starts):
        if not in_image(start, base, size_img):
            continue
        cur = start
        size = 0
        liftable = True
        end_kind = "max_instructions"
        while size // 2 < max_block_insns:
            if not in_image(cur, base, size_img):
                end_kind = "out_of_image"
                liftable = False
                break
            if cur != start and cur in starts:
                end_kind = "split"
                break
            insn = _decode(binary, base, cur)
            mnem = insn.text.split()[0] if insn.known else ".word"
            size += 2
            if mnem in ("SLEEP", "TRAPA"):
                end_kind = mnem.lower()
                break
            if insn.delayed:
                slot = (cur + 2) & 0xFFFFFFFF
                if not in_image(slot, base, size_img):
                    end_kind = "delay_out_of_image"
                    liftable = False
                    break
                size += 2  # the delay slot is part of the block
                end_kind = "delayed_" + mnem.lower().replace("/", "_")
                break
            if mnem in ("BT", "BF"):
                end_kind = mnem.lower()
                break
            cur = (cur + 2) & 0xFFFFFFFF
        if size < 2:
            liftable = False
        blocks.append(
            {
                "cpu": None,  # filled per CPU below
                "pc": f"0x{start:08X}",
                "size": size,
                "instructions": size // 2,
                "liftable": liftable,
                "end": end_kind,
            }
        )
    return blocks


def discover_cpu(binary: bytes, base: int, seeds: set[int], max_block_insns: int = 128) -> list[dict]:
    starts = collect_starts(binary, base, seeds, max_block_insns)
    return build_blocks(binary, base, starts, max_block_insns)


def discover_image(binary: bytes, base: int, seeds_by_cpu: dict[str, set[int]], max_block_insns: int = 128) -> list[dict]:
    out: list[dict] = []
    for cpu in CPUS:
        blocks = discover_cpu(binary, base, seeds_by_cpu.get(cpu, set()), max_block_insns)
        for b in blocks:
            b["cpu"] = cpu
            out.append(b)
    return out


def update_block_db(db_path: str, blocks: list[dict], module: str) -> None:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import blockdb  # noqa: E402

    conn = blockdb.connect(db_path, create=True)
    try:
        blockdb.init_db(conn)
        cur = conn.cursor()
        for b in blocks:
            if not b.get("liftable", True):
                continue
            cur.execute(
                """
                INSERT INTO blocks(cpu, pc, size, module)
                VALUES (?, ?, ?, ?)
                ON CONFLICT(cpu, pc) DO UPDATE SET
                    size = excluded.size,
                    module = COALESCE(blocks.module, excluded.module)
                """,
                (b["cpu"], parse_pc(b["pc"]), b["size"], module),
            )
        conn.commit()
    finally:
        conn.close()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", required=True, help="extracted module image (e.g. 0;1 from the user's disc)")
    parser.add_argument("--base", default="0x06004000", help="load address of the module (default 0x06004000)")
    parser.add_argument("--fallback-log", action="append", default=[], help="runtime fallback JSONL log (repeatable)")
    parser.add_argument("--entry", action="append", default=[], help="extra seed entry: [cpu:]address (repeatable)")
    parser.add_argument("--module", default="0;1", help="module label stored in the block DB (default 0;1)")
    parser.add_argument("--max-block-insns", type=int, default=128, help="maximum instructions per block (default 128)")
    parser.add_argument("--out", help="write block description JSON here")
    parser.add_argument("--db", help="optional SQLite block DB to upsert sizes into")
    args = parser.parse_args(argv)

    try:
        base = int(args.base, 0)
        binary = Path(args.binary).read_bytes()
        if len(binary) < 2:
            raise ValueError("module image is empty")
        seeds = load_seeds(args.fallback_log, args.entry, base, len(binary))
        blocks = discover_image(binary, base, seeds, max(1, args.max_block_insns))
    except (OSError, ValueError, ImportError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    doc = {
        "format": FORMAT,
        "base": f"0x{base:08X}",
        "binary_size": len(binary),
        "blocks": blocks,
    }
    if args.out:
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8")
    if args.db:
        try:
            update_block_db(args.db, blocks, args.module)
        except (OSError, ValueError, Exception) as exc:  # sqlite3.Error included via Exception fallback
            if exc.__class__.__module__ not in ("sqlite3",):
                print(f"error: {exc}", file=sys.stderr)
                return 2
            print(f"error: block DB update failed: {exc}", file=sys.stderr)
            return 2

    by_cpu = {cpu: sum(1 for b in blocks if b["cpu"] == cpu) for cpu in CPUS}
    liftable = sum(1 for b in blocks if b["liftable"])
    total_bytes = sum(b["size"] for b in blocks if b["liftable"])
    print(
        f"discovered {len(blocks)} block(s) ({by_cpu['master']} master, {by_cpu['slave']} slave), "
        f"{liftable} liftable ({total_bytes} bytes)"
    )
    if args.out:
        print(f"wrote {args.out}")
    if args.db:
        print(f"updated {args.db}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
