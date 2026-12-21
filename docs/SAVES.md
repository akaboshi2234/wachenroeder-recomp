# Save slots

In a running game use **F5** to save to slot 2 and **F9** to load it. **F6** opens the save picker (2–10), **F10** the load picker (1–10). Use arrows, Enter to confirm or Esc to cancel. The machine pauses while choosing. Slot **1** is automatic only. The launcher shows thumbnails under Partidas salvas; Continuar resumes the most recently written valid slot. Jogar still boots the disc.

Each `<data>/saves/N/current.lstr` holds a 160×112 thumbnail and machine state after a complete frame, not an input recording. The v1 little-endian format is local to this runtime, not compatible with London or emulators. Keep the same disc, BIOS, module and build. A disc layout fingerprint helps catch mismatches; it is not content authentication. Only load your own files. Use one instance per directory.

The writer closes and rereads a temporary file, verifies its checksum and layout, then rotates a valid current file to `previous.lstr` before publishing. If current is missing or damaged, loading tries previous, including its own preview. A bad current never replaces a good previous. If both fail, the running machine is unchanged. Copy the entire saves directory for off-device backups. The game's existing `backup_ram.bin` stays at its configured path; the first load preserves a separate `.legacy` copy without overwriting it on later launches. Loading a slot restores guest backup memory, not the disk image on the host; only subsequent guest writes persist there.

## Automatic checkpoints

The runtime observes CD reads against the disc's ISO directory. A new story, backdrop, map or shop resource arms a save after 90 frames, coalescing nearby loads. The prologue was verified on disc (`KT_01.PS`, frame 657 with the integration replay). Battle completion is **inferred** from a tactical resource (`MM*.PS`, `TACTEVT.PAC`, `RAND*`) followed by story/map return, including return to the same event. Title and game-over cancel pending saves. This is not a decoded victory flag: a mid-battle dialogue may trigger a save, or a transition without a visible disc read may be missed. Tactical transitions are unit-tested, not verified through a full battle. Keep manual checkpoints too.

## Verification

CTest includes `wach_saves_test` and (SDL3) `wach_pad_test`. For the optional Linux disc integration run `python3 tests/saves_disc.py build-portable/WachRecomp /path/to/prepared/data`. It uses a temporary saves folder, compares every resumed frame checkpoint plus the final image against uninterrupted play, then corrupts a manual snapshot and checks recovery. For diagnostics `--load-slot N` restores at startup and `--save-slot N` saves on exit. Headless runs do not autosave unless passed `--autosave`.
