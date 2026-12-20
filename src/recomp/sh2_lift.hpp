// sh2_lift.hpp - in-process SH-2 block discovery and C++ lifting for the
// portable launcher (BYOA: inputs are the user's own extracted module image;
// outputs are local, never tracked).
//
// This is a C++ port of the reference Python pipeline
// (tools/recomp/sh2_disasm.py + discover.py + lift.py) so the portable
// executable can prepare recompiled blocks with no Python installation.
// Generated code mirrors the reference emitter byte for byte and targets the
// same runtime ABI (src/runtime/recomp.hpp).
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "runtime/types.hpp"

namespace wach::recomp {

// One decoded SH-2 instruction (subset of sh2_disasm.Instruction used by the
// lifter; text matches the Python disassembler formatting).
struct DecodedInsn {
    std::string text;
    bool known = true;
    bool delayed = false;
    bool has_target = false;
    u32 target = 0;
};

DecodedInsn decode_sh2(u16 word, u32 pc);

// CFG discovery result for one basic block.
struct LiftBlock {
    std::string cpu;  // "master" or "slave"
    u32 pc = 0;
    u32 size = 0;
    bool liftable = true;
    std::string end = "max_instructions";
};

struct Seed {
    CpuRole cpu = CpuRole::Master;
    u32 pc = 0;
};

// Recursive-descent CFG recovery: seeds plus branch/delay-slot discovery,
// matching tools/recomp/discover.py.
std::vector<LiftBlock> discover_blocks(const std::vector<u8>& image, u32 base, const std::vector<Seed>& seeds,
                                       int max_block_insns = 128, std::string* error = nullptr);

// Emits C++20 source for one block (same format as tools/recomp/lift.py).
std::string emit_block_source(const std::vector<u8>& image, u32 base, const LiftBlock& block, u32& max_cycles,
                              std::string* error = nullptr);

// Lifts *blocks* into chunked blocks_gen_NNN.cpp files under out_dir (old
// blocks_gen_*.cpp are removed first), matching `lift.py --out-dir`.
bool lift_blocks_to_dir(const std::vector<u8>& image, u32 base, const std::vector<LiftBlock>& blocks,
                        u32 chunk_size, const std::string& out_dir, int* written_files = nullptr,
                        std::string* error = nullptr);

// Writes the block description JSON (same schema as discover.py --out).
bool write_blocks_json(const std::vector<LiftBlock>& blocks, u32 base, std::size_t image_size,
                       const std::string& path, std::string* error = nullptr);

}  // namespace wach::recomp
