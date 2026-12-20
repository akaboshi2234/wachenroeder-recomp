# Architecture

This document describes the target architecture of **wachenroeder-recomp**. It is written for M0: some parts
exist as compiling skeletons, others exist only as interfaces. Every claim about the Saturn hardware below is
sourced from public documentation (see [credits.md](credits.md)); every claim about *Wachenröder* is marked as
observed or `TODO(re)`.

## 1. Design principles

1. **BYOA.** Disc images, BIOS dumps and extracted assets live outside the repository. Paths are supplied
   through `config.toml`, CLI flags or environment variables. Python tools never write into the repo unless
   the user explicitly passes an output path.
2. **Faithful baseline, opt-in extras.** Default execution reproduces the original NTSC-J disc at its native
   resolution, timing and language. Widescreen, hi-res, filtering, save states, font replacement and
   additional languages are independent switches under `[enhancements]` / `[localization]`.
3. **Static recompilation with an interpreter fallback.** The runtime is designed around a block table keyed by
   `(cpu, physical_pc)` with two execution paths for every basic block:
   - **Recompiled (AOT)**: C++ function emitted by `tools/recomp` (M2).
   - **Interpreter fallback**: SH-2 interpreter executes the block, records a hit, and returns.
   The game is bootable as soon as the interpreter exists (M1). The fallback log is the evidence that tells
   the recompiler what to lift next, so coverage work is driven by real execution instead of guesswork.
4. **Readable, equivalence-checked rewrites.** Lifted code is plain C++ against a documented CPU state, not an
   opaque blob. Each block keeps a non-commercial provenance key (source disc hash + load module + PC) and is
   verified against the interpreter and, at frame level, against an external oracle.
5. **Portable core, thin platform.** No OS APIs inside `src/runtime`, `src/video`, `src/audio`, `src/i18n`,
   `src/game`. SDL3 is one `Platform` implementation; `NullPlatform` always builds for headless CI and tests.
6. **Unknowns stay visible.** Anything not yet reversed is `TODO(re)` and, where machine-readable, a record in
   `data/formats.json` or `docs/re-notes.md`. No speculative addresses or formats.

## 2. Processors and memory map (hardware baseline)

The Saturn is a multi-processor machine behind an arbiter (SCU). The reference notes in
[credits.md](credits.md) list the full map; the subset the runtime must model first:

| Address (physical; add `0x20000000` for cache-through) | Size | Device | M0 status |
|---|---|---|---|
| `0x00000000–0x000FFFFF` | 512 KiB | Boot ROM (IPL) | `bios` loader stub (user-supplied only) |
| `0x00100000–0x0017FFFF` | 128 B mirrored | SMPC registers | `smpc` stub |
| `0x00180000–0x001FFFFF` | 32 KiB | Backup RAM | `backup` stub |
| `0x00200000–0x002FFFFF` | 1 MiB | WRAM-L | `bus` storage |
| `0x05800000–0x058FFFFF` | regs | CD block (A-Bus CS2; `0x25890000` cache-through) | `cd_block` stub |
| `0x05A00000–0x05AFFFFF` | 512 KiB | Sound RAM (MC68EC000 + SCSP) | `bus` storage |
| `0x05B00000–0x05BFFFFF` | 4 KiB mirrored | SCSP registers | `scsp` stub |
| `0x05C00000–0x05C7FFFF` | 512 KiB | VDP1 VRAM | `bus` storage |
| `0x05C80000–0x05CFFFFF` | 256 KiB draw window | VDP1 framebuffer | `bus` storage |
| `0x05D00000–0x05D7FFFF` | 24 B | VDP1 registers | `vdp1` stub |
| `0x05E00000–0x05EFFFFF` | 512 KiB populated | VDP2 VRAM | `bus` storage |
| `0x05F00000–0x05F7FFFF` | 4 KiB | VDP2 CRAM | `bus` storage |
| `0x05F80000–0x05FBFFFF` | 512 B | VDP2 registers | `vdp2` stub |
| `0x05FE0000–0x05FEFFFF` | 256 B | SCU registers | `scu` stub |
| `0x06000000–0x07FFFFFF` | 1 MiB mirrored ×32 | WRAM-H | `bus` storage |

Implementation notes (see `src/runtime/types.hpp` and `bus.cpp`):

- **Address canonicalisation.** The SH-2 uses bits 31–29 for cache behaviour, not device selection. The bus
  normalises device addresses with `addr & 0x07FFFFFF`. Cache-through vs. cached *semantics* per CPU
  (4 KiB non-coherent caches) are `TODO(M1)`; ignoring cache coherency is a known source of dual-CPU
  handshake bugs.
- **Clocks.** NTSC master clock is 53.693175 MHz; the SH-2s run at 26.8741 MHz in 320-dot mode and
  28.63636 MHz in 352-dot mode. `SMPC CKCHG320/CKCHG352` re-clock CPUs and video, so the scheduler must not
  hardcode one frequency (`TODO(M1)`).
- **Bus width.** The B-Bus (VDP1, VDP2, SCSP) is 16-bit; longword accesses split into two cycles. Cycle
  accuracy is a Tier-B concern (see roadmap, M3).
- **Endianness.** SH-2 and MC68000 are big-endian on Saturn. Helper functions in `types.hpp` make all bus
  accesses explicitly big-endian.

VDP1/VDP2/SCSP/CD-block register semantics, DMA, timers, SCU DSP and the CD block command protocol are M1–M3
work. Stubs only store register bytes so the bus behaves predictably during integration.

## 3. Static recompilation pipeline

```
 disc dump ──► tools/disc ──► ISO files, manifests, module inventory
                                   │
 runtime boot (M1) ──► fallback log (pc, cpu, hits) ──► blockdb.py
                                   │                         │
                                   ▼                         ▼
                         hot basic blocks  ◄──────  SH-2 disassembler / CFG
                                   │
                           lifter + C++ emitter (M2)
                                   │
                    src/recomp/generated/blocks_gen.cpp
                                   │
             runtime dispatcher:  AOT block ──► equivalence check vs. interpreter
                                   │
                         frame state hashes vs. oracle trace (Ymir/Mednafen)
```

- **SH-2 code location.** On Saturn, game code is loaded from CD into RAM per module, so the block table is keyed
  by physical PC *and* associated with the loaded module identity (tracked when the CD block DMA/load path is
  understood). The M2 block DB (`tools/recomp/blockdb.py`, SQLite) stores block boundaries, lift status,
  verification status, hit counts and edges.
- **Code ABI.** `src/runtime/recomp.hpp` defines `BlockFn = void (*)(Sh2&, Bus&)` and a self-registering
  `BlockRegistry`. Generated files live in `src/recomp/generated/` (gitignored outputs; only templates and docs
  are tracked) and register with `WACH_REGISTER_BLOCK`. The interpreter fallback records misses by
  `(cpu, canonical_pc)`. Blocks must preserve delay-slot semantics (SH-2 has a branch delay slot) and
  PC-relative loads inside delay slots resolve against the branch PC — the interpreter defines these semantics
  first; the lifter only mirrors them.
- **Second target: MC68EC000 sound CPU.** The SCSP works with a 68EC000 running the game's sound driver from
  sound RAM. Whether *Wachenröder* uses it, and what `SOUND.HED` / `*.BIN` contain, is `TODO(re)`. The runtime
  reserves `m68k.hpp` for this; it is a separate, smaller recompilation target (M3).
- **Verification tiers** (from the roadmap):
  - block equivalence: AOT output vs. interpreter state (registers, flags, memory writes) on test vectors;
  - trace equivalence: same scripted inputs produce the same ordered block trace;
  - frame equivalence: state hash (CPUs, WRAM, VRAM, devices) at fixed frame numbers equals the oracle trace.

## 4. Runtime modules

| Module | Files | Responsibility | Milestone |
|---|---|---|---|
| Bus | `bus.hpp/.cpp`, `device.hpp`, `types.hpp` | address normalisation, RAM/VRAM/sound-RAM storage, MMIO dispatch | M0 storage, M1 access rules |
| SH-2 | `sh2.hpp/.cpp` | CPU state, interrupt acceptance, interpreter/step, block dispatch | M1 full interpreter |
| Recomp ABI | `recomp.hpp/.cpp` | block registry, fallback counters, JSONL export for `blockdb.py` | M0 API, M2 emitted code |
| SCU | `scu.hpp/.cpp` | interrupt controller, 3 DMA channels, DSP, timers | M1 interrupts/timers, M2 DMA, M3 DSP |
| SMPC | `smpc.hpp/.cpp` | reset/clock, slave enable, RTC, INTBACK controller data | M1 minimal boot, M3 input |
| CD block | `cd_block.hpp/.cpp` | command interface over the disc abstraction (CUE/BIN/CHD via host layer), filter/selector/partition | M1 command subset, M2 data loads |
| VDP1 | `vdp1.hpp/.cpp` | command-list rasteriser, framebuffers | M3 (skeleton M0) |
| VDP2 | `vdp2.hpp/.cpp` | tile/bitmap planes, CRAM, priority/blending, video timing | M3 (skeleton M0) |
| SCSP + MC68EC000 | `scsp.hpp/.cpp`, `m68k.hpp/.cpp` | 32 slots, sound RAM, DSP effects, sound CPU | M3 |
| CD-DA | `cdda.hpp/.cpp` | Redbook audio tracks (2–5 on both dumps) | M3 |
| Backup RAM | `backup.hpp/.cpp` | 32 KiB battery-backed RAM + save file mapping | M3 |
| BIOS | `bios.hpp/.cpp` | optional 512 KiB user IPL loader; clean-room HLE boot | M1 |
| System | `system.hpp/.cpp` | owns everything, reset, frame scheduler, deterministic hashing | M0 skeleton |
| Trace/verify | `verify.hpp` | FNV-1a state hashes, JSONL checkpoints | M2 |

`src/runtime/verify.hpp` defines a stable hash helper and checkpoint format so the eventual oracle harness
(`tools/recomp/verify_trace.py`) and the runtime agree on a simple line-oriented JSONL format.

## 5. Platform, video, audio

- **`Platform` interface** (`src/platform/platform.hpp`): `init`, `shutdown`, `poll(InputState&)`,
  `present(FrameBuffer&)`, `push_audio(span)`, `now_ms()`. `FrameBuffer` is ARGB8888, matching
  `SDL_PIXELFORMAT_ARGB8888` on little-endian hosts.
- **SDL3 backend** (`sdl3_platform.cpp`): window + streaming texture + push-mode `SDL_AudioStream`; graceful
  fallback to video-only if audio device creation fails. Built only when `find_package(SDL3 CONFIG)` succeeds.
- **Null backend** (`null_platform.cpp`): headless, optionally converts the last presented frame to a PPM
  (`--screenshot` future option), quits after a configured number of frames. Used for CI and tooling.
- **Rendering plan (M3):** software reference renderer first (correctness, deterministic screenshots), then an
  SDL3 GPU backend targeting Vulkan/D3D12/Metal via SDL_GPU for hi-res/upscaling. Faithful 1:1 output is the
  default; filtering defaults to nearest.
- **Audio plan (M3):** SCSP renders 44.1 kHz stereo into `audio::Mixer`; CD-DA is mixed on the same path;
  `Platform::push_audio` resamples only if the device demands it (SDL3 audio streams convert automatically).

## 6. Localization architecture

Localization is split between offline tooling (`tools/i18n`) and a small runtime reader (`src/i18n`):

- **Source of truth:** external UTF-8 JSON tables with `schema: "wach.stringtable/1"`. Each entry carries the
  original Japanese, an optional English reference (fan translation, read-only), the pt-BR target and layout
  metadata (`max_width`, `max_lines`, `control_codes`, `status`). Split by scene/module via `context` and id
  prefixes; tables can be merged or fanned out per module without schema changes.
- **Runtime:** `StringTable` loads the JSON via the bundled `json_mini` parser; `LocaleManager` implements
  fallback (`pt-BR` → `en-US` → `ja-JP`, configurable). Text layout (`text_layout.cpp`) implements real greedy
  word-wrap with explicit newlines, CJK break opportunities, alignment (left/center/right) and box-overflow
  detection using injected glyph metrics.
- **Fonts:** the original font encoding, glyph dimensions and textbox geometry are `TODO(re)`. Until then the
  runtime uses a monospace placeholder metric and the tooling validates against column widths. The final
  font layer will support two modes: original 1bpp/4bpp glyphs extended with pt-BR diacritics, or an opt-in
  high-resolution atlas/TTF (e.g. SDL3_ttf) that must pass `pt_br_required_glyphs()` coverage and the same
  layout validator.
- **Injection:** the original game decompresses its scripts into RAM; the runtime hooks the text pointer and
  substitutes a localized string of equal or validated width, handling control codes and explicit line
  breaks. Hook addresses are `TODO(re)` and will be recorded in `docs/re-notes.md` with evidence.
- **Safety:** shipping builds never include `original_jp` or `ref_en` text unless the user's own baseline allows
  it; released localization tables will be filtered to `target_pt_br` + layout metadata. See
  [localization.md](localization.md) for the full workflow.

## 7. Disc abstraction and tooling

- Python `tools/wachlib` provides:
  - `cue.py` — CUE parsing and 2352/2048 sector extraction (Track 1 MODE1/2352 + audio tracks with pregaps);
  - `chd.py` — pure-Python CHD v5 reader for CD images: Huffman+RLE map decoding, `cdlz` (LZMA) and `cdzl`
    (zlib) codecs, `cdfl` (FLAC) via optional external `ffmpeg`. It extracts user data (offset 16..2064 of
    each 2352-byte MODE1 sector); ECC and 96-byte subcode channels are not regenerated;
  - `iso9660.py`, `ipbin.py` — filesystem and IP.BIN parsing;
  - `disc.py` — unified disc source (CUE/BIN, CHD, raw ISO);
  - `discdiff.py` — streaming file-level comparison of two discs;
  - `stringtable.py` — schema/wrap/placeholder/glossary validation and progress statistics.
- The C++ runtime will need the same capabilities in-process. For M1, `cd_block` will take preloaded sector
  access through a `DiscImage` interface; the initial implementation can read `.cue`/`.bin` directly and CHD
  via a small vendored C reader (libchdr) or a documented conversion step (user runs `chdman extractcd`
  themselves). Decision deferred to M1 (`TODO(re)`).

## 8. Determinism and testing

- Single-threaded cooperative scheduler first (master SH-2, slave SH-2, MC68EC000, devices advanced by cycle
  budget). Parallelisation, if ever added, must not change observable order.
- Every subsystem gets deterministic unit tests under `tests/` (to be added alongside M1 code) and golden
  state hashes at frame boundaries.
- Python tooling is tested with stdlib `unittest` (`tools/tests`) against synthetic discs and fixtures, so the
  test suite never requires game assets.
