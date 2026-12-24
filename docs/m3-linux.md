# Linux M3 — title to prologue

From the repository root after the Linux release build in `setup-linux.md`, with your own disc:

```sh
python3 tools/m3_replay.py --disc cache/track1.iso --frames 3100 --screenshot cache/prologue.ppm
python3 tools/m3_replay.py --disc cache/track1.iso --frames 3100 --screenshot cache/repeat.ppm
cmp cache/prologue.ppm cache/repeat.ppm
python3 tools/m3_replay.py --disc cache/track1.iso --frames 4050 --screenshot cache/street.ppm
```

The script uses a temporary configuration and saves directory, not the player's saves. It runs `wach --headless --frames ... --screenshot ...` with `WACH_PAD_SCRIPT` set. Each comma-separated triple is `first last mask` (decimal, inclusive, starting at frame 1). Masks from `Smpc::PadButton` are ORed with live input. The script alternates A (128) and Start (64) for ten frames each, with ten released frames in between, from frame 460. This is a replay of pad input, not a forced game state. PPM files and disc data stay outside Git.

Japanese Track 1, Linux release interpreter, 320×224 PPM observations:

- 800 with no input: title. With replay: character artwork and Japanese narration.
- 3100: landscape, SHA-256 `ce778f5f4506af9914e0534e82f0d6be7e4a4f9436e00249330bc5a3efa7c47f`.
- 4050: street, SHA-256 `4e745ec063911fac2d4f64f5bcb1e3e45fa580d0ff5fb28877879f1a34ed40d4`.

SH-2 burst DMA previously counted each longword four times, overwriting neighboring VDP2 plane maps and palettes. The regression checks a sentinel word beyond the destination. The 68k interrupt handler also depended on reversed MOVEM predecrement masks and SCSP IRQ deassertion after acknowledgment.

## Controls

Arrows / D-pad move. Enter / Start opens the menu. Z X C map to Saturn A B C (south, east, right shoulder); A S D to X Y Z (west, north, left shoulder); Q E to L R (triggers). Escape quits. The SDL test uses a virtual controller and dummy video/audio, not a physical gamepad.

## Saves

The runtime loads `[paths].saves_dir` / `[saves].backup_ram_file` relative to the config, creates an empty 32 KiB image on first disc run and replaces it via rename after a dirty frame. Keep one running instance per save directory. A `.pending` directory indicates an interrupted write; inspect it before moving it aside. The HLE directory is private WBP1, not interchangeable with real Saturn or emulator saves. Use a fresh directory. CTest exercises write, file save, clearing RAM, reload, directory, read, verify, deletion and missing-file handling through the HLE entry points. A blank image alone is not proof that the game saved progress. The in-game save menu and resuming a campaign have not been verified.

## Audio and CD

The cooked ISO contains no audio tracks. For CD-DA, use the split-BIN CUE (one binary per track with INDEX 01). Optional integration test with the local five-track dump:

```sh
c++ -std=c++20 -Isrc tests/m3_disc.cpp build/linux-release/libwach_core.a -o cache/m3_disc
cache/m3_disc "$CUE"
```

The test commands Play and Seek via the CD registers and checks three seconds of nonzero PCM and sector position for each of tracks 2–5. This is not a listening test. The transport handles one track at a time; cross-track ranges, finite repeats, single-BIN sheets and accurate CD timing are not implemented. SCSP mixes simple 8/16-bit PCM, forward loops, pitch, TL and pan once per video frame, monitoring effect-only inputs dry. Its unit test verifies PCM and IRQ bits. With the 24/12 dry-PCM/key-on/loop/pitch/pan patch (commit 236545b), a 4.500-frame prologue replay reports `audio ... nonzero frames=2996` (was 0); this proves the guest PCM reaches the mixer, not fidelity or audition. Full DSP, ADSR, timers/IRQ, FM, DMA and sample-accurate scheduling are still missing. `nonzero frames` counts mixed output buffers with at least one nonzero sample.

## First battle (audit, local disc)

A scripted replay reaches the first battle map with the user disc. The standard A/Start
cadence in `tools/m3_replay.py` stops at the character-select screen (`SELECTED`,
~47,600 frames): it needs Right + A + Start. The slot-2 save must be made by the same
runtime/state layout: save files from before commit `236545b` (for example
`cache/audit/probes/*` and `cache/audit/run17`) keep a valid checksum but are rejected
by `--load-slot` with `slot missing, damaged or incompatible`, because that commit added
two bytes per SCSP voice to the state archive without bumping the slot format version.
Create a fresh slot on `SELECTED` with F5 / `--save-slot 2`, or let the helper replay
from boot and write one (`--make-psel-save DIR`, ~47,600 frames; it verifies the static
VRAM at the end):

```sh
python3 tools/m3_battle.py --disc cache/track1.iso \
    --make-psel-save cache/audit/psel_saves
python3 tools/m3_battle.py --disc cache/track1.iso \
    --saves cache/audit/psel_saves --screenshot cache/audit/battle.ppm
```

The helper applies the Right/A/Start route and passes only when the trace leaves the
selection VRAM image and keeps changing on the battle map (master hashes alone change
on the static PSEL wait loop, so they are not used as proof). A rebuilt slot at
`cache/audit/psel_current/saves` (outside Git) was produced at the PSEL state, and at
HEAD the 900-frame run passed with VRAM `19763dbedd45 -> 960600d6feef` (29 distinct
tail VRAM hashes) and a screenshot of the battle map and units. With `--frames 6000`
the same slot reaches the map plus the `システムコマンド` system menu
(`ターン終了/ステータス/ターン情報/データ/コンフィグ/レーダー`), VRAM
`19763dbedd45 -> 913849f979d3`, 13 distinct tail VRAM hashes; no turn-ending or
victory/return input was sent.

Evidence from the earlier audit (frames, hashes and files in `docs/WACHEN-PARITY.md`):
`PSELBG.PAC`/`PSEL.PAC` are read by ~47,600; after the route the mission-objective
screen shows (`勝利条件 敵を全滅せよ` / `敗北条件 ルジアンの死亡`) and the map loads
(`RAND00.PAC`, `MM01.PS`, `PP01/02/05`, `ZP07/ZP20`, `BG03ALL.PS`, `SPRTEX.PS`) by
~53,600. The map shows units, cursor and AP/HP; B closes the system menu, C confirms the
selected item, Down/Up move it and X opens status. The default item (`ターン終了`) ran
the enemy turn and showed damage 18; Down Down C opens `ターン情報` (turn 1, clear,
20 °C, victory/defeat conditions). Winning the battle, returning to the story and the
in-game save menu are still unverified; the 24/12 SCSP dry-PCM patch produces nonzero PCM in a 4.500-frame prologue (`nonzero frames=2996`), but DSP/envelopes/FM remain incomplete.

## Limits of the evidence

The replay demonstrates interactive title exit, distinct story scenes and entry into the
first battle map, not a complete playthrough. Some transitions show partially revealed
text; the battle-menu selection highlight did not appear in captures even though the
state and CRAM changed. Rotation, line windows and color calculation remain incomplete.
No BIOS, screenshots, game data or save files belong in the commit.
