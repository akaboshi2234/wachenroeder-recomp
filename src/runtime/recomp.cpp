#include "runtime/recomp.hpp"

#include <fstream>
#include <sstream>

#include "platform/fs.hpp"

namespace wach {

namespace {

std::string format_pc(u32 pc) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out = "0x";
    for (int shift = 28; shift >= 0; shift -= 4) {
        out.push_back(kDigits[(pc >> shift) & 0xFu]);
    }
    return out;
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char raw : text) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(ch >> 4) & 0xFu]);
                    out.push_back(kHex[ch & 0xFu]);
                } else {
                    out.push_back(raw);
                }
                break;
        }
    }
    return out;
}

}  // namespace

bool BlockRegistry::bit_get(const std::array<u64, kPageWords>& bits, u32 page) {
    return (bits[page >> 6] & (1ull << (page & 63u))) != 0;
}

void BlockRegistry::bit_set(std::array<u64, kPageWords>& bits, u32 page) {
    bits[page >> 6] |= (1ull << (page & 63u));
}

void BlockRegistry::mark_pages(std::array<u64, kPageWords>& bits, u32 address, u32 size) {
    address &= 0x07FFFFFFu;
    if (size == 0) {
        bit_set(bits, address >> kPageShift);
        return;
    }
    const u32 first = address >> kPageShift;
    const u32 last = (address + size - 1u) >> kPageShift;
    for (u32 page = first; page <= last && page < kPageCount; ++page) {
        bit_set(bits, page);
    }
}

bool BlockRegistry::block_page_dirty(u32 pc) const {
    return bit_get(dirty_code_pages_, (pc & 0x07FFFFFFu) >> kPageShift);
}

void BlockRegistry::note_code_write(u32 physical_address, u32 size) {
    if (size == 0) {
        return;
    }
    const u32 physical = physical_address & 0x07FFFFFFu;
    const u32 first = physical >> kPageShift;
    const u32 last = (physical + size - 1u) >> kPageShift;
    for (u32 page = first; page <= last && page < kPageCount; ++page) {
        if (bit_get(code_pages_, page)) {
            bit_set(dirty_code_pages_, page);
            ++code_page_write_count_;
        }
    }
}

std::size_t BlockRegistry::invalidated_code_pages() const {
    std::size_t count = 0;
    for (u64 word : dirty_code_pages_) {
        while (word != 0) {
            word &= word - 1u;
            ++count;
        }
    }
    return count;
}

void BlockRegistry::clear() {
    records_.clear();
    aot_functions_.clear();
    active_module_.clear();
    code_pages_.fill(0);
    dirty_code_pages_.fill(0);
    code_page_write_count_ = 0;
}

void BlockRegistry::register_block(CpuRole cpu, u32 pc, BlockFn fn, std::string module, u32 size,
                                   u32 max_cycles) {
    const BlockKey key{cpu, pc};
    aot_functions_[key] = BlockEntry{fn, size, max_cycles};
    // Track every code page a registered block spans so runtime writes to it
    // invalidate AOT dispatch (self-modifying code -> interpreter fallback).
    if (size > 0) {
        mark_pages(code_pages_, pc, size);
    } else {
        bit_set(code_pages_, (pc & 0x07FFFFFFu) >> kPageShift);
    }
    BlockStats& stats = records_[key];
    if (stats.size == 0 && size > 0) {
        stats.size = size;
    }
    if (stats.module.empty() && !module.empty()) {
        stats.module = std::move(module);
    }
}

BlockFn BlockRegistry::lookup(CpuRole cpu, u32 pc) const {
    if (block_page_dirty(pc)) {
        return nullptr;
    }
    const auto it = aot_functions_.find(BlockKey{cpu, pc});
    return it == aot_functions_.end() ? nullptr : it->second.fn;
}

BlockRegistry::BlockEntry BlockRegistry::lookup_dispatch(CpuRole cpu, u32 pc) const {
    if (block_page_dirty(pc)) {
        return BlockEntry{};
    }
    const auto it = aot_functions_.find(BlockKey{cpu, pc});
    return it == aot_functions_.end() ? BlockEntry{} : it->second;
}

std::size_t BlockRegistry::registered_count() const {
    std::size_t count = 0;
    for (const auto& entry : aot_functions_) {
        if (entry.second.fn != nullptr) {
            ++count;
        }
    }
    return count;
}

void BlockRegistry::record_fallback_hit(CpuRole cpu, u32 pc, u32 size, u32 frame) {
    BlockStats& stats = records_[BlockKey{cpu, pc}];
    ++stats.hits;
    ++stats.fallback_hits;
    if (size > 0) {
        stats.size = size;
    }
    if (stats.module.empty()) {
        stats.module = active_module_;
    }
    if (!stats.has_frames) {
        stats.first_frame = frame;
        stats.last_frame = frame;
        stats.has_frames = true;
    } else {
        if (frame < stats.first_frame) {
            stats.first_frame = frame;
        }
        if (frame > stats.last_frame) {
            stats.last_frame = frame;
        }
    }
}

void BlockRegistry::record_aot_hit(CpuRole cpu, u32 pc, u32 size, u32 frame) {
    BlockStats& stats = records_[BlockKey{cpu, pc}];
    ++stats.hits;
    if (size > 0) {
        stats.size = size;
    }
    if (stats.module.empty()) {
        stats.module = active_module_;
    }
    if (!stats.has_frames) {
        stats.first_frame = frame;
        stats.last_frame = frame;
        stats.has_frames = true;
    } else {
        if (frame < stats.first_frame) {
            stats.first_frame = frame;
        }
        if (frame > stats.last_frame) {
            stats.last_frame = frame;
        }
    }
}

void BlockRegistry::record_edge(CpuRole from_cpu, u32 pc, CpuRole to_cpu, u32 to_pc, EdgeKind kind) {
    BlockStats& stats = records_[BlockKey{from_cpu, pc}];
    if (stats.module.empty()) {
        stats.module = active_module_;
    }
    ++stats.edges[EdgeKey{to_cpu, to_pc, kind}];
}

u64 BlockRegistry::total_hits() const {
    u64 total = 0;
    for (const auto& entry : records_) {
        total += entry.second.hits;
    }
    return total;
}

u64 BlockRegistry::total_fallback_hits() const {
    u64 total = 0;
    for (const auto& entry : records_) {
        total += entry.second.fallback_hits;
    }
    return total;
}

u64 BlockRegistry::total_aot_hits() const {
    return total_hits() - total_fallback_hits();
}

std::string BlockRegistry::to_jsonl() const {
    std::ostringstream out;
    for (const auto& [key, stats] : records_) {
        out << "{\"cpu\":\"" << cpu_role_name(key.cpu) << "\",\"pc\":\"" << format_pc(key.pc)
            << "\",\"hits\":" << stats.hits;
        if (stats.size > 0) {
            out << ",\"size\":" << stats.size;
        }
        if (!stats.module.empty()) {
            out << ",\"module\":\"" << json_escape(stats.module) << "\"";
        }
        if (stats.has_frames) {
            out << ",\"first_frame\":" << stats.first_frame << ",\"last_frame\":" << stats.last_frame;
        }
        out << ",\"edges\":[";
        bool first = true;
        for (const auto& [edge, hits] : stats.edges) {
            if (!first) {
                out << ',';
            }
            first = false;
            out << "{\"to\":\"" << format_pc(edge.pc) << "\",\"kind\":\"" << edge_kind_name(edge.kind)
                << "\",\"hits\":" << hits;
            if (edge.cpu != key.cpu) {
                out << ",\"cpu\":\"" << cpu_role_name(edge.cpu) << "\"";
            }
            out << '}';
        }
        out << "]}\n";
    }
    return out.str();
}

bool BlockRegistry::write_jsonl_file(const std::string& path, std::string* error) const {
    std::ofstream out(fs::path_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) {
            *error = "cannot open fallback log for writing: " + path;
        }
        return false;
    }
    out << to_jsonl();
    if (!out) {
        if (error != nullptr) {
            *error = "failed while writing fallback log: " + path;
        }
        return false;
    }
    return true;
}

BlockRegistry& generated_blocks() {
    static BlockRegistry registry;
    return registry;
}

BlockRegistrar::BlockRegistrar(CpuRole cpu, u32 pc, BlockFn fn, const char* module, u32 size, u32 max_cycles) {
    generated_blocks().register_block(cpu, pc, fn, module != nullptr ? std::string(module) : std::string(), size,
                                      max_cycles);
}

}  // namespace wach
