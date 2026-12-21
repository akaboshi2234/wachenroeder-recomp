# Graphical launcher

`WachRecomp` ships a graphical front-end (`--launcher`, or simply double-clicking the
executable with no arguments) that wraps the same `--prepare` / `--play` flow as the CLI.
No game data is included: the launcher reads artwork captured from **your own disc**
after `--prepare` finishes recompiling it, and falls back to a procedural emblem when
those files are missing.

## Look and feel

The layout follows the London Recompiled launcher — a double gold frame with corner
jewels, a left panel with the brand and a mechanical gear emblem, and a right column of icon
buttons — painted with the **Wachenröder title-screen palette** (sampled from the
704×480/320×224 title frames):

| Role | Colour | Where it appears |
|---|---|---|
| Obsidian | `#0a0c0c` | negative space, picture well |
| Charcoal / umber | `#14110f` / `#2a1f18` | window gradient, panels, buttons |
| Plaque | `#3d2c21` | title plaque, button hover/active |
| Bronze / brass | `#806840` / `#b08058` | hairlines, secondary text, frame |
| Gold | `#f0c888` | lettering, focus cursor, primary button |
| Ivory | `#f7f6f5` | bright text |
| Prompt blue | `#7d7df8` / `#a0a0f8` | "PRESS START" accent: selection jewel |
| Patina | `#4d5a47` / `#707870` | mottled machinery (fallback emblem) |
| Ash | `#a89b86` | captions, helper text |

On the home page the left panel shows the brand, the framed disc artwork (a slow
slideshow through the available captures, starting with the title screen), the
"RECOMPILADO" line and a compact mechanical emblem (a toothed gear wheel with a meshing
pinion, spokes and a gold hub jewel, drawn in vector). Sub-pages show the large version
of the same emblem, replacing the clock face of the reference launcher. The emblem is
drawn with the ImGui draw list in the bronze/gold/rust palette above, so it scales with
the window and needs no disc artwork; there is no clock or time/date text anymore.

## Menus

| Menu | Page | Behaviour |
|---|---|---|
| Jogar | — | Starts the game (`--play`, with the selected game language and optional fullscreen). Without prepared data it opens the prepare page. |
| Continuar | — | Resumes the newest valid slot, or boots with the existing backup RAM for legacy installations. |
| Música | music | Local music library extracted from your own disc (95 tracks: CRI ADX BGM + Red Book CD-DA converted to WAV): navigable playlist with title, composer(s)/credit note and duration, play/pause, previous/next, progress, volume, repeat (off/all/one) and shuffle. Missing/incomplete libraries show an extraction panel; starting the game stops playback first. See `docs/music.md`. |
| Configurações | settings | Video, speed, rewind, save states, data folder and diagnostics. |
| Controles | controls | Rebind all 13 Saturn inputs, restore defaults and consult launcher shortcuts. |
| Idioma | language | Launcher language (pt-BR default, en-US, ja-JP; applied immediately) and game text language (ja-JP, en-US, pt-BR; passed as `--language`). |
| Capítulos | chapters | Lists campaign chapters when `<data>/saves/chapters.json` exists; otherwise explains the feature is in preparation and shows the extracted prologue artwork. |
| Partidas salvas | saves | Select a snapshot by thumbnail, slot and frame. Also lists legacy files with size and modification time. |
| Sair | — | Closes the launcher. |

Interface strings live in `src/app/launcher_core.cpp` (pt-BR, en-US, ja-JP). Preferences
are stored in `<data>/launcher.json` (`ui_language`, `game_language`, `fullscreen`,
`vsync`, `nearest`, `integer_scale`, `aspect`, `speed`, `rewind`, `states`, `keys`, `pads`)
inside the private data directory. The profile is versioned (`"schema": "wach.launcher/2"`);
v1 files from v0.1 load with all values preserved and are written back as v2. `--play` reads it at
startup; explicit CLI overrides win. Selecting a game locale loads a string table, not a translation
of missing disc text.

- Choose native pixels, corrected 4:3 or stretch. Stretch overrides integer scaling;
  smaller windows fit the picture without cropping. Nearest off uses linear filtering.
- Hold **F3** for 2x or 4x (CPU permitting); sound is muted while advancing.
  Hold **F2** to step back through up to eight seconds in RAM. Loading a slot
  clears this history. Rewinding does not undo files already written to disk.
- Disabling save states stops in-game autosaves and F5/F6/F9/F10, not native
  backup RAM, explicit slot launches, command-line operations or F2.
- Click a keyboard cell then press a key (Esc cancels), or choose a controller
  button or trigger from the adjacent list. Reusing a binding swaps the two
  actions. Escape and the six function shortcuts are reserved.

## Keyboard and gamepad

- **Keyboard:** arrows navigate, `Enter`/`Space` confirm, `Esc`/`Backspace` leave the
  current page (home stays), mouse clicks also work.
- **Gamepad:** D-pad or left stick navigate (with deadzone and re-arm), `A` (south)
  confirms, `B` (east) leaves the current page. Controller hot-plug is handled.

## Artwork extracted from the user's disc

After the recompiled blocks compile, `--prepare` runs the freshly built module with the
same scripted pad replay as `tools/m3_replay.py` and captures frames of your own disc
into `<data>/launcher/art/` (binary P6 PPM, 320×224):

| File | Frame | Content |
|---|---|---|
| `title.ppm` | 380 (free from the interpreter baseline) | Title screen (logo plaque + machinery) |
| `prologue.ppm` | 800 (with pad replay) | Prologue artwork with character portraits |
| `scene.ppm` | 4050 (with pad replay) | Gameplay scene (landscape/street establishing shot) |

Frame numbers are story sequence positions; the text in the captures comes from the disc
you supplied (original Japanese or a fan-translated dump). The files are listed in
`disc.json` (`launcher_art`, `launcher_art_dir`) and are **never** shipped or committed:
`scripts/package-portable.py` refuses `.ppm` files and the launcher package contains no
`launcher/` directory.

**Fallback:** when `<data>/launcher/art/` is missing or empty (unprepared data, a
prepared directory from an older build, or a failed capture), the home panel draws the
project emblem (the same gear wheel and meshing pinion, without disc art) and the caption "Sem imagens do disco:
emblema do projeto". Artwork failures during prepare are warnings and never abort a
working setup; the game still plays through `--play` and the "Jogar" button.

## Prepare page

When the data directory is not ready, the launcher opens on the prepare page: pick your
own disc dump (`.chd`, `.cue`, `.bin`, `.iso`) with the file dialog or type the path
(`--disc PATH` with `--launcher` pre-fills it),
then "Iniciar preparação". The prepare pipeline runs in a background worker with a phase
progress bar (validating, cooking Track 1, extracting `0;1`, block discovery, lifting,
compiling, disc artwork) and shows the last log lines if it fails. The start button is
disabled while a run is active; the window can be closed at any time and the next launch
restarts cleanly (no `complete` marker is written until the run succeeds).

## Command-line diagnostics

```
WachRecomp --launcher                              # open the launcher
WachRecomp --launcher-page saves --data DIR        # open a specific page
WachRecomp --launcher-screenshot PATH --data DIR   # render, save PNG (RGB, stored deflate), exit
WachRecomp --launcher-press down,down,return ...   # scripted keyboard input for diagnostics
WachRecomp --launcher-press pad:down,pad:a ...    # scripted gamepad buttons through the pad path
```

`--launcher-press` also accepts music diagnostics tokens: `music:play`, `music:next`,
`music:prev`, `music:repeat`, `music:shuffle`, `music:volume:N`, `music:select:N`,
`music:seek:S`, plus `delay:MS` (real-time wait that keeps audio pumping) and `quit`.
`--extract-music --data DIR [--disc PATH]` runs only the music extraction/repair step.

`--launcher-press` disables mouse hover for the run and waits for window focus on a real
display, so scripts behave the same as with a person at the keyboard. `pad:` tokens feed
the launcher's gamepad navigation path (D-pad plus `a`/`b` face buttons) without a
physical controller; physical pads are opened from `SDL_EVENT_GAMEPAD_ADDED` and read
with `SDL_GetGamepadButton`/`SDL_GetGamepadAxis` exactly like the reference launcher.
Screenshot mode is also used headless (`SDL_VIDEODRIVER=dummy`, `--headless` hides the
window) by `scripts/test-portable.sh`. The PNG writer is dependency-free (stored DEFLATE
blocks + CRC32/Adler32) and the layout is pixel-checked in the acceptance run.

## Tests

- `wach_launcher_test` (CTest, no SDL3 required): menu/page model, pt-BR menu labels,
  en-US/ja-JP translations and fallback, `launcher.json` round-trip and corrupt-file
  fallback, PPM decode/encode and rejection cases, PNG writer round-trip through a
  stored-DEFLATE reader, save listing/size formatting, chapter listing, artwork slot
  discovery.
- Headless UI checks against a prepared data directory (see `docs/PORTABLE.md`):
  keyboard navigation (`down,down,return` opens Configurações and `escape` returns home),
  gamepad navigation (`pad:down,pad:down,pad:a` opens Configurações, `pad:b` returns
  home), activate-on-first-press (`down,return` runs Jogar, which spawns
  `WachRecomp --play --data <dir> --language <locale>` as a child process while the
  launcher hides until the game exits), every page renders and the screenshot is saved
  as PNG.

## Limitations

- The launcher needs SDL3. Builds configured with `-DWACH_ENABLE_SDL3=OFF` (the CI
  portable jobs) keep the CLI only; `--launcher*` flags then exit with a usage error.
- The music page requires SDL3 audio; on headless/no-SDL3 builds the library is still
  extracted (`--extract-music`) and inspected, but playback is unavailable. Windows
  runtime validation of the music player was not possible on this Linux host (shared
  CMake/SDL3 code and CI presets only).
- Official sources do not publish a per-entry title/composer map for the 51 BGM.ACX
  streams; titles are associated with album `MJCA-00028` by order/duration and marked as
  such, composers of BGM use the collective credit, and `BGM 0x32` plus the 41 short cues
  remain unconfirmed/identifier-only. See `docs/music.md`.
- See [Save slots](SAVES.md) for keys, backup recovery and autosave detection limits.
- "Capítulos" is a read-only list that appears once the saves/campaign snapshots task
  writes `chapters.json`; no chapter names are invented.
- Fonts come from the packaged `assets/fonts/ui.ttf`/`display.ttf` if present, otherwise
  common system fonts (DejaVu/Liberation/Noto on Linux, Segoe UI/Georgia on Windows,
  including a CJK face for Japanese); with none available Dear ImGui's built-in font is
  used and accented glyphs may be limited.
- The disc artwork capture runs one 4,050-frame pass with the compiled module (about two
  minutes on a desktop CPU) and is why the first prepare takes longer than the block
  compilation alone.
