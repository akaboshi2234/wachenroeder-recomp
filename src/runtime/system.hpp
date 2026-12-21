// system.hpp - owns the Saturn machine (bus, CPUs, devices) and the frame loop.
//
// M1: dual SH-2 interpreter with HLE BIOS work area, disc image + CD block,
// SCU/SMPC, line-based scheduler (NTSC: 263 lines, VBlank IN at line 225,
// VBlank OUT at end of frame). Without a disc the system falls back to the M0
// placeholder frame so the headless smoke tests keep working.
#pragma once

#include <cstdio>
#include <string>

#include "audio/mixer.hpp"
#include "runtime/backup.hpp"
#include "runtime/bios.hpp"
#include "runtime/bus.hpp"
#include "runtime/cd_block.hpp"
#include "runtime/cdda.hpp"
#include "runtime/disc_image.hpp"
#include "runtime/hle_bios.hpp"
#include "runtime/m68k.hpp"
#include "runtime/recomp.hpp"
#include "runtime/scsp.hpp"
#include "runtime/scu.hpp"
#include "runtime/sh2.hpp"
#include "runtime/smpc.hpp"
#include "runtime/types.hpp"
#include "runtime/vdp1.hpp"
#include "runtime/vdp2.hpp"
#include "runtime/verify.hpp"
#include "video/framebuffer.hpp"
#include "video/software_renderer.hpp"

namespace wach {

struct SystemConfig {
    std::string disc_path;  // "" = no disc (M0 stub frames only)
    std::string bios_path;  // "" = no user BIOS; HLE boot work area is used
    bool use_hle_bios = true;  // false = user IPL dump boots the machine
    bool fallback_logging = true;
    u32 video_width = 704;
    u32 video_height = 480;
    u32 audio_sample_rate = 44100;
    u32 audio_channels = 2;
};

class System {
    friend class StateArchive;
public:
    static constexpr u32 kLinesPerFrame = 263;    // NTSC
    static constexpr u32 kVBlankInLine = 225;     // VBlank IN starts at this line
    static constexpr u32 kSh2Clock320 = 26874100; // Hz (320-dot mode)
    static constexpr u32 kSh2Clock352 = 28636360; // Hz (352-dot mode)

    System();
    System(const System&) = delete;
    System& operator=(const System&) = delete;
    System(System&&) = delete;
    System& operator=(System&&) = delete;

    // Loads the optional user BIOS (when bios_path is set), opens the disc
    // image, resets all devices and boots (HLE IPL work area or user IPL).
    // Returns false with *error on bad BIOS/dimensions/disc.
    bool reset(const SystemConfig& config, std::string* error = nullptr);
    void shutdown();

    // Runs one video frame (263 scanlines): for a booted machine this
    // executes Saturn code, raises VBlank IN/OUT and HBlank IN at the right
    // line boundaries. Without a disc it renders the deterministic M0
    // placeholder so the headless smoke path still produces a frame.
    void run_frame();
    void run_frames(u32 count);

    u32 frame() const { return frame_; }
    bool booted() const { return booted_; }
    bool using_hle_bios() const { return using_hle_bios_; }
    bool slave_running() const { return slave_running_; }
    bool sound_running() const { return m68k_running_; }
    const SystemConfig& config() const { return config_; }

    // Deterministic checkpoint compatible with tools/recomp/verify_trace.py.
    verify::Checkpoint checkpoint() const;

    Bus& bus() { return bus_; }
    const Bus& bus() const { return bus_; }
    Bios& bios() { return bios_; }
    Backup& backup() { return backup_; }
    Smpc& smpc() { return smpc_; }
    Scu& scu() { return scu_; }
    CdBlock& cd_block() { return cd_block_; }
    DiscImage& disc() { return disc_; }
    const DiscImage& disc() const { return disc_; }
    HleBios& hle_bios() { return hle_bios_; }
    const HleBios& hle_bios() const { return hle_bios_; }
    Vdp1& vdp1() { return vdp1_; }
    Vdp2& vdp2() { return vdp2_; }
    Scsp& scsp() { return scsp_; }
    M68k& m68k() { return m68k_; }
    Cdda& cdda() { return cdda_; }
    Sh2& master() { return master_; }
    Sh2& slave() { return slave_; }
    video::FrameBuffer& framebuffer() { return framebuffer_; }
    const video::FrameBuffer& framebuffer() const { return framebuffer_; }
    BlockRegistry& blocks() { return *blocks_; }
    const BlockRegistry& blocks() const { return *blocks_; }

    // The block registry defaults to the process-wide registry populated by
    // generated code; tests may swap in an isolated one.
    void set_block_registry(BlockRegistry* registry);

    // Optional debug hook called before every instruction / BIOS service
    // dispatch in run_cpu (used by bring-up tracers; null in normal runs).
    using StepHook = void (*)(void* context, System& system, bool is_slave, u32 pc, bool bios_entry);
    void set_step_hook(StepHook hook, void* context = nullptr) {
        step_hook_ = hook;
        step_hook_context_ = context;
    }

private:
    // Cross-CPU FRT input capture: writes at 0x01000000-0x017FFFFF pulse the
    // slave SH-2 FRT capture input (SINIT), 0x01800000-0x01FFFFFF the master
    // SH-2 (MINIT).
    class InputCaptureDevice final : public MmioDevice {
    public:
        void bind(Sh2* master, Sh2* slave) {
            master_ = master;
            slave_ = slave;
        }
        u32 read(u32, AccessSize) override { return 0; }
        void write(u32 offset, u32, AccessSize) override {
            if (offset < 0x00800000u) {
                if (slave_ != nullptr) slave_->frt_input_capture();
            } else {
                if (master_ != nullptr) master_->frt_input_capture();
            }
        }

    private:
        Sh2* master_ = nullptr;
        Sh2* slave_ = nullptr;
    };

    // Self-modifying code: WRAM-H storage writes are forwarded to the block
    // registry so pages holding registered AOT blocks fall back to the
    // interpreter once modified.
    void on_wram_h_write(u32 offset, u32 size);
    void wire_devices();
    void wire_callbacks();
    bool boot_hle(const SystemConfig& config, std::string* error);
    bool boot_user_bios(std::string* error);
    void apply_clock_change(u32 dots);
    void start_slave();
    void stop_slave();
    void start_sound_cpu();
    void stop_sound_cpu();
    void run_cpu(Sh2& cpu, bool is_slave, bool enabled, u32 budget);
    u32 line_cycles() const;

    // Interpreter fallback block accounting: tracks the currently executing
    // basic block (start PC, size in bytes) across budget slices so fallback
    // hits/edges are logged with one record per dynamic block.
    struct FallbackTracker {
        bool open = false;
        u32 start_pc = 0;
        u32 size = 0;
    };
    FallbackTracker master_fallback_;
    FallbackTracker slave_fallback_;

    SystemConfig config_;
    Bus bus_;
    Bios bios_;
    Backup backup_;
    Smpc smpc_;
    Scu scu_;
    CdBlock cd_block_;
    DiscImage disc_;
    HleBios hle_bios_;
    Vdp1 vdp1_;
    Vdp2 vdp2_;
    Scsp scsp_;
    M68k m68k_;
    Cdda cdda_;
    Sh2 master_;
    Sh2 slave_;
    InputCaptureDevice input_capture_;
    video::SoftwareRenderer renderer_;
    video::FrameBuffer framebuffer_;
    BlockRegistry* blocks_ = nullptr;
    u32 frame_ = 0;
    bool ready_ = false;
    bool booted_ = false;
    bool using_hle_bios_ = true;
    bool slave_running_ = false;
    bool m68k_running_ = false;
    u32 reported_unhandled_bios_ = 0;
    StepHook step_hook_ = nullptr;
    void* step_hook_context_ = nullptr;
};

}  // namespace wach
