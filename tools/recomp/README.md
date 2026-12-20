# `tools/recomp/` — recompilation pipeline tooling

| Tool | Status | Purpose |
|---|---|---|
| `sh2_disasm.py` | M0 (integer SH-2 ISA; cross-validate against Capstone before M2) | Disassemble a module image or hex words at a load address; marks delay slots and resolves direct branch / PC-relative targets |
| `blockdb.py` | M0 | SQLite block database: import runtime fallback logs, list hot blocks, track lift/verify status, hit-weighted coverage reports |
| `verify_trace.py` | M0 | Compare deterministic frame-hash checkpoint traces (runtime vs. oracle emulator); oracle harness itself is TODO(M2) |
| `discover.py` | stub (M2) | Seed blocks from fallback PCs and load-module entry points, recover CFG, persist blocks/edges |
| `lift.py` | stub (M2) | Lower blocks to readable C++20 against `src/runtime/recomp.hpp`; emit `src/recomp/generated/blocks_gen.cpp` |

## Quick start

```bash
# Inspect the boot executable (extract "0;1" first with tools/disc/extract_files.py)
python tools/recomp/sh2_disasm.py --binary extracted/0.bin --base 0x06004000 --count 32

# Block database workflow (M1 runtime emits logs/fallback.jsonl)
python tools/recomp/blockdb.py init
python tools/recomp/blockdb.py import-fallback logs/fallback.jsonl
python tools/recomp/blockdb.py stats
python tools/recomp/blockdb.py list --sort hits --limit 20
python tools/recomp/blockdb.py set-status --cpu master --pc 0x06004000 --lift lifted --verify passed
python tools/recomp/blockdb.py report --markdown

# Compare runtime vs. oracle frame hashes
python tools/recomp/verify_trace.py --runtime logs/runtime_trace.jsonl --oracle logs/oracle_trace.jsonl
```

## Fallback log format (JSONL, written by the M1 runtime)

```json
{"cpu":"master","pc":"0x06004000","hits":12,"size":16,"module":"0;1","first_frame":0,"last_frame":59,
 "edges":[{"to":"0x06004010","kind":"fallthrough","hits":12}]}
```

- `cpu`: `master` | `slave` | `m68k` (aliases like `sh2-master` are normalised).
- `pc`, `edges[].to`: integer or `"0x…"` string; physical address (cache bits already masked).
- `hits`: non-negative integer, summed across imports.
- Optional: `size` (bytes), `module`, `first_frame`, `last_frame`, `edges`.

## Trace checkpoint format

```json
{"frame": 120, "hashes": {"master": "5f2c…", "slave": "…", "wram_h": "…", "vram": "…", "cram": "…"}}
```

The runtime side is produced by `src/runtime/verify.hpp` helpers (FNV-1a 64-bit state hashes).
The oracle harness (Ymir or Mednafen, fixed scripted input, dumping the same fields per frame)
is TODO(M2). `verify_trace.py` compares the intersection of fields unless `--field` is given.

## Rules

- Never guess addresses, block boundaries, or code-vs-data: everything must come from disc
  evidence, runtime traces, or oracle traces. Mark unresolved items in `docs/re-notes.md`.
- Generated sources and the block DB are gitignored (`src/recomp/generated/`, `data/blocks/*.sqlite`).
- Do not commit extracted binaries, fallback logs containing game data, or oracle traces.
