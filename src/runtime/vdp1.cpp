#include "runtime/vdp1.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace wach {

namespace {

constexpr u32 kVramMask = 0x7FFFFu;

u16 load_vram16(std::span<const u8> vram, u32 address) {
    if (vram.size() < 0x80000u) {
        return 0;
    }
    const u32 a = address & kVramMask;
    const u8 hi = vram[a];
    const u8 lo = vram[(a + 1u) & kVramMask];
    return static_cast<u16>((static_cast<u16>(hi) << 8) | lo);
}

inline i32 clamp5(i32 v) { return v < 0 ? 0 : (v > 0x1F ? 0x1F : v); }

inline u32 blend16(u32 dst, u32 src, u32 level) {
    const i32 inv = 256 - static_cast<i32>(level);
    const i32 sr = static_cast<i32>(src & 0x1Fu);
    const i32 dr = static_cast<i32>(dst & 0x1Fu);
    const i32 sg = static_cast<i32>(src & 0x3E0u);
    const i32 dg = static_cast<i32>(dst & 0x3E0u);
    const i32 sb = static_cast<i32>(src & 0x7C00u);
    const i32 db = static_cast<i32>(dst & 0x7C00u);
    const u32 r = (static_cast<u32>(sr * static_cast<i32>(level) + dr * inv) >> 8) & 0x1Fu;
    const u32 g = (static_cast<u32>(sg * static_cast<i32>(level) + dg * inv) >> 8) & 0x3E0u;
    const u32 b = (static_cast<u32>(sb * static_cast<i32>(level) + db * inv) >> 8) & 0x7C00u;
    return r | g | b;
}

}  // namespace

Vdp1::Vdp1() = default;

void Vdp1::reset() {
    tvr_ = 0;
    fbcr_ = 0;
    ptmr_ = 0;
    ewdr_ = 0;
    ewlr_ = 0;
    ewrr_ = 0;
    edsr_ = 0;
    lopr_ = 0;
    copr_ = 0;
    modr_ = 0x1000;
    addr_ = 0;

    local_x_ = 0;
    local_y_ = 0;
    user_x1_ = 0;
    user_y1_ = 0;
    user_x2_ = 512;
    user_y2_ = 256;
    system_x1_ = 0;
    system_y1_ = 0;
    system_x2_ = 512;
    system_y2_ = 256;

    manual_change_ = false;
    manual_erase_ = false;
    display_toggle_ = true;
    width_ = 512;
    height_ = 256;
    pixel_size_ = 2;
    interlace_ = 1;
    char_width_ = 0;
    char_height_ = 0;
}

void Vdp1::bind_memory(std::span<u8> vram_512k, std::span<u8> framebuffer_256k) {
    vram_ = vram_512k;
    fb_ = framebuffer_256k;
    front_.assign(fb_.size(), 0);
}

u16 Vdp1::read_reg(u16 offset) const {
    switch (offset & 0xFEu) {
        case 0x10u: return edsr_;
        case 0x12u: return lopr_;
        case 0x14u: return copr_;
        case 0x16u:
            return static_cast<u16>(0x1000u | ((ptmr_ & 2u) << 7) | ((fbcr_ & 0x1Eu) << 3) | (tvr_ & 0x0Fu));
        default:
            return 0;  // write-only register read returns 0 on hardware
    }
}

void Vdp1::write_reg(u16 offset, u16 value) {
    switch (offset & 0xFEu) {
        case 0x00u:
            tvr_ = value;
            break;
        case 0x02u:
            fbcr_ = value;
            if ((fbcr_ & 3u) == 3u) {
                manual_change_ = true;
            } else if ((fbcr_ & 3u) == 2u) {
                manual_erase_ = true;
            }
            break;
        case 0x04u:
            copr_ = 0;
            ptmr_ = value;
            if (value == 1u) {
                draw();
            }
            break;
        case 0x06u:
            ewdr_ = value;
            break;
        case 0x08u:
            ewlr_ = value;
            break;
        case 0x0Au:
            ewrr_ = value;
            break;
        default:
            // ENDR (0x0C) and the read-only status registers ignore writes.
            break;
    }
}

u32 Vdp1::read(u32 offset, AccessSize size) {
    const u16 off = static_cast<u16>(offset & 0xFFu);
    switch (size) {
        case AccessSize::Byte:
            // VDP1 registers are 16-bit; byte reads return 0 on hardware.
            return 0;
        case AccessSize::Word:
            return read_reg(off);
        case AccessSize::Long: {
            const u16 hi = read_reg(static_cast<u16>(off & 0xFCu));
            const u16 lo = read_reg(static_cast<u16>((off + 2u) & 0xFCu));
            return (static_cast<u32>(hi) << 16) | lo;
        }
    }
    return 0;
}

void Vdp1::write(u32 offset, u32 value, AccessSize size) {
    const u16 off = static_cast<u16>(offset & 0xFFu);
    switch (size) {
        case AccessSize::Byte:
            // Byte writes to the 16-bit VDP1 register interface are ignored.
            return;
        case AccessSize::Word:
            write_reg(off, static_cast<u16>(value & 0xFFFFu));
            return;
        case AccessSize::Long:
            write_reg(static_cast<u16>(off & 0xFCu), static_cast<u16>((value >> 16) & 0xFFFFu));
            write_reg(static_cast<u16>((off + 2u) & 0xFCu), static_cast<u16>(value & 0xFFFFu));
            return;
    }
}

void Vdp1::vblank_in() {
    copr_ = 0;
    if (manual_change_) {
        edsr_ >>= 1;
    }
}

void Vdp1::vblank_out() {
    if (ptmr_ == 2u) {
        draw();
    }
    if ((fbcr_ & 2u) != 0u && (tvr_ & 8u) != 0u) {
        manual_erase_ = true;
    }
}

void Vdp1::swap_frame_buffers() {
    if ((fbcr_ & 2u) != 0u && !manual_change_) {
        return;
    }
    if (front_.size() != fb_.size() || front_.empty()) {
        return;
    }
    std::swap_ranges(front_.begin(), front_.end(), fb_.begin());
    manual_change_ = false;
}

void Vdp1::notify_draw_end() {
    if (draw_end_callback_ != nullptr) {
        draw_end_callback_(draw_end_context_);
    }
}

Vdp1::Command Vdp1::read_command(u32 address) const {
    const auto w = [&](u32 off) { return load_vram16(vram_, address + off); };
    Command cmd;
    cmd.ctrl = w(0x00u);
    cmd.link = w(0x02u);
    cmd.pmod = w(0x04u);
    cmd.colr = w(0x06u);
    cmd.srca = w(0x08u);
    cmd.size = w(0x0Au);
    cmd.xa = static_cast<i16>(w(0x0Cu));
    cmd.ya = static_cast<i16>(w(0x0Eu));
    cmd.xb = static_cast<i16>(w(0x10u));
    cmd.yb = static_cast<i16>(w(0x12u));
    cmd.xc = static_cast<i16>(w(0x14u));
    cmd.yc = static_cast<i16>(w(0x16u));
    cmd.xd = static_cast<i16>(w(0x18u));
    cmd.yd = static_cast<i16>(w(0x1Au));
    cmd.grda = w(0x1Cu);
    return cmd;
}

void Vdp1::setup_frame() {
    interlace_ = ((fbcr_ & 8u) != 0u) ? 2 : 1;
    if ((tvr_ & 1u) != 0u) {
        if ((tvr_ & 2u) != 0u) {
            width_ = 512;
            height_ = 512;
        } else {
            width_ = 1024;
            height_ = 256;
        }
        pixel_size_ = 1;
    } else {
        width_ = 512;
        height_ = 256;
        pixel_size_ = 2;
    }
    erase_frame_buffer();
}

void Vdp1::erase_frame_buffer() {
    if ((fbcr_ & 2u) != 0u && !manual_erase_) {
        return;
    }
    if (fb_.empty()) {
        return;
    }
    i32 h = static_cast<i32>(ewrr_ & 0x1FFu) + 1;
    i32 y0 = static_cast<i32>(ewlr_ & 0x1FFu);
    i32 x0 = static_cast<i32>((ewlr_ >> 6) & 0x1F8u);
    if (pixel_size_ == 2) {
        i32 w = static_cast<i32>(((ewrr_ >> 6) & 0x3F8u) + 8u);
        h = std::min(h, height_);
        w = std::min(w, width_);
        y0 = std::max<i32>(0, y0);
        x0 = std::max<i32>(0, x0);
        const u16 fill = ewdr_;
        for (i32 y = y0; y < h && y < height_; ++y) {
            for (i32 x = x0; x < w && x < width_; ++x) {
                const std::size_t off = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                                         static_cast<std::size_t>(x)) * 2u;
                if (off + 2u <= fb_.size()) {
                    endian::store_be16(fb_.data() + off, fill);
                }
            }
        }
    } else {
        i32 w = static_cast<i32>((ewrr_ >> 9) * 16u);
        h = std::min(h, height_);
        w = std::min(w, width_);
        y0 = std::max<i32>(0, y0);
        x0 = std::max<i32>(0, x0);
        const u8 fill = static_cast<u8>(ewdr_ & 0xFFu);
        for (i32 y = y0; y < h && y < height_; ++y) {
            const std::size_t row = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
            for (i32 x = x0; x < w && x < width_; ++x) {
                const std::size_t off = row + static_cast<std::size_t>(x);
                if (off < fb_.size()) {
                    fb_[off] = fill;
                }
            }
        }
    }
    manual_erase_ = false;
}

void Vdp1::execute_commands(bool no_draw) {
    u32 return_addr = 0;
    bool have_return = false;
    u16 command = load_vram16(vram_, addr_);
    u32 count = 0;
    while ((command & 0x8000u) == 0u && count < 2000u) {
        if ((command & 0x4000u) == 0u) {
            const Command cmd = read_command(addr_);
            switch (command & 0x000Fu) {
                case 0u: if (!no_draw) draw_normal_sprite(cmd); break;
                case 1u: if (!no_draw) draw_scaled_sprite(cmd); break;
                case 2u:
                case 3u: if (!no_draw) draw_distorted_sprite(cmd); break;
                case 4u: if (!no_draw) draw_distorted_sprite(cmd); break;
                case 5u:
                case 7u: if (!no_draw) draw_polyline(cmd); break;
                case 6u: if (!no_draw) draw_line(cmd); break;
                case 8u:
                case 11u: draw_user_clip(cmd); break;
                case 9u: draw_system_clip(cmd); break;
                case 10u: draw_local_coord(cmd); break;
                default:
                    edsr_ |= 2u;
                    lopr_ = static_cast<u16>(addr_ >> 3);
                    copr_ = static_cast<u16>(addr_ >> 3);
                    return;
            }
        }
        switch ((command & 0x3000u) >> 12) {
            case 0u:
                addr_ += 0x20u;
                break;
            case 1u:
                addr_ = static_cast<u32>(load_vram16(vram_, addr_ + 2u)) * 8u;
                break;
            case 2u:
                if (!have_return) {
                    return_addr = addr_ + 0x20u;
                    have_return = true;
                }
                addr_ = static_cast<u32>(load_vram16(vram_, addr_ + 2u)) * 8u;
                break;
            case 3u:
                if (have_return) {
                    addr_ = return_addr;
                    have_return = false;
                } else {
                    addr_ += 0x20u;
                }
                break;
            default:
                break;
        }
        addr_ &= kVramMask;
        command = load_vram16(vram_, addr_);
        ++count;
    }
}

void Vdp1::draw() {
    if (!display_toggle_) {
        edsr_ >>= 1;
        copr_ = 0;
        execute_commands(true);
        edsr_ |= 2u;
        manual_change_ = false;
        notify_draw_end();
        return;
    }
    addr_ = 0;
    edsr_ >>= 1;
    copr_ = 0;
    setup_frame();
    execute_commands(false);
    edsr_ |= 2u;
    lopr_ = static_cast<u16>(addr_ >> 3);
    copr_ = static_cast<u16>(addr_ >> 3);
    notify_draw_end();
}

void Vdp1::draw_normal_sprite(const Command& cmd) {
    char_width_ = static_cast<int>((cmd.size >> 8) & 0x3Fu) * 8;
    char_height_ = static_cast<int>(cmd.size & 0xFFu);
    if (char_width_ <= 0 || char_height_ <= 0) {
        return;
    }
    const i32 tl_x = static_cast<i32>(cmd.xa) + local_x_;
    const i32 tl_y = static_cast<i32>(cmd.ya) + local_y_;
    const i32 br_x = tl_x + char_width_ - 1;
    const i32 br_y = tl_y + char_height_ - 1;
    draw_quad(cmd, tl_x, tl_y, tl_x, br_y, br_x, tl_y, br_x, br_y);
}

void Vdp1::draw_scaled_sprite(const Command& cmd) {
    char_width_ = static_cast<int>((cmd.size >> 8) & 0x3Fu) * 8;
    char_height_ = static_cast<int>(cmd.size & 0xFFu);
    if (char_width_ <= 0 || char_height_ <= 0) {
        return;
    }
    i32 x0 = static_cast<i32>(cmd.xa) + local_x_;
    i32 y0 = static_cast<i32>(cmd.ya) + local_y_;
    i32 x1 = 0;
    i32 y1 = 0;
    switch ((cmd.ctrl >> 8) & 0xFu) {
        case 0x0u:
        default:
            x1 = static_cast<i32>(cmd.xc) - static_cast<i32>(cmd.xa) + 1;
            y1 = static_cast<i32>(cmd.yc) - static_cast<i32>(cmd.ya) + 1;
            break;
        case 0x5u:
            x1 = static_cast<i32>(cmd.xb) + 1;
            y1 = static_cast<i32>(cmd.yb) + 1;
            break;
        case 0x6u:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            x0 -= x1 / 2;
            ++x1;
            ++y1;
            break;
        case 0x7u:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            x0 -= x1;
            ++x1;
            ++y1;
            break;
        case 0x9u:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            y0 -= y1 / 2;
            ++x1;
            ++y1;
            break;
        case 0xAu:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            x0 -= x1 / 2;
            y0 -= y1 / 2;
            ++x1;
            ++y1;
            break;
        case 0xBu:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            x0 -= x1;
            y0 -= y1 / 2;
            ++x1;
            ++y1;
            break;
        case 0xDu:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            y0 -= y1;
            ++x1;
            ++y1;
            break;
        case 0xEu:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            x0 -= x1 / 2;
            y0 -= y1;
            ++x1;
            ++y1;
            break;
        case 0xFu:
            x1 = static_cast<i32>(cmd.xb);
            y1 = static_cast<i32>(cmd.yb);
            x0 -= x1;
            y0 -= y1;
            ++x1;
            ++y1;
            break;
    }
    if (x1 <= 0 || y1 <= 0) {
        return;
    }
    const i32 tr_x = x0 + x1 - 1;
    const i32 br_y = y0 + y1 - 1;
    draw_quad(cmd, x0, y0, x0, br_y, tr_x, y0, tr_x, br_y);
}

void Vdp1::draw_distorted_sprite(const Command& cmd) {
    char_width_ = static_cast<int>((cmd.size >> 8) & 0x3Fu) * 8;
    char_height_ = static_cast<int>(cmd.size & 0xFFu);
    if (char_width_ <= 0 || char_height_ <= 0) {
        return;
    }
    const i32 xa = static_cast<i32>(cmd.xa) + local_x_;
    const i32 ya = static_cast<i32>(cmd.ya) + local_y_;
    const i32 xb = static_cast<i32>(cmd.xb) + local_x_;
    const i32 yb = static_cast<i32>(cmd.yb) + local_y_;
    const i32 xc = static_cast<i32>(cmd.xc) + local_x_;
    const i32 yc = static_cast<i32>(cmd.yc) + local_y_;
    const i32 xd = static_cast<i32>(cmd.xd) + local_x_;
    const i32 yd = static_cast<i32>(cmd.yd) + local_y_;
    draw_quad(cmd, xa, ya, xd, yd, xb, yb, xc, yc);
}

void Vdp1::draw_polyline(const Command& cmd) {
    char_width_ = static_cast<int>((cmd.size >> 8) & 0x3Fu) * 8;
    char_height_ = static_cast<int>(cmd.size & 0xFFu);
    RGB tl, bl, tr, br;
    load_gouraud(cmd, tl, bl, tr, br);
    const bool gouraud = (cmd.pmod & 4u) != 0u;
    const i32 xs[4] = {cmd.xa + local_x_, cmd.xb + local_x_, cmd.xc + local_x_, cmd.xd + local_x_};
    const i32 ys[4] = {cmd.ya + local_y_, cmd.yb + local_y_, cmd.yc + local_y_, cmd.yd + local_y_};
    const RGB colors[4] = {tl, tr, br, bl};
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) & 3;
        draw_line_segment(cmd, xs[i], ys[i], xs[j], ys[j], true, colors[i], colors[j], gouraud);
    }
}

void Vdp1::draw_line(const Command& cmd) {
    char_width_ = static_cast<int>((cmd.size >> 8) & 0x3Fu) * 8;
    char_height_ = static_cast<int>(cmd.size & 0xFFu);
    RGB tl, bl, tr, br;
    load_gouraud(cmd, tl, bl, tr, br);
    const bool gouraud = (cmd.pmod & 4u) != 0u;
    draw_line_segment(cmd, cmd.xa + local_x_, cmd.ya + local_y_, cmd.xb + local_x_, cmd.yb + local_y_, true,
                      tl, tr, gouraud);
}

void Vdp1::draw_user_clip(const Command& cmd) {
    user_x1_ = static_cast<u16>(cmd.xa);
    user_y1_ = static_cast<u16>(cmd.ya);
    user_x2_ = static_cast<u16>(cmd.xc);
    user_y2_ = static_cast<u16>(cmd.yc);
}

void Vdp1::draw_system_clip(const Command& cmd) {
    system_x1_ = 0;
    system_y1_ = 0;
    system_x2_ = static_cast<u16>(cmd.xc);
    system_y2_ = static_cast<u16>(cmd.yc);
}

void Vdp1::draw_local_coord(const Command& cmd) {
    local_x_ = cmd.xa;
    local_y_ = cmd.ya;
}

void Vdp1::load_gouraud(const Command& cmd, RGB& tl, RGB& bl, RGB& tr, RGB& br) const {
    const u32 base = static_cast<u32>(cmd.grda) << 3;
    const auto unpack = [](u32 word) -> RGB {
        return RGB{static_cast<i32>(word & 0x1Fu), static_cast<i32>((word >> 5) & 0x1Fu),
                   static_cast<i32>((word >> 10) & 0x1Fu)};
    };
    tl = unpack(load_vram16(vram_, base));
    tr = unpack(load_vram16(vram_, base + 2u));
    br = unpack(load_vram16(vram_, base + 4u));
    bl = unpack(load_vram16(vram_, base + 6u));
}

bool Vdp1::interlace_skip(i32 y) const {
    if (interlace_ != 2) {
        return false;
    }
    const bool dil = (fbcr_ & 4u) != 0u;
    if (dil) {
        return (y & 1) == 0;
    }
    return (y & 1) != 0;
}

bool Vdp1::clipped(const Command& cmd, i32 x, i32 y) const {
    const bool system_clip = !(x >= 0 && x <= static_cast<i32>(system_x2_) && y >= 0 &&
                               y <= static_cast<i32>(system_y2_));
    if ((cmd.pmod & 0x0400u) != 0u) {
        bool user_clip = !(x >= static_cast<i32>(user_x1_) && x <= static_cast<i32>(user_x2_) &&
                           y >= static_cast<i32>(user_y1_) && y <= static_cast<i32>(user_y2_));
        if (((cmd.pmod >> 9) & 3u) == 3u) {
            user_clip = !user_clip;
        }
        return user_clip || system_clip;
    }
    return system_clip;
}

bool Vdp1::sample_texture(const Command& cmd, i32 u, i32 v, u32& pixel, u32& visible_mask) const {
    const i32 shape = static_cast<i32>(cmd.ctrl & 0x7u);
    const bool textured = !(shape == 4 || shape == 5 || shape == 6);
    const bool spd = (cmd.pmod & 0x40u) != 0u;
    const bool endcode_enabled = (cmd.pmod & 0x80u) == 0u;
    if (!textured) {
        pixel = cmd.colr;
        visible_mask = 0xFFFFu;
        return true;
    }
    if (char_width_ <= 0 || char_height_ <= 0) {
        return false;
    }

    i32 x = u;
    i32 y = v;
    {
        const i32 flip_mode = static_cast<i32>((cmd.ctrl >> 4) & 3u);
        if (flip_mode == 1 || flip_mode == 3) {
            x = char_width_ - x - 1;
        }
        if (flip_mode == 2 || flip_mode == 3) {
            y = char_height_ - y - 1;
        }
        x = std::clamp(x, 0, char_width_ - 1);
        y = std::clamp(y, 0, char_height_ - 1);
        const u32 base = static_cast<u32>(cmd.srca) << 3;
        const int mode = static_cast<int>((cmd.pmod >> 3) & 0x7u);
        switch (mode) {
            case 0: {  // 4bpp bank
                const u32 addr = base + static_cast<u32>((y * (char_width_ >> 1)) + (x >> 1));
                if (addr >= vram_.size()) return false;
                const u8 packed = vram_[addr & kVramMask];
                const u32 raw = (x & 1) == 0 ? (packed >> 4) : (packed & 0xFu);
                if (endcode_enabled && raw == 0xFu) return false;
                visible_mask = 0xFu;
                if (raw == 0u && !spd) {
                    pixel = 0;
                } else {
                    pixel = (static_cast<u32>(cmd.colr) & 0xFFF0u) | raw;
                }
                return true;
            }
            case 1: {  // 4bpp LUT
                const u32 addr = base + static_cast<u32>((y * (char_width_ >> 1)) + (x >> 1));
                if (addr >= vram_.size()) return false;
                const u8 packed = vram_[addr & kVramMask];
                const u32 raw = (x & 1) == 0 ? (packed >> 4) : (packed & 0xFu);
                if (endcode_enabled && raw == 0xFu) return false;
                visible_mask = 0xFFFFu;
                if (raw == 0u && !spd) {
                    pixel = 0;
                } else {
                    pixel = load_vram16(vram_, (static_cast<u32>(cmd.colr) << 3) + raw * 2u);
                }
                return true;
            }
            case 2: {  // 8bpp 64-colour bank
                const u32 addr = base + static_cast<u32>(y * char_width_ + x);
                if (addr >= vram_.size()) return false;
                u32 raw = vram_[addr & kVramMask] & 0x3Fu;
                if (endcode_enabled && raw == 63u) {
                    raw = 0;
                }
                visible_mask = 0x3Fu;
                if (raw == 0u && !spd) {
                    pixel = 0;
                } else {
                    pixel = (static_cast<u32>(cmd.colr) & 0xFFC0u) | raw;
                }
                return true;
            }
            case 3: {  // 128-colour bank
                const u32 addr = base + static_cast<u32>(y * char_width_ + x);
                if (addr >= vram_.size()) return false;
                const u32 raw = vram_[addr & kVramMask] & 0x7Fu;
                if (endcode_enabled && raw == 0x7Fu) return false;
                visible_mask = 0x7Fu;
                if (raw == 0u && !spd) {
                    pixel = 0;
                } else {
                    pixel = (static_cast<u32>(cmd.colr) & 0xFF80u) | raw;
                }
                return true;
            }
            case 4: {  // 256-colour bank
                const u32 addr = base + static_cast<u32>(y * char_width_ + x);
                if (addr >= vram_.size()) return false;
                const u32 raw = vram_[addr & kVramMask];
                if (endcode_enabled && raw == 0xFFu) return false;
                visible_mask = 0xFFu;
                if (raw == 0u && !spd) {
                    pixel = 0;
                } else {
                    pixel = (static_cast<u32>(cmd.colr) & 0xFF00u) | raw;
                }
                return true;
            }
            case 5:
            case 6: {  // 16bpp
                const u32 addr = base + static_cast<u32>((y * char_width_ + x) * 2);
                if (addr >= vram_.size()) return false;
                u32 raw = load_vram16(vram_, addr);
                if (endcode_enabled && raw == 0x7FFFu) return false;
                visible_mask = 0xFFFFu;
                if ((raw & 0x8000u) == 0u && !spd) {
                    raw = 0;
                }
                pixel = raw;
                return true;
            }
            default:
                pixel = 0;
                visible_mask = 0xFFFFu;
                return true;
        }
    }
}

bool Vdp1::color_visible(const Command& cmd, u32 pixel, u32 visible_mask) const {
    const bool spd = (cmd.pmod & 0x40u) != 0u;
    return spd || ((pixel & visible_mask) != 0u);
}

void Vdp1::put_pixel8(const Command& cmd, i32 x, i32 y, u32 pixel, u32 visible_mask) {
    if (interlace_skip(y)) {
        return;
    }
    const i32 yy = y / interlace_;
    const std::size_t off = static_cast<std::size_t>(yy) * static_cast<std::size_t>(width_) +
                            static_cast<std::size_t>(x);
    if (off >= fb_.size()) {
        return;
    }
    if ((cmd.pmod & 0x0100u) != 0u && (((x ^ yy) & 1) != 0)) {
        return;
    }
    if (clipped(cmd, x, y)) {
        return;
    }
    if (!color_visible(cmd, pixel, visible_mask)) {
        return;
    }
    const u8 value = static_cast<u8>(pixel & 0xFFu);
    if (value == 0 && (cmd.pmod & 0x40u) == 0u) {
        return;
    }
    fb_[off] = value;
}

void Vdp1::put_pixel(const Command& cmd, i32 x, i32 y, u32 pixel, u32 visible_mask, const RGB& g) {
    if (pixel_size_ == 1) {
        put_pixel8(cmd, x, y, pixel, visible_mask);
        return;
    }
    if (interlace_skip(y)) {
        return;
    }
    const i32 yy = y / interlace_;
    if (x < 0 || x >= width_ || yy < 0 || yy >= height_) {
        return;
    }
    const std::size_t off = (static_cast<std::size_t>(yy) * static_cast<std::size_t>(width_) +
                             static_cast<std::size_t>(x)) * 2u;
    if (off + 2u > fb_.size()) {
        return;
    }
    if ((cmd.pmod & 0x0100u) != 0u && (((x ^ yy) & 1) != 0)) {
        return;
    }
    if (clipped(cmd, x, y)) {
        return;
    }
    const bool spd = (cmd.pmod & 0x40u) != 0u;
    u16 dst = endian::load_be16(fb_.data() + off);
    if ((cmd.pmod & 0x8000u) != 0u) {
        if (pixel != 0u) {
            dst = static_cast<u16>(dst | 0x8000u);
        }
        endian::store_be16(fb_.data() + off, dst);
        return;
    }
    if (!color_visible(cmd, pixel, visible_mask)) {
        return;
    }
    u16 out = dst;
    switch (cmd.pmod & 0x7u) {
        case 0u:  // replace
            if (!(pixel == 0u && !spd)) {
                out = static_cast<u16>(pixel);
            }
            break;
        case 1u:  // shadow
            if ((dst & 0x8000u) != 0u) {
                out = static_cast<u16>(blend16(dst, 0, 128) | 0x8000u);
            }
            break;
        case 2u:  // half luminance
            out = static_cast<u16>(((pixel & ~0x8421u) >> 1) | 0x8000u);
            break;
        case 3u:  // half transparent
            if ((dst & 0x8000u) != 0u) {
                out = static_cast<u16>(blend16(dst, pixel, 128) | 0x8000u);
            } else {
                out = static_cast<u16>(pixel);
            }
            break;
        case 4u: {  // gouraud
            const int mode = static_cast<int>((cmd.pmod >> 3) & 0x7u);
            if (mode != 5 && mode != 1 && g.g == 0x10 && g.b == 0x10) {
                i32 c = static_cast<i32>(pixel) + (g.r - 0x10);
                c = std::clamp(c, 0, 0x7FFF);
                out = static_cast<u16>(c);
                break;
            }
            const u16 src = static_cast<u16>(pixel);
            const i32 r = clamp5(static_cast<i32>(src & 0x1Fu) + (g.r - 0x10));
            const i32 gg = clamp5(static_cast<i32>((src >> 5) & 0x1Fu) + (g.g - 0x10));
            const i32 b = clamp5(static_cast<i32>((src >> 10) & 0x1Fu) + (g.b - 0x10));
            out = static_cast<u16>(0x8000u | static_cast<u32>(r) | (static_cast<u32>(gg) << 5) |
                                   (static_cast<u32>(b) << 10));
            break;
        }
        default: {  // 5..7: gouraud + half blend
            const u16 gc = static_cast<u16>(0x8000u | static_cast<u32>(clamp5(g.r)) |
                                            (static_cast<u32>(clamp5(g.g)) << 5) |
                                            (static_cast<u32>(clamp5(g.b)) << 10));
            out = static_cast<u16>(blend16(gc, pixel, 128) | 0x8000u);
            break;
        }
    }
    endian::store_be16(fb_.data() + off, out);
}

void Vdp1::draw_quad(const Command& cmd, i32 tl_x, i32 tl_y, i32 bl_x, i32 bl_y, i32 tr_x, i32 tr_y,
                     i32 br_x, i32 br_y) {
    if (char_width_ <= 0 || char_height_ <= 0) {
        return;
    }
    const bool axis_aligned = (tl_y == tr_y) && (bl_y == br_y) && (tl_x == bl_x) && (tr_x == br_x) &&
                              (tr_x >= tl_x) && (bl_y >= tl_y);
    if (axis_aligned) {
        fill_axis_aligned(cmd, tl_x, tl_y, tr_x, bl_y);
        return;
    }
    const Point tl{tl_x, tl_y, 0, 0};
    const Point bl{bl_x, bl_y, 0, char_height_ - 1};
    const Point br{br_x, br_y, char_width_ - 1, char_height_ - 1};
    const Point tr{tr_x, tr_y, char_width_ - 1, 0};
    fill_generic_quad(cmd, tl, bl, br, tr);
}

void Vdp1::fill_axis_aligned(const Command& cmd, i32 x0, i32 y0, i32 x1, i32 y1) {
    if (x1 < x0 || y1 < y0) {
        return;
    }
    RGB gtl, gbl, gtr, gbr;
    load_gouraud(cmd, gtl, gbl, gtr, gbr);
    const i32 cx0 = std::max<i32>(0, x0);
    const i32 cx1 = std::min<i32>(width_ - 1, x1);
    const i32 cy0 = std::max<i32>(0, y0);
    const i32 cy1 = std::min<i32>(height_ * interlace_ - 1, y1);
    const i32 dx = x1 - x0;
    const i32 dy = y1 - y0;
    for (i32 y = cy0; y <= cy1; ++y) {
        const i32 tv = (dy > 0) ? ((y - y0) * (char_height_ - 1)) / dy : 0;
        const i32 fy = (dy > 0) ? (y - y0) : 0;
        for (i32 x = cx0; x <= cx1; ++x) {
            const i32 tu = (dx > 0) ? ((x - x0) * (char_width_ - 1)) / dx : 0;
            u32 pixel = 0;
            u32 mask = 0;
            if (!sample_texture(cmd, tu, tv, pixel, mask)) {
                continue;
            }
            RGB g{};
            if (dx > 0) {
                const i32 fx = x - x0;
                g.r = (gtl.r * (dx - fx) + gtr.r * fx) / dx;
                g.g = (gtl.g * (dx - fx) + gtr.g * fx) / dx;
                g.b = (gtl.b * (dx - fx) + gtr.b * fx) / dx;
            } else {
                g = gtl;
            }
            if (dy > 0) {
                const i32 top_r = g.r;
                const i32 top_g = g.g;
                const i32 top_b = g.b;
                RGB bottom{};
                if (dx > 0) {
                    const i32 fx = x - x0;
                    bottom.r = (gbl.r * (dx - fx) + gbr.r * fx) / dx;
                    bottom.g = (gbl.g * (dx - fx) + gbr.g * fx) / dx;
                    bottom.b = (gbl.b * (dx - fx) + gbr.b * fx) / dx;
                } else {
                    bottom = gbl;
                }
                g.r = (top_r * (dy - fy) + bottom.r * fy) / dy;
                g.g = (top_g * (dy - fy) + bottom.g * fy) / dy;
                g.b = (top_b * (dy - fy) + bottom.b * fy) / dy;
            }
            put_pixel(cmd, x, y, pixel, mask, g);
        }
    }
}

void Vdp1::fill_generic_quad(const Command& cmd, const Point& tl, const Point& bl, const Point& br,
                             const Point& tr) {
    const Point verts[4] = {tl, bl, br, tr};
    i32 min_y = verts[0].y;
    i32 max_y = verts[0].y;
    i32 min_x = verts[0].x;
    i32 max_x = verts[0].x;
    for (const Point& p : verts) {
        min_y = std::min(min_y, p.y);
        max_y = std::max(max_y, p.y);
        min_x = std::min(min_x, p.x);
        max_x = std::max(max_x, p.x);
    }
    if (max_x < 0 || min_x >= width_ || max_y < 0 || min_y >= height_ * interlace_) {
        return;
    }
    const i32 y_start = std::max<i32>(0, static_cast<i32>(std::floor(static_cast<double>(min_y))));
    const i32 y_end = std::min<i32>(height_ * interlace_ - 1, static_cast<i32>(std::ceil(static_cast<double>(max_y))));
    RGB gtl, gbl, gtr, gbr;
    load_gouraud(cmd, gtl, gbl, gtr, gbr);
    for (i32 y = y_start; y <= y_end; ++y) {
        const double yc = static_cast<double>(y) + 0.5;
        struct Hit {
            double x;
            double u;
            double v;
        };
        Hit hits[4];
        int hit_count = 0;
        for (int i = 0; i < 4; ++i) {
            const Point& a = verts[i];
            const Point& b = verts[(i + 1) & 3];
            const double ay = static_cast<double>(a.y);
            const double by = static_cast<double>(b.y);
            if (ay == by) {
                continue;
            }
            const double ymin = std::min(ay, by);
            const double ymax = std::max(ay, by);
            if (yc < ymin || yc >= ymax) {
                continue;
            }
            const double t = (yc - ay) / (by - ay);
            if (hit_count < 4) {
                hits[hit_count++] = Hit{static_cast<double>(a.x) + t * (static_cast<double>(b.x) - a.x),
                                        static_cast<double>(a.u) + t * (static_cast<double>(b.u) - a.u),
                                        static_cast<double>(a.v) + t * (static_cast<double>(b.v) - a.v)};
            }
        }
        if (hit_count < 2) {
            continue;
        }
        // Insertion sort at most four scanline crossings (kept local instead of
        // std::sort: libstdc++ 16 triggers a false -Warray-bounds warning on a
        // fixed-size stack array when it is inlined here).
        for (int i = 1; i < hit_count; ++i) {
            const Hit current = hits[i];
            int j = i;
            while (j > 0 && current.x < hits[j - 1].x) {
                hits[j] = hits[j - 1];
                --j;
            }
            hits[j] = current;
        }
        const Hit& left = hits[0];
        const Hit& right = hits[hit_count - 1];
        if (right.x - left.x <= 1e-6) {
            continue;
        }
        const i32 x_start = std::max<i32>(0, static_cast<i32>(std::floor(left.x)));
        const i32 x_end = std::min<i32>(width_ - 1, static_cast<i32>(std::ceil(right.x)));
        for (i32 x = x_start; x <= x_end; ++x) {
            const double xc = static_cast<double>(x) + 0.5;
            if (xc <= left.x || xc >= right.x) {
                continue;
            }
            const double t = (xc - left.x) / (right.x - left.x);
            const i32 tu = static_cast<i32>(left.u + t * (right.u - left.u));
            const i32 tv = static_cast<i32>(left.v + t * (right.v - left.v));
            u32 pixel = 0;
            u32 mask = 0;
            if (!sample_texture(cmd, tu, tv, pixel, mask)) {
                continue;
            }
            const double fu = std::clamp(static_cast<double>(tu) / std::max(1, char_width_ - 1), 0.0, 1.0);
            const double fv = std::clamp(static_cast<double>(tv) / std::max(1, char_height_ - 1), 0.0, 1.0);
            RGB g{};
            g.r = static_cast<i32>((static_cast<double>(gtl.r) * (1.0 - fu) + static_cast<double>(gtr.r) * fu) * (1.0 - fv) +
                                    (static_cast<double>(gbl.r) * (1.0 - fu) + static_cast<double>(gbr.r) * fu) * fv);
            g.g = static_cast<i32>((static_cast<double>(gtl.g) * (1.0 - fu) + static_cast<double>(gtr.g) * fu) * (1.0 - fv) +
                                    (static_cast<double>(gbl.g) * (1.0 - fu) + static_cast<double>(gbr.g) * fu) * fv);
            g.b = static_cast<i32>((static_cast<double>(gtl.b) * (1.0 - fu) + static_cast<double>(gtr.b) * fu) * (1.0 - fv) +
                                    (static_cast<double>(gbl.b) * (1.0 - fu) + static_cast<double>(gbr.b) * fu) * fv);
            put_pixel(cmd, x, y, pixel, mask, g);
        }
    }
}

void Vdp1::draw_line_segment(const Command& cmd, i32 x1, i32 y1, i32 x2, i32 y2, bool greedy,
                             const RGB& c1, const RGB& c2, bool gouraud) {
    (void)greedy;
    i32 dx = x2 - x1;
    i32 dy = y2 - y1;
    if (std::abs(dx) > 4096 || std::abs(dy) > 4096) {
        return;
    }
    const i32 steps = std::max(std::abs(dx), std::abs(dy));
    const i32 count = steps == 0 ? 1 : steps + 1;
    for (i32 i = 0; i < count; ++i) {
        const i32 x = (count == 1) ? x1 : x1 + (dx * i) / steps;
        const i32 y = (count == 1) ? y1 : y1 + (dy * i) / steps;
        if (x < 0 || x >= width_ || y < 0 || y >= height_ * interlace_) {
            continue;
        }
        u32 pixel = cmd.colr;
        u32 mask = 0xFFFFu;
        if ((cmd.pmod & 0x8000u) == 0u && !color_visible(cmd, pixel, mask)) {
            continue;
        }
        RGB g{};
        if (gouraud && count > 1) {
            g.r = (c1.r * (count - 1 - i) + c2.r * i) / (count - 1);
            g.g = (c1.g * (count - 1 - i) + c2.g * i) / (count - 1);
            g.b = (c1.b * (count - 1 - i) + c2.b * i) / (count - 1);
        } else {
            g = c1;
        }
        put_pixel(cmd, x, y, pixel, mask, g);
    }
}

}  // namespace wach
