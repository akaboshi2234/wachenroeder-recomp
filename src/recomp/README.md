# `src/recomp/` — generated recompiled code (M2)

This directory holds generated artefacts only. No generated code is committed in M0.

- `generated/` — output of `tools/recomp/lift.py`: `blocks_gen.cpp` plus optional headers.
  Everything in `generated/` except `.gitkeep` is gitignored.
- Generated translation units register blocks with `WACH_REGISTER_BLOCK` (see
  `src/runtime/recomp.hpp`) using the ABI `void block_fn(Sh2& cpu, Bus& bus)`.
- CMake: when `src/recomp/generated/blocks_gen.cpp` exists it is picked up by adding it to
  `WACH_CORE_SOURCES` (the M2 build integration step).
- Until a block is lifted, the interpreter fallback executes it and records a hit. The
  fallback log (`logs/fallback.jsonl`) drives `tools/recomp/blockdb.py`.

Do not hand-edit generated files; fix the lifter and regenerate.
