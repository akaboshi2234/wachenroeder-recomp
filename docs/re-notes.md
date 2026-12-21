# Reverse-engineering notes & `TODO(re)` registry

Everything here is either **Observed** (measured from the workspace dumps, reproducible with `tools/disc/`)
or **TODO(re)** (unknown — do not guess). When a TODO is resolved, add the evidence (command/trace/offset)
next to it and update `data/formats.json`.

## Disc / boot

| Item | Status | Notes |
|---|---|---|
| Disc identity | Observed | IP.BIN: `SEGA SEGASATURN `, `SEGA ENTERPRISES`, `GS-9183   `, `V1.005`, `19980701`, `CD-1/1  `, area `JT`, peripheral `J`, title `WACHENRODER`. PVD volume `WACHENRODER`. |
| Boot file | Observed | ISO9660 `0;1`, LBA 34, 404,832 bytes, loaded to `0x06004000` (IP.BIN 0xF0); IP size `0x1800`. **TODO(re):** code/data layout inside `0;1` (entry point offset, main loop, CD read path, text/font hooks). |
| IP.BIN security code | TODO(re) | Standard Saturn boot flow validates the security ring code; the user BIOS handles it in M1. HLE boot must not embed Sega code. |
| Region/area checks | Observed | Area `JT` (Japan/Taiwan? standard Saturn area symbols) — JP disc. **TODO(re):** whether `0;1` checks region itself. |
| t148 translation boot patch | Observed | `0;1` differs in 1,210 bytes (small ranges at `0x2800+`, `0x5306+`, etc.) vs. original. **TODO(re):** disassemble ranges to identify patched functions (probably hardware ID / font / text routines). |

## Campaign structure — chapter selector not applicable (GS-9183)

The campaign progresses through scenes, locations and tactical battles. The
completion conditions belong to battles; we found no separate story chapter
with an identifiable start and clear event. Do not turn file loads or autosave
triggers into chapter unlocks.

**Disc check.** On both the original cooked track and t148 (Track 1, 2048
payload bytes at offset 16 per 2352-byte sector), `wachlib.iso9660.Iso9660`
returned 475 root files. Compare `list_files()` display names with the ASCII
names in `read_file('0')`. First and last name offsets relative to that file
are identical on both discs, spaced 18 bytes apart within each group:

| Group | Entries | First / last offset |
|---|---:|---|
| `MM01`–`MM31.PS` | 31 | `0x5fd9e` / `0x5ffba` |
| `EVTTK01`–`EVTTK61.PAC`, then `EVTTK99.PAC` | 62 | `0x60ae8` / `0x60f32` |
| `INTR_00`–`INTR_09.PS` | 10 | `0x60f7a` / `0x6101c` |

These are resource lists, not a chapter index. Neither executable contains
`chapter`, `kapitel` or `episode` as case-insensitive ASCII. This search alone
cannot rule out compressed text. As an independent check, the
[gameplay guide](https://gamefaqs.gamespot.com/saturn/574646-wachenroder/faqs/6793)
identifies the name and number on the victory screen as **the battle**. It
lists battles 1–31 separately from scenes and locations, with battles 28–31
all after the last save location. The count matches `MM`, but does not prove
a file-to-stage mapping or a second progression system.
Local playback checked the narrated prologue (frame 950, input cadence from
`tests/saves_disc.py`), not a full campaign. The existing launcher placeholder
is not disc evidence. No chapter manifest, replay or unlock logic was added.

## Filesystem & archives

| Item | Status | Notes |
|---|---|---|
| ISO9660 | Observed | 475 root entries, flat directory (471 data files + 4 `CDDA*` audio-area placeholders; between the discs: 301 identical data files, 170 changed data files, 4 audio-area references); PVD LBA 16, root LBA 20 len 22,528. Track 1 = 189,337 frames (orig) / 189,340 (t148). |
| PAC/PS container header | Observed | Big-endian u32 count followed by u32 offsets (e.g. `MEM01.PAC` 0x30 = 48 entries; `TITLE.PAC` 24; `BACKUP.PAC` 12). |
| PAC/PS sub-block compression | **TODO(re)** | Sub-blocks after the offset table are compressed with an unidentified format. Must be reversed before text/script extraction. Check classic Saturn LZSS/PRS/RLE variants, but do not assume. |
| `EVTTK*.PAC` (62 files incl. `EVTTK99`) | Observed / TODO(re) | Event talk scripts; 61 changed in t148, resized by small deltas (`EVTTK58` untouched); likely text containers. Format TODO(re). |
| `MM*.PS` (31), `INTR_*.PS` (10), `FINBG.PS`, `OP_02.PS` | Observed / TODO(re) | Changed in t148. `.PS` likely shares the PAC-like container header; contents/role unknown (`MM` may be map/scene scripts; `INTR` intro). TODO(re). |
| `RAND*.PAC` (30), `WB_*.PAC` (14), `SENG*.PAC` (9) | Observed / TODO(re) | Changed in t148; text/data presumed. TODO(re). |
| `ASCII.PAC` | Observed / TODO(re) | 89,949 → 103,117 B (+13,168) in t148; likely Latin glyph/font archive. **TODO(re):** glyph format, width table, encoding. |
| `OPMES.PAC` | Observed / TODO(re) | 3,235 → 11,464 B (+8,229) in t148; likely option/menu messages. TODO(re). |
| UI files (`TITLE`, `TITLEBG`, `PSEL`, `STDAT`, `SHOPDATA`, `TACTEVT`, `VTKALL`, `ROLL_BG`, `BUP_DATA`, `BACKUP`) | Observed / TODO(re) | Changed in t148; roles guessed from names only. TODO(re). |
| `MEM01`–`MEM17.PAC` and other archives outside the changed list | Observed | Identical content between discs (many relocated only). Format TODO(re). |
| FMV `.CAK` (18 files) | Observed | All byte-identical between discs; never touched by the translation. Video codec TODO(re) (M3 scope; not needed for faithful play until FMV support). |
| `.TXT` files | Observed | `WACH_CPY/ABS/BIB.TXT` are Shift-JIS Japanese, unchanged. |
| Sound files | Observed / TODO(re) | `SOUND.HED`, `SE_ALL1/2/3.BIN`, `BGM.ACX` (~134 MB), `VOICE.ACX` identical between discs. Formats and MC68EC000 driver execution TODO(re). |

## Text / localization

| Item | Status | Notes |
|---|---|---|
| Text encoding in scripts | TODO(re) | Possibly Shift-JIS or custom glyph indices. No plaintext English found in changed archives. |
| Control codes | TODO(re) | Needed for `control_codes` validation. Placeholders `{NAME}`/`%s` used by the validator are our own schema, not yet mapped to game codes. |
| Textbox geometry / `max_width` / `max_lines` | TODO(re) | Derive from VDP2/VDP1 rendering once text rendering is found; until then `max_width` may be `null`. |
| Font format & glyph metrics | TODO(re) | Original font is likely 1bpp/4bpp tiles; diacritic glyphs may not exist in the JP font → font extension or replacement needed for pt-BR. |
| Text display hook / string pointer | TODO(re) | Needed for M4 runtime injection. |
| Fan translation attribution | Partially verified | Folder label `t148`; community coverage attributes the English patch to Pale Abyss (v1.45+ reported Oct 2026, later t148). **TODO:** confirm before publishing credits. Do not redistribute its text. |

## Hardware behaviour to pin (from SaturnRecomp HARDWARE.md / official manuals)

These are platform facts with confidence markers in the reference documents; items marked `TODO(hw)` need
pinning against Mednafen/official manuals before M1/M3 completion.

| Area | M0 code | Open points |
|---|---|---|
| SH-2 cores | `sh2.hpp/.cpp` | Full SH-2 instruction set, delay slots, MAC saturation, DIVU latency, on-chip peripherals (INTC, FRT, WDT, BSC, DIVU), cache semantics (4 KiB 4-way, non-coherent between CPUs). |
| Clocks | `types.hpp` | 320/352 mode switching via SMPC `CKCHG320`/`CKCHG352` (26.8741 / 28.63636 MHz SH-2). NTSC master 53.693175 MHz. |
| SCU | `scu.hpp/.cpp` | Interrupt vectors/levels, DMA channels 0–2 (indirect mode, start factors, bus restrictions), timers 0/1, DSP (instruction encoding to pin from Mednafen). |
| SMPC | `smpc.hpp/.cpp` | Commands (SSHON, INTBACK, CKCHG*, SETTIME…), RTC, controller encoding (digital + 3D pad). |
| CD block | `cd_block.hpp/.cpp` | Register semantics at `0x25890000`, command set, filter/selector/partition chain, HIRQ bits, authentication response `0x04`, double-speed timing. |
| VDP1 | `vdp1.hpp/.cpp` | Command list semantics, formats, mesh/gouraud/clipping, draw-end timing. |
| VDP2 | `vdp2.hpp/.cpp` | Register map (ST-058), VRAM/CRAM bank mapping, cycle patterns, timing (dots/lines/blanking), compositing rules. |
| SCSP / MC68EC000 | `scsp.hpp/.cpp`, `m68k.hpp/.cpp` | Slot register bit layout, DSP effects microcode format, timers/DMAC, 68k reset vector loading (`SOUND.HED`?). |
| CD-DA | `cdda.hpp/.cpp` | Routing CD-DA through SCSP external input, pregap handling, volume registers. |
| BIOS / boot | `bios.hpp/.cpp` | User BIOS loading works only when the user supplies a 512 KiB dump; clean-room HLE boot is `TODO(M1)`. |
| Backup RAM | `backup.hpp/.cpp` | 32 KiB image format; whether the game uses internal backup or cartridge. |
| Save states | — | Full serialization of CPU + devices + RAM + cache/TLB-less state (`TODO(M3)`). |

## Verification / recompilation

| Item | Status | Notes |
|---|---|---|
| Hot blocks | Observed (M2) | 380-frame headless boot→title run (`cache/track1.iso`, pure-interpreter build): the fallback JSONL log has 2,747 dynamic blocks (2,704 master, 43 slave) covering `0;1`, the IP.BIN AIP entry region (from `0x06002E00`) and the HLE work-area stubs (`0x06000610`). `discover.py` recursive descent from those seeds recovers 5,206 liftable CFG blocks inside `0;1` (5,121 master, 85 slave; 57,392 bytes; block start/end from direct branches, call returns, delay slots and fallback splits). `lift.py` emits chunked `blocks_gen_*.cpp` translation units with size/max-cycle metadata. |
| Module load events | TODO(M1) | Code is loaded from CD into RAM; block identity should include module context. Need to hook CD block DMA/load target. In the boot/title run only the boot module `0;1` (plus IP.BIN/HLE regions) executes, so boot-block lifting needs no module overlays yet. |
| Slave SH-2 usage | Observed (M2) | SMPC enables the slave (`SSHON`); in the 380-frame boot/title run it executes 166,384,701 instructions (PC `0605ED02`, 0 illegal) and its 85 lifted blocks have state/hash parity with the interpreter. |
| MC68EC000 sound driver | TODO(re) | Confirm whether `SOUND.HED` loads a 68k reset-vector image into sound RAM (compare with `SDDRVS.TSK` pattern from other Saturn titles but do not assume). Sound RAM hashes match AOT vs interpreter; driver execution is not yet reverse-engineered. |
| Self-modifying code | Observed / handled | **Observed:** the game rewrites its own code in WRAM. At frame 157 a master write from PC `0x06047296` stores `0xF4088BFA` at `0x060526B6`, turning `ADD #8,R4` (`0x7408`) into `0xF408` (illegal/FPU encoding on SH7604). Because the interpreter re-fetches memory, that loop then stops advancing R4 and counts one illegal instruction per iteration (master total 694 illegal at frame 380), whereas an AOT block lifted from the static image kept executing the old `ADD #8,R4` and diverged in WRAM from frame 164 on. **Handled:** `BlockRegistry` tracks the 4 KiB canonical physical pages containing registered blocks and `System` forwards every WRAM-H bus write (including cache-through aliases) to it; any written code page permanently disables AOT dispatch for that page, so it falls back to the interpreter (live fetch). 6 code pages are invalidated in the 380-frame run; AOT and interpreter match exactly afterwards. **TODO(M1/hw):** on real SH7604 `0xF408` raises an illegal-instruction exception (vector 4); the interpreter currently only counts it as illegal and continues — model that exception before calling the CPU core hardware-accurate. |
| Oracle harness | Partial (M2) | External oracle (Ymir/Mednafen) harness still TODO(M2). The deterministic AOT-vs-interpreter check works end-to-end via `tools/recomp/aot_pipeline.py` + `tools/recomp/verify_trace.py`: 380 frames × 6 fields (`master`, `slave`, `wram_h`, `vram`, `cram`, `sound_ram`) = 2,280 comparisons, 0 mismatches. Final frame-380 checkpoint identical in both builds: `master=174f5fdbc0700ced`, `slave=6f6ea8ae5f181ba5`, `wram_h=1596766edcae87e7`, `vram=c785f188d0de1fba`, `cram=4552e0799d17c4a3`, `sound_ram=3be848cae5d4691c`; master PC `06052E62` (144,595,996 instructions, 694 illegal), slave PC `0605ED02` (166,384,701 instructions). AOT build with `-DWACH_GENERATED_BLOCKS_DIR`: 5,206 blocks registered, 112,129,143 dispatches, 72,026,935 AOT hits, 40,102,208 fallback hits, 5,287 blocks seen, 6 self-modified code pages invalidated, framebuffer PPM byte-identical to the interpreter run (`cmp`). |
| CHD in runtime | TODO(M1) | C++ runtime reads CUE/BIN first; CHD either via libchdr (BSD-3-Clause) or user conversion. Python tools already read CHD v5. |

### M2 reproducible check

```bash
# Pure-interpreter baseline build + tests (from the repo root; cmake/ninja from ~/tools/bin)
cmake --preset linux-release && cmake --build --preset linux-release
ctest --test-dir build/linux-release --output-on-failure
python3 -m unittest discover -s tools/tests -v               # 44 tests, incl. discover/lift/verify_trace

# Discover -> lift -> AOT build (-DWACH_GENERATED_BLOCKS_DIR) -> AOT run -> trace compare
python3 tools/recomp/aot_pipeline.py --disc cache/track1.iso --frames 380 \
    --workdir cache/aot --aot-build-dir build/aot \
    --screenshot-png "$HOME/.hermes/reports/wachenroeder/latest.png"
```

The pipeline finishes with `Frames: runtime=380 oracle=380 compared=380 fields compared=2280` +
`OK: traces match` (exit code 0) and leaves the per-step logs/JSON under the gitignored
`cache/aot/` (`blocks.json`, `blocks.sqlite`, `generated/blocks_gen_*.cpp`, `aot_report.txt`,
`verify_report.json`). The linked blocks satisfy the interpreter semantics instruction by
instruction (delay slots, per-instruction interrupt delivery at block boundaries, MAC/DIV flags,
TRAPA/RTE/RTS, on-chip register accesses) and the compiler emits `WACH_REGISTER_BLOCK_META`
worst-case cycle costs so the 16-cycle master/slave scheduler interleaving stays identical.
