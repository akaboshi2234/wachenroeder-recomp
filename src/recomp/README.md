# `src/recomp/` — generated recompiled code (M2)

This directory holds generated artefacts only. No generated code is committed.

- `sh2_lift.{hpp,cpp}` — in-process C++ port of `sh2_disasm.py` + `discover.py` +
  `lift.py` used by the portable BYOA launcher (`WachRecomp --prepare`) so no Python
  installation is needed on the player's machine. Output is byte-identical to `lift.py`.
- `generated/` — output of `tools/recomp/lift.py` (or the portable C++ lifter):
  `blocks_gen.cpp` / chunked `blocks_gen_*.cpp` plus optional headers. Everything in
  `generated/` except `.gitkeep` and `blocks_stub.cpp` is gitignored.
- Generated translation units register blocks with `WACH_REGISTER_BLOCK_META` (see
  `src/runtime/recomp.hpp`) using the ABI `void block_fn(Sh2& cpu, Bus& bus)`, including the
  block byte size and worst-case SH-2 cycle cost.
- CMake: `-DWACH_GENERATED_BLOCKS_DIR=<dir>` (or `-DWACH_GENERATED_BLOCKS=<file>`) compiles the
  generated chunks directly into `wach`; when unset, `generated/blocks_gen.cpp` is used if
  present, otherwise the tracked `blocks_stub.cpp` keeps the tree buildable without game assets.
- Self-modifying code: the runtime (`BlockRegistry::note_code_write` + Bus WRAM-H write hook)
  invalidates AOT dispatch for any 4 KiB code page written at runtime, falling back to the
  interpreter for that page.
- Until a block is lifted, the interpreter fallback executes it and records a hit. The
  fallback log (`logs/fallback.jsonl`) drives `tools/recomp/blockdb.py`.

Do not hand-edit generated files; fix the lifter and regenerate.
