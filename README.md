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
- **Languages:** localized launcher; the game runs in Japanese with an experimental Brazilian Portuguese draft (**Idioma → Idioma do jogo → pt-BR**; coverage is partial and unmatched text stays Japanese).
- **Automatic upgrades** of previously prepared data.

## What's not playable yet

- **The full game** — you can leave the title screen and see the opening story scenes, but the campaign doesn't run to the end.
- **Battles / tactical combat** — not playable yet.
- **Some graphics and audio** — a few transitions show text partially revealed, and some sounds/music are missing or incomplete.
- **Translation** — the pt-BR draft is partial; unmatched text stays in Japanese.

v0.1 is an early preview. Details in [playability limits](docs/m3-linux.md) and the [roadmap](docs/roadmap.md).

## More

- [Portable package guide](docs/PORTABLE.md) · [Launcher](docs/LAUNCHER.md) · [Music](docs/music.md) · [Saves](docs/SAVES.md) · [Localization](docs/localization.md)
- Technical notes: [architecture](docs/architecture.md) · [reverse-engineering notes](docs/re-notes.md) · [Linux setup](docs/setup-linux.md)
- [Credits](docs/credits.md) · [License](LICENSE)

Bring your own copy of the game — the disc, extracted data and generated code are yours alone and shouldn't be redistributed.
