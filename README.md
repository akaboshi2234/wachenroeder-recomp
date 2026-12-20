# Wachenröder Recomp

A static recompilation and preservation project for **Wachenröder** (Sega Saturn, 1998, SEGA / TNS, serial **GS-9183**, NTSC-J).

- **Language / toolchain:** C++20, CMake ≥ 3.24 + Ninja, Python 3.10+ tooling, optional SDL3 front-end.
- **Status:** **v0.0.1 — M1 bring-up preview.** The clean-room HLE IPL work area boots the user's disc
  through the dual SH-2 interpreter and the CD block/GFS protocol; the VDP1 rasteriser and VDP2 compositor
  render the title screen (NBG0–NBG3 tile/bitmap planes, priority resolution, windows, VDP1 sprite overlay),
  SMPC `INTBACK` reports a standard digital pad, and the 68EC000 runs the `SOUND.HED` driver. A first
  static-recompilation pipeline (`tools/recomp/discover.py`, `lift.py`) emits local C++ blocks from the
  user's own `0;1` image for the budget-aware AOT dispatcher; per-instruction equivalence verification,
  audio synthesis, launcher automation and localization integration remain in progress. No game assets are
  included.
- **Faithfulness first.** Visual/audio enhancements and extra languages are opt-in and off by default.

> [!IMPORTANT]
> **Bring Your Own Assets (BYOA).** This repository contains **no** BIOS ROMs, disc images, extracted
> executables, audio tracks, fonts, game text, or other copyrighted game assets. You must supply your own
> legally obtained dump of *Wachenröder*. Tools read that dump locally and write output only to paths you
> choose. Never commit dumps or extracted assets — `.gitignore` blocks the common patterns.

---

## 1. What was found in the workspace (Step 1 inspection)

The workspace (parent directory of this repo) contained two user-supplied artifacts. They were inspected
read-only; nothing was modified.

| Artifact | What it is | Key facts |
|---|---|---|
| `Wachenroeder (Japan).chd` | Original Japanese disc, CHD v5 (CD) | 5 tracks (1 × MODE1/RAW + 4 × AUDIO), 231,644 frames, hunk 19,584 B, unit 2,448 B, codecs `cdlz`/`cdzl`/`cdfl`; IP.BIN product `GS-9183`, version `V1.005`, date `19980701`, title `WACHENRODER` |
| `Wachenroder - t148/` | **Pre-patched English fan translation, labelled t148** (`Track 1..5.bin` + `.cue`) | Full BIN/CUE disc image, **not** a patch file. Data track is 189,340 sectors (+3 vs. original, same +3 in PVD volume size); Tracks 2–5 are audio with INDEX 00 pregaps |

**Translation format:** there is **no IPS/BPS/PPF patch and no extracted script**. The fan translation is a
complete rebuilt disc. Both discs have the same 475 ISO9660 root entries (471 data files + 4 `CDDA*`
audio-area placeholders that point into the audio tracks and are never read or hashed as data):

- **301 data files are byte-identical** (213 of them only relocated; 88 unchanged in place).
- **170 data files changed content**: the boot executable `0;1` and `BACKUP.PAC` were modified in place, and
  168 data files (165 resized + relocated, 3 relocated with the same size: `FINBG.PS`, `OP_02.PS`,
  `ROLL_BG.PAC`) were rebuilt. By family: 61 `EVTTK*.PAC` (event talk scripts), 31 `MM*.PS`, 30 `RAND*.PAC`,
  14 `WB_*.PAC`, 10 `INTR_*.PS`, 9 `SENG*.PAC`, and 13 other menu/system/font archives (`ASCII.PAC`,
  `OPMES.PAC`, `TITLE.PAC`, `PSEL.PAC`, `STDAT.PAC`, `SHOPDATA.PAC`, `TACTEVT.PAC`, `VTKALL.PAC`,
  `ROLL_BG.PAC`, `TITLEBG.PAC`, `BUP_DATA.PAC`, `FINBG.PS`, `OP_02.PS`). All 18 FMV `.CAK` files, both `.ACX`
  audio archives, `SOUND.HED`, the `.BIN` sound archives, and the Japanese `.TXT` files are untouched.
- `0;1` has 1,210 differing bytes in mostly small ranges (translation hook/font/text patches); the compressed
  archives were rebuilt with small size deltas (all changed files together: 8,971,602 → 8,946,895 bytes).
- PAC/PS archives begin with a big-endian count + 32-bit offset table followed by compressed sub-blocks; the
  **sub-block compression is unidentified** (`TODO(re)`), and no plaintext English script is present.

Full details, method, and caveats: [`docs/translation-format.md`](docs/translation-format.md).
The t148 disc is treated strictly as a **read-only external reference** for cross-checking our own
localization; its text is never copied into this repository.

---

## 2. Architecture (Step 2)

The design follows the toolkit/game split proven by the reference projects in [`docs/credits.md`](docs/credits.md):
a portable runtime plus a game-specific recompilation database, with an interpreter fallback that keeps the
machine runnable from day one.

```
  user disc (CUE/BIN or CHD) ──► Python disc tools ──► manifests, file diffs, RE notes
                                                          │
  C++ runtime                                                ▼
  ┌──────────────────────────────────────────────────────────────────────────┐
  │ app / front-end        config, launcher, locale selection               │
  ├──────────────────────────────────────────────────────────────────────────┤
  │ game layer             game.cfg profile, opt-in hooks/patches           │
  ├──────────────────────────────────────────────────────────────────────────┤
  │ recomp dispatcher      AOT block table (C++) + interpreter fallback      │
  │                        (block hits counted → tools/recomp/blockdb.py)   │
  ├──────────────────────────────────────────────────────────────────────────┤
  │ Saturn machine         dual SH-2, bus, SCU, SMPC, CD block, VDP1/VDP2,  │
  │                        SCSP + MC68EC000, CD-DA, backup RAM, BIOS loader │
  ├───────────────────────────────┬──────────────────────────────────────────┤
  │ video/audio                   │ i18n (C++20)                             │
  │ software framebuffer, mixer,  │ UTF-8, JSON string tables, word-wrap,    │
  │ VDP1/VDP2 sinks (M3)          │ alignment, box overflow, font metrics    │
  ├───────────────────────────────┴──────────────────────────────────────────┤
  │ platform layer         Platform interface → SDL3 (Win/Linux/macOS)       │
  │                        or NullPlatform (headless / CI)                   │
  └──────────────────────────────────────────────────────────────────────────┘
  tools/  disc/  recomp/  i18n/  → block DB, verification traces, pt-BR/glossary validation
```

Key engineering rules (elaborated in [`docs/architecture.md`](docs/architecture.md)):

1. **BYOA end to end.** No game bytes in git. The runtime takes paths from `config.toml` / CLI.
2. **Deterministic core, portable platform layer.** All Saturn logic is platform-neutral C++20; SDL3 is an
   optional backend and a null backend always builds. Renderer targets: software reference first, then
   SDL3 GPU (Vulkan/D3D12/Metal) in M3.
3. **Static recompilation with interpreter fallback.** Every block not yet lifted runs in the interpreter and
   is counted; hot blocks feed `tools/recomp/blockdb.py` to prioritise M2 work. Generated code calls the same
   runtime ABI (`src/runtime/recomp.hpp`), so lifted code can be verified block-by-block against the interpreter
   and against an external oracle trace (Ymir / Mednafen).
4. **No invented facts.** Hardware register bases come from public Sega documentation and community
   references (see `docs/credits.md`). Every game-specific address, format, or offset that is not yet known is
   marked `TODO(re)`.
5. **Enhancements are additive and opt-in.** Widescreen, hi-res, filtering, save states, font replacement and
   additional languages all sit behind `[enhancements]` / `[localization]` switches, default off.
6. **Localization is data, not code.** External UTF-8 JSON tables per locale (split per scene/module via
   `context`/id prefixes or separate files), validated by Python tooling and loaded by the same schema in C++.

### Milestones

| Milestone | Goal | Exit criteria |
|---|---|---|
| **M0 — Bootstrap & RE foundation** *(current scaffold)* | Repo, build system, config, disc inspector, diff/cross-reference tooling, localization validator, runtime skeletons, RE registry | Python tooling runs against the user's dumps; headless C++ skeleton builds with/without SDL3; all unknowns listed as `TODO(re)` |
| **M1 — Boot under interpreter fallback** | Disc loader, BIOS loader (user dump; HLE boot stub), SH-2 interpreter, bus, SCU/SMPC/CD block minimal command path, framebuffer sink; fallback block logging | Master SH-2 reaches first user code at `0x06004000` (IP.BIN first-read address) and produces a first frame; hot-block log importable into `blockdb.py` |
| **M2 — Static recompilation & deterministic verification** | SH-2 disassembler/lifter/emitter, block DB pipeline, recompiled block ABI, per-block equivalence vs. interpreter, frame-hash comparison vs. oracle trace; continue in M1 style through the whole boot/module load path | Boot + first scenes run from recompiled blocks with zero fallbacks on covered paths; hashes match oracle for a fixed scripted input sequence |
| **M3 — Full Saturn platform** | VDP1 rasteriser, VDP2 compositor, SCSP + MC68EC000 sound, CD-DA, backup RAM, controller (digital + 3D pad), SDL3 GPU renderer, save states, optional enhancements | Playable from boot through gameplay on Windows + Linux with audio and saves; enhancement switches independently toggleable |
| **M4 — Localization & release polish** | Reverse PAC/PS text containers and font/control-code format; external en-US reference loading; pt-BR tables, glossary enforcement, font atlas with full diacritics, layout-safe injection, full-game validation/progress reporting | Validated pt-BR table for all scenes, no overflow/placeholder/control-code errors, no text outside boxes; reproducible release builds + credits |

Details and task breakdown: [`docs/roadmap.md`](docs/roadmap.md).

---

## 3. Repository layout

```
wachenroeder-recomp/
├── CMakeLists.txt, CMakePresets.json      C++20 build (Ninja, optional SDL3, null backend always)
├── game.cfg                               per-game declaration (observed disc facts + TODO(re))
├── config.toml                            runtime/user options; enhancements off by default
├── glossary.json                          proper nouns, setting terms, intentional German terms
├── strings/                               external UTF-8 string tables (ja-JP, en-US, pt-BR) + example
├── schemas/                               JSON Schemas for string tables and glossary
├── docs/                                  architecture, roadmap, localization, RE notes, credits
├── data/
│   ├── formats.json                       machine-readable RE format registry (status: unknown/partial)
│   └── blocks/.gitkeep                    generated block DBs live here (gitignored)
├── src/
│   ├── main.cpp                           CLI entry point
│   ├── app/                               config loading (toml_lite), app lifecycle
│   ├── runtime/                           Saturn machine: bus, SH-2, SCU, SMPC, CD, VDP1/2, SCSP, 68k, ...
│   ├── recomp/                            recompiler docs + generated code directory
│   ├── video/                             FrameBuffer, VideoSink, software renderer
│   ├── audio/                             mixer (SCSP + CD-DA)
│   ├── i18n/                              UTF-8, JSON tables, text layout, font metrics, locale
│   ├── platform/                          Platform interface, SDL3 backend, null backend, fs
│   └── game/                              Wachenröder profile + opt-in patch hooks
├── tools/
│   ├── wachlib/                           shared Python library (cue, iso9660, chd v5, ip.bin, diff, strings)
│   ├── disc/                              inspect_disc.py, extract_files.py, compare_discs.py
│   ├── i18n/                              validate_strings.py, progress_report.py, crossref.py, extract_reference.py
│   ├── recomp/                            blockdb.py, sh2_disasm.py, verify_trace.py, discover.py, lift.py
│   └── tests/                             stdlib unittest suite for the tooling
├── tests/self_test.cpp                    C++ component self-tests (CTest target wach_selftest; no game assets needed)
└── upstream-reference/                    (not present; reference repos are external, see credits)
```

---

## 4. Quick start (Python tooling)

Requires Python ≥ 3.10, standard library only. For `.chd` input, decoding the single FLAC hunk in Track 1
(`cdfl`) needs an `ffmpeg` binary on `PATH`, via `WACH_FFMPEG=/path/to/ffmpeg`, or from the optional
`imageio-ffmpeg` package (`pip install imageio-ffmpeg`). CUE/BIN input needs no extra tools.

```bash
# Inspect a dump (IP.BIN, tracks, ISO9660, optional manifest JSON)
python tools/disc/inspect_disc.py --disc "path/to/Wachenroder - t148.cue" --list
python tools/disc/inspect_disc.py --disc "path/to/Wachenroeder (Japan).chd" --json manifest.json

# Extract selected files from your own dump (keep the output directory out of git)
python tools/disc/extract_files.py --disc "path/to/Track.cue" --out ./extracted --name "0;1" --name "EVTTK01.PAC;1"

# Compare original vs. translated discs (file-level classification + report)
python tools/disc/compare_discs.py \
    --original "path/to/Wachenroeder (Japan).chd" \
    --translated "path/to/Wachenroder - t148.cue" \
    --markdown reference/disc-diff.md --json reference/disc-diff.json

# Validate pt-BR strings and glossary (placeholders, control codes, wrapping, overflow, diacritics)
python tools/i18n/validate_strings.py strings/pt-BR.json strings/examples/demo.pt-BR.json --glossary glossary.json
python tools/i18n/progress_report.py strings/pt-BR.json --glossary glossary.json --markdown

# Cross-reference table entries with extracted reference corpora (plain text / JSONL)
python tools/i18n/extract_reference.py --disc "path/to/Track.cue" --out reference/corpus.jsonl
python tools/i18n/crossref.py --table strings/examples/demo.pt-BR.json --fan-corpus reference/corpus.jsonl

# Recomp tooling
python tools/recomp/blockdb.py init
python tools/recomp/blockdb.py import-fallback logs/fallback.jsonl
python tools/recomp/blockdb.py stats
python tools/recomp/sh2_disasm.py --binary extracted/0.bin --base 0x06004000 --count 16

# Tests
python -m unittest discover -s tools/tests -v
```

## 5. Quick start (C++ build)

Requires CMake ≥ 3.24, Ninja, and a C++20 compiler (MSVC 2022, clang-cl, GCC 12+, or Clang 15+). SDL3 is
optional; without it the build produces only the headless `NullPlatform` backend. A verified Linux
walkthrough (toolchain, SDL3 3.4 notes, Track 1 cooking, headless screenshot) is in
[`docs/setup-linux.md`](docs/setup-linux.md).

```bash
cmake --preset windows-release        # or linux-release; add -DWACH_ENABLE_SDL3=OFF to skip SDL3 detection
cmake --build --preset windows-release
ctest --test-dir build/windows-release --output-on-failure   # C++ component self-tests (wach_selftest)
./build/windows-release/wach --headless --frames 3 --config config.toml
./build/windows-release/wach --print-config --config config.toml
```

Without a disc the executable validates the configuration, loads the selected external string table, runs N
stub frames and prints fallback-block counters. With a user-supplied disc image (--disc), the M1 runtime
boots the machine via the clean-room HLE IPL work area and runs real Saturn code; --frames N limits the
number of 60 Hz frames, --fallback-log PATH exports non-recompiled basic blocks as JSONL, --trace-out
writes deterministic per-frame checkpoints and --screenshot saves the last frame. WACH_BUILD_TESTS=ON (the
default) builds 	ests/self_test.cpp, which needs no game dumps or BIOS and covers the TOML/JSON parsers,
string tables, text layout, locale fallback, recomp registry/JSONL writer, bus/devices, BIOS/backup RAM, SH-2
interpreter, framebuffer, mixer and filesystem helpers.

Local recompilation prototype (BYOA; every output stays on your machine and is gitignored):

`ash
# 1. Cook Track 1 from your own dump, extract "0;1" locally, then run the interpreter while
#    logging executed blocks:
python tools/disc/cook_track1.py --disc "path/to/Wachenroeder (Japan).chd" --out cache/track1.iso
python tools/disc/extract_files.py --disc cache/track1.iso --out cache/extracted --name "0;1"
./build/windows-release/wach --headless --frames 380 --disc cache/track1.iso \
    --fallback-log cache/fallback.jsonl
# 2. Recover basic blocks and lower them to readable C++ (never committed):
python tools/recomp/discover.py --binary cache/extracted/0 --base 0x06004000 \
    --fallback-log cache/fallback.jsonl --out cache/blocks.json
python tools/recomp/lift.py --binary cache/extracted/0 --base 0x06004000 \
    --blocks cache/blocks.json --out-dir cache/gen
# 3. Reconfigure CMake with -DWACH_GENERATED_BLOCKS_DIR=<absolute cache/gen> and rebuild wach.
#    Or run the whole discover/lift/AOT-build/verify flow with tools/recomp/aot_pipeline.py.
```

> **Verification status of v0.0.1:** the Python suite (python -m unittest discover -s tools/tests) passes
> all 44 tests and the C++ self-tests pass (wach_selftest). Runtime + recompiler tooling build cleanly with
> MSVC 19.50 (BuildTools 18) + CMake + Ninja with /W4 /permissive- /utf-8 /WX; SDL3 was not present in the
> build environment, so only the headless NullPlatform backend was exercised. With the user's own Japanese
> CHD cooked locally to a temporary .iso, the interpreter boot path reaches the title screen and the
> Start-menu/prologue, and a first locally generated block set compiles and executes through the AOT
> dispatcher. On the boot/title 380-frame run, AOT and interpreter checkpoint traces match on all six
> state-hash fields (2,280 comparisons, 0 mismatches via `tools/recomp/aot_pipeline.py` +
> `verify_trace.py`). No BIOS, disc image, extracted executable, generated block source or other game asset
> is tracked by the repository.

---

## 6. Localization workflow (summary)

See [`docs/localization.md`](docs/localization.md) for the full schema and rules.

- **Files:** `strings/pt-BR.json` (and `ja-JP` / `en-US`) use `"schema": "wach.stringtable/1"` with a list of
  entries holding `id, context, speaker, original_jp, ref_en, target_pt_br, max_width, control_codes, status`
  plus optional `max_lines`, `preserve_linebreaks`, `notes`, `source_ref`.
- **Reference separation:** `original_jp` comes from your dump; `ref_en` records the English fan translation
  only as a **read-only cross-reference**; `target_pt_br` is our original translation. Neither reference
  string should be exported/shipped in releases.
- **Glossary:** `glossary.json` locks proper nouns (e.g. *Sledge*, *Wachenröder*), setting terms
  (*Steam Refine Gear*) and intentional German terms/quotes. Rules are `keep` (must appear verbatim in
  pt-BR, optionally italic) or `translate` (must use the preferred pt-BR term).
- **Validation:** UTF-8 NFC, mojibake detection, placeholder parity (`{NAME}`, `%s`, `%1$s`), declared control
  codes, explicit/implicit line breaks, greedy word-wrap against `max_width` and `max_lines` (columns or
  external glyph metrics), glossary compliance, and a warning-only diacritics linter for common missing
  accents (e.g. `nao` → `não`, `configuracao` → `configuração`).
- **Font coverage:** `src/i18n/encoding.cpp` exposes `pt_br_required_glyphs()` covering
  `á à â ã é ê í ó ô õ ú ç` and uppercase plus `ü`/`Ü` for German names, so an atlas/TTF can be checked
  before shipping.

---

## 7. Credits & references

Wachenröder is © SEGA / TNS. This is a non-commercial fan preservation project and is not affiliated with or
endorsed by SEGA. We do not distribute game assets, BIOS files, or the fan translation.

Reference projects studied for architecture and hardware documentation (no code copied):

- [tmcleroy/satrecomp](https://github.com/tmcleroy/satrecomp) — toolkit/game split, `game.cfg`, interpreter
  fallback and reference-vs-oracle verification model (GPL-3.0-only upstream).
- [sonsegajp/SaturnRecomp](https://github.com/sonsegajp/SaturnRecomp) — hardware reference notes (register map,
  clocks, SCU/VDP/SMPC/CD block summaries).
- [vs-sr-dev/saturnkit](https://github.com/vs-sr-dev/saturnkit) — Saturn runtime/build layout reference.
- [mattkuhnQAAI/sfiii-native](https://github.com/mattkuhnQAAI/sfiii-native) — SRPG port/launcher/widescreen
  and translation-profile reference (MIT upstream); **not** treated as the engine of this game.
- [tmcleroy/fighting-vipers-recomp](https://github.com/tmcleroy/fighting-vipers-recomp),
  [tmcleroy/fighters-megamix-recomp](https://github.com/tmcleroy/fighters-megamix-recomp),
  [vs-sr-dev/pc-xjapan](https://github.com/vs-sr-dev/pc-xjapan),
  [goodshepherd23/Baroque-SaturnRecomp](https://github.com/goodshepherd23/Baroque-SaturnRecomp) — recompilation
  workflow references.
- Hardware: official Sega Saturn manuals (VDP1 ST-013, VDP2 ST-058, SCU, SMPC, SCSP), Yabause wiki,
  Mednafen/Beetle Saturn, Ymir, Charles MacDonald's hardware notes, MAME's CHD v5 format/codec code (BSD-3-Clause)
  as reference for `tools/wachlib/chd.py`.

Fan translation: the workspace reference disc labelled **t148** is a community English fan translation
attributed in release coverage to **Pale Abyss** (verify attribution before publishing any credits; the text
appears machine-translated). It is not bundled, not relicensed, and used only as a local read-only reference.

Full references: [`docs/credits.md`](docs/credits.md).

## 8. License

No project license has been chosen yet (no `LICENSE` file). Until one is added, all rights are reserved by
the project authors; upstream reference projects retain their own licenses.
