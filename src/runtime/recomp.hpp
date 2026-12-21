// recomp.hpp - statically recompiled block ABI, fallback counters and JSONL export.
//
// Every basic block is keyed by (cpu role, canonical physical PC). It is either
// a C++ function emitted by tools/recomp (M2) and registered through
// WACH_REGISTER_BLOCK, or it runs through the SH-2 interpreter fallback (M1).
// Fallback hits are recorded per block and exported as JSONL that
// `tools/recomp/blockdb.py import-fallback` consumes directly.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include "runtime/abi.hpp"
#include "runtime/types.hpp"

#ifndef WACH_MODULE_API
#if defined(_WIN32) && defined(WACH_MODULE_EXPORTS)
// The portable build loads locally compiled block modules (wachblocks.dll)
// that resolve the runtime ABI from the executable's import library.
#define WACH_MODULE_API __declspec(dllexport)
#else
#define WACH_MODULE_API
#endif
#endif

namespace wach {

class Sh2;
class Bus;

// ABI of a recompiled basic block: it operates on the shared CPU state and
// the bus, ending with the next PC written to Sh2::state().pc.
using BlockFn = void (*)(Sh2& cpu, Bus& bus);

enum class EdgeKind : u8 {
    Branch = 0,
    Call = 1,
    Fallthrough = 2,
    Indirect = 3,
};

constexpr std::string_view edge_kind_name(EdgeKind kind) {
    switch (kind) {
        case EdgeKind::Branch: return "branch";
        case EdgeKind::Call: return "call";
        case EdgeKind::Fallthrough: return "fallthrough";
        case EdgeKind::Indirect: return "indirect";
    }
    return "branch";
}

struct BlockKey {
    CpuRole cpu = CpuRole::Master;
    u32 pc = 0;
    friend constexpr bool operator==(const BlockKey&, const BlockKey&) = default;
};

struct BlockKeyLess {
    constexpr bool operator()(const BlockKey& a, const BlockKey& b) const {
        if (a.cpu != b.cpu) {
            return static_cast<u8>(a.cpu) < static_cast<u8>(b.cpu);
        }
        return a.pc < b.pc;
    }
};

struct EdgeKey {
    CpuRole cpu = CpuRole::Master;
    u32 pc = 0;
    EdgeKind kind = EdgeKind::Branch;
};

struct EdgeKeyLess {
    constexpr bool operator()(const EdgeKey& a, const EdgeKey& b) const {
        if (a.cpu != b.cpu) {
            return static_cast<u8>(a.cpu) < static_cast<u8>(b.cpu);
        }
        if (a.pc != b.pc) {
            return a.pc < b.pc;
        }
        return static_cast<u8>(a.kind) < static_cast<u8>(b.kind);
    }
};

class BlockRegistry {
    friend class StateArchive;
public:
    // Dispatch metadata for a registered AOT block. max_cycles is the static
    // worst-case SH-2 cycle cost of the whole block (0 = unknown/legacy), used
    // by the scheduler to run a block only when it fits the remaining quantum
    // so AOT/interpreter interleaving stays cycle-identical.
    struct BlockEntry {
        BlockFn fn = nullptr;
        u32 size = 0;
        u32 max_cycles = 0;
    };

    struct BlockStats {
        u32 size = 0;            // block size in bytes (0 = unknown)
        std::string module;      // load module identity, e.g. "0;1"
        u64 hits = 0;            // total dispatches (AOT + fallback)
        u64 fallback_hits = 0;   // dispatches through the interpreter fallback
        u32 first_frame = 0;
        u32 last_frame = 0;
        bool has_frames = false;
        std::map<EdgeKey, u64, EdgeKeyLess> edges;  // outgoing edges and their hit counts
    };

    void clear();

    // Called by generated code (usually through WACH_REGISTER_BLOCK).
    WACH_MODULE_API void register_block(CpuRole cpu, u32 pc, BlockFn fn, std::string module = {}, u32 size = 0,
                                        u32 max_cycles = 0);
    // Returns nullptr when the block must run through the interpreter fallback.
    BlockFn lookup(CpuRole cpu, u32 pc) const;
    // Full dispatch metadata for the budget-aware AOT fast path.
    BlockEntry lookup_dispatch(CpuRole cpu, u32 pc) const;

    // Active module label attached to blocks seen for the first time.
    // TODO(M1): update on CD-block module load events.
    void set_active_module(std::string module) { active_module_ = std::move(module); }
    const std::string& active_module() const { return active_module_; }

    // Fallback interpreter accounting (M1 interpreter calls these).
    void record_fallback_hit(CpuRole cpu, u32 pc, u32 size, u32 frame);
    // AOT block accounting (dispatcher calls this for registered blocks).
    void record_aot_hit(CpuRole cpu, u32 pc, u32 size, u32 frame);
    // Control-flow edge accounting for the block database.
    void record_edge(CpuRole from_cpu, u32 pc, CpuRole to_cpu, u32 to_pc, EdgeKind kind);

    // Self-modifying code: any storage write that overlaps a canonical
    // physical 4 KiB page containing a registered block invalidates AOT
    // dispatch for that page, so execution falls back to the interpreter,
    // which fetches the live bytes. *physical_address* is honoured modulo the
    // 32 MiB canonical physical space; *size* is the written byte count.
    void note_code_write(u32 physical_address, u32 size);
    // Number of distinct code pages invalidated by writes so far.
    std::size_t invalidated_code_pages() const;
    // Number of writes that hit a code page (diagnostic counter).
    u64 code_page_write_count() const { return code_page_write_count_; }

    std::size_t block_count() const { return records_.size(); }
    std::size_t registered_count() const;
    u64 total_hits() const;
    u64 total_fallback_hits() const;
    u64 total_aot_hits() const;
    const std::map<BlockKey, BlockStats, BlockKeyLess>& records() const { return records_; }

    // JSONL records in deterministic (cpu role, pc) order; empty records produce "".
    std::string to_jsonl() const;
    // Writes to_jsonl() to *path*. The caller creates parent directories.
    bool write_jsonl_file(const std::string& path, std::string* error = nullptr) const;

private:
    static constexpr u32 kPageShift = 12u;
    static constexpr u32 kPageCount = 0x08000000u >> kPageShift;  // canonical 128 MiB space
    static constexpr std::size_t kPageWords = (kPageCount + 63u) / 64u;

    static bool bit_get(const std::array<u64, kPageWords>& bits, u32 page);
    static void bit_set(std::array<u64, kPageWords>& bits, u32 page);
    void mark_pages(std::array<u64, kPageWords>& bits, u32 address, u32 size);
    bool block_page_dirty(u32 pc) const;

    std::map<BlockKey, BlockStats, BlockKeyLess> records_;
    std::map<BlockKey, BlockEntry, BlockKeyLess> aot_functions_;
    std::string active_module_;
    std::array<u64, kPageWords> code_pages_{};        // pages with registered AOT blocks
    std::array<u64, kPageWords> dirty_code_pages_{};  // pages written after registration
    u64 code_page_write_count_ = 0;
};

// Process-wide registry populated by generated code at static-init time.
BlockRegistry& generated_blocks();

// Helper behind WACH_REGISTER_BLOCK; registers into generated_blocks().
struct BlockRegistrar {
    WACH_MODULE_API BlockRegistrar(CpuRole cpu, u32 pc, BlockFn fn, const char* module = nullptr, u32 size = 0,
                                   u32 max_cycles = 0);
};

#define WACH_DETAIL_CAT2(a, b) a##b
#define WACH_DETAIL_CAT(a, b) WACH_DETAIL_CAT2(a, b)

// Usage (in generated code):
//   WACH_REGISTER_BLOCK(CpuRole::Master, 0x06004000u, &block_master_06004000);
#define WACH_REGISTER_BLOCK(cpu_role, block_pc, fn)                                                       \
    namespace {                                                                                           \
    const ::wach::BlockRegistrar WACH_DETAIL_CAT(wach_block_registrar_, __LINE__)((cpu_role), (block_pc), \
                                                                                  (fn));                  \
    }

// Generated blocks register their byte size and worst-case cycle cost so the
// scheduler can keep the 16-cycle master/slave interleaving identical to the
// interpreter (a block only runs AOT when it fits the remaining quantum).
#define WACH_REGISTER_BLOCK_META(cpu_role, block_pc, fn, block_size, block_max_cycles)                    \
    namespace {                                                                                           \
    const ::wach::BlockRegistrar WACH_DETAIL_CAT(wach_block_registrar_, __LINE__)(                        \
        (cpu_role), (block_pc), (fn), nullptr, (block_size), (block_max_cycles));                          \
    }

}  // namespace wach
