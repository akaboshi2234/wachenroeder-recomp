// hle_bios.hpp - clean-room high-level emulation of the Saturn IPL work area
// and the BIOS service entry points SGL and games call through it.
//
// BYOA: no Sega code is shipped or executed here. The real IPL initialises a
// work area at the start of WRAM-H (0x06000000) with exception vectors,
// default handlers, a service-pointer table and SCU interrupt dispatch
// tables. This class writes an equivalent layout (documented Saturn BIOS
// interface, reimplemented from scratch) and services calls that land on the
// low-ROM entry addresses (0x00000210..0x000004B0).
#pragma once

#include <array>
#include <string>

#include "runtime/types.hpp"

namespace wach {

class Bus;
class Sh2;
class Smpc;
class Scu;

class HleBios {
    friend class StateArchive;
public:
    // Work-area addresses (WRAM-H).
    static constexpr u32 kWorkAreaBase = 0x06000000u;
    static constexpr u32 kSlaveVectorBase = 0x06000400u;
    static constexpr u32 kScuHandlerTable = 0x06000900u;
    static constexpr u32 kScuMaskStorage = 0x06000348u;
    static constexpr u32 kClockStorage = 0x06000324u;
    static constexpr u32 kSemaphoreBase = 0x06000B00u;
    static constexpr u32 kDefaultHandler = 0x06000600u;
    static constexpr u32 kDefaultStopHandler = 0x06000604u;
    static constexpr u32 kDefaultReturnHandler = 0x06000610u;
    static constexpr u32 kScuReturnStub = 0x00000480u;

    HleBios();

    // Initialises BIOS state and tables (call on reset; host pointers are kept).
    void reset();

    void set_host(Smpc* smpc, Scu* scu) {
        smpc_ = smpc;
        scu_ = scu;
    }

    // Writes the IPL work area into WRAM-H: exception vector tables for both
    // SH-2s, default handler stubs, service pointer table, SCU dispatch
    // tables and default handler entries.
    void init_work_area(Bus& bus);

    // True when *pc* is inside the low-ROM area emulated by HLE (service
    // entries 0x200-0x3FF, SCU stubs 0x400-0x47F and the return stub 0x480).
    static bool is_entry(u32 pc) { return pc >= 0x200u && pc < 0x484u; }

    // Executes the HLE service for cpu.state().pc. Returns false when the
    // address is not a known entry (nothing is modified in that case).
    bool handle(Sh2& cpu, Bus& bus, bool is_slave);

    bool clock_352() const { return clock_352_; }

    u64 service_calls() const { return service_calls_; }
    u64 scu_interrupt_calls() const { return scu_interrupt_calls_; }
    u64 unhandled_calls() const { return unhandled_calls_; }
    u32 last_unhandled_pc() const { return last_unhandled_pc_; }
    u64 bup_calls() const { return bup_calls_; }
    // Per-service call count (index = entry PC >> 2, valid for 0x200..0x3FF).
    u64 service_hits(u32 entry_pc) const {
        const u32 index = (entry_pc & 0x3FFu) >> 2;
        return index < service_hits_.size() ? service_hits_[index] : 0;
    }

private:
    void handle_scu_interrupt(Sh2& cpu, Bus& bus, int vector);
    void handle_scu_interrupt_return(Sh2& cpu, Bus& bus);
    u32 default_sh2_vector(u32 vector) const;

    Smpc* smpc_ = nullptr;
    Scu* scu_ = nullptr;
    std::array<u8, 0x20> sh2_masks_{};
    std::array<u32, 0x20> scu_masks_{};
    bool clock_352_ = false;
    u64 service_calls_ = 0;
    u64 scu_interrupt_calls_ = 0;
    u64 unhandled_calls_ = 0;
    u32 last_unhandled_pc_ = 0;
    u64 bup_calls_ = 0;
    std::array<u64, 0x100> service_hits_{};
};

}  // namespace wach
