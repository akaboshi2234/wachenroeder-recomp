# Linux setup: build, tests and first headless screenshot

Verified commands for reproducing the v0.0.1 bring-up on Linux (the branch `auto/dev` baseline).
Everything below only writes to gitignored locations (`build/`, `cache/`, `logs/`) — no game data
(disc image, extracted files, BIOS, generated blocks) ever lands in the repository (BYOA).

## 0. Toolchain

| Tool | Version used | Notes |
|---|---|---|
| CMake | 4.5.1 | ≥ 3.24 required by `CMakeLists.txt` |
| Ninja | 1.13.2 | `linux-release` preset generator |
| C++20 compiler | system `g++`/`clang++` | `-Wall -Wextra -Wpedantic -Wshadow` |
| SDL3 | 3.4.22 (`/usr/lib/cmake/SDL3`) | optional; if absent the build is headless-only |
| Python | 3.14.9 | stdlib only, ≥ 3.10 needed |
| ffmpeg | any recent | CHD `cdfl` hunk decode + PPM → PNG conversion |

On this host CMake/Ninja/`ctest`/`chdman` live in `~/tools/bin`, so prefix commands with:

```bash
export PATH="$HOME/tools/bin:$PATH"
```

## 1. Configure and build (Linux release)

```bash
cd ~/projetos/wachenroeder-recomp-auto          # worktree on branch auto/dev
cmake --preset linux-release                    # -DWACH_ENABLE_SDL3=OFF to force the null backend
cmake --build --preset linux-release
```

The configure output should report `SDL3 backend: enabled (/usr/lib/cmake/SDL3)` when SDL3 is
installed; the executable is `build/linux-release/wach`.

### SDL3 3.4.x source fixes

The SDL3 backend (`src/platform/sdl3_platform.cpp`) originally targeted an older SDL3 snapshot and
did not compile against SDL3 3.4.22. Two minimal changes fixed it:

- `SDL_SetMainReady()` is declared in `<SDL3/SDL_main.h>`, which `SDL.h` does not include — the
  translation unit now includes `<SDL3/SDL_main.h>` explicitly (after `#define SDL_MAIN_HANDLED`).
- `SDL_LOGICAL_PRESENTATION_LINEAR` does not exist in SDL3 3.4 (only `DISABLED`, `STRETCH`,
  `LETTERBOX`, `OVERSCAN`, `INTEGER_SCALE`). The non-integer-scale branch now uses
  `SDL_LOGICAL_PRESENTATION_LETTERBOX`, which scales with linear filtering and keeps the 4:3 aspect.

## 2. Tests

```bash
ctest --test-dir build/linux-release --output-on-failure      # C++ self-tests (wach_selftest)
python3 -m unittest discover -s tools/tests -v                # Python tooling suite (44 tests)
```

Expected on the v0.0.1 baseline: `100% tests passed out of 1` and `Ran 44 tests ... OK`. Neither
suite needs game assets or a BIOS.

## 3. Cook Track 1 from your own dump (local only)

The runtime reads CUE/BIN or a cooked 2,048-byte/sector `.iso`; CHD v5 is converted once, locally.

```bash
# From the original CHD (needs ffmpeg on PATH for the FLAC cdfl hunk):
python3 tools/disc/cook_track1.py --disc "$HOME/Downloads/Wachenroder/Wachenroeder (Japan).chd" \
    --out cache/track1.iso --force
# Or straight from the CUE/BIN dump (no ffmpeg needed):
# python3 tools/disc/cook_track1.py --disc "$HOME/Downloads/Wachenroder/Wachenroder - t148/Wachenroder - t148.cue" \
#     --out cache/track1.iso --force
```

`cache/track1.iso` is gitignored; keep it (and anything derived from it) out of commits.

## 4. Headless run and screenshot

```bash
mkdir -p "$HOME/.hermes/cache/scratch" "$HOME/.hermes/reports/wachenroeder"
./build/linux-release/wach --headless --frames 380 --disc cache/track1.iso \
    --screenshot "$HOME/.hermes/cache/scratch/track1_f380.ppm"
ffmpeg -y -v error -i "$HOME/.hermes/cache/scratch/track1_f380.ppm" -frames:v 1 \
    "$HOME/.hermes/reports/wachenroeder/latest.png"
```

Notes:

- The headless `NullPlatform` backend always writes **PPM** (`P6`, 320×224) regardless of the
  `--screenshot` extension; the SDL3 backend writes BMP. Hence the explicit `ffmpeg` conversion to
  PNG for the report artifact.
- 380 frames take ~12–13 s on this machine (~260 M interpreted SH-2 instructions, 2,747 distinct
  blocks, all served by the interpreter fallback since no AOT blocks are lifted yet).
- The run also appends `logs/fallback.jsonl` (gitignored) and prints a deterministic per-frame
  checkpoint, e.g.
  `{"frame":380,"hashes":{"master":"174f5fdbc0700ced","slave":"6f6ea8ae5f181ba5","wram_h":"1596766edcae87e7","vram":"c785f188d0de1fba","cram":"4552e0799d17c4a3","sound_ram":"3be848cae5d4691c"}}`.
  Matching hashes are the quick determinism check when comparing builds or changes.
- At frame 380 the framebuffer is the Wachenröder title screen (rust-brown plaque with the
  "WACHENRÖDER" logo, "Press Start button" prompt, gears/pipes background), so the screenshot is a
  meaningful M1 bring-up artifact.

## 5. M2 — static recompiled blocks verified against the interpreter

The whole pipeline is automated by `tools/recomp/aot_pipeline.py` (BYOA: all outputs stay in
the gitignored `cache/aot/` and `build/aot/`):

```bash
python3 tools/recomp/aot_pipeline.py --disc cache/track1.iso --frames 380 \
    --workdir cache/aot --aot-build-dir build/aot \
    --screenshot-png "$HOME/.hermes/reports/wachenroeder/latest.png"
```

It performs, in order: pure-interpreter 380-frame run (`interp_trace.jsonl`,
`interp_fallback.jsonl`); extracts `0;1` from the local disc; `discover.py` (5,206 CFG blocks,
written to `blocks.json`/`blocks.sqlite`); `lift.py` (`generated/blocks_gen_*.cpp`);
`cmake` configure/build with `-DWACH_GENERATED_BLOCKS_DIR=<workdir>/generated`; the AOT
380-frame run; and `verify_trace.py --runtime aot_trace.jsonl --oracle interp_trace.jsonl`.
Success prints:

```
Frames: runtime=380 oracle=380 compared=380  fields compared=2280
OK: traces match
blocks    : 5206 registered, ... 72026935 AOT hits (... 6 self-modified code page(s) invalidated)
```

Manual equivalent (if you prefer running the steps by hand):

```bash
python3 tools/disc/extract_files.py --disc cache/track1.iso --out cache/m2/extracted --name "0;1"
python3 tools/recomp/discover.py --binary cache/m2/extracted/0 --base 0x06004000 \
    --fallback-log logs/fallback.jsonl --module "0;1" --out cache/m2/blocks.json --db cache/m2/blocks.sqlite
python3 tools/recomp/lift.py --binary cache/m2/extracted/0 --base 0x06004000 \
    --blocks cache/m2/blocks.json --out-dir cache/m2/generated
cmake -S . -B build/aot -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DWACH_GENERATED_BLOCKS_DIR="$(pwd)/cache/m2/generated"
cmake --build build/aot
./build/aot/wach --headless --frames 380 --disc cache/track1.iso \
    --trace-out cache/m2/aot_trace.jsonl --fallback-log cache/m2/aot_fallback.jsonl \
    --screenshot cache/m2/aot_frame.ppm
python3 tools/recomp/verify_trace.py --runtime cache/m2/aot_trace.jsonl --oracle logs/runtime_trace.jsonl
```

The runtime tracks self-modifying code at 4 KiB code-page granularity (see
`docs/re-notes.md`): the boot/title run rewrites `0x060526B6` at frame 157, 6 code pages are
invalidated, and those pages fall back to the interpreter so AOT and interpreter traces match
on all 380 frames / 2,280 field comparisons (`verify_trace.py` exit code 0). The AOT frame-380
PPM is byte-identical to the interpreter one (`cmp`), and the title-screen screenshot at
`~/.hermes/reports/wachenroeder/latest.png` is converted from it with `ffmpeg`.

## 6. Repository hygiene check

```bash
git status --short --ignored   # build/, cache/, logs/ and __pycache__/ must show as ignored (!!)
git status --short             # only tracked source/doc changes should be listed
```

## 7. Portable BYOA package (Linux; Windows details in docs/PORTABLE.md)

```bash
cmake --preset portable-linux && cmake --build --preset portable-linux
python3 scripts/package-portable.py --build build-portable --platform linux
scripts/test-portable.sh build-portable/Wachenroeder-Recomp-Linux-x64 \
  "$HOME/Downloads/Wachenroder/Wachenroder - t148/Wachenroder - t148.cue" \
  /tmp/wach-portable-test "$HOME/.hermes/reports/wachenroeder/portable.png"
```

The portable executable `WachRecomp` has no build-time disc dependency. `--prepare --disc <dump>
--data <dir>` validates the disc, cooks Track 1, extracts `0;1`, runs the 380-frame interpreter
baseline, lifts blocks with the in-process C++ lifter (byte-identical to `tools/recomp/lift.py`),
compiles `libwachblocks.so` with the system compiler or bundled Zig, and writes `complete`.
`--play --data <dir>` loads `libwachblocks.so` and the cooked image; the staged package contains
no game assets (`build-portable/Wachenroeder-Recomp-Linux-x64`). The acceptance script uses a
disposable data directory and checks the AOT trace matches the interpreter baseline. For `.chd`
inputs put `chdman` on `PATH` or set `WACH_CHDMAN`; CUE/BIN and ISO need none.
