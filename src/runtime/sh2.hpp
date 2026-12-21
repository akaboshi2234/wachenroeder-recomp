// sh2.hpp - SH7604 (SH-2) CPU state, on-chip peripherals and interpreter.
//
// Implements the SH-2 integer instruction set (delay slots, T/S/Q/M flags,
// MAC saturation, DIV1, TAS, TRAPA/RTE/RTS, interrupts) and the on-chip
// modules the Saturn uses: INTC interrupt queue, FRT, WDT, DIVU and the
// SH-2 DMA controller (two channels, immediate transfer). The SH7604 has no
// FPU, so 0xFxxx encodings are illegal instructions.
#pragma once

#include <array>
#include <cstddef>
#include <vector>

#include "runtime/types.hpp"

#ifndef WACH_MODULE_API
#if defined(_WIN32) && defined(WACH_MODULE_EXPORTS)
// Exported from WachRecomp.exe for locally compiled wachblocks.dll modules.
#define WACH_MODULE_API __declspec(dllexport)
#else
#define WACH_MODULE_API
#endif
#endif

namespace wach {

class Bus;

// SH-2 status register (SR, 32 bits) bit positions.
// Layout (SH7604): bit 0 T, bit 1 S, bits 7-4 I3..I0, bit 8 Q, bit 9 M.
inline constexpr u32 kSrT = 0x00000001u;
inline constexpr u32 kSrS = 0x00000002u;
inline constexpr u32 kSrQ = 0x00000100u;
inline constexpr u32 kSrM = 0x00000200u;
inline constexpr u32 kSrInterruptMaskField = 0x000000F0u;  // I3..I0
inline constexpr u32 kSrValidBits = 0x000003F3u;          // T,S,I3-I0,Q,M

// Architectural SH-2 state. The Saturn's SH-2 has no FPU.
struct Sh2State {
    std::array<u32, 16> r{};  // R0..R15 (R15 = stack pointer)
    u32 pc = 0;               // program counter
    u32 pr = 0;               // procedure register (return address)
    u32 gbr = 0;              // global base register
    u32 vbr = 0;              // vector base register
    u32 mach = 0;             // MAC/MUL high word
    u32 macl = 0;             // MAC/MUL low word
    u32 macs = 0;             // MAC saturation flag (bit 0, internal)
    u32 sr = 0;               // status register (32-bit; only kSrValidBits writable)
    bool in_delay_slot = false;
    u32 delay_target = 0;     // branch target applied after the delay slot
};

// SH7604 on-chip peripheral registers (offsets from 0xFFFFFE00).
// Reset values follow the SH7604 hardware manual where known.
struct Sh2OnChip {
    // INTC
    u16 icr = 0;     // 0x0E0 interrupt control (IRL level sense)
    u16 ipra = 0;    // 0x0E2 (WDT, DIVU, DMA priorities)
    u16 iprb = 0;    // 0x060 (FRT priorities)
    u16 vcra = 0;    // 0x062 (FRT ICI vector)
    u16 vcrb = 0;    // 0x064 (FRT OCI vector)
    u16 vcrc = 0;    // 0x066 (FRT OVI vector)
    u16 vcrd = 0;    // 0x068
    u16 vcrwdt = 0;  // 0x0E4
    // FRT (free-running timer)
    u8 tier = 0x01;  // 0x010 (bit 0 reads 1)
    u8 ftcsr = 0;    // 0x011
    u8 tcr = 0;      // 0x016
    u8 tocr = 0xE0;  // 0x017
    u16 frc = 0;     // 0x012
    u16 ocra = 0;    // 0x014/0x015 (OCRA/OCRB selected by TOCR bit 4)
    u16 ocrb = 0;
    u16 ficr = 0;    // 0x018
    // WDT (watchdog / interval timer)
    u8 wtcsr = 0x18;  // 0x080
    u8 wtcnt = 0;     // 0x081
    u8 rstcsr = 0x1F; // 0x083
    // Standby / cache control
    u8 sbycr = 0;  // 0x091
    u8 ccr = 0;    // 0x092
    // DIVU
    u32 dvsr = 0;     // 0x100
    u32 dvcr = 0;     // 0x108
    u32 vcrdiv = 0;   // 0x10C
    u32 dvdnth = 0;   // 0x110
    u32 dvdntl = 0;   // 0x114
    u32 dvdntuh = 0;  // 0x118
    u32 dvdntul = 0;  // 0x11C
    // SH-2 DMA controller
    u32 sar0 = 0;     // 0x180
    u32 dar0 = 0;     // 0x184
    u32 tcr0 = 0;     // 0x188
    u32 chcr0 = 0;    // 0x18C
    u32 sar1 = 0;     // 0x190
    u32 dar1 = 0;     // 0x194
    u32 tcr1 = 0;     // 0x198
    u32 chcr1 = 0;    // 0x19C
    u32 vcrdma0 = 0;  // 0x1A0
    u32 vcrdma1 = 0;  // 0x1A8
    u32 dmaor = 0;    // 0x1B0
    // BSC / refresh timer (register storage; no SDRAM refresh model)
    u16 bcr1 = 0;     // 0x1E0 (slave SH-2 resets to 0x8000)
    u16 bcr2 = 0;     // 0x1E4
    u16 wcr = 0;      // 0x1E8
    u16 mcr = 0;      // 0x1EC
    u16 rtcsr = 0;    // 0x1F0
    u16 rtcnt = 0;    // 0x1F4
    u16 rtcor = 0;    // 0x1F8
    // FRT/WDT internal counters (not memory mapped)
    u32 frc_leftover = 0;
    u32 wdt_leftover = 0;
};

class Sh2 {
    friend class StateArchive;
public:
    enum class StepStatus : u8 {
        Ok,             // one instruction executed
        Exception,      // interrupt taken before the next instruction
        Unimplemented,  // no longer returned by the M1 interpreter
    };

    explicit Sh2(CpuRole role = CpuRole::Master);

    // Resets the architectural state and sets PC to *start_pc*. On-chip
    // registers are reset too (use reset(keep_onchip) to keep them).
    void reset(u32 start_pc);
    CpuRole role() const { return role_; }

    // Executes one instruction, or takes the highest-priority pending
    // interrupt when its level is greater than SR.I3-I0. Updates cycles().
    StepStatus step(Bus& bus);

    // Queues an interrupt (vector number, priority 1..15). Duplicate pending
    // vectors are ignored, mirroring the SH-2 INTC behaviour.
    void request_interrupt(u8 vector, u8 level);
    bool interrupt_pending() const { return !interrupts_.empty(); }
    void clear_interrupts() { interrupts_.clear(); }
    bool interrupt_pending_for(u8 vector) const;
    // True when a pending interrupt has a level greater than SR.I3-I0.
    bool interrupt_deliverable() const;

    u64 illegal_instructions() const { return illegal_instructions_; }
    u64 instructions_executed() const { return instructions_; }

    // Advances the on-chip FRT/WDT by *cycles* SH-2 clock cycles. Called by
    // the system scheduler after running a slice of instructions.
    void tick_peripherals(Bus& bus, u32 cycles);

    // FRT input capture (SINIT/MINIT): a write to the other CPU's capture
    // address latches FRC into FICR, sets FTCSR.ICF and raises the ICI
    // interrupt when TIER.ICI is enabled.
    void frt_input_capture();

    // True while the CPU executed SLEEP and no interrupt is pending.
    bool sleeping() const { return sleeping_; }
    void wake() { sleeping_ = false; }

    bool t() const { return (state_.sr & kSrT) != 0; }
    void set_t(bool value) { state_.sr = (state_.sr & ~kSrT) | (value ? kSrT : 0u); }
    bool s() const { return (state_.sr & kSrS) != 0; }
    void set_s(bool value) { state_.sr = (state_.sr & ~kSrS) | (value ? kSrS : 0u); }
    bool q() const { return (state_.sr & kSrQ) != 0; }
    void set_q(bool value) { state_.sr = (state_.sr & ~kSrQ) | (value ? kSrQ : 0u); }
    bool m() const { return (state_.sr & kSrM) != 0; }
    void set_m(bool value) { state_.sr = (state_.sr & ~kSrM) | (value ? kSrM : 0u); }
    u8 interrupt_mask() const { return static_cast<u8>((state_.sr >> 4) & 0x0Fu); }
    void set_interrupt_mask(u8 level) {
        state_.sr = (state_.sr & ~kSrInterruptMaskField) | ((static_cast<u32>(level) & 0x0Fu) << 4);
    }

    // R0..R15 accessors for the recompiled-block ABI (index is masked to 4 bits).
    u32 reg(u32 index) const { return state_.r[index & 15u]; }
    void set_reg(u32 index, u32 value) { state_.r[index & 15u] = value; }

    // Deterministic 64-bit FNV-1a hash over the full architectural state.
    u64 state_hash() const;

    u64 step_attempts() const { return step_attempts_; }
    u64 cycles() const { return cycles_; }
    void add_cycles(u32 cycles) { cycles_ += cycles; }

    // -----------------------------------------------------------------------
    // AOT block ABI helpers (used by code emitted from tools/recomp/lift.py).
    // Recompiled blocks operate directly on state() and route memory accesses
    // through these helpers so on-chip peripherals/peripheral timing stay
    // identical to the interpreter.
    // -----------------------------------------------------------------------
    u8 aot_read8(Bus& bus, u32 address) { return read8(bus, address); }
    u16 aot_read16(Bus& bus, u32 address) { return read16(bus, address); }
    u32 aot_read32(Bus& bus, u32 address) { return read32(bus, address); }
    void aot_write8(Bus& bus, u32 address, u8 value) { write8(bus, address, value); }
    void aot_write16(Bus& bus, u32 address, u16 value) { write16(bus, address, value); }
    void aot_write32(Bus& bus, u32 address, u32 value) { write32(bus, address, value); }
    // Per-instruction bookkeeping, matching Sh2::execute()/step().
    void aot_finish_instruction(u32 cycles) {
        ++step_attempts_;
        ++instructions_;
        cycles_ += cycles;
    }
    void aot_illegal() { ++illegal_instructions_; }
    void aot_set_sleeping(bool value) { sleeping_ = value; }
    // Equivalent to the interrupt check at the top of Sh2::step().
    bool aot_take_interrupt(Bus& bus) {
        ++step_attempts_;
        sleeping_ = false;
        return take_interrupt(bus);
    }

    Sh2State& state() { return state_; }
    const Sh2State& state() const { return state_; }
    Sh2OnChip& onchip() { return onchip_; }
    const Sh2OnChip& onchip() const { return onchip_; }

private:
    struct PendingInterrupt {
        u8 vector = 0;
        u8 level = 0;
    };

    bool is_onchip(u32 address) const { return (address & 0x1FFFFFFFu) >= 0x1FFFFE00u; }
    WACH_MODULE_API u8 read8(Bus& bus, u32 address);
    WACH_MODULE_API u16 read16(Bus& bus, u32 address);
    WACH_MODULE_API u32 read32(Bus& bus, u32 address);
    WACH_MODULE_API void write8(Bus& bus, u32 address, u8 value);
    WACH_MODULE_API void write16(Bus& bus, u32 address, u16 value);
    WACH_MODULE_API void write32(Bus& bus, u32 address, u32 value);

    u8 onchip_read8(u32 offset);
    u16 onchip_read16(u32 offset);
    u32 onchip_read32(u32 offset);
    void onchip_write8(Bus& bus, u32 offset, u8 value);
    void onchip_write16(Bus& bus, u32 offset, u16 value);
    void onchip_write32(Bus& bus, u32 offset, u32 value);
    void onchip_reset();
    void run_dma(Bus& bus, int channel);
    void frt_tick();
    void wdt_tick();

    bool take_interrupt(Bus& bus);
    StepStatus execute(Bus& bus);

    Sh2State state_;
    Sh2OnChip onchip_;
    CpuRole role_;
    std::vector<PendingInterrupt> interrupts_;
    u64 step_attempts_ = 0;
    u64 cycles_ = 0;
    bool sleeping_ = false;
    u64 instructions_ = 0;
    u64 illegal_instructions_ = 0;
};

}  // namespace wach
