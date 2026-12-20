# `tools/recomp/` — recompilation pipeline tooling

| Tool | Status | Purpose |
|---|---|---|
| `sh2_disasm.py` | M0 (integer SH-2 ISA; cross-validate against Capstone before M2) | Disassemble a module image or hex words at a load address; marks delay slots and resolves direct branch / PC-relative targets |
| `blockdb.py` | M0 | SQLite block database: import runtime fallback logs, list hot blocks, track lift/verify status, hit-weighted coverage reports |
| `verify_trace.py` | M2 | Compare deterministic frame-hash checkpoint traces (runtime vs. interpreter baseline, or runtime vs. an external oracle emulator; the external Ymir/Mednafen harness is still TODO(M2)) |
| `discover.py` | M2 | Seed blocks from fallback PCs and extra entry points, recover CFG (delay slots, splits, branch targets), persist blocks/edges; 5,206 blocks recovered for the boot/title `0;1` module |
| `lift.py` | M2 | Lower blocks to readable C++20 against `src/runtime/recomp.hpp`; emit chunked `blocks_gen_*.cpp` plus `WACH_REGISTER_BLOCK_META` size/max-cycle metadata |
| `aot_pipeline.py` | M2 | Reproducible end-to-end acceptance test: interpreter trace + fallback log → discover → lift → CMake build with `-DWACH_GENERATED_BLOCKS_DIR` → AOT run → `verify_trace.py` comparison |
| `src/recomp/sh2_lift.cpp` | M2 | C++ port of the discover/lift pipeline used by the portable launcher (compiles the user's own disc locally without Python; output byte-identical to `lift.py`) |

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

# Compare runtime vs. baseline/oracle frame hashes
python tools/recomp/verify_trace.py --runtime logs/runtime_trace.jsonl --oracle logs/oracle_trace.jsonl

# Reproducible M2 pipeline (discover -> lift -> AOT build -> verify vs interpreter)
python3 tools/recomp/aot_pipeline.py --disc cache/track1.iso --frames 380 \
    --workdir cache/aot --aot-build-dir build/aot \
    --screenshot-png "$HOME/.hermes/reports/wachenroeder/latest.png"
```

The pipeline expects the pure-interpreter build (`build/linux-release/wach`) to exist; it
runs it once for the deterministic trace + fallback log, generates blocks under
`cache/aot/generated/`, builds the AOT executable with `-DWACH_GENERATED_BLOCKS_DIR`, then
runs the AOT executable with the same input and compares both 380-frame checkpoint traces.
On the boot/title run both traces match on all six hash fields (2,280 comparisons, 0
mismatches) with 72,026,935 AOT block hits, 40,102,208 interpreter-fallback hits and 6
self-modified code pages invalidated.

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
- Self-modifying code: the runtime tracks 4 KiB canonical physical pages containing registered
  blocks and invalidates AOT dispatch for any page written through the bus. Invalidation is
  permanent for the run; those pages fall back to the interpreter, which fetches live memory.
  Observed in the boot/title run: the game rewrites `0x060526B6` (`ADD #8,R4` → `0xF408`, an
  illegal/FPU opcode) at frame 157, and 6 code pages are invalidated in total.
