# Wachenröder Recomp

A fan-made PC port of *Wachenröder* (Sega Saturn, 1998) for Windows and Linux. The game isn't bundled: point the launcher at your own disc (GS-9183) and it builds everything on your machine.

**[Download v0.1 — Windows and Linux](https://github.com/akaboshi2234/wachenroeder-recomp/releases/tag/v0.1)**

## How to play

**Windows**
1. Download the ZIP and extract it to a short, writable folder.
2. Open `WachRecomp` and click **Preparar jogo** to pick your disc.
3. Wait while it prepares the game locally, then play. First run needs the MSVC Build Tools (`cl.exe` or `clang-cl`) or Zig at `tools/zig/zig.exe`; `.chd` also needs `chdman`.

**Linux**
1. Download the `.tar.gz` and extract it (x86-64, glibc 2.35 or newer; SDL3 is built in).
2. Run `WachRecomp` and click **Jogar** to pick your disc.
3. First run needs a C++20 compiler (`g++`/`clang++`) or a Zig binary at `tools/zig/zig`; `.chd` also needs `chdman` (`mame-tools`).

Allow about 1 GB of free space during the first setup. Your disc stays where you keep it and everything prepared lives in the data folder next to the launcher. Upgrades are automatic and keep your saves, profile, music and launcher art.

## Features

- **Launcher in the game's style**, with art taken from your own disc and a built-in music player.
- **Save slots** with previews, automatic checkpoints and recovery.
- **Rewind and fast-forward:** hold F2 to rewind and F3 to speed up (when enabled), plus keyboard and controller remapping.
- **Languages:** localized launcher; the game runs in Japanese or with the reviewed Brazilian Portuguese table (**Idioma → Idioma do jogo → pt-BR**; 2,854 entries; in-game coverage is partial and unmatched text or images stay Japanese).
- **Automatic upgrades** of previously prepared data.

## What's not playable yet

- **The full campaign** — the opening scenes, party selection and the first battle map load and respond to input, but a complete campaign playthrough has not been verified.
- **Battles** — the first battle's map, turn menu and attacks are reached; finishing a battle and returning to the story are not verified yet.
- **Audio** — the guest PCM path now produces nonzero mixed frames in a 4.500-frame prologue replay (`nonzero frames=2996`, was 0) after the dry-PCM/key-on/loops/pitch/pan patch, but full DSP/ADSR/timers/FM/DMA and fidelity/audition are still pending; the launcher's music player works and the game volume/mute setting is passed to `--audio-volume`.
- **Some graphics and menus** — VDP2 color calculation, line windows and rotation are still approximate; some menu highlights do not show and a few scenes may show visual artifacts.
- **Translation** — the pt-BR table is reviewed (2,854 entries); dialogue/options and the first battle's system/turn-info menus are translated, but PSEL prompts/name/status, the weather value and image text still stay Japanese or English.

v0.1 is an early preview. Details in [playability limits](docs/m3-linux.md), [parity audit](docs/WACHEN-PARITY.md) and the [roadmap](docs/roadmap.md).

## More

- [Portable package guide](docs/PORTABLE.md) · [Launcher](docs/LAUNCHER.md) · [Music](docs/music.md) · [Saves](docs/SAVES.md) · [Localization](docs/localization.md)
- Technical notes: [architecture](docs/architecture.md) · [reverse-engineering notes](docs/re-notes.md) · [Linux setup](docs/setup-linux.md)
- [Credits](docs/credits.md) · [License](LICENSE)

Bring your own copy of the game — the disc, extracted data and generated code are yours alone and shouldn't be redistributed.
