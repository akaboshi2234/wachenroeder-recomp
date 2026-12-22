# Wachenröder Recomp — portable BYOA package (Linux x64 / Windows x64)

This package contains **no game files**. It is the Bring Your Own Assets
(BYOA) distribution of the Wachenröder static-recompilation project: you point
it at your own legally owned copy of *Wachenröder* (Sega Saturn, serial
**GS-9183**), and it prepares everything locally on your machine.

The package holds only the `WachRecomp` launcher/runtime, configuration,
locale tables (including the reviewed experimental pt-BR table), the runtime headers needed to compile recompiled
blocks, and documentation. Disc images, extracted executables, generated C++
blocks, compiled modules and saves always live in your private data directory
and must never be redistributed.

Open **WachRecomp** and choose **Preparar jogo** (shown as **Jogar** once the data folder
is ready) to prepare the disc. **Idioma → Idioma do jogo**
selects game text separately from the launcher UI. Portuguese coverage is partial;
unmatched dialogue, images and videos may remain Japanese. No English script is supplied.

## Requirements

- **Linux x86-64:** glibc **2.35 or newer** and the standard C++ runtime. Official
  packages are built inside Ubuntu 22.04 and link SDL3 3.4.22 statically (no
  `libSDL3.so` runtime dependency). Check your glibc with
  `getconf GNU_LIBC_VERSION`; a package that asks for `GLIBC_2.43` is not the
  current release. To build recompiled blocks on
  first run: a C++20 compiler (`g++`/`clang++` from `PATH`, or `WACH_CXX`/`CXX`),
  **or** a Linux Zig binary placed at `tools/zig/zig` (with its `lib/`
  directory) in the package folder. Bundled Zig takes precedence over the
  system compiler.
- **Windows x64:** v0.1 links SDL3 statically. Use the x64 VS developer environment for first run.
  The package includes `WachRecomp.lib` (the executable's
  import library). Compiling `wachblocks.dll` requires MSVC Build Tools
  (`cl.exe`) or `clang-cl` on the environment — or Zig at `tools/zig/zig.exe`
  when the executable was built with the GNU/clang ABI. The Windows portable
  build is exercised by the GitHub Actions CI matrix.
- **CHD input only:** `chdman` (MAME tools) on `PATH` or `WACH_CHDMAN`. CHD
  files are converted to a temporary CUE/BIN and then cooked natively. CUE/BIN
  and cooked ISO dumps need no extra tools.
- About 1 GB of free space for the cooked Track 1 image, extracted boot
  executable, generated block sources and compiled module.

The release does not bundle a compiler or `chdman`. Use a full disc with audio tracks for the music library.

## Prepare (first run)

```sh
./WachRecomp --prepare --disc "/path/to/your/Wachenroeder.cue" --data /path/to/data
./WachRecomp --play    --data /path/to/data
```

`--disc` accepts your original `.chd`, `.cue` (with its `.bin` tracks), a bare
track-1 `.bin` (MODE1/2352 or cooked 2048), or a cooked `.iso`.

If you omit `--data`, the data directory is chosen in this order:

1. `recompdata` beside the executable, if that folder already exists;
2. `WACH_DATA` / `RECOMPLAUNCHER_DATA` environment variable;
3. Linux: `$XDG_DATA_HOME/wachenroeder-recomp` or `~/.local/share/wachenroeder-recomp`;
   Windows: `%LOCALAPPDATA%\WachenroederRecomp`.

`--prepare` prints `progress ...` lines and exits after printing
`progress 1 Ready`. It performs:

1. **Validate** — the disc must be a Sega Saturn disc (`SEGA SEGASATURN`
   IP.BIN), product `GS-9183`, ISO9660, with boot executable `0;1` in the root
   directory. Wrong inputs stop with a `wrong-input game ...` diagnostic.
2. **Cook Track 1** — writes `track1.iso` (2,048-byte user sectors).
3. **Extract `0;1`** — writes `extracted/0` (the boot executable, loaded at
   `0x06004000`).
4. **Discover blocks** — runs the interpreter baseline for 380 frames (boot
   and title) in-process and records executed blocks.
5. **Lift** — lowers the discovered SH-2 blocks to C++ (`generated/blocks_gen_*.cpp`),
   byte-identical to `tools/recomp/lift.py`.
6. **Compile** — builds `libwachblocks.so` (Linux) or `wachblocks.dll`
   (Windows) with the system compiler or bundled Zig; the log is `compile.log`.
7. **Extract disc artwork** — captures title/prologue/scene PPMs into
   `<data>/launcher/art/` (warning-only).
8. **Extract music** — reads `BGM.ACX` from `track1.iso` (51 main CRI ADX streams +
   41 short cues) and the three CD-DA music tracks (3–5) into `<data>/music/` as
   reusable ADX/WAV files plus `manifest.json` and the `complete` marker
   (warning-only; the game remains playable if this fails). Re-running is resumable:
   valid files are kept and missing/corrupt ones are rebuilt. `--extract-music`
   runs this step alone; an existing prepared directory without `music/` is upgraded
   automatically on the next `--prepare` or when the launcher's Música page opens.
9. Writes `disc.json` (including `music_complete`, `music_tracks_valid`,
   `music_tracks_total`, `music_dir`) and finally the `complete` marker.

A prepared data directory is reused: running `--prepare` again prints
`progress 1 Ready` without touching the marker (it still checks the music library
and extracts it if missing/incomplete). Pass `--force` (or remove the
`complete` marker) to rebuild. Music details, the real disc formats, credits and
pending attributions are documented in `docs/music.md`.

## Play

```sh
./WachRecomp --play --data /path/to/data
```

`--play` loads the cooked `track1.iso`, the compiled block module and the
saves directory under `<data>/saves`, then starts the game. Headless checks
accept the usual flags, e.g. `--headless --frames 380 --screenshot shot.ppm
--trace-out trace.jsonl`.

When the portable executable is launched with no arguments, it opens the **graphical
launcher**: a gold-framed, London-style two-column window with the brand and disc artwork
(or the gear emblem) on the left and the actions on the right. The home card highlights
**Jogar** (or **Preparar jogo** before the first setup) and **Continuar**, followed by
**Configurações**, **Controles**, **Música**, **Idioma**, **Partidas salvas**, **Sobre**
and **Sair**; keyboard, gamepad and mouse navigation all work (pt-BR interface by
default). The launcher's **Jogar** button runs the same `--play` flow, and without
prepared data the primary button opens a prepare page that wraps `--prepare` with a
progress bar; **Partidas salvas** lists the ten slots with previews; **Sobre** carries
credits and shortcuts. Builds made with `-DWACH_ENABLE_SDL3=OFF` keep the CLI only.
Look, palette, menus, artwork extraction and diagnostics: `docs/LAUNCHER.md` in the
source repository.

After `--prepare` compiles the recompiled blocks, it also captures the title screen,
prologue portraits and a gameplay scene from your own disc into `<data>/launcher/art/`
for the launcher (with a procedural emblem fallback when absent). Those PPM files are
game-derived, stay inside your private data directory and are never packaged.

## Linux glibc and shared-library requirements

Linux release packages must run on older distributions (SteamOS, Debian 12/13,
Ubuntu 22.04) without replacing system libraries. The CI job that builds the
portable Linux package runs inside an **Ubuntu 22.04** container (glibc 2.35)
and compiles SDL3 statically on that same baseline. Before the artifact is
uploaded — and again before it is attached to a release — the unpacked
`WachRecomp` is checked with `scripts/check-linux-abi.py`:

- `readelf --version-info` must show **no `GLIBC_*` above 2.35** (and no
  `GLIBCXX_*` above 3.4.29, the GCC 11 / Ubuntu 22.04 toolchain);
- `ldd` must resolve every shared library and must **not** list `libSDL3.so`
  (SDL3 is linked into the launcher);
- the package smoke test rejects an invalid disc (`wrong-input game ...`) and
  the simulated upgrade test runs against the packaged launcher.

The pipeline fails instead of publishing a launcher built on a newer glibc.
To recheck a downloaded package on your own machine:

```sh
python3 scripts/check-linux-abi.py /path/to/Wachenroeder-Recomp-Linux-x64/WachRecomp
```

If you build the package locally on a rolling-release distribution (for
example CachyOS/Arch with glibc 2.43), `scripts/check-linux-abi.py` will
rightfully report a newer GLIBC requirement; use the CI artifact for releases.
The game module (`libwachblocks.so`) is compiled on the player's machine with
their own compiler, so it naturally targets their local glibc.

## Upgrading from an earlier version

Prepared data directories and profiles are versioned and upgraded in place:

- `<data>/disc.json` carries `"schema": "wach.portable/2"` plus `runtime_abi`
  and `module_abi` (the launcher/module ABI revision, currently **2**); the
  `complete` marker also records `runtime_abi`. Installs created by v0.1 have
  schema 1 without ABI fields and are detected as **legacy ABI 1**.
- **Automatic upgrade:** running `WachRecomp --play` (or the launcher's Jogar
  button, which executes the same command) or a cached `--prepare` on an older
  data directory regenerates the block module for the current ABI. It first
  recompiles the existing `generated/blocks_gen_*.cpp` sources with the
  current runtime headers and ABI stamp; if those are missing it re-lifts the
  blocks from the already extracted `extracted/0` and `track1.iso` (no
  original disc needed for this step).
- **Preserved data:** `saves/`, `launcher.json`, `music/` and `launcher/art/`
  are never modified by the upgrade. If regeneration cannot run (for example
  no compiler available), the legacy ABI 1 module is still loaded through the
  compatibility fallback with a warning, because all old runtime exports are
  kept.
- **Manual check/upgrade:** `WachRecomp --upgrade --data <dir>` performs the
  same check and exits 0 (`runtime upgraded to module ABI 2` or
  `runtime up to date`); `WachRecomp --module-info <module>` prints a module's
  ABI version, capabilities and compatibility (exit 0 compatible, 1
  incompatible). A module newer than the launcher is rejected with a clear
  message; update the launcher instead of mixing versions.
- **ABI contract:** existing runtime exports keep their names/signatures.
  New exports (`wach_abi_version`, `wach_abi_capabilities`,
  `wach_abi_min_module_version`) and module exports (`wach_module_abi_version`,
  `wach_module_capabilities`) are optional; modules without them are treated
  as legacy ABI 1 with capabilities `0x0` (no block metadata — the scheduler
  keeps the interpreter-aligned fallback). New modules advertise capabilities
  `0x3` (`block-metadata`, `abi-versioning`).
- **Profiles and saves:** `launcher.json` uses `"schema": "wach.launcher/2"`;
  v1 files load with every value preserved and are written back as v2 on the
  next save. Unknown/future profile schemas fall back to defaults instead of
  blocking the launcher. Save slots remain the **v1** `WCHSAVR` format (the
  version byte is stored in the header); v1 saves from v0.1 keep loading, and
  files with an unknown/newer format version are rejected without touching
  the running machine. See [`docs/SAVES.md`](SAVES.md).

## Data directory layout (private, never distribute)

```
<data>/
├── complete                  marker written last (presence = ready)
├── track1.iso                cooked 2,048-byte/sector Track 1
├── disc.json                 source/IP facts, block counts, compiler, schema/ABI (wach.portable/2)
├── extracted/0               boot executable 0;1 (game data)
├── generated/blocks_gen_*.cpp  locally lifted SH-2 blocks (game code)
├── libwachblocks.so          compiled block module (wachblocks.dll on Windows), ABI-stamped
├── compile.log               compiler output
├── saves/                    backup RAM / saves (format v1, preserved on upgrade)
├── launcher.json             launcher preferences (schema wach.launcher/2; v1 migrated)
├── launcher/art/             title.ppm, prologue.ppm, scene.ppm captured from your disc
├── music/                    private music library (manifest.json, complete, tracks/*.adx|*.wav)
└── work/                     baseline_trace.jsonl, fallback.jsonl, blocks.json
```

## Build and package from source

```sh
# Linux
cmake --preset portable-linux
cmake --build --preset portable-linux
python3 scripts/package-portable.py --build build-portable --platform linux

# Windows (Developer PowerShell for VS 2022, x64)
cmake --preset portable-windows
cmake --build --preset portable-windows
python scripts\package-portable.py --build build-portable --platform windows
```

Packaging stages `build-portable/Wachenroeder-Recomp-<Platform>-x64/` and an
archive (`.tar.gz` on Linux, `.zip` on Windows). It refuses to include disc
images, extracted data, generated block sources, compiled modules, markers or
other user data. Add `--zig /path/to/zig` to bundle a Zig toolchain under
`tools/zig/`. The package includes `include/runtime/abi.hpp` so modules
compiled locally carry the current ABI stamp.

Linux release packages must be built on the glibc 2.35 baseline (Ubuntu 22.04
container, as in the CI `portable-linux` job) and pass
`python3 scripts/check-linux-abi.py <package>/WachRecomp` before upload; the
`attach-release` job repeats that check on the unpacked tarball before
`gh release upload`. CI also runs `python3 scripts/test-upgrade.py
--launcher build-portable/WachRecomp` (new launcher + simulated legacy ABI 1
module) on every push.

## Headless acceptance test (Linux)

```sh
scripts/test-portable.sh build-portable/Wachenroeder-Recomp-Linux-x64 \
  "$HOME/Downloads/Wachenroder/Wachenroder - t148/Wachenroder - t148.cue" \
  /tmp/wach-portable-test "$HOME/.hermes/reports/wachenroeder/portable.png" \
  "$HOME/.hermes/reports/wachenroeder/latest.png"
```

The script checks the package contains no game-derived files, rejects a wrong
input, runs a real prepare from your dump, verifies the cached rerun keeps the
marker, checks the launcher artwork extracted into `<data>/launcher/art/`
(`title.ppm`, `prologue.ppm`, `scene.ppm` + `disc.json`), renders the graphical
launcher headlessly and saves its PNG (fifth argument; skipped with a notice on
builds without SDL3), plays headless with the compiled module, compares the AOT
checkpoint trace against the interpreter baseline with
`tools/recomp/verify_trace.py`, and converts the last game frame to PNG when
`ffmpeg` is available.

## Legal / BYOA

Wachenröder is © SEGA / TNS. This is a non-commercial fan preservation
project, not affiliated with or endorsed by SEGA. No BIOS, disc image,
extracted executable, generated code or save is included or redistributed.
Keep your disc dump, prepared data directory and compiled modules private.
