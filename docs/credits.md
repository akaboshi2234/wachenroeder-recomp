# Credits and references

## Game

**Wachenröder** (ウォーヘンローダー) — Sega Saturn, Japan, 1998. Published by SEGA; developed by TNS (per
community records; verify exact credits). Serial `GS-9183`, version `V1.005`. All game content, characters,
music, and text are © their respective rights holders (SEGA / TNS and affiliates). This is an unofficial,
non-commercial fan preservation project, not affiliated with or endorsed by SEGA.

## Music

The game's music is stored as 92 CRI ADX streams inside `BGM.ACX` (51 main BGM streams
and 41 short cues) plus three Red Book CD-DA music tracks on the disc (tracks 3–5;
track 2 is the CD Warning message and is excluded, as are `VOICE.ACX`, `SE_ALL*.BIN`
and `SOUND.HED`). The launcher extracts them into the user's private `<data>/music/`
directory and plays them through SDL3; no music or derived audio is committed or
packaged. Details: `docs/music.md`.

Official/community sources used for titles and credits:

- [VGMdb — WACHENRÖDER (MJCA-00028)](https://vgmdb.net/album/4365): 54-track album list,
  Japanese titles, composer/arranger credits and notes (tracks 1, 52 and 53 by Ian
  McDonald; track 13 *Raw Dream* is an arrangement of J. S. Bach's Prelude No. 1 in C
  major, BWV 846; tracks 53–54 are marked bonus/unused).
- [VGMdb — Wachenröder game credits](https://vgmdb.net/product/9660) and
  [release 13135](https://vgmdb.net/release/13135): Main Theme composer Ian McDonald;
  BGM by Takayuki Negishi, Studio PJ (Kennosuke Suemura), T's MUSIC (Satoshi Miyashita,
  CHAMY). A per-track split among the BGM composers is not published.
- [Sega Retro — Wachenröder/Technical information](https://segaretro.org/Wachenr%C3%B6der/Technical_information):
  game-disc track list with per-track composer — track 3 *Blind Girl* (3:51), track 4
  *DAY DREAM* (2:42), track 5 *CATASTOROPHE* (2:36), composed by Ian McDonald; track 2
  *CD Warning message (special)* (0:14).
- Community gamerips (zophar.net and khinsider gamerip) were used only for spot
  audio/index cross-checks; they carry identifier-only names (`BGM_xx`) and no titles.

Confirmed vs pending per track is recorded in `manifest.json` and shown in the UI: CD-DA
tracks 3–5 have official titles/composer Ian McDonald; BGM `0x00`–`0x31` use album titles
matched by order/duration (the official sources publish no per-stream map) with the
official collective BGM credit; `BGM 0x32` (3:49, no matching album track or CD-DA
audio), the 41 short cues, and the album's unused track 54 cannot be per-track confirmed
and are kept identifier-only/uncredited or documented as pending.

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
