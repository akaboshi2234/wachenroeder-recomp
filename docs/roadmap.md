# Roadmap (M0–M4)

Each milestone lists deliverables, exit criteria, and explicit non-goals. Unknowns are tracked in
[re-notes.md](re-notes.md) and `data/formats.json`. Milestones are sequential for the core runtime, but
tooling/i18n work can proceed in parallel once its inputs exist.

---

## M0 — Bootstrap and RE foundation (done)

**Goal:** make the workspace reproducible, inspect the discs, lock the architecture and localization
contract, and verify the tooling before writing emulator code.

Deliverables (all present in this repository):

- [x] C++20 CMake/Ninja project with optional SDL3 backend and always-available headless `NullPlatform`.
- [x] `game.cfg` (observed disc facts + `TODO(re)`) and `config.toml` (faithful defaults, opt-in enhancements).
- [x] Runtime skeletons: bus, dual SH-2, SCU, SMPC, CD block, VDP1, VDP2, SCSP, MC68EC000, CD-DA, backup RAM,
      user BIOS loader, system scheduler, recomp block registry with fallback counters, state hash helpers.
- [x] Platform layer: `Platform` interface, SDL3 backend, null backend, filesystem helpers.
- [x] i18n layer: UTF-8 utilities, JSON mini-parser, string table loader, locale fallback, word-wrap/alignment
      layout, font metrics interfaces and pt-BR glyph coverage list.
- [x] Python `tools/wachlib`: CUE parser, IP.BIN parser, ISO9660 reader, pure-Python CHD v5 reader
      (`cdlz`/`cdzl`/`cdfl`), unified disc source, streaming file-level disc diff, string-table validator
      library.
- [x] CLI tools: `inspect_disc.py`, `extract_files.py`, `compare_discs.py`; `validate_strings.py`,
      `progress_report.py`, `crossref.py`, `extract_reference.py`; `blockdb.py`, `sh2_disasm.py`,
      `verify_trace.py`, `discover.py`/`lift.py` stubs.
- [x] String tables (`strings/pt-BR.json`, `ja-JP`, `en-US`, demo), `glossary.json`, JSON schemas, docs
      (architecture, translation format, localization, RE notes, credits).
- [x] Python unit tests (`tools/tests`) that run without game assets.
- [x] C++ component self-tests (`tests/self_test.cpp`, CTest target `wach_selftest`) that run without game
      assets: parsers, i18n stack, locale fallback, recomp registry/JSONL, bus/devices, BIOS/backup RAM,
      framebuffer, mixer, filesystem.

Exit criteria:

- `inspect_disc.py` reports IP.BIN, tracks and ISO9660 for both the CHD and CUE/BIN dumps.
- `compare_discs.py` reproduces the 475-file comparison and the 170-changed-file classification.
- `validate_strings.py` passes the empty pt-BR table and the demo table, and rejects the negative test cases.
- `blockdb.py` init/import/stats works on a sample fallback log.
- C++ builds cleanly with CMake/Ninja and a C++20 compiler (verified in the scaffold environment with MSVC
  19.50 + Ninja, warnings-as-errors; SDL3 was absent so only the null backend was built),
  `ctest` passes `wach_selftest`, and `wach --headless --frames 3` exits 0.
- Every unknown is either absent or marked `TODO(re)`; no fabricated addresses or formats.

Non-goals: executing Saturn code, decoding PAC/PS, rendering, audio.

---

## M1 — Boot under interpreter fallback (in progress: runtime boots and renders title/prologue; recompiler prototype in progress)

**Goal:** execute the real disc boot path in the interpreter and produce evidence (fallback block log) for
the recompiler. Correctness over speed.

Workstreams:

1. **Disc layer in C++** (`cd_block` + host `DiscImage`): CUE/BIN first (MODE1/2352 user sectors, audio track
   table). CHD: either vendor libchdr or require user-side `chdman extractcd` to CUE/BIN for now. Evidence
   needed: which CD block commands the game issues in what order (`TODO(re)`: trace from `0;1`).
2. **BIOS path:** load a user-supplied 512 KiB IPL dump; implement the SH-2 reset vector fetch from the
   boot ROM and enough of the IPL's disc-read path via CD block registers. Clean-room HLE boot remains a stub;
   if feasible, implement an HLE that validates IP.BIN, reads `0;1` to `0x06004000` and jumps — clearly
   labelled, no Sega code.
3. **SH-2 interpreter** (`sh2.cpp`): complete SH-2 ISA including delay slots, T/M/Q bits, MAC saturation,
   exception handling, on-chip peripheral registers (INTC/FRT/DIVU/WDT/BSC minimal), interrupt priority vs.
   `SR.I3–I0`. Validate against a public SH-2 test suite and/or capstone-style disassembly cross-checks.
   Address canonicalisation + cache-through semantics at the bus level; non-coherent 4 KiB caches can start as
   "no cache, correct for cache-through, TODO for cached shared data" but must be tracked.
4. **Bus + minimal devices:** WRAM-L/H, BIOS, SMPC reset/clock/slave-enable, SCU interrupt controller + timers
   + DMA (needed by virtually every boot path), VDP2 minimal register state and V-blank/H-blank interrupt
   timing to drive the main loop, VDP1 end-of-draw interrupt as no-op. CD block command subset: init, drive
   status, read sectors with filter/partition behavior as needed by the boot trace.
5. **Dual CPU scheduler:** master SH-2 active, slave enabled by `SMPC SSHON` (`0x00000002`); cooperative
   cycle-budget stepping; FRT input-capture IPC (`MINIT`/`SINIT`) once evidence shows it is used.
6. **Framebuffer sink:** black/placeholder frames via software `FrameBuffer`; no real VDP rendering yet.
7. **Fallback logging:** every interpreted block records `(cpu, pc)` hits; `--fallback-log PATH` writes JSONL
   compatible with `tools/recomp/blockdb.py import-fallback`. Add a module-load marker whenever a disc file is
   read into RAM (for later module-aware keying; format `TODO(re)`).

Exit criteria:

- The master SH-2 reaches first user code at `0x06004000` from a user-supplied BIOS + disc dump and executes
  a full frame loop without unimplemented-opcode traps (with documented device stubs).
- Fallback log fills and imports into the block DB with zero malformed records.
- Deterministic: same inputs produce identical fallback logs across runs.
- No game asset is required to build or to run unit tests.

Risks: BIOS boot path complexity; SH-2 cache coherency; CD block protocol; clock switching at boot.
Mitigation: trace-first approach, boot with user BIOS, pin hardware behaviour against Mednafen/Yabause.

---

## M2 — Static recompilation and deterministic verification

**Goal:** lift hot blocks to readable C++20 and prove equivalence block-by-block and frame-by-frame.

Workstreams:

1. **SH-2 decoder/disassembler** (`tools/recomp/sh2_disasm.py`, growing from partial to full ISA):
   cross-validate every one of the 65,536 opcodes against an established decoder (e.g. capstone SH-2 mode)
   before the lifter trusts it. Disassembler must model delay slots and PC-relative addressing.
2. **Block discovery & CFG:** seed from fallback log + entry points from load events; static recursive descent
   with indirect-branch resolution via jump tables/traces; persist blocks and edges in the SQLite block DB
   (`blockdb.py`). Keys include CPU role and module identity. Unresolved indirect targets stay as dispatcher
   lookups.
3. **Lifter + C++ emitter** (`tools/recomp/lift.py`): emit readable functions against `Sh2` state with
   explicit delay-slot sequencing, flag computations, memory accesses via `Bus`, and fallback hook at block
   exits that are not statically resolved. Keep a human-readable mapping block → source PC. Output goes to
   `src/recomp/generated/` (gitignored), built as part of the game target.
4. **Runtime ABI hardening:** `BlockRegistry` lookup (fast path for hot PCs), dispatch-table swap on module
   load, code invalidation if self-modifying code is detected (`TODO(re)`: check whether Wachenröder writes
   code into RAM).
5. **Equivalence testing:** per-block differential test (AOT vs. interpreter on randomized register/memory
   states plus recorded states); record statuses in block DB.
6. **Oracle verification:** build an instance of the game in an oracle emulator (Ymir or Mednafen) with a
   deterministic input script, capture per-frame state hashes/checkpoints using a documented format
   (`tools/recomp/verify_trace.py`). Compare against runtime JSONL checkpoints
   (`src/runtime/verify.hpp`). Fix all mismatches before expanding coverage.
7. **Tooling:** `discover.py`, `lift.py`, `verify_trace.py` become functional; `blockdb.py report` prints
   coverage (blocks lifted/verified vs. fallback hits weighted).

Exit criteria:

- Boot through the first scenes using recompiled blocks for all executed hot paths (zero fallback on the
  verified script), with AOT/interpreter equivalence on every lifted block.
- Frame hashes match the oracle for a fixed scripted input sequence of at least N frames (N chosen once the
  boot path is stable), repeated twice with identical results.
- No guessed game addresses: every hook/entry is backed by trace evidence recorded in `docs/re-notes.md`.

Non-goals: full-speed gameplay, VDP rendering fidelity, audio, localization UI.

---

## M3 — Complete Saturn platform and playable port

**Goal:** playable, faithful Windows/Linux port from boot through gameplay, with audio, input, saves, and
opt-in enhancements.

Workstreams:

1. **VDP1 rasteriser:** command list parser (normal/scaled/distorted sprites, polygons, lines, clipping, local
   coordinates, jump/call/return, end bit), texture formats (4/8/16 bpp, colour bank, RGB, lookup), gouraud,
   half-transparency, half-brightness, shadow, mesh, end-of-draw interrupt timing.
2. **VDP2 compositor:** VRAM/CRAM access rules, NBG0–3, RBG0–1 (rotation tables), cell and bitmap formats,
   line scroll, priority/blending/windows, cycle-pattern timing (Tier B), interlace/resolution modes,
   V-blank/H-blank timing. Screen modes: 320/352/640/704 × 224/240/256 (interlaced 448/480/512).
3. **Video output:** software reference renderer first, golden-image tests; then SDL3 GPU backend
   (Vulkan/D3D12/Metal) for scaling/hi-res/widescreen. Nearest-neighbour default. Widescreen and hi-res
   enhancement toggles must be independently verifiable against faithful mode.
4. **Audio:** SCSP 32-slot PCM/FM, ADSR/LFO, timers/interrupts, 512 KiB sound RAM, MC68EC000 core (interpreter
   first, possibly AOT later) running the game's sound driver; routing through `audio::Mixer`; CD-DA for
   Tracks 2–5 with pregap handling. Sound driver format of `SOUND.HED`/`*.BIN` is `TODO(re)`.
5. **Input:** SMPC `INTBACK` peripheral data; keyboard + gamepad mapping via SDL3; digital pad and 3D control
   pad.
6. **Saves:** backup RAM persistence (32 KiB image in `paths.saves_dir`), save format mapping `TODO(re)`;
   optional save states (full deterministic state serialization) behind `[enhancements].save_states`.
7. **CD block completion:** full command subset observed in traces, double-speed timing, filter/selector,
   error responses that the game actually checks.
8. **Enhancements (opt-in only):** widescreen 16:9 (VDP2 scroll/plane width audit), hi-res scaling (2×/4×),
   texture filtering, fast-forward, skip FMV, font replacement, external languages. Each documented with
   known caveats and OFF by default.
9. **Build/release:** Windows and Linux CI, reproducible builds, launcher/front-end with "prepare game"
   (locate user dump, validate IP.BIN + hashes, detect existing translation reference), credits screen.

Exit criteria:

- Full game playable start-to-finish in automated smoke script (or at least to the first save point, then
  documented manual completion) with video, audio, input and saves on Windows and Linux.
- Golden-image regression suite for VDP1/VDP2 scenes; audio output non-silent on all 4 CD-DA tracks and
  SCSP BGM.
- Enhancements toggle matrix tested: faithful mode byte-identical to baseline screenshots.

---

## M4 — Localization (en-US loading + pt-BR) and release polish

**Goal:** original pt-BR localization integrated with safe layout and validated tables, plus optional runtime
loading of an external en-US table.

Workstreams:

1. **Reverse PAC/PS text containers & font format** (`TODO(re)`): identify compression, text encoding, glyph
   format, width tables, textbox geometry, control codes. Record in `data/formats.json`/`docs/re-notes.md`.
2. **Extraction tooling:** `tools/i18n/extract_reference.py` becomes a real decoder producing original
   Japanese and (separately, locally) fan-translation reference JSONL; `crossref.py` aligns entries and
   produces a to-translate backlog. `ref_en`/`original_jp` are never committed.
3. **String tables:** populate `strings/pt-BR.json` per scene/module with `max_width`/`max_lines`/control
   codes; translate and review; keep `glossary.json` updated (verify seed terms against the Japanese).
4. **Font pipeline:** either extend the original bitmap font with pt-BR diacritics (preferred faithful mode) or
   ship an opt-in high-resolution atlas/TTF (with license-compatible font, e.g. OFL). Validate
   `pt_br_required_glyphs()` coverage and accent positioning.
5. **Runtime text rendering & injection:** hook text pointers; render with `text_layout` using real glyph
   metrics; enforce wraplength; handle textboxes, menus, names, battle UI, FMV subtitles (if any), credits.
6. **Validation & QA:** `validate_strings.py` zero errors/warnings on final table; `progress_report.py` shows
   100% approved/skip; in-game screenshot checks for longest lines, menus, narrow boxes; pseudo-localization
   test with +30% length to find overflow hotspots.
7. **Release polish:** credits (references + fan-translation acknowledgement + contributors), documentation,
   reproducibility notes, issue templates, optional installers/portable zips. No assets in the repo or
   release artefacts; local-only build step composes game + tables.

Exit criteria:

- pt-BR full-game pass from clean install using a user-supplied dump; no text outside boxes, no missing
  glyphs, no untranslated strings except documented `skip` entries.
- Validator and progress report pass clean; glossary compliance verified across all entries.
- External en-US table loads via the same mechanism (for users who want the fan translation), with clear
  provenance and no redistribution.
- Faithful ja-JP mode still byte-identical in layout to the original.

---

## Cross-cutting engineering practices

- **Tests before features.** Every subsystem lands with deterministic tests; Python tooling stays stdlib-only.
- **Evidence-driven RE.** Addresses/hooks/format findings go into `docs/re-notes.md` with the tool/command
  that produced them. Unverified claims stay `TODO(re)`.
- **No asset leakage.** CI checks that no `.bin/.cue/.chd/.iso/.ACX/.PAC/.PS` or extracted text is tracked;
  release packaging never includes reference fields.
- **License hygiene.** Before M2 code generation is merged, choose a project license compatible with
  inspiration-only use of upstream GPL projects (no code copied) and document third-party licenses
  (e.g. libchdr BSD-3-Clause, SDL3 zlib, OFL font if used).
