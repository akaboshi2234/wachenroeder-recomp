// scu.hpp - System Control Unit (0x05FE0000-0x05FEFFFF, 256 B registers).
//
// M1 scope: register file, SCU interrupt controller (IMS/IST, fixed Saturn
// vectors 0x40-0x5F, delivery to the master SH-2), timer 0 (HBlank counter),
// level-0/1/2 DMA (direct and indirect, immediate completion) and the timing
// events driven by the system scheduler (VBlank IN/OUT, HBlank IN, System
// Manager, Sound Request, Draw End). The SCU DSP is TODO(M3) and only stores
// its port registers; A-bus refresh timing is not modelled.
#pragma once

#include <array>
#include <vector>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Bus;
class Sh2;

class Scu final : public MmioDevice {
    friend class StateArchive;
public:
    // Interrupt source indices (fixed SCU vectors 0x40 + index).
    enum Source : int {
        kVBlankIn = 0,      // vector 0x40, level 0xF, IMS bit 0
        kVBlankOut = 1,     // vector 0x41, level 0xE, IMS bit 1
        kHBlankIn = 2,      // vector 0x42, level 0xD, IMS bit 2
        kTimer0 = 3,        // vector 0x43, level 0xC, IMS bit 3
        kTimer1 = 4,        // vector 0x44, level 0xB, IMS bit 4
        kDspEnd = 5,        // vector 0x45, level 0xA, IMS bit 5
        kSoundRequest = 6,  // vector 0x46, level 0x9, IMS bit 6
        kSystemManager = 7, // vector 0x47, level 0x8, IMS bit 7
        kPad = 8,           // vector 0x48, level 0x8, IMS bit 8
        kLevel2DmaEnd = 9,  // vector 0x49, level 0x6, IMS bit 9
        kLevel1DmaEnd = 10, // vector 0x4A, level 0x6, IMS bit 10
        kLevel0DmaEnd = 11, // vector 0x4B, level 0x5, IMS bit 11
        kDmaIllegal = 12,   // vector 0x4C, level 0x3, IMS bit 12
        kDrawEnd = 13,      // vector 0x4D, level 0x2, IMS bit 13
        kExternal0 = 14,    // vectors 0x50..0x5F, IMS bit 15, IST bits 16..31
    };
    static constexpr int kSourceCount = 30;

    Scu();

    void reset() override;
    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;

    // Bus / CPUs used by DMA and interrupt delivery. Not owned.
    void bind_bus(Bus* bus) { bus_ = bus; }
    void bind_cpus(Sh2* master, Sh2* slave) {
        master_ = master;
        slave_ = slave;
    }

    // Scheduler / device events.
    void vblank_in();
    void vblank_out();
    void hblank_in();
    void raise(int source);       // 0..29 (Source enum)
    void raise_external(int line); // 0..15

    // Diagnostics for tests and debugging.
    u32 ims() const { return regs_[0xA0 >> 2]; }
    u32 ist() const { return regs_[0xA4 >> 2]; }
    u32 timer0_count() const { return timer0_; }
    u64 interrupts_delivered() const { return interrupts_delivered_; }
    u64 dma_transfers() const { return dma_transfers_; }

private:
    struct SlotInfo {
        u8 vector;
        u8 level;
        u16 ims_mask;
        u32 ist_bit;
    };
    static const SlotInfo& slot_info(int source);

    void write_long(u32 offset, u32 value);
    void write_word(u32 offset, u32 value);
    void check_interrupt_mask();
    void queue_or_send(int source);
    void check_dma_start(int factor);
    void run_dma(int channel);
    void do_dma(u32 read_address, u32 read_add, u32 write_address, u32 write_add, u32 transfer_size);

    std::array<u32, 64> regs_{};  // offsets 0x00..0xFC, 32-bit registers
    u32 timer0_ = 0;
    std::vector<int> pending_;  // queued source indices, ascending level
    Bus* bus_ = nullptr;
    Sh2* master_ = nullptr;
    Sh2* slave_ = nullptr;
    u64 interrupts_delivered_ = 0;
    u64 dma_transfers_ = 0;
};

}  // namespace wach
