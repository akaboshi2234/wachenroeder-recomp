# Credits and references

## Game

**Wachenröder** (ウォーヘンローダー) — Sega Saturn, Japan, 1998. Published by SEGA; developed by TNS (per
community records; verify exact credits). Serial `GS-9183`, version `V1.005`. All game content, characters,
music, and text are © their respective rights holders (SEGA / TNS and affiliates). This is an unofficial,
non-commercial fan preservation project, not affiliated with or endorsed by SEGA.

## Fan translation reference

The workspace reference disc `Wachenroder - t148/` is a community English fan-translated disc image labelled
**t148**. Community release coverage attributes the English patch to **Pale Abyss** (AI/machine-assisted
translation; v1.45 reported around October 2026, with later `t147`/`t148` builds). **Attribution must be
re-verified against the translator's own release notes before publication.** The translation is used only as
a local, read-only reference for cross-checking; no text from it is shipped, committed or relicensed here.
No patches or assets from the community translation (including any Knight0fDragon beta material, which is
not part of this build) were used as inputs.

## Reference projects (architecture and study only; no code copied)

| Project | Role in this project | Upstream license |
|---|---|---|
| [tmcleroy/satrecomp](https://github.com/tmcleroy/satrecomp) | Toolkit/game-repo split, `game.cfg`, interpreter fallback + block DB, deterministic verification against emulator oracle, readable rewrites | GPL-3.0-only |
| [sonsegajp/SaturnRecomp](https://github.com/sonsegajp/SaturnRecomp) | Saturn hardware reference notes (`docs/HARDWARE.md`: clocks, memory map, SCU/VDP/SMPC/CD/SCSP summaries, IP.BIN layout) | see upstream |
| [vs-sr-dev/saturnkit](https://github.com/vs-sr-dev/saturnkit) | Saturn runtime/build layout reference | see upstream |
| [mattkuhnQAAI/sfiii-native](https://github.com/mattkuhnQAAI/sfiii-native) | SRPG port launcher, save handling, widescreen and translation-profile ideas (and *Shining Force III* translation profile concepts); **not** an engine match for Wachenröder | MIT |
| [tmcleroy/fighting-vipers-recomp](https://github.com/tmcleroy/fighting-vipers-recomp) | Recompilation workflow reference | see upstream |
| [tmcleroy/fighters-megamix-recomp](https://github.com/tmcleroy/fighters-megamix-recomp) | Recompilation workflow reference | see upstream |
| [vs-sr-dev/pc-xjapan](https://github.com/vs-sr-dev/pc-xjapan) | Recompilation workflow reference | see upstream |
| [goodshepherd23/Baroque-SaturnRecomp](https://github.com/goodshepherd23/Baroque-SaturnRecomp) | Recompilation workflow reference | see upstream |

Those projects' licenses govern their own code. This repository contains only original scaffold code; if any
code is later adapted from a GPL project, the project must adopt a compatible license and record it.

## Hardware documentation and emulator references

- Sega Saturn official manuals: Overview Manual, VDP1 User's Manual (ST-013-R3), VDP2 User's Manual
  (ST-058-R2), SCU User's Manual (3rd ed.), SMPC User's Manual, SCSP User's Manual.
- Yabause wiki/hardware notes, Yabause/Kronos source, Mednafen / Beetle Saturn, Ymir, Charles MacDonald's
  *Sega Saturn hardware notes*, Copetti's *Sega Saturn Architecture*, Jo Engine register header.
- MAME (`src/lib/util/chd.cpp`, `chdcodec.cpp`, `huffman.cpp`) — CHD v5 container/map/codec reference
  (BSD-3-Clause). `tools/wachlib/chd.py` is an independent pure-Python implementation written for this project;
  `cdfl` hunks are decoded through an external `ffmpeg` executable.
- Correctness oracle (planned, M2): Ymir and/or Mednafen; traces/screenshots generated locally, never
  redistributed.

## Tools and libraries

- SDL3 (zlib license) — optional windowing/input/audio/GPU backend.
- Dear ImGui 1.92.5 (MIT license, `third_party/imgui/LICENSE.txt`) with its SDL3 +
  SDL_Renderer3 backends — renders the graphical launcher (`src/app/launcher_ui.cpp`).
  Only built when SDL3 is found.
- Python standard library only for tooling (`lzma`, `zlib`, `hashlib`, `struct`, `json`, `unicodedata`, …).
- Optional: `ffmpeg` (LGPL/GPL depending on build) or `imageio-ffmpeg` wheel solely to decode FLAC sub-hunks
  of CHD CD images in Python tooling.

## Project contributors

- Project design, scaffold, disc inspection and localization tooling: contributors of this repository
  (add names here as the project grows).
