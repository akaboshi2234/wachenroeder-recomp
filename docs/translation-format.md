# Translation format — inspection findings (Step 1)

This document records what the two workspace dumps are and how the English fan translation is stored. All
facts below were measured with read-only inspection scripts; the reusable versions of those scripts live in
`tools/disc` and `tools/wachlib`.

## 1. Workspace artifacts

| Artifact | Size | Identification |
|---|---|---|
| `Wachenroeder (Japan).chd` | 391,197,669 bytes | Original Japanese disc, CHD v5, CD profile |
| `Wachenroder - t148/Wachenroder - t148.cue` + `Track 1.bin` … `Track 5.bin` | Track 1: 445,327,680 B; Track 2: 2,453,136 B; Track 3: 40,746,048 B; Track 4: 28,499,184 B; Track 5: 27,786,528 B | Pre-patched English fan translation, labelled **t148** |

### CUE sheet (t148)

- Track 1: `MODE1/2352`, INDEX 01 `00:00:00` → 189,340 sectors (equals file size ÷ 2352).
- Tracks 2–5: `AUDIO` with INDEX 00 pregaps (`00:02:00`, `00:01:74`, `00:01:74`, `00:01:74`):
  sector counts 1,043 / 17,324 / 12,117 / 11,814.
- Total 231,638 sectors, exactly matching the PVD "volume space size" (231,638) of the patched disc.

### CHD header (original)

- Tag `MComprHD`, version 5, header 124 bytes; compression slots `cdlz` (LZMA), `cdzl` (zlib), `cdfl` (FLAC).
- Logical bytes 567,064,512; hunk 19,584 (8 frames × 2,448); unit 2,448 (2,352 raw sector + 96 subcode).
- 28,956 hunks; CHT2 metadata: Track 1 `MODE1_RAW` 189,337 frames; Track 2 AUDIO 1,043 (pregap 150);
  Track 3 AUDIO 17,324 (pregap 149); Track 4 AUDIO 12,117 (pregap 149); Track 5 AUDIO 11,814 (pregap 149).
- Track 1 hunks use `cdlz` (18,337), `cdzl` (5,330) and `cdfl` once (hunk 25, frames 200–207); audio tracks are
  FLAC-compressed with self-references.
- PVD volume size 231,635 = 189,337 + 1,043 + 17,324 + 12,117 + 11,814.

The t148 disc has **3 more data sectors** than the original. The extra sectors come from the rebuilt ISO
layout, not from extra content (same 475 root entries: 471 data files + 4 `CDDA*` audio-area placeholders;
FMV/audio untouched).

## 2. IP.BIN (both discs, sector 0)

| Field | Offset | Length | Value |
|---|---|---|---|
| Hardware ID | 0x00 | 16 | `SEGA SEGASATURN ` |
| Maker ID | 0x10 | 16 | `SEGA ENTERPRISES` |
| Product number | 0x20 | 10 | `GS-9183   ` |
| Version | 0x2A | 6 | `V1.005` |
| Release date | 0x30 | 8 | `19980701` |
| Device info | 0x38 | 8 | `CD-1/1  ` |
| Area symbols | 0x40 | 10 | `JT` (+ padding) |
| Peripherals | 0x50 | 16 | `J` (+ padding) |
| Game title | 0x60 | 112 | `WACHENRODER` |
| IP size | 0xE0 | 4 | `0x00001800` |
| Master stack | 0xE8 | 4 | `0x00000000` |
| Slave stack | 0xEC | 4 | `0x00000000` |
| First-read address | 0xF0 | 4 | `0x06004000` (WRAM-H + 0x4000) |
| First-read size | 0xF4 | 4 | 0 (load whole file) |

The IP.BIN of the boot sector is unchanged by the translation (date/serial/title still Japanese-release
metadata).

## 3. ISO9660 layout

- Both discs: 475 root entries (flat root directory — 471 data files + 4 `CDDA*` audio-area placeholders), PVD at LBA 16, root directory at LBA 20.
- File families (by extension): 250 `.PAC`, 192 `.PS`, 18 `.CAK` (FMV), 2 `.ACX` (`BGM.ACX` ≈ 134 MB,
  `VOICE.ACX`), 3 `.BIN` (`SE_ALL1/2/3.BIN`), 1 `.HED` (`SOUND.HED`), 1 `.BAK`, 3 `.TXT` (Japanese
  `WACH_CPY/ABS/BIB.TXT`, Shift-JIS, unchanged), plus no-extension entries `0;1` (boot executable, 404,832
  bytes) and four `CDDA*` dummy entries.
- Noteworthy entries: `MEM01`–`MEM17.PAC`, `MM01`–`MM31.PS`, `EVTTK01`–`EVTTK61.PAC` + `EVTTK99.PAC`,
  `VTKALL.PAC`, `ASCII.PAC`, `OPMES.PAC`, `TITLE.PAC`, `TITLEBG.PAC`, `PSEL.PAC`, `STDAT.PAC`.
- **Reordering:** on t148, `ASCII.PAC`, `OPMES.PAC`, `EVTTK04.PAC` and `VTKALL.PAC` sit near the end of the
  data area (LBA 189,190–189,313), and other files were shifted; 385 entries changed LBA and/or size.

### Archive header observation (both discs)

PAC and PS files start with a **big-endian 32-bit entry count**, then 32-bit offsets (example: `MEM01.PAC`
begins `00 00 00 30` → 48 entries; `TITLE.PAC` 24; `BACKUP.PAC` 12), followed by sub-blocks that do not decode
as plain stored data — the sub-block compression is **unidentified**. `TODO(re)` in `data/formats.json`.

## 4. What the fan translation actually changed

Comparison method: decode Track 1 user data of the CHD (CD-frame → 2,048-byte user sector), extract every
ISO9660 file from both discs, compare SHA-256 digests. The 3 extra sectors are trimmed by ISO sizes, so the
comparison is file-accurate.

| Class | Count | Notes |
|---|---|---|
| Identical content | **301** | 88 in place + 213 relocated unchanged (graphics, FMV, audio, most `.PS`) |
| Audio-area references (not data) | **4** | `CDDA1`–`CDDA4` point into the audio tracks; never read or hashed as data |
| Changed — modified in place | **2** | `0;1` and `BACKUP.PAC` |
| Changed — resized and relocated | **165** | all changed data files except the two in-place files and the three moved-same-size files |
| Changed — relocated with same size but different bytes | **3** | `FINBG.PS`, `OP_02.PS`, `ROLL_BG.PAC` |
| **Total changed** | **170** | total size 8,971,602 B → 8,946,895 B |

301 identical + 170 changed + 4 audio-area placeholders = 475 root entries in both discs.

Changed files by family:

| Family | Changed | What it likely is (hypothesis — `TODO(re)`, not confirmed) |
|---|---|---|
| `EVTTK01`–`EVTTK61`, `EVTTK99` (`.PAC`) | 61 (only `EVTTK58` untouched) | Event talk scripts: dialogue/narration text |
| `MM01`–`MM31` (`.PS`) | 31 | Scene/module text or scripted backgrounds |
| `RAND00`–`RAND30` (`.PAC`) | 30 (one number unused) | Short text blocks (battle/random lines?) |
| `WB_01`–`WB_14` (`.PAC`) | 14 | Text/data archive |
| `INTR_00`–`INTR_09` (`.PS`) | 10 | Intro sequences (sizes shrank ~1.1–1.6 KB each) |
| `SENG00`–`SENG08` (`.PAC`) | 9 | Text/data archive |
| `ASCII.PAC` | 1 | Grew 89,949 → 103,117 B (+13,168) — likely the Latin font/tile set used by the patch |
| `OPMES.PAC` | 1 | Grew 3,235 → 11,464 B (+8,229) — likely option/menu messages |
| `TITLE.PAC`, `TITLEBG.PAC`, `PSEL.PAC`, `STDAT.PAC`, `SHOPDATA.PAC`, `ROLL_BG.PAC`, `TACTEVT.PAC`, `VTKALL.PAC`, `BUP_DATA.PAC`, `BACKUP.PAC` | 1 each | Menus, shop, status, save/load UI, title |
| `FINBG.PS`, `OP_02.PS`, `ROLL_BG.PAC` | 1 each | Moved, same size, different bytes |
| `0;1` (boot executable) | 1 | 1,210 bytes differ in many small ranges (hooks/font/text handling) |

Untouched (byte-identical): all 18 `.CAK` FMV movies, both `.ACX` audio archives, `SOUND.HED`, the three
`.BIN` sound files, the three Japanese `.TXT` files, and 274 other unchanged data files — 301 identical data
files in total. The four `CDDA*` audio-area placeholders are not data and are excluded from the counts.

### Why this matters for our localization

1. **There is no script to import.** The fan translation is baked into recompressed PAC/PS archives, so
   extracting `ref_en` requires reversing the archive compression first. Until then `ref_en` entries stay
   `null`; `original_jp` extraction is blocked on the same step.
2. **The fan translation is machine-assisted** (per community release coverage) and cannot be trusted as a
   style or accuracy authority. It is useful as a **read-only alignment aid**: which file contains which lines,
   line-length norms, and a sanity check for meaning.
3. **Text budgets are tight.** EVTTK archives changed by tens to a few hundred bytes when swapping Japanese
   for English; pt-BR is typically longer than English, so our layout validation and `max_width`/`max_lines`
   metadata are essential.
4. **Font/layout changes live in the executable.** The translation changed `0;1` in place and grew `ASCII.PAC`,
   confirming that Latin glyphs were added. Our pt-BR build needs full diacritic coverage; the opt-in font
   replacement path avoids touching the original executable.

## 5. Reproducing this inspection

```bash
python tools/disc/inspect_disc.py --disc "path/to/Wachenroeder (Japan).chd"
python tools/disc/inspect_disc.py --disc "path/to/Wachenroder - t148/Wachenroder - t148.cue" --list
python tools/disc/compare_discs.py --original "path/to/Wachenroeder (Japan).chd" \
    --translated "path/to/Wachenroder - t148/Wachenroder - t148.cue" \
    --markdown reference/disc-diff.md --json reference/disc-diff.json
```

The CHD reader in `tools/wachlib/chd.py` needs an `ffmpeg` executable only for the single `cdfl` hunk inside
Track 1; set `WACH_FFMPEG` or install `ffmpeg` / `imageio-ffmpeg`.

## 6. Open questions (`TODO(re)`)

- PAC/PS sub-block compression format and decompression.
- Text encoding inside EVTTK/MM/RAND/etc. (likely Shift-JIS or a custom glyph-index encoding) and control codes.
- Which archive streams are text vs. graphics/audio; whether `ASCII.PAC` is a font.
- Boot executable `0;1` structure: load module map, text-rendering routines, patch hunks (compare t148 vs.
  original to learn where text pointers are consumed).
- Sound: `SOUND.HED`, `SE_ALL1/2/3.BIN`, `BGM.ACX`, `VOICE.ACX` formats; MC68EC000 driver execution.
- Whether a two-disc release exists; this disc is `CD-1/1` only.
