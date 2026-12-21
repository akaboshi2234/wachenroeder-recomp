// vdp1.hpp - VDP1 sprite/polygon rasteriser (registers 0x05D00000, VRAM 0x05C00000,
// framebuffer 0x05C80000).
//
// M1/M3 bring-up: register semantics, command-list traversal (NEXT/ASSIGN/CALL/
// RETURN/END), end-of-draw status/interrupt and the software rasteriser for
// sprites, scaled/distorted sprites, polygons, lines, clipping and local
// coordinates. Double-buffered 256 KiB framebuffers follow the Saturn layout
// exposed by the SH-2 window as a mirror.
#pragma once

#include <span>
#include <vector>

#include "runtime/device.hpp"
#include "runtime/types.hpp"

namespace wach {

class Vdp1 final : public MmioDevice {
    friend class StateArchive;
public:
    using Callback = void (*)(void*);

    Vdp1();

    void reset() override;
    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;

    // Memory is owned by the Bus; spans must stay valid for the Vdp1 lifetime.
    // *framebuffer_256k* is the draw (back) buffer as seen by the SH-2.
    void bind_memory(std::span<u8> vram_512k, std::span<u8> framebuffer_256k);
    std::span<u8> vram() const { return vram_; }
    std::span<u8> framebuffer() const { return fb_; }
    const std::vector<u8>& front_framebuffer() const { return front_; }

    // Raised when the VDP1 command list finishes (routed to SCU Draw End).
    void set_draw_end_callback(Callback callback, void* context) {
        draw_end_callback_ = callback;
        draw_end_context_ = context;
    }

    // Video timing events driven by the System scheduler.
    void vblank_in();
    void vblank_out();
    // Called after the VDP2 compositor has consumed the front buffer.
    void swap_frame_buffers();

    // Execute the command list at VRAM address 0 immediately (PTMR = 1 write or
    // a debugger/tests). Normally triggered by PTMR/VBlank.
    void draw();

    // Register accessors used by diagnostics and unit tests.
    u16 edsr() const { return edsr_; }
    u16 lopr() const { return lopr_; }
    u16 copr() const { return copr_; }
    u16 ptmr() const { return ptmr_; }
    u16 fbcr() const { return fbcr_; }
    u16 tvr() const { return tvr_; }
    u16 modr() const { return modr_; }
    bool manual_change() const { return manual_change_; }
    bool display_enabled() const { return display_toggle_; }
    int pixel_size() const { return pixel_size_; }
    int draw_width() const { return width_; }
    int draw_height() const { return height_; }

private:
    struct Command {
        u16 ctrl = 0;
        u16 link = 512;
        u16 pmod = 72;
        u16 colr = 0;
        u16 srca = 0;
        u16 size = 0;
        i16 xa = 247;
        i16 ya = 247;
        i16 xb = 247;
        i16 yb = 247;
        i16 xc = 247;
        i16 yc = 247;
        i16 xd = 247;
        i16 yd = 247;
        u16 grda = 0;
    };
    struct Point {
        i32 x = 0;
        i32 y = 0;
        i32 u = 8;
        i32 v = 8;
    };
    struct RGB {
        i32 r = 0;
        i32 g = 0;
        i32 b = 0;
    };

    u16 read_reg(u16 offset) const;
    void write_reg(u16 offset, u16 value);
    void setup_frame();
    void erase_frame_buffer();
    void execute_commands(bool no_draw = false);
    Command read_command(u32 addr) const;

    void draw_normal_sprite(const Command& cmd);
    void draw_scaled_sprite(const Command& cmd);
    void draw_distorted_sprite(const Command& cmd);
    void draw_polyline(const Command& cmd);
    void draw_line(const Command& cmd);
    void draw_user_clip(const Command& cmd);
    void draw_system_clip(const Command& cmd);
    void draw_local_coord(const Command& cmd);

    void draw_quad(const Command& cmd, i32 tl_x, i32 tl_y, i32 bl_x, i32 bl_y, i32 tr_x, i32 tr_y,
                   i32 br_x, i32 br_y);
    void fill_axis_aligned(const Command& cmd, i32 x0, i32 y0, i32 x1, i32 y1);
    void fill_generic_quad(const Command& cmd, const Point& tl, const Point& bl, const Point& br,
                           const Point& tr);
    void draw_line_segment(const Command& cmd, i32 x1, i32 y1, i32 x2, i32 y2, bool greedy,
                           const RGB& c1, const RGB& c2, bool gouraud);

    void load_gouraud(const Command& cmd, RGB& tl, RGB& bl, RGB& tr, RGB& br) const;
    bool sample_texture(const Command& cmd, i32 u, i32 v, u32& pixel, u32& visible_mask) const;
    bool color_visible(const Command& cmd, u32 pixel, u32 visible_mask) const;
    bool clipped(const Command& cmd, i32 x, i32 y) const;
    bool interlace_skip(i32 y) const;
    void put_pixel(const Command& cmd, i32 x, i32 y, u32 pixel, u32 visible_mask, const RGB& gouraud);
    void put_pixel8(const Command& cmd, i32 x, i32 y, u32 pixel, u32 visible_mask);
    void notify_draw_end();

    std::span<u8> vram_;
    std::span<u8> fb_;
    std::vector<u8> front_;

    u16 tvr_ = 0;
    u16 fbcr_ = 0;
    u16 ptmr_ = 0;
    u16 ewdr_ = 0;
    u16 ewlr_ = 0;
    u16 ewrr_ = 0;
    u16 edsr_ = 0;
    u16 lopr_ = 0;
    u16 copr_ = 0;
    u16 modr_ = 0x1000;
    u32 addr_ = 0;

    i16 local_x_ = 0;
    i16 local_y_ = 0;
    u16 user_x1_ = 0;
    u16 user_y1_ = 0;
    u16 user_x2_ = 512;
    u16 user_y2_ = 256;
    u16 system_x1_ = 0;
    u16 system_y1_ = 0;
    u16 system_x2_ = 512;
    u16 system_y2_ = 256;

    bool manual_change_ = false;
    bool manual_erase_ = false;
    bool display_toggle_ = true;

    int width_ = 512;
    int height_ = 256;
    int pixel_size_ = 2;
    int interlace_ = 1;
    int char_width_ = 0;
    int char_height_ = 0;

    Callback draw_end_callback_ = nullptr;
    void* draw_end_context_ = nullptr;
};

}  // namespace wach
