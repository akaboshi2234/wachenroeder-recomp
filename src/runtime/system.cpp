#include "runtime/system.hpp"

#include <algorithm>
#include <cstring>

namespace wach {

namespace {

bool wram_copy(Bus& bus, u32 address, std::span<const u8> data) {
    std::span<u8> wram = bus.wram_h();
    const u32 offset = (address - addr::WRAM_H_BASE) & (addr::WRAM_H_SIZE - 1u);
    if (static_cast<std::size_t>(offset) + data.size() > wram.size()) {
        return false;
    }
    std::copy(data.begin(), data.end(), wram.begin() + offset);
    return true;
}

u32 read_be32(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) |
           static_cast<u32>(p[3]);
}

}  // namespace

System::System()
    : master_(CpuRole::Master), slave_(CpuRole::Slave), blocks_(&generated_blocks()) {
    wire_devices();
}

void System::on_wram_h_write(u32 offset, u32 size) {
    blocks_->note_code_write(addr::WRAM_H_BASE + offset, size);
}

void System::wire_devices() {
    bus_.set_wram_h_write_hook(
        [](void* context, u32 offset, u32 size) { static_cast<System*>(context)->on_wram_h_write(offset, size); },
        this);
    bus_.attach(addr::BIOS_BASE, addr::BIOS_SIZE, &bios_);
    bus_.attach(addr::SMPC_BASE, addr::SMPC_WINDOW_SIZE, &smpc_);
    bus_.attach(addr::BACKUP_BASE, addr::BACKUP_SIZE, &backup_);
    bus_.attach(addr::CD_BLOCK_BASE, addr::CD_BLOCK_SIZE, &cd_block_);
    bus_.attach(addr::SCSP_BASE, addr::SCSP_WINDOW_SIZE, &scsp_);
    bus_.attach(addr::VDP1_REGS_BASE, addr::VDP1_REGS_WINDOW_SIZE, &vdp1_);
    bus_.attach(addr::VDP2_REGS_BASE, addr::VDP2_REGS_WINDOW_SIZE, &vdp2_);
    bus_.attach(addr::SCU_BASE, addr::SCU_WINDOW_SIZE, &scu_);
    // FRT input-capture window: 0x01000000-0x01FFFFFF (slave SINIT at
    // 0x01000000-0x017FFFFF, master MINIT at 0x01800000-0x01FFFFFF).
    input_capture_.bind(&master_, &slave_);
    bus_.attach(0x01000000u, 0x01000000u, &input_capture_);
    // VDP1/VDP2/SCSP read and write the bus-owned RAM through stable spans.
    vdp1_.bind_memory(bus_.vdp1_vram(), bus_.vdp1_fb());
    vdp1_.set_draw_end_callback(
        [](void* ctx) { static_cast<System*>(ctx)->scu().raise(Scu::kDrawEnd); }, this);
    vdp2_.bind_memory(bus_.vdp2_vram(), bus_.cram());
    scsp_.bind_memory(bus_.sound_ram());
    m68k_.bind_scsp(&scsp_);
    scu_.bind_bus(&bus_);
    scu_.bind_cpus(&master_, &slave_);
}

void System::wire_callbacks() {
    smpc_.on_clock_change = [this](u32 dots) { apply_clock_change(dots); };
    smpc_.on_interrupt = [this](u8 vector, u8 level) { master_.request_interrupt(vector, level); };
    smpc_.on_system_manager = [this]() { scu_.raise(Scu::kSystemManager); };
    smpc_.on_sound_start = [this]() { start_sound_cpu(); };
    smpc_.on_sound_stop = [this]() { stop_sound_cpu(); };
    scsp_.on_main_irq = [this]() { scu_.raise(Scu::kSoundRequest); };
    hle_bios_.set_host(&smpc_, &scu_);
}

void System::apply_clock_change(u32 dots) {
    smpc_.set_clock_mode(dots);
    // CKCHG320/CKCHG352 reset VDP1, VDP2, SCU and SCSP, stop the slave SH-2,
    // switch the clock and raise an NMI on the master SH-2.
    scu_.reset();
    vdp1_.reset();
    vdp2_.reset();
    scsp_.reset();
    stop_slave();
    master_.request_interrupt(0x0Bu, 16);
}

void System::start_slave() {
    // The HLE work area launches the slave SH-2 like the IPL's SSHON path:
    // VBR = slave vector table, entry point from slot 0x06000250, stack from
    // slot 0x060002AC (or the IP.BIN slave stack / default area).
    u32 entry = bus_.read32(0x06000250u);
    u32 stack = bus_.read32(0x060002ACu);
    if (stack == 0) {
        const u32 ip_stack = bus_.read32(0x06002000u + 0xECu);
        stack = ip_stack != 0 ? ip_stack : 0x06001000u;
    }
    slave_.state().vbr = 0x06000400u;
    slave_.state().r[15] = stack;
    slave_.state().pc = entry;
    slave_.state().in_delay_slot = false;
    slave_.state().sr = 0x000000F0u;
    slave_.clear_interrupts();
    slave_running_ = true;
}

void System::stop_slave() {
    slave_.reset(0);
    slave_running_ = false;
}

void System::start_sound_cpu() {
    // SMPC SNDON releases the 68EC000 from reset: it fetches SSP/PC from the
    // first two longwords of sound RAM (SOUND.HED's vector table).
    m68k_.reset_from_bus(bus_);
    m68k_running_ = true;
}

void System::stop_sound_cpu() {
    m68k_.reset();
    m68k_running_ = false;
}

bool System::boot_hle(const SystemConfig& /*config*/, std::string* error) {
    if (!disc_.is_open()) {
        // No disc: keep the M0 stub path (placeholder frames).
        booted_ = false;
        return true;
    }
    std::string disc_error;
    if (!disc_.iso_probe(&disc_error)) {
        if (error != nullptr) {
            *error = "disc is not a usable Saturn image: " + disc_error;
        }
        return false;
    }

    using_hle_bios_ = true;
    hle_bios_.reset();
    hle_bios_.init_work_area(bus_);

    // The IPL reads sector 0 and copies the IP.BIN/AIP region to 0x06002000
    // before starting the AIP entry point at IP offset 0xE00.
    u8 ip_sector[2048] = {};
    if (!disc_.read_user_sector_to(0, ip_sector)) {
        if (error != nullptr) {
            *error = "cannot read sector 0 (IP.BIN) from the disc image";
        }
        return false;
    }
    static constexpr char kSignature[] = "SEGA SEGASATURN ";
    if (std::memcmp(ip_sector, kSignature, 16) != 0) {
        if (error != nullptr) {
            *error = "sector 0 is not a Sega Saturn IP.BIN (missing 'SEGA SEGASATURN' signature)";
        }
        return false;
    }
    u32 ip_size = read_be32(ip_sector + 0xE0);
    if (ip_size == 0 || ip_size > 0x2000) {
        ip_size = 0x1800;
    }
    const u32 ip_rounded = (ip_size + 2047u) & ~2047u;
    std::vector<u8> ip_image(ip_rounded, 0);
    for (u32 sector = 0; sector < ip_rounded / 2048u; ++sector) {
        if (!disc_.read_user_sector_to(sector, ip_image.data() + static_cast<std::size_t>(sector) * 2048u)) {
            if (error != nullptr) {
                *error = "cannot read IP.BIN sectors from the disc image";
            }
            return false;
        }
    }
    if (!wram_copy(bus_, 0x06002000u, ip_image)) {
        if (error != nullptr) {
            *error = "IP.BIN does not fit in WRAM-H";
        }
        return false;
    }

    const u32 first_read_address = read_be32(ip_image.data() + 0xF0);
    const u32 first_read_size = read_be32(ip_image.data() + 0xF4);
    if (first_read_address < addr::WRAM_H_BASE || first_read_address >= 0x08000000u) {
        if (error != nullptr) {
            *error = "IP.BIN first-read address is outside WRAM-H";
        }
        return false;
    }
    std::vector<u8> boot_file;
    std::string file_error;
    if (!disc_.iso_read_file("0;1", boot_file, &file_error)) {
        if (error != nullptr) {
            *error = "cannot load boot executable '0;1': " + file_error;
        }
        return false;
    }
    if (first_read_size != 0 && first_read_size < boot_file.size()) {
        boot_file.resize(first_read_size);
    }
    if (!wram_copy(bus_, first_read_address, boot_file)) {
        if (error != nullptr) {
            *error = "boot executable does not fit in WRAM-H at its first-read address";
        }
        return false;
    }
    blocks_->set_active_module("0;1");

    // Initial master SH-2 state (real IPL leaves VBR at the vector table base
    // and starts the AIP entry with the master stack).
    u32 master_stack = read_be32(ip_image.data() + 0xE8);
    if (master_stack == 0) {
        master_stack = 0x06002000u;
    }
    master_.reset(0x06002E00u);
    master_.state().vbr = 0x06000000u;
    master_.state().r[15] = master_stack;
    // The IPL hands control to the AIP entry with exception vectors installed
    // and interrupts enabled (SR.I3-I0 = 0).
    master_.state().sr = 0x00000000u;

    // Slave SH-2 stays held until SMPC SSHON. Its vector table (slave banks)
    // is at 0x06000400; give it a clean state and a safe stack.
    slave_.reset(0);
    slave_.state().vbr = 0x06000400u;
    u32 slave_stack = read_be32(ip_image.data() + 0xEC);
    slave_.state().r[15] = slave_stack != 0 ? slave_stack : 0x06001000u;
    slave_running_ = false;

    booted_ = true;
    return true;
}

bool System::boot_user_bios(std::string* error) {
    using_hle_bios_ = false;
    if (!bios_.loaded()) {
        if (error != nullptr) {
            *error = "user BIOS mode selected but no BIOS dump is loaded";
        }
        return false;
    }
    // Cold reset: master SH-2 fetches its PC and SP from the reset vector at
    // the start of the ROM; the slave stays held until the IPL enables it.
    const u32 pc = bus_.read32(0x00000000u);
    const u32 sp = bus_.read32(0x00000004u);
    master_.reset(pc);
    master_.state().r[15] = sp;
    master_.state().sr = 0x000000F0u;
    slave_.reset(0);
    slave_running_ = false;
    booted_ = true;
    return true;
}

void System::set_block_registry(BlockRegistry* registry) {
    blocks_ = registry != nullptr ? registry : &generated_blocks();
}

bool System::reset(const SystemConfig& config, std::string* error) {
    if (config.video_width == 0 || config.video_height == 0) {
        if (error != nullptr) {
            *error = "video width and height must be non-zero";
        }
        return false;
    }
    config_ = config;

    // Optional user-supplied IPL dump. An explicitly configured BIOS that
    // cannot be loaded is a hard error; an empty path means HLE boot.
    if (!config_.bios_path.empty()) {
        if (!bios_.load_file(config_.bios_path, error)) {
            return false;
        }
    } else {
        bios_.clear();
    }

    bus_.reset();
    smpc_.reset();
    scu_.reset();
    cd_block_.reset();
    vdp1_.reset();
    vdp2_.reset();
    scsp_.reset();
    m68k_.reset();
    m68k_running_ = false;
    cdda_.reset();
    disc_.close();
    cd_block_.set_disc(nullptr);
    wire_devices();
    wire_callbacks();

    framebuffer_.resize(config_.video_width, config_.video_height);
    frame_ = 0;
    ready_ = true;
    booted_ = false;
    slave_running_ = false;
    master_fallback_ = FallbackTracker{};
    slave_fallback_ = FallbackTracker{};
    reported_unhandled_bios_ = 0;

    if (!config_.disc_path.empty()) {
        std::string disc_error;
        if (!disc_.open(config_.disc_path, &disc_error)) {
            if (error != nullptr) {
                *error = "cannot open disc image: " + disc_error;
            }
            ready_ = false;
            return false;
        }
        cd_block_.set_disc(&disc_);
        cdda_.open_cue(config_.disc_path, disc_.sector_count());
        cd_block_.bind_audio(&cdda_);
    }

    if (config_.use_hle_bios) {
        return boot_hle(config_, error);
    }
    return boot_user_bios(error);
}

void System::shutdown() {
    ready_ = false;
    booted_ = false;
    bios_.clear();
    cd_block_.set_disc(nullptr);
    disc_.close();
    framebuffer_ = video::FrameBuffer{};
}

u32 System::line_cycles() const {
    const u32 clock_hz = smpc_.clock_mode() == 352 ? kSh2Clock352 : kSh2Clock320;
    return clock_hz / (60u * kLinesPerFrame);
}

void System::run_cpu(Sh2& cpu, bool is_slave, bool enabled, u32 budget) {
    if (!enabled) {
        return;
    }
    const u64 start_cycles = cpu.cycles();
    const CpuRole role = cpu.role();
    FallbackTracker& tracker = is_slave ? slave_fallback_ : master_fallback_;
    for (;;) {
        const u64 used = cpu.cycles() - start_cycles;
        if (used >= budget) {
            break;
        }
        if (cpu.sleeping() && !cpu.interrupt_deliverable()) {
            const u32 remaining = budget - static_cast<u32>(used);
            cpu.add_cycles(remaining);
            break;
        }
        const u32 pc = cpu.state().pc;
        if (!tracker.open) {
            if (step_hook_ != nullptr) {
                step_hook_(step_hook_context_, *this, is_slave, pc, HleBios::is_entry(pc));
            }
            if (HleBios::is_entry(pc)) {
                if (hle_bios_.handle(cpu, bus_, is_slave)) {
                    continue;
                }
                // Unknown entry in the low BIOS window: report once per address.
                static u32 last_reported = 0xFFFFFFFFu;
                if (pc != last_reported) {
                    last_reported = pc;
                    std::fprintf(stderr,
                                 "warning: unhandled BIOS entry at %08X (PR=%08X VBR=%08X%s)\n", pc,
                                 cpu.state().pr, cpu.state().vbr, is_slave ? ", slave" : "");
                }
            } else {
                // Deliver a pending interrupt at the block boundary exactly as
                // Sh2::step() would before fetching the next instruction.
                if (cpu.interrupt_deliverable()) {
                    cpu.aot_take_interrupt(bus_);
                    continue;
                }
                // Static recompilation fast path: locally generated blocks are
                // registered under (cpu role, physical PC). A block only runs
                // AOT when its worst-case cycle cost fits the remaining
                // scheduler quantum; otherwise it falls back to the
                // interpreter for this quantum so master/slave interleaving
                // stays cycle-identical to the pure interpreter.
                const u32 remaining = budget - static_cast<u32>(used);
                const BlockRegistry::BlockEntry entry = blocks_->lookup_dispatch(role, pc);
                if (entry.fn != nullptr && (entry.max_cycles == 0u || entry.max_cycles <= remaining)) {
                    blocks_->record_aot_hit(role, pc, entry.size, frame_);
                    entry.fn(cpu, bus_);
                    continue;
                }
            }
            // Interpreter fallback: open a dynamic basic block at this PC.
            tracker.open = true;
            tracker.start_pc = pc;
            tracker.size = 0;
        } else {
            if (step_hook_ != nullptr) {
                step_hook_(step_hook_context_, *this, is_slave, pc, HleBios::is_entry(pc));
            }
            if (HleBios::is_entry(pc)) {
                // Defensive: a service entry reached without a control-flow
                // block boundary; account the partial block and let the next
                // iteration service the HLE entry.
                if (tracker.size > 0) {
                    blocks_->record_fallback_hit(role, tracker.start_pc, tracker.size, frame_);
                }
                tracker.open = false;
                tracker.size = 0;
                continue;
            }
        }

        const bool was_slot = cpu.state().in_delay_slot;
        const Sh2::StepStatus status = cpu.step(bus_);
        if (status == Sh2::StepStatus::Exception) {
            // Defensive: interrupts are normally taken at the boundary above.
            if (tracker.open && tracker.size > 0) {
                blocks_->record_fallback_hit(role, tracker.start_pc, tracker.size, frame_);
            }
            tracker.open = false;
            tracker.size = 0;
            continue;
        }
        tracker.size += 2u;
        if (cpu.state().in_delay_slot) {
            // Delayed branch/jump/return: keep the block open for its slot.
            continue;
        }
        bool end_block = false;
        if (was_slot) {
            end_block = true;  // executed a delay slot: block ends at target
        } else if (cpu.sleeping() || cpu.state().pc != pc + 2u) {
            end_block = true;  // SLEEP, taken non-delayed branch or TRAPA
        }
        if (end_block) {
            const u32 next = cpu.state().pc;
            blocks_->record_fallback_hit(role, tracker.start_pc, tracker.size, frame_);
            blocks_->record_edge(role, tracker.start_pc, role, next, EdgeKind::Branch);
            tracker.open = false;
            tracker.size = 0;
        }
    }
    const u32 spent = static_cast<u32>(cpu.cycles() - start_cycles);
    cpu.tick_peripherals(bus_, spent);
}

void System::run_frame() {
    if (!ready_) {
        return;
    }
    if (!booted_) {
        renderer_.render_placeholder(framebuffer_, frame_);
        ++frame_;
        return;
    }
    for (u32 line = 0; line < kLinesPerFrame; ++line) {
        if (line == kVBlankInLine) {
            vdp1_.vblank_in();
            vdp2_.vblank_in();
            scu_.vblank_in();
            if (slave_running_) {
                slave_.request_interrupt(0x43u, 0x06u);  // VDP2 VBlank to slave SH-2
            }
        }
        // A running slave consumes its own slice while the master executes;
        // both are budgeted per scanline.
        if (smpc_.slave_enabled() && !slave_running_) {
            start_slave();
        } else if (!smpc_.slave_enabled() && slave_running_) {
            stop_slave();
        }
        // Interleave the two SH-2s in fine quanta so cross-CPU handshakes
        // (FRT input capture pulses, SCU/comm flags) see each other's writes
        // with low latency; coarse per-line slices break SGL's queue protocol.
        u32 remaining = line_cycles();
        while (remaining > 0) {
            const u32 quantum = remaining < 16u ? remaining : 16u;
            run_cpu(master_, false, true, quantum);
            run_cpu(slave_, true, slave_running_, quantum);
            remaining -= quantum;
        }
        // Sound subsystem: 68EC000 at ~11.29 MHz (715 cycles per NTSC line)
        // and SCSP timer ticks (44.1 kHz samples) advance once per scanline.
        scsp_.tick_scanline();
        if (m68k_running_) {
            m68k_.exec(bus_, 715u);
            m68k_.set_irq(scsp_.sound_irq_level());
        }
        vdp2_.hblank_in();
        scu_.hblank_in();
        if (slave_running_) {
            slave_.request_interrupt(0x41u, 0x02u);  // VDP2 HBlank to slave SH-2
        }
        vdp2_.hblank_out();
        if (line + 1 == kLinesPerFrame) {
            vdp1_.vblank_out();
            vdp2_.vblank_out();
            scu_.vblank_out();
        }
    }
    cd_block_.tick();
    // Compose the visible frame from VDP2 + the current VDP1 front buffer,
    // then hand the freshly drawn VDP1 back buffer over for the next frame.
    vdp2_.render(framebuffer_, vdp1_);
    vdp1_.swap_frame_buffers();
    ++frame_;
}

void System::run_frames(u32 count) {
    for (u32 i = 0; i < count; ++i) {
        run_frame();
    }
}

verify::Checkpoint System::checkpoint() const {
    verify::Checkpoint cp;
    cp.frame = frame_;
    u64 vram_hash = verify::kFnvOffsetBasis;
    vram_hash = verify::fnv1a64_update(vram_hash, bus_.vdp1_vram());
    vram_hash = verify::fnv1a64_update(vram_hash, bus_.vdp1_fb());
    vram_hash = verify::fnv1a64_update(vram_hash, bus_.vdp2_vram());
    cp.hashes = {
        {std::string(verify::kFieldMaster), master_.state_hash()},
        {std::string(verify::kFieldSlave), slave_.state_hash()},
        {std::string(verify::kFieldWramH), verify::fnv1a64(bus_.wram_h())},
        {std::string(verify::kFieldVram), vram_hash},
        {std::string(verify::kFieldCram), verify::fnv1a64(bus_.cram())},
        {std::string(verify::kFieldSoundRam), verify::fnv1a64(bus_.sound_ram())},
    };
    return cp;
}

}  // namespace wach
