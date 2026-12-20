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

The test commands Play and Seek via the CD registers and checks three seconds of nonzero PCM and sector position for each of tracks 2–5. This is not a listening test. The transport handles one track at a time; cross-track ranges, finite repeats, single-BIN sheets and accurate CD timing are not implemented. SCSP mixes simple 8/16-bit PCM, forward loops, pitch, TL and pan once per video frame, monitoring effect-only inputs dry. Its unit test verifies PCM and IRQ bits; however the game runs in these replays still report `nonzero frames=0`: sample streaming/refill and DSP routing are incomplete, so do not treat the guest's SCSP output as audible yet. No full DSP, envelopes, FM, reverse loops or sample-accurate scheduling. `nonzero frames` counts mixed output buffers with at least one nonzero sample, not fidelity.

## Limits of the evidence

The replay demonstrates interactive title exit and distinct story scenes, not a complete playthrough or tactical combat. Some transitions show partially revealed text. Rotation, line windows and color calculation remain incomplete. No BIOS, screenshots, game data or save files belong in the commit.
