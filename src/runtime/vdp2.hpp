// vdp2.hpp - VDP2 background/compositor (registers 0x05F80000, VRAM
// 0x05E00000-0x05EFFFFF, CRAM 0x05F00000-0x05F7FFFF).
//
// M1 bring-up: register file, TVSTAT timing and a software compositor for
// NBG0-NBG3 (tile/bitmap planes), the VDP1 sprite layer, back screen,
// priority resolution and windows. Rotation screens (RBG0/RBG1), line
// windows, sprite-window masking, interlace and color calculation blending
// remain TODO(re) and are marked at their call sites.
#pragma once

#include <span>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Vdp1;
namespace video {
struct FrameBuffer;
}

class Vdp2 final : public MmioDevice {
    friend class StateArchive;
public:
    Vdp2();

    void reset() override;
    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;

    // Video timing events (called by the System scheduler).
    void vblank_in();   // sets TVSTAT VBLANK bit (0x0008)
    void vblank_out();  // clears VBLANK and ODD bits
    void hblank_in();   // sets TVSTAT HBLANK bit (0x0004)
    void hblank_out();  // clears HBLANK bit
    u16 tvstat() const { return static_cast<u16>(regs_.read(0x04, AccessSize::Word)); }

    // Memory is owned by the Bus; spans must stay valid for the Vdp2 lifetime.
    void bind_memory(std::span<u8> vram_512k, std::span<u8> cram_4k);
    std::span<u8> vram() const { return vram_; }
    std::span<u8> cram() const { return cram_; }

    const RegisterFile& registers() const { return regs_; }

    // Native picture size selected by TVMD (320/352/640/704 x 224/240/256,
    // doubled when double-density interlace is selected).
    void native_resolution(u32& width, u32& height) const;

    // Software compositor. Samples NBG0-NBG3, the VDP1 front framebuffer and
    // the back screen, resolves priorities and writes ARGB8888 pixels into
    // *target* (resized to the native VDP2 resolution when needed).
    void render(video::FrameBuffer& target, const Vdp1& vdp1) const;

private:
    u16 read_word(u32 offset);

    RegisterFile regs_{addr::VDP2_REG_BYTES};
    std::span<u8> vram_;
    std::span<u8> cram_;
    bool odd_frame_ = false;
};

}  // namespace wach
