# Music player (launcher)

The launcher's **Música / Music / 音楽** page plays the music that already lives on the
user's own Wachenröder disc. Nothing is bundled: every track is extracted into the
private data directory and stays there.

## What is extracted

| Source on the disc | Format | Entries | In the playlist |
|---|---|---|---|
| `BGM.ACX;1` inside Track 1 | CRI ADX v3 (encoding 3, 18-byte blocks, 4-bit ADPCM, 32 samples/block, stereo 44.1 kHz) | 92 streams | 51 main BGM streams (`bgm_000`..`bgm_050`) + 41 short cues (`bgm_051`..`bgm_091`) |
| CD-DA tracks 3, 4, 5 | Red Book audio, big-endian S16 stereo 44.1 kHz, 2,352-byte frames | 3 tracks | Converted to stereo S16LE WAV (`cdda_03.wav`, `cdda_04.wav`, `cdda_05.wav`) |

Deliberately excluded:

- `VOICE.ACX;1` — 729 ADX entries of character voices, not music.
- `SE_ALL1/2/3.BIN` and `SOUND.HED` — sound effects and sound driver.
- CD-DA track 2 — "CD Warning message (special)", a warning voice clip.
- No sequenced music format (PSG/SCSP sequence) was found on the disc; BGM is streamed
  ADX. The extraction code is structured so a future sequenced source can be added, but
  none is present in this title.

Total library: 95 tracks (54 main entries + 41 short cues), about 220 MB in
`<data>/music/`.

## Where it lives and how it is recovered

```
<data>/music/
├── manifest.json   schema wach.music/1: formats, sources, pending notes, all tracks
├── complete        written only after every track file is verified
└── tracks/         bgm_000.adx .. bgm_091.adx, cdda_03.wav .. cdda_05.wav
```

- Extraction runs automatically at the end of `--prepare`, after the recompiled blocks
  compile. A failure is only a warning: the game remains playable.
- Existing installations (a `complete` marker from an older build, no `music/`) are
  upgraded automatically when `--prepare` is run again or when the Music page opens in a
  prepared data directory; the launcher also offers "Extrair músicas do disco" and
  `--extract-music` on the CLI.
- The library is resumable/repairable: valid files are kept (BGM files are size/header
  checked, CD-DA WAVs are RIFF/WAVE + exact size checked) and missing/corrupt ones are
  re-extracted. The `complete` marker is removed first and rewritten only if all 95
  tracks validate, so an interrupted run is detected and repaired on the next attempt.
- CD-DA extraction needs a `.cue` (with its audio `.bin` tracks) or a `.chd` converted with
  `chdman`; if the original disc path is gone but the WAVs are already valid, they are
  preserved. Missing BGM extraction only needs `<data>/track1.iso`.
- `scripts/package-portable.py` and `scripts/test-portable.sh` refuse music files and the
  `music/` directory in the package; the library never enters Git.

## Playlist and controls

- Navigable playlist with title, composer(s)/credit note and duration for every track.
  Long official titles and collective composer strings wrap (no ellipsis/cropping); the
  keyboard-focused row is centred so its full text stays visible.
- Play/pause, previous/next, seekable progress, volume (0–100%), repeat (off/all/one) and
  shuffle. Continuous playback advances at the end of a track according to repeat/shuffle.
- State is persisted in `<data>/launcher.json`: `music_volume`, `music_shuffle`,
  `music_repeat` (`off`/`all`/`one`) and `music_track`. Missing or older config files keep
  the defaults (volume 80, shuffle off, repeat all, no track selected).
- Selecting "Jogar"/"Continuar" stops the launcher's audio before spawning the game, so
  music never overlaps the game's own audio.
- Keyboard/gamepad: arrows navigate (Left/Right also move inside a row and adjust the
  slider), Enter/A confirms, Esc/B goes back. Button labels change (Reproduzir/Pausar,
  repeat/shuffle states) without losing focus.
- Audio is decoded by the project's own ADX decoder (verified sample-for-sample against
  FFmpeg's `adpcm_adx` for the first 2,000,000 samples of `bgm_000.adx`) and WAV reader,
  converted to stereo S16 44.1 kHz and played through an SDL3 audio stream. The decoder
  supports seeking.

## Titles and credits — what is confirmed and what is pending

Sources used (kept in `manifest.json`):

- VGMdb album `MJCA-00028` (WACHENRÖDER, 1998-08-05): 54-track list, Japanese titles,
  composer/arranger credits and notes. Tracks 1, 52 and 53 are credited to Ian McDonald;
  track 13 (*Raw Dream*) is an arrangement of J. S. Bach's Prelude No. 1 in C major,
  BWV 846, with no arranger individually named. Tracks 53 and 54 are marked bonus/unused.
- VGMdb game entry `product/9660` and release `13135`: game credits — Main Theme composer
  Ian McDonald; BGM by Takayuki Negishi, Studio PJ (Kennosuke Suemura), T's MUSIC
  (Satoshi Miyashita, CHAMY); no per-track split between the BGM composers is published.
- Sega Retro `Wachenröder/Technical_information`: the game disc's CD-DA track list with
  titles, durations and per-track composer — track 3 *Blind Girl* (3:51), track 4
  *DAY DREAM* (2:42), track 5 *CATASTOROPHE* (2:36), all composed by Ian McDonald; track 2
  is the CD Warning message (0:14).
- Community gamerips (zophar.net, khinsider gamerip) with identifier-only names
  (`BGM_00`..`BGM_32`, `GS-9183_03`..`05`): used only for spot audio/index checks. They
  carry no per-track titles.

Per-track status shown in the UI and stored in `manifest.json` (`credit_status`):

| Status | Tracks | Meaning |
|---|---|---|
| `confirmed` | CD-DA `cdda_03` (Blind Girl), `cdda_04` (DAY DREAM), `cdda_05` (CATASTROPHE) | Title and composer Ian McDonald confirmed by the Sega Retro game-disc track list; extracted durations 3:49 / 2:39.57 / 2:35.53 match 3:51 / 2:42 / 2:36. |
| `main-theme` | `bgm_000` (Main Title, 1:13) | Main theme credit Ian McDonald from the game credits; album title matched by order/duration (album 1:12). |
| `arrangement` | `bgm_011` (Raw Dream, 1:53) | Album track 13, Bach Prelude BWV 846 arrangement; arranger not named in official credits; album title matched by order/duration (album 1:53). |
| `collective` | `bgm_001`..`bgm_049` (49 tracks) | Official BGM collective credit (Takayuki Negishi; Kennosuke Suemura, Studio PJ; Satoshi Miyashita; CHAMY, T's MUSIC). Album titles #3–#51 are associated by order/duration — **not** an officially published per-stream map; later game streams are differently edited loops (album versions can be longer or shorter). |
| `unconfirmed` | `bgm_050` (`BGM 0x32`, 3:49) and the 41 short cues `bgm_051`..`bgm_091` | No official title/credit. `bgm_050` matches no album track duration and its audio is not the CD-DA CATASTROPHE; it is kept identifier-only pending verification. Short cues have no album entry. |

Pending notes (also written into `manifest.json`):

- Official sources publish no per-entry title/composer map for the 51 BGM.ACX streams;
  entries `BGM 0x00`–`0x31` follow the album order by correspondence (the first entries
  match album durations within about two seconds; the rest are differently edited game
  loops), which the UI labels explicitly as order/duration association.
- Per-track composer split among the BGM composers is unpublished and never invented.
- Album track 54 *Edvard's Song of Praise* (bonus/unused) has no matching stream or CD-DA
  track on the disc and is not in the playlist.
- CD-DA track 2 (CD Warning message) is excluded as non-music.

## Verification performed locally

- Linux portable build (`cmake --build --preset portable-linux`) and CTest (`wach_selftest`,
  `wach_launcher_test`, `wach_pad_test`) pass; unit tests cover catalogue integrity,
  playlist/repeat/shuffle logic, ADX header/decoder, WAV parser, manifest inspection,
  incomplete-library detection, config round-trip/defaults and translations.
- Real extraction on the user's reference disc produced 95/95 valid tracks (92 ADX +
  3 WAV, ~220 MB) in `music/`; re-running keeps the library complete without re-extracting
  valid files; deleting/invalidating files marks the library incomplete and re-extraction
  repairs only what is needed.
- Played through the real launcher UI with SDL's disk audio driver: the captured output is
  byte-exact to the decoded WAV/ADX samples scaled by the 80% volume (correlation 1.0),
  and the ADX decoder's PCM matches FFmpeg's decode of `bgm_000.adx` sample-for-sample.
- Screenshots checked for pt-BR accents, long titles/composer lists, focus behaviour and
  no clipping; reopening restores volume/repeat/shuffle/track from `launcher.json`.
- Windows: the launcher/music code is platform-neutral C++20 and part of the shared
  `wach_core`/SDL3 build exercised by the Windows CI presets; no Windows host is available
  in this workspace for local runtime testing.
