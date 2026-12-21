// m68k.hpp - MC68EC000 sound CPU interpreter (sound RAM + SCSP register bus).
//
// Wachenroder's SOUND.HED image is a 68000 sound driver loaded into the 512 KiB
// sound RAM and started through SMPC SNDON. The interpreter implements the
// base MC68000 integer instruction set used by that driver; unimplemented or
// illegal opcodes are counted and take the illegal-instruction vector so
// bring-up traces can flag them. The audio synthesis itself lives in Scsp.
#pragma once

#include <array>

#include "runtime/types.hpp"

namespace wach {

class Bus;
class Scsp;

class M68k {
    friend class StateArchive;
public:
    struct State {
        std::array<u32, 8> d{};  // D0..D7
        std::array<u32, 8> a{};  // A0..A7 (A7 = active stack pointer)
        u32 pc = 0;
        u16 sr = 0;
    };

    M68k();

    void reset();
    // Loads the reset vectors: initial SSP/PC from sound RAM offsets 0 and 4.
    void reset_from_bus(Bus& bus);
    void set_reset_vector(u32 initial_ssp, u32 initial_pc);

    State& state() { return state_; }
    const State& state() const { return state_; }

    // Executes instructions until *budget* cycles have been consumed.
    void exec(Bus& bus, u32 budget);

    // Executes one instruction. Returns cycles consumed (>= 4); unimplemented
    // opcodes execute the illegal-instruction exception and are counted.
    u32 step(Bus& bus);

    u64 step_attempts() const { return step_attempts_; }
    u64 unknown_opcodes() const { return unknown_opcodes_; }
    u32 last_unknown_pc() const { return last_unknown_pc_; }
    u16 last_unknown_op() const { return last_unknown_op_; }
    bool stopped() const { return stopped_; }

    void set_irq(int level);
    void bind_scsp(Scsp* scsp) { scsp_ = scsp; }

    // Optional per-instruction trace hook for bring-up harnesses.
    using TraceHook = void (*)(void* context, const M68k& cpu, u32 pc, u16 opcode);
    void set_trace_hook(TraceHook hook, void* context = nullptr) {
        trace_hook_ = hook;
        trace_context_ = context;
    }

private:
    enum Size : u8 { kByte = 0, kWord = 1, kLong = 2 };

    struct Ea {
        u8 mode = 0;
        u8 reg = 0;
        u8 size = 0;
        bool resolved = false;
        u32 addr = 0;
        u32 imm = 0;
        i32 disp = 0;
        u32 base = 0;
        u32 index_value = 0;
    };

    // Memory access (68EC000 view: sound RAM below 0x100000, SCSP above).
    u8 mem_read8(Bus& bus, u32 address);
    u16 mem_read16(Bus& bus, u32 address);
    u32 mem_read32(Bus& bus, u32 address);
    void mem_write8(Bus& bus, u32 address, u8 value);
    void mem_write16(Bus& bus, u32 address, u16 value);
    void mem_write32(Bus& bus, u32 address, u32 value);

    u16 fetch16(Bus& bus);
    u32 fetch32(Bus& bus);
    void push16(Bus& bus, u16 value);
    void push32(Bus& bus, u32 value);
    u16 pop16(Bus& bus);
    u32 pop32(Bus& bus);

    // Effective addresses.
    Ea decode_ea(u32 ea_field, Size size, Bus& bus);
    u32 resolve_ea(Ea& ea);
    u32 ea_read(Bus& bus, Ea& ea, Size size);
    void ea_write(Bus& bus, Ea& ea, Size size, u32 value);
    u32 ea_address(Ea& ea);

    // Condition codes / exception handling.
    bool test_cc(u32 cc) const;
    void set_sr(u16 new_sr);
    void exception(Bus& bus, u32 vector, int new_mask = -1);
    void illegal(Bus& bus, u32 opcode);

    // Flag helpers.
    void set_nz(u32 value, Size size);
    void clear_nzvc();
    u32 add_flags(u32 a, u32 b, u32 carry_in, Size size, bool affect_x, bool extend_z);
    u32 sub_flags(u32 a, u32 b, u32 carry_in, Size size, bool affect_x, bool extend_z);
    u32 shift_value(u32 value, Size size, u32 type, bool left, u32 count, bool& overflow,
                    u32& last_bit);

    // Instruction groups.
    u32 execute(u16 opcode, Bus& bus);
    u32 exec_group0(u16 opcode, Bus& bus);
    u32 exec_move(u16 opcode, Bus& bus, u32 top);
    u32 exec_group4(u16 opcode, Bus& bus);
    u32 exec_group5(u16 opcode, Bus& bus);
    u32 exec_branch(u16 opcode, Bus& bus);
    u32 exec_alu(u16 opcode, Bus& bus, u32 top);
    u32 exec_group_e(u16 opcode, Bus& bus);

    // ALU helpers.
    u32 alu_read_dn(u32 reg, Size size) const;
    void alu_write_dn(u32 reg, Size size, u32 value);
    u32 do_bitop(u32 bitop, Ea& ea, u32 bit_number, Bus& bus);
    u32 do_bcd(u32 opcode, Bus& bus, bool subtract);
    u32 do_addx_subx(u32 opcode, Bus& bus, bool subtract, bool memory_form);
    u32 do_movem(u32 opcode, Bus& bus, bool to_memory);
    u32 do_div(u32 opcode, Bus& bus, bool is_signed);
    u32 do_mul(u32 opcode, Bus& bus, bool is_signed);
    u32 do_exg(u32 opcode);
    u32 do_imm_op(u32 kind, u16 opcode, Bus& bus);

    State state_;
    u32 usp_ = 0;
    u32 ssp_ = 0;
    int irq_line_ = 0;
    int irq_pending_ = 0;
    bool stopped_ = false;
    u64 step_attempts_ = 0;
    u64 unknown_opcodes_ = 0;
    u32 last_unknown_pc_ = 0;
    u16 last_unknown_op_ = 0;
    Scsp* scsp_ = nullptr;
    TraceHook trace_hook_ = nullptr;
    void* trace_context_ = nullptr;
};

}  // namespace wach
