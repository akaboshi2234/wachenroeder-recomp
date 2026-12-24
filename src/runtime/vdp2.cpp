#include "runtime/vdp2.hpp"

#include <algorithm>
#include <vector>

#include "runtime/vdp1.hpp"
#include "video/framebuffer.hpp"

namespace wach {

namespace {

constexpr u32 kVramMask = 0x7FFFFu;
constexpr u32 kCramMask = 0x0FFFu;

u16 be16(const u8* p) {
    return static_cast<u16>((static_cast<u16>(p[0]) << 8) | static_cast<u16>(p[1]));
}

u32 be32(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

u16 vram16(std::span<const u8> vram, u32 address) {
    const u32 a = address & kVramMask;
    const u32 hi = vram[a];
    const u32 lo = vram[(a + 1u) & kVramMask];
    return static_cast<u16>((hi << 8) | lo);
}

u32 vram32(std::span<const u8> vram, u32 address) {
    const u32 a = address & kVramMask;
    u32 value = 0;
    for (u32 i = 0; i < 4u; ++i) {
        value = (value << 8) | vram[(a + i) & kVramMask];
    }
    return value;
}

// Saturn CRAM color lookup. Color mode 0/1 store 15-bit BGR555 words
// (0BBBBBGGGGGRRRRR); mode 2 stores 24-bit colors with R in bits 0-7.
u32 cram_color(std::span<const u8> cram, int mode, u32 index) {
    switch (mode) {
        case 0:
        case 1: {
            const u32 a = (index << 1) & kCramMask;
            const u16 tmp = be16(cram.data() + a);
            const u32 r = static_cast<u32>(tmp & 0x1Fu) << 3;
            const u32 g = static_cast<u32>((tmp >> 5) & 0x1Fu) << 3;
            const u32 b = static_cast<u32>((tmp >> 10) & 0x1Fu) << 3;
            return 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        case 2: {
            const u32 a = (index << 2) & kCramMask;
            const u32 tmp = be32(cram.data() + a);
            const u32 r = tmp & 0xFFu;
            const u32 g = (tmp >> 8) & 0xFFu;
            const u32 b = (tmp >> 16) & 0xFFu;
            return 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        default:
            return 0xFF000000u;
    }
}

bool cram_msb(std::span<const u8> cram, int mode, u32 index) {
    if (mode == 0 || mode == 1) {
        const u32 a = (index << 1) & kCramMask;
        return (be16(cram.data() + a) & 0x8000u) != 0;
    }
    const u32 a = (index << 2) & kCramMask;
    return (be32(cram.data() + a) & 0x80000000u) != 0;
}

u32 rgb555_to_argb(u16 pixel) {
    const u32 r = static_cast<u32>(pixel & 0x1Fu) << 3;
    const u32 g = static_cast<u32>((pixel >> 5) & 0x1Fu) << 3;
    const u32 b = static_cast<u32>((pixel >> 10) & 0x1Fu) << 3;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

// Read-only view over the 512-byte VDP2 register file (big-endian words).
struct RegView {
    const u8* raw = nullptr;
    u16 w(u32 offset) const {
        const u32 o = offset & 0x1FEu;
        return static_cast<u16>((static_cast<u16>(raw[o]) << 8) | static_cast<u16>(raw[o + 1u]));
    }
    u32 l(u32 offset) const {
        return (static_cast<u32>(w(offset)) << 16) | static_cast<u32>(w(offset + 2u));
    }
};

struct Clip {
    int xstart = 0;
    int ystart = 0;
    int xend = 0;
    int yend = 0;
};

struct WindowDef {
    Clip rect[2];
    bool line[2] = {false, false};
    u32 line_addr[2] = {0, 0};
};

void scale_window_x(u16 tvmd, Clip& clip) {
    switch ((tvmd >> 1) & 0x3u) {
        case 0:  // normal
            clip.xstart = (clip.xstart >> 1) & 0x1FF;
            clip.xend = (clip.xend >> 1) & 0x1FF;
            break;
        case 1:  // hi-res
            clip.xstart &= 0x3FF;
            clip.xend &= 0x3FF;
            break;
        case 2:  // exclusive normal
            clip.xstart &= 0x1FF;
            clip.xend &= 0x1FF;
            break;
        default:  // exclusive hi-res
            clip.xstart = (clip.xstart & 0x3FF) >> 1;
            clip.xend = (clip.xend & 0x3FF) >> 1;
            break;
    }
}

void read_window_coordinates(int num, Clip& clip, const RegView& regs) {
    if (num == 0) {
        clip.xstart = regs.w(0xC0);
        clip.ystart = regs.w(0xC2) & 0x1FF;
        clip.xend = regs.w(0xC4);
        clip.yend = regs.w(0xC6) & 0x1FF;
    } else {
        clip.xstart = regs.w(0xC8);
        clip.ystart = regs.w(0xCA) & 0x1FF;
        clip.xend = regs.w(0xCC);
        clip.yend = regs.w(0xCE) & 0x1FF;
    }
    scale_window_x(regs.w(0x00), clip);
}

void read_window_data(int wctl, WindowDef& win, const RegView& regs) {
    win = WindowDef{};
    if ((wctl & 0x2) != 0) read_window_coordinates(0, win.rect[0], regs);
    if ((wctl & 0x8) != 0) read_window_coordinates(1, win.rect[1], regs);
    // Line window enable is bit 15 of LWTA0/LWTA1; the 18-bit table address
    // field is stored in bits 18..1 and multiplied by 4 to form a VRAM byte
    // address (ST-058-R2 8.x, "Line Window Table Address Register").
    if ((wctl & 0x2) != 0 && (regs.w(0xD8) & 0x8000u) != 0) {
        win.line[0] = true;
        win.line_addr[0] = (regs.l(0xD8) & 0x7FFFEu) << 1;
    }
    if ((wctl & 0x8) != 0 && (regs.w(0xDC) & 0x8000u) != 0) {
        win.line[1] = true;
        win.line_addr[1] = (regs.l(0xDC) & 0x7FFFEu) << 1;
    }
    // TODO(re): sprite-window mask from VDP1 palette MSB data.
}

// Resolves the rectangular window or its per-line horizontal override for
// scanline *y* (single-density interlace shares one table entry per 2 lines).
void read_window_clip(const WindowDef& win, u16 tvmd, int y, std::span<const u8> vram, Clip clip[2]) {
    clip[0] = win.rect[0];
    clip[1] = win.rect[1];
    const int row = (((tvmd >> 6) & 0x3u) == 2u) ? (y >> 1) : y;
    for (int i = 0; i < 2; ++i) {
        if (!win.line[i]) continue;
        const u32 addr = (win.line_addr[i] + static_cast<u32>(row) * 4u) & kVramMask;
        const u16 xs = be16(vram.data() + addr);
        const u16 xe = be16(vram.data() + ((addr + 2u) & kVramMask));
        if (xe == 0xFFFFu) {
            // Common convention (3D Baseball, Panzer Dragoon Saga): an all-ones
            // end coordinate marks a line with no active window. Invert the
            // range so the whole line is outside the window.
            clip[i].xstart = 1;
            clip[i].xend = 0;
            continue;
        }
        Clip line_clip;
        line_clip.xstart = static_cast<int>(xs & 0x3FFu);
        line_clip.xend = static_cast<int>(xe & 0x3FFu);
        scale_window_x(tvmd, line_clip);
        clip[i].xstart = line_clip.xstart;
        clip[i].xend = line_clip.xend;
    }
}

int test_window(int wctl, int enablemask, int inoutmask, const Clip& clip, int x, int y) {
    if ((wctl & enablemask) != 0) {
        // ST-058-R2: a start coordinate larger than the end coordinate puts
        // the whole screen outside the window (inside area is empty).
        if (clip.xstart > clip.xend || clip.ystart > clip.yend) {
            return (wctl & inoutmask) != 0 ? 0 : 1;
        }
        if ((wctl & inoutmask) != 0) {
            // Draw inside the window.
            if (x < clip.xstart || x > clip.xend || y < clip.ystart || y > clip.yend) return 0;
        } else {
            // Draw outside the window.
            if (x >= clip.xstart && x <= clip.xend && y >= clip.ystart && y <= clip.yend) return 0;
            // Yabause mirrors a hardware quirk where yend past the active
            // height still clips the vertical range (vidsoft.c TestWindow).
            if (clip.yend > 224 && x >= clip.xstart && x <= clip.xend) return 0;
        }
        return 1;
    }
    return 3;
}

int window_logic(int wctl, int w0, int w1) {
    if ((wctl & 0x80) == 0x80) {
        return w0 || w1;  // AND logic
    }
    return w0 && w1;  // OR logic
}

int test_sprite_window(int wctl, int /*x*/, int /*y*/) {
    // TODO(re): sprite window is only exercised when WCTL.SWE (bit 5) is set;
    // returning 3 reports "disabled" so the other windows still combine.
    (void)wctl;
    return 3;
}

int test_both_window(int wctl, const Clip clip[2], int x, int y) {
    const int w0 = test_window(wctl, 0x2, 0x1, clip[0], x, y);
    const int w1 = test_window(wctl, 0x8, 0x4, clip[1], x, y);
    const int spr = test_sprite_window(wctl, x, y);

    if ((wctl & 0x2a) == 0) {
        if ((wctl & 0x80) == 0x80) return 0;
        return 1;
    }
    if ((w1 & 2) != 0 && (spr & 2) != 0) return w0 & 1;
    if ((w0 & 2) != 0 && (spr & 2) != 0) return w1 & 1;
    if ((spr & 2) != 0) return window_logic(wctl, w0, w1);
    if ((w1 & 2) != 0 && (w0 & 2) != 0) return spr & 1;
    if ((wctl & 0x2a) == 0x22) return window_logic(wctl, w0, spr);
    if ((wctl & 0x2a) == 0x28) return window_logic(wctl, w1, spr);
    if ((wctl & 0x2a) == 0x2a) {
        if ((wctl & 0x80) == 0x80) return w0 || w1 || spr;
        return w0 && w1 && spr;
    }
    return 1;
}

// One compositor candidate per layer and screen dot.
enum LayerSlot : int {
    kSlotSprite = 0,  // tie order: sprite > RBG0 > NBG0 > NBG1 > NBG2 > NBG3
    kSlotRbg0 = 1,
    kSlotNbg0 = 2,
    kSlotNbg1 = 3,
    kSlotNbg2 = 4,
    kSlotNbg3 = 5,
    kSlotCount = 6,
};

struct LayerPixel {
    u32 color = 0;
    u8 priority = 0;
    u8 alpha = 0x3F;
    u8 valid = 0;
    u8 colorcalc = 0;  // top color calculation enabled for this dot
    u8 ratio = 0;      // 5-bit xxCCRT register value for this dot
};

inline void put_layer_pixel(LayerPixel& dst, u32 color, int priority, bool colorcalc = false,
                            u8 ratio = 0) {
    if (priority <= 0) return;  // priority 0 is transparent on VDP2
    if (priority > 7) priority = 7;
    dst.color = color;
    dst.priority = static_cast<u8>(priority);
    dst.alpha = 0x3F;
    dst.valid = 1;
    dst.colorcalc = colorcalc ? 1 : 0;
    dst.ratio = ratio;
}

struct Layer {
    int layer_index = 0;
    bool enable = false;
    bool isbitmap = false;
    int colornumber = 0;
    int transparencyenable = 1;
    int specialprimode = 0;
    int specialfunction = 0;
    int specialcolormode = 0;
    int specialcolorfunction = 0;
    int ccr = 0;
    bool cc_enable = false;
    int mapwh = 2;
    int planew = 1;
    int planew_bits = 0;
    int planeh = 1;
    int planeh_bits = 0;
    int patternwh = 1;
    int patternwh_bits = 0;
    int patterndatasize = 1;
    int patterndatasize_bits = 0;
    int pagewh = 64;
    int pagewh_bits = 6;
    int cellw = 8;
    int cellh = 8;
    int x = 0;
    int y = 0;
    int priority = 0;
    int coloroffset = 0;
    int base_charaddr = 0;
    int base_paladdr = 0;
    int wctl = 0;
    int supplementdata = 0;
    int auxmode = 0;
    int specialcode = 0;
    int mosaicxmask = 1;
    int mosaicymask = 1;
    int islinescroll = 0;
    u32 linescrolltbl = 0;
    int lineinc = 1;
    double coordincx = 1.0;
    double coordincy = 1.0;
    u32 planetbl[4] = {0, 0, 0, 0};
};

void read_plane_size(Layer& li, u16 reg) {
    switch (reg & 0x3u) {
        case 1:
            li.planew = 2;
            li.planew_bits = 1;
            li.planeh = 1;
            li.planeh_bits = 0;
            break;
        case 3:
            li.planew = 2;
            li.planew_bits = 1;
            li.planeh = 2;
            li.planeh_bits = 1;
            break;
        default:
            li.planew = 1;
            li.planew_bits = 0;
            li.planeh = 1;
            li.planeh_bits = 0;
            break;
    }
}

void read_bitmap_size(Layer& li, u16 bm, int mask) {
    switch (bm & mask) {
        case 0:
            li.cellw = 512;
            li.cellh = 256;
            break;
        case 1:
            li.cellw = 512;
            li.cellh = 512;
            break;
        case 2:
            li.cellw = 1024;
            li.cellh = 256;
            break;
        default:
            li.cellw = 1024;
            li.cellh = 512;
            break;
    }
}

void read_pattern_data(Layer& li, u16 pnc, bool chctlwh) {
    if ((pnc & 0x8000u) != 0) {
        li.patterndatasize = 1;
        li.patterndatasize_bits = 0;
    } else {
        li.patterndatasize = 2;
        li.patterndatasize_bits = 1;
    }
    if (chctlwh) {
        li.patternwh = 2;
        li.patternwh_bits = 1;
    } else {
        li.patternwh = 1;
        li.patternwh_bits = 0;
    }
    li.pagewh = 64 >> li.patternwh_bits;
    li.pagewh_bits = 6 - li.patternwh_bits;
    li.cellw = 8;
    li.cellh = 8;
    li.supplementdata = pnc & 0x3FF;
    li.auxmode = (pnc & 0x4000) >> 14;
}

u32 calc_plane_addr(const Layer& li, u32 tmp) {
    const int deca = li.planeh + li.planew - 2;
    const int multi = li.planeh * li.planew;
    if (li.patterndatasize == 1) {
        if (li.patternwh == 1) {
            return ((tmp & 0x3Fu) >> deca) * static_cast<u32>(multi * 0x2000);
        }
        return (tmp >> deca) * static_cast<u32>(multi * 0x800);
    }
    if (li.patternwh == 1) {
        return ((tmp & 0x1Fu) >> deca) * static_cast<u32>(multi * 0x4000);
    }
    return ((tmp & 0x7Fu) >> deca) * static_cast<u32>(multi * 0x1000);
}

void make_planetbl(Layer& li, const RegView& regs) {
    u32 offset = 0;
    u16 pab = 0;
    u16 pcd = 0;
    switch (li.layer_index) {
        case 0:
            offset = (regs.w(0x3C) & 0x7u) << 6;
            pab = regs.w(0x40);
            pcd = regs.w(0x42);
            break;
        case 1:
            offset = (regs.w(0x3C) & 0x70u) << 2;
            pab = regs.w(0x44);
            pcd = regs.w(0x46);
            break;
        case 2:
            offset = (regs.w(0x3C) & 0x700u) >> 2;
            pab = regs.w(0x48);
            pcd = regs.w(0x4A);
            break;
        default:
            offset = (regs.w(0x3C) & 0x7000u) >> 6;
            pab = regs.w(0x4C);
            pcd = regs.w(0x4E);
            break;
    }
    const int count = li.mapwh * li.mapwh;
    for (int i = 0; i < count; ++i) {
        u32 tmp = 0;
        switch (i) {
            case 0: tmp = pab & 0xFFu; break;
            case 1: tmp = pab >> 8; break;
            case 2: tmp = pcd & 0xFFu; break;
            default: tmp = pcd >> 8; break;
        }
        li.planetbl[i] = calc_plane_addr(li, offset | tmp);
    }
}

struct PatternInfo {
    u32 charaddr = 0;
    u32 paladdr = 0;
    int flipfunction = 0;
    int specialfunction = 0;
    int specialcolorfunction = 0;
};

PatternInfo decode_pattern(const Layer& li, const RegView& regs, std::span<const u8> vram, u32 addr) {
    PatternInfo p;
    const u32 supplement = static_cast<u32>(li.supplementdata);
    if (li.patterndatasize == 1) {
        const u16 tmp = vram16(vram, addr);
        p.specialfunction = static_cast<int>((supplement >> 9) & 1u);
        p.specialcolorfunction = static_cast<int>((supplement >> 8) & 1u);
        if (li.colornumber == 0) {
            p.paladdr = ((static_cast<u32>(tmp) & 0xF000u) >> 8) | ((supplement & 0xE0u) << 3);
        } else {
            p.paladdr = (static_cast<u32>(tmp) & 0x7000u) >> 4;
        }
        if (li.auxmode == 0) {
            p.flipfunction = static_cast<int>((tmp & 0xC00u) >> 10);
            if (li.patternwh == 1) {
                p.charaddr = (static_cast<u32>(tmp) & 0x3FFu) | ((supplement & 0x1Fu) << 10);
            } else {
                p.charaddr = ((static_cast<u32>(tmp) & 0x3FFu) << 2) | (supplement & 0x3u) |
                             ((supplement & 0x1Cu) << 10);
            }
        } else {
            p.flipfunction = 0;
            if (li.patternwh == 1) {
                p.charaddr = (static_cast<u32>(tmp) & 0xFFFu) | ((supplement & 0x1Cu) << 10);
            } else {
                p.charaddr = ((static_cast<u32>(tmp) & 0xFFFu) << 2) | (supplement & 0x3u) |
                             ((supplement & 0x10u) << 10);
            }
        }
    } else {
        const u16 tmp1 = vram16(vram, addr);
        const u16 tmp2 = vram16(vram, addr + 2u);
        p.charaddr = static_cast<u32>(tmp2) & 0x7FFFu;
        p.flipfunction = static_cast<int>((tmp1 & 0xC000u) >> 14);
        if (li.colornumber == 0) {
            p.paladdr = (static_cast<u32>(tmp1) & 0x7Fu) << 4;
        } else {
            p.paladdr = (static_cast<u32>(tmp1) & 0x70u) << 4;
        }
        p.specialfunction = static_cast<int>((tmp1 & 0x2000u) >> 13);
        p.specialcolorfunction = static_cast<int>((tmp1 & 0x1000u) >> 12);
    }
    if ((regs.w(0x06) & 0x8000u) == 0) {
        p.charaddr &= 0x3FFFu;
    }
    p.charaddr = (p.charaddr * 0x20u) & kVramMask;
    return p;
}

bool pixel_is_special_priority(int specialcode, u32 dot) {
    const u32 pair = (dot & 0xFu) >> 1;
    return ((static_cast<u32>(specialcode) >> pair) & 1u) != 0;
}

// Fetches one dot from the pattern/bitmap generator. *x*/*y* are local pixel
// coordinates; *cellw* is 8 for tile patterns (including the 8x8 sub-tile
// layout of 16x16 patterns) or the bitmap width for bitmap screens.
bool fetch_pixel_from_vram(const Layer& li, std::span<const u8> vram, std::span<const u8> cram, int cmode,
                           u32 charaddr, u32 palbase, int x, int y, int cellw, u32& color, u32& dot,
                           bool& palette_msb) {
    palette_msb = false;
    switch (li.colornumber) {
        case 0: {  // 4 bpp, 16 colors
            const u32 byte_index = static_cast<u32>((y * cellw + x) >> 1);
            const u8 packed = vram[(charaddr + byte_index) & kVramMask];
            dot = ((x & 1) == 0) ? static_cast<u32>(packed >> 4) : static_cast<u32>(packed & 0x0Fu);
            if (dot == 0u && li.transparencyenable != 0) return false;
            color = cram_color(cram, cmode, palbase + dot);
            palette_msb = cram_msb(cram, cmode, palbase + dot);
            return true;
        }
        case 1: {  // 8 bpp, 256 colors
            const u32 byte_index = static_cast<u32>(y * cellw + x);
            dot = vram[(charaddr + byte_index) & kVramMask];
            if (dot == 0u && li.transparencyenable != 0) return false;
            color = cram_color(cram, cmode, palbase + dot);
            palette_msb = cram_msb(cram, cmode, palbase + dot);
            return true;
        }
        case 2: {  // 16 bpp palette
            const u32 word_index = static_cast<u32>(y * cellw + x);
            dot = vram16(vram, charaddr + word_index * 2u);
            if (dot == 0u && li.transparencyenable != 0) return false;
            color = cram_color(cram, cmode, palbase + dot);
            palette_msb = cram_msb(cram, cmode, palbase + dot);
            return true;
        }
        case 3: {  // 16 bpp direct RGB555 (bit 15 = opaque flag)
            const u32 word_index = static_cast<u32>(y * cellw + x);
            const u16 word = vram16(vram, charaddr + word_index * 2u);
            if ((word & 0x8000u) == 0u && li.transparencyenable != 0) return false;
            dot = word;
            color = rgb555_to_argb(word);
            return true;
        }
        case 4: {  // 32 bpp direct RGB888
            const u32 long_index = static_cast<u32>(y * cellw + x);
            const u32 word = vram32(vram, charaddr + long_index * 4u);
            if ((word & 0x80000000u) == 0u && li.transparencyenable != 0) return false;
            dot = word;
            const u32 r = word & 0xFFu;
            const u32 g = (word >> 8) & 0xFFu;
            const u32 b = (word >> 16) & 0xFFu;
            color = 0xFF000000u | (r << 16) | (g << 8) | b;
            return true;
        }
        default:
            return false;
    }
}

bool color_calc_dot_allowed(const Layer& li, int specialcolorfunction, bool is_rgb,
                            bool palette_msb, u32 dot) {
    if (!li.cc_enable) return false;
    switch (li.specialcolormode) {
        case 0:
            return true;  // enabled per screen by CCCTL.xxCCEN
        case 1:
            return (specialcolorfunction & 1) != 0;
        case 2:
            return (specialcolorfunction & 1) != 0 &&
                   pixel_is_special_priority(li.specialcode, dot);
        case 3:
            return is_rgb || palette_msb;
        default:
            return false;
    }
}

void draw_scroll_layer(Layer& li, const RegView& regs, std::span<const u8> vram, std::span<const u8> cram,
                       int width, int height, int cmode, LayerPixel* out) {
    if (!li.enable) return;
    WindowDef win;
    read_window_data(li.wctl, win, regs);
    const int ccwctl = (regs.w(0xD6) >> 8) & 0xFF;
    WindowDef ccwin;
    read_window_data(ccwctl, ccwin, regs);
    const u16 tvmd = regs.w(0x00);
    const bool tile = !li.isbitmap;
    int planepixelwidth = 0;
    int planepixelwidth_bits = 0;
    int planepixelwidth_mask = 0;
    int planepixelheight = 0;
    int planepixelheight_bits = 0;
    int planepixelheight_mask = 0;
    int xmask = 0;
    int ymask = 0;
    const int cellwh = 2 + li.patternwh;
    if (tile) {
        constexpr int kPagePixel = 64 * 8;  // one page = 64 tiles per axis
        planepixelwidth = li.planew * kPagePixel;
        planepixelwidth_bits = 8 + li.planew;
        planepixelwidth_mask = (1 << planepixelwidth_bits) - 1;
        planepixelheight = li.planeh * kPagePixel;
        planepixelheight_bits = 8 + li.planeh;
        planepixelheight_mask = (1 << planepixelheight_bits) - 1;
        const int screenwidth = li.mapwh * planepixelwidth;
        const int screenheight = li.mapwh * planepixelheight;
        xmask = screenwidth - 1;
        ymask = screenheight - 1;
    } else {
        xmask = li.cellw - 1;
        ymask = li.cellh - 1;
    }

    // Precompute per-line scroll tables (LSTA0/LSTA1) once per screen.
    std::vector<int> linescrollx_table(static_cast<std::size_t>(height), 0);
    std::vector<int> linescrolly_table(static_cast<std::size_t>(height), 0);
    std::vector<double> lineszoom_table(static_cast<std::size_t>(height), 1.0);
    if (li.islinescroll != 0) {
        u32 tbl = li.linescrolltbl;
        for (int j = 0; j < height; ++j) {
            const bool need_increment = (j != 0) && (((j + 1) % li.lineinc) == 0);
            const std::size_t jj = static_cast<std::size_t>(j);
            if ((li.islinescroll & 0x1) != 0) {
                linescrollx_table[jj] = static_cast<int>((vram32(vram, tbl) >> 16) & 0x7FFu);
                if (need_increment) tbl += 4u;
            }
            if ((li.islinescroll & 0x2) != 0) {
                linescrolly_table[jj] = static_cast<int>(vram16(vram, tbl) & 0x7FFu) + li.y;
                if (need_increment) tbl += 4u;
            }
            if ((li.islinescroll & 0x4) != 0) {
                lineszoom_table[jj] = static_cast<double>(vram32(vram, tbl) & 0x7FF00u) / 65536.0;
                if (need_increment) tbl += 4u;
            }
        }
    }

    for (int j = 0; j < height; ++j) {
        int linescrollx = 0;
        int Y = 0;
        double coordincx = li.coordincx;
        const int my = (j / li.mosaicymask) * li.mosaicymask;
        if (li.islinescroll != 0) {
            if ((li.islinescroll & 0x1) != 0) linescrollx = linescrollx_table[static_cast<std::size_t>(j)];
            if ((li.islinescroll & 0x2) != 0) {
                Y = linescrolly_table[static_cast<std::size_t>(j)];
            } else {
                Y = static_cast<int>(li.y + li.coordincy * static_cast<double>(my));
            }
            if ((li.islinescroll & 0x4) != 0) coordincx = lineszoom_table[static_cast<std::size_t>(j)];
        } else {
            Y = static_cast<int>(li.y + li.coordincy * static_cast<double>(my));
        }
        Y &= ymask;

        Clip clip[2];
        read_window_clip(win, tvmd, j, vram, clip);
        Clip ccclip[2];
        read_window_clip(ccwin, tvmd, j, vram, ccclip);
        LayerPixel* const row = out + static_cast<std::size_t>(j) * static_cast<std::size_t>(width);
        for (int i = 0; i < width; ++i) {
            if (test_both_window(li.wctl, clip, i, j) == 0) continue;
            const int mx = (i / li.mosaicxmask) * li.mosaicxmask;
            int x = static_cast<int>(li.x + static_cast<double>(mx) * coordincx);
            x &= xmask;
            if (linescrollx != 0) x = (x + linescrollx) & 0x3FF;

            if (tile) {
                int tx = x;
                int ty = Y;
                const int planenum = ((ty >> planepixelheight_bits) * li.mapwh) + (tx >> planepixelwidth_bits);
                tx &= planepixelwidth_mask;
                ty &= planepixelheight_mask;
                const int pagesize_bits = li.pagewh_bits * 2;
                const int tile_index = ((((ty >> 9) << pagesize_bits) << li.planew_bits) +
                                        ((tx >> 9) << pagesize_bits) +
                                        (((ty & 511) >> cellwh) << li.pagewh_bits) +
                                        ((tx & 511) >> cellwh));
                const u32 name_addr =
                    (li.planetbl[planenum] + (static_cast<u32>(tile_index) << (li.patterndatasize_bits + 1))) &
                    kVramMask;
                const PatternInfo pat = decode_pattern(li, regs, vram, name_addr);

                if (li.patternwh == 1) {
                    tx &= 7;
                    ty &= 7;
                    switch (pat.flipfunction & 0x3) {
                        case 1: tx = 7 - tx; break;
                        case 2: ty = 7 - ty; break;
                        case 3:
                            tx = 7 - tx;
                            ty = 7 - ty;
                            break;
                        default: break;
                    }
                } else if (pat.flipfunction != 0) {
                    ty &= 15;
                    if ((pat.flipfunction & 0x2) != 0) {
                        if ((ty & 8) == 0) {
                            ty = 7 - ty + 16;
                        } else {
                            ty = 15 - ty;
                        }
                    } else if ((ty & 8) != 0) {
                        ty += 8;
                    }
                    if ((pat.flipfunction & 0x1) != 0) {
                        if ((tx & 8) == 0) ty += 8;
                        tx &= 7;
                        tx = 7 - tx;
                    } else if ((tx & 8) != 0) {
                        ty += 8;
                        tx &= 7;
                    } else {
                        tx &= 7;
                    }
                } else {
                    ty &= 15;
                    if ((ty & 8) != 0) ty += 8;
                    if ((tx & 8) != 0) ty += 8;
                    tx &= 7;
                }

                const u32 palbase = static_cast<u32>(li.coloroffset) +
                                    ((li.colornumber == 2) ? 0u : pat.paladdr);
                u32 color = 0;
                u32 dot = 0;
                bool palette_msb = false;
                if (!fetch_pixel_from_vram(li, vram, cram, cmode, pat.charaddr, palbase, tx, ty, 8, color, dot,
                                           palette_msb)) {
                    continue;
                }
                int priority = li.priority;
                if (li.specialprimode == 1) {
                    priority = (priority & 0xE) | (pat.specialfunction & 1);
                } else if (li.specialprimode == 2) {
                    priority = (priority & 0xE) |
                               (((pat.specialfunction & 1) != 0 && pixel_is_special_priority(li.specialcode, dot))
                                    ? 1
                                    : 0);
                }
                // Color calculation enable is decided per dot (special color
                // calculation modes) and masked by the CC window; line
                // screen and color offset remain separate functions.
                bool cc = color_calc_dot_allowed(li, pat.specialcolorfunction, li.colornumber >= 3,
                                                 palette_msb, dot);
                if (cc && test_both_window(ccwctl, ccclip, i, j) == 0) cc = false;
                put_layer_pixel(row[i], color, priority, cc, static_cast<u8>(li.ccr & 0x1F));
            } else {
                const u32 palbase = static_cast<u32>(li.coloroffset) +
                                    ((li.colornumber == 2) ? 0u : static_cast<u32>(li.base_paladdr));
                u32 color = 0;
                u32 dot = 0;
                bool palette_msb = false;
                if (!fetch_pixel_from_vram(li, vram, cram, cmode, static_cast<u32>(li.base_charaddr), palbase, x, Y,
                                           li.cellw, color, dot, palette_msb)) {
                    continue;
                }
                int priority = li.priority;
                if (li.specialprimode == 2) {
                    priority = (priority & 0xE) |
                               ((pixel_is_special_priority(li.specialcode, dot)) ? 1 : 0);
                }
                bool cc = color_calc_dot_allowed(li, li.specialcolorfunction, li.colornumber >= 3,
                                                 palette_msb, dot);
                if (cc && test_both_window(ccwctl, ccclip, i, j) == 0) cc = false;
                put_layer_pixel(row[i], color, priority, cc, static_cast<u8>(li.ccr & 0x1F));
            }
        }
    }
}

struct SpritePixelInfo {
    bool normalshadow = false;
    bool msbshadow = false;
    int priority = 0;
    int colorcalc = 0;
};

// Decodes the sprite priority/shadow/color-calculation bits packed into a
// VDP1 color-bank pixel according to SPCTL.SPTYPE.
SpritePixelInfo decode_sprite_pixel(int type, u16& pixel) {
    SpritePixelInfo s;
    switch (type) {
        case 0x0:
            s.priority = pixel >> 14;
            s.colorcalc = (pixel >> 11) & 7;
            pixel &= 0x7FF;
            s.normalshadow = (pixel == 0x7FE);
            break;
        case 0x1:
            s.priority = pixel >> 13;
            s.colorcalc = (pixel >> 11) & 3;
            pixel &= 0x7FF;
            s.normalshadow = (pixel == 0x7FE);
            break;
        case 0x2:
            s.msbshadow = ((pixel >> 15) & 1) != 0;
            s.priority = (pixel >> 14) & 1;
            s.colorcalc = (pixel >> 11) & 7;
            pixel &= 0x7FF;
            s.normalshadow = (pixel == 0x7FE);
            break;
        case 0x3:
            s.msbshadow = ((pixel >> 15) & 1) != 0;
            s.priority = (pixel >> 13) & 3;
            s.colorcalc = (pixel >> 11) & 3;
            pixel &= 0x7FF;
            s.normalshadow = (pixel == 0x7FE);
            break;
        case 0x4:
            s.msbshadow = ((pixel >> 15) & 1) != 0;
            s.priority = (pixel >> 13) & 3;
            s.colorcalc = (pixel >> 10) & 7;
            pixel &= 0x3FF;
            s.normalshadow = (pixel == 0x3FE);
            break;
        case 0x5:
            s.msbshadow = ((pixel >> 15) & 1) != 0;
            s.priority = (pixel >> 12) & 7;
            s.colorcalc = (pixel >> 11) & 1;
            pixel &= 0x7FF;
            s.normalshadow = (pixel == 0x7FE);
            break;
        case 0x6:
            s.msbshadow = ((pixel >> 15) & 1) != 0;
            s.priority = (pixel >> 12) & 7;
            s.colorcalc = (pixel >> 10) & 3;
            pixel &= 0x3FF;
            s.normalshadow = (pixel == 0x3FE);
            break;
        case 0x7:
            s.msbshadow = ((pixel >> 15) & 1) != 0;
            s.priority = (pixel >> 12) & 7;
            s.colorcalc = (pixel >> 9) & 7;
            pixel &= 0x1FF;
            s.normalshadow = (pixel == 0x1FE);
            break;
        case 0x8:
            s.priority = (pixel >> 7) & 1;
            pixel &= 0x7F;
            s.normalshadow = (pixel == 0x7E);
            break;
        case 0x9:
            s.priority = (pixel >> 7) & 1;
            s.colorcalc = (pixel >> 6) & 1;
            pixel &= 0x3F;
            s.normalshadow = (pixel == 0x3E);
            break;
        case 0xA:
            s.priority = (pixel >> 6) & 3;
            pixel &= 0x3F;
            s.normalshadow = (pixel == 0x3E);
            break;
        case 0xB:
            s.colorcalc = (pixel >> 6) & 3;
            pixel &= 0x3F;
            s.normalshadow = (pixel == 0x3E);
            break;
        case 0xC:
            s.priority = (pixel >> 7) & 1;
            s.normalshadow = (pixel == 0xFE);
            break;
        case 0xD:
            s.priority = (pixel >> 7) & 1;
            s.colorcalc = (pixel >> 6) & 1;
            s.normalshadow = (pixel == 0xFE);
            break;
        case 0xE:
            s.priority = (pixel >> 6) & 3;
            s.normalshadow = (pixel == 0xFE);
            break;
        case 0xF:
            s.colorcalc = (pixel >> 6) & 3;
            s.normalshadow = (pixel == 0xFE);
            break;
        default:
            break;
    }
    return s;
}

bool sprite_cc_condition(const RegView& regs, int priority, bool color_msb) {
    if ((regs.w(0xEC) & 0x40u) == 0) return false;  // SPCCEN
    const u16 spctl = regs.w(0xE0);
    const int cond = (spctl >> 12) & 0x3;
    const int cmp = (spctl >> 8) & 0x7;
    switch (cond) {
        case 0:
            return priority <= cmp;
        case 1:
            return priority == cmp;
        case 2:
            return priority >= cmp;
        default:
            return color_msb;
    }
}

void draw_sprite_layer(const RegView& regs, std::span<const u8> vram, std::span<const u8> cram, int cmode,
                        const Vdp1& vdp1, int width, int height, LayerPixel* out) {
    if (!vdp1.display_enabled() || (regs.w(0x00) & 0x8000u) == 0) return;
    const u16 spctl = regs.w(0xE0);
    const bool colormode = (spctl & 0x20u) != 0;
    const bool hires = ((regs.w(0x00) & 0x7u) >= 2u);  // 640/704-dot VDP2 modes
    const int spritetype = spctl & 0xF;
    const bool sprite_window_enabled = (spctl & 0x10u) != 0;

    const u16 prisa = regs.w(0xF0);
    const u16 prisb = regs.w(0xF2);
    const u16 prisc = regs.w(0xF4);
    const u16 prisd = regs.w(0xF6);
    const int prioritytable[8] = {
        prisa & 0x7, (prisa >> 8) & 0x7, prisb & 0x7, (prisb >> 8) & 0x7,
        prisc & 0x7, (prisc >> 8) & 0x7, prisd & 0x7, (prisd >> 8) & 0x7,
    };
    const u32 vdp1coloroffset = (static_cast<u32>(regs.w(0xE6)) & 0x70u) << 4;  // CRAOFB
    const int wctl = (regs.w(0xD4) >> 8) & 0xFF;                                // WCTLC sprite window
    WindowDef win;
    read_window_data(wctl, win, regs);
    const int ccwctl = (regs.w(0xD6) >> 8) & 0xFF;
    WindowDef ccwin;
    read_window_data(ccwctl, ccwin, regs);
    const u16 tvmd = regs.w(0x00);
    const u16 ccr[4] = {regs.w(0x100), regs.w(0x102), regs.w(0x104), regs.w(0x106)};
    u8 sprite_ratio[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) {
        sprite_ratio[i] = static_cast<u8>((ccr[i >> 1] >> ((i & 1) ? 8 : 0)) & 0x1F);
    }

    const int vdp1width = vdp1.draw_width();
    const int vdp1height = vdp1.draw_height();
    const bool pixelsize2 = vdp1.pixel_size() == 2;
    const std::vector<u8>& front = vdp1.front_framebuffer();
    if (front.empty()) return;

    for (int y = 0; y < height; ++y) {
        if (y >= vdp1height) break;
        Clip clip[2];
        read_window_clip(win, tvmd, y, vram, clip);
        Clip ccclip[2];
        read_window_clip(ccwin, tvmd, y, vram, ccclip);
        LayerPixel* const row = out + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x) {
            // TODO(re): VDP1 rotation parameter table (TVMR bit 1) is not
            // applied yet; only the normal 1:1 / half-res readout is handled.
            int vx = x;
            if (vdp1width == 1024) {
                vx = hires ? x : (x * 2);
            } else if (vdp1width == 512) {
                vx = hires ? (x / 2) : x;
            }
            if (vx < 0 || vx >= vdp1width || y < 0 || y >= vdp1height) continue;
            if (!sprite_window_enabled && test_both_window(wctl, clip, x, y) == 0) continue;

            u32 color = 0;
            int priority = 0;
            bool opaque = false;
            bool shadow = false;
            bool color_msb = false;
            int colorcalc_index = 0;
            if (pixelsize2) {
                const std::size_t off =
                    (static_cast<std::size_t>(y) * static_cast<std::size_t>(vdp1width) + static_cast<std::size_t>(vx)) *
                    2u;
                if (off + 2u > front.size()) continue;
                const u16 pixel = be16(front.data() + off);
                if (pixel == 0) continue;
                if ((pixel & 0x8000u) != 0 && colormode) {
                    // 16 bpp direct RGB555 sprite.
                    if (pixel != 0x8000u || spritetype < 2 ||
                        (spritetype < 8 && !sprite_window_enabled)) {
                        color = rgb555_to_argb(pixel);
                        priority = prioritytable[0];
                        color_msb = true;
                        opaque = true;
                    }
                } else {
                    // Color bank sprite: priority/shadow bits packed in pixel.
                    u16 pix = pixel;
                    const SpritePixelInfo spi = decode_sprite_pixel(spritetype, pix);
                    if (spi.normalshadow) {
                        // TODO(re): VDP2 shadow processing; approximate as an
                        // opaque black dot at the sprite priority.
                        color = 0xFF000000u;
                        priority = prioritytable[spi.priority];
                        shadow = true;
                        opaque = true;
                    } else {
                        const u32 pal = vdp1coloroffset + static_cast<u32>(pix);
                        color = cram_color(cram, cmode, pal);
                        color_msb = cram_msb(cram, cmode, pal);
                        priority = prioritytable[spi.priority];
                        colorcalc_index = spi.colorcalc;
                        opaque = true;
                    }
                }
            } else {
                // 8 bpp color-bank sprite.
                const std::size_t off =
                    static_cast<std::size_t>(y) * static_cast<std::size_t>(vdp1width) + static_cast<std::size_t>(vx);
                if (off >= front.size()) continue;
                const u16 pixel = front[off];
                if (pixel == 0) continue;
                u16 pix = pixel;
                const SpritePixelInfo spi = decode_sprite_pixel(spritetype, pix);
                if (spi.normalshadow) {
                    color = 0xFF000000u;
                    shadow = true;
                } else {
                    const u32 pal = vdp1coloroffset + static_cast<u32>(pix);
                    color = cram_color(cram, cmode, pal);
                    color_msb = cram_msb(cram, cmode, pal);
                    colorcalc_index = spi.colorcalc;
                }
                priority = prioritytable[spi.priority];
                opaque = true;
            }
            if (opaque) {
                bool cc = false;
                if (!shadow) {
                    cc = sprite_cc_condition(regs, priority, color_msb);
                    if (cc && test_both_window(ccwctl, ccclip, x, y) == 0) cc = false;
                }
                put_layer_pixel(row[x], color, priority, cc,
                                sprite_ratio[colorcalc_index & 7]);
            }
        }
    }
}

u32 back_screen_color(const RegView& regs, std::span<const u8> vram, int y) {
    const u16 tvmd = regs.w(0x00);
    // Only draw black when both TVMD.DISP (bit 15) and BDCLMD (bit 8) are 0.
    if ((tvmd & 0x8000u) == 0 && (tvmd & 0x0100u) == 0) return 0xFF000000u;
    const u16 bktau = regs.w(0xAC);
    const u16 bktal = regs.w(0xAE);
    u32 scr_addr = 0;
    if ((regs.w(0x06) & 0x8000u) != 0) {
        scr_addr = (((static_cast<u32>(bktau) & 0x7u) << 16) | bktal) * 2u;
    } else {
        scr_addr = (((static_cast<u32>(bktau) & 0x3u) << 16) | bktal) * 2u;
    }
    u16 dot = 0;
    if ((bktau & 0x8000u) != 0) {
        dot = vram16(vram, scr_addr + static_cast<u32>(y) * 2u);
    } else {
        dot = vram16(vram, scr_addr);
    }
    return rgb555_to_argb(dot);
}

int scroll_color_ratio(const RegView& regs, int index) {
    switch (index) {
        case 0:
            return regs.w(0x108) & 0x1F;
        case 1:
            return (regs.w(0x108) >> 8) & 0x1F;
        case 2:
            return regs.w(0x10A) & 0x1F;
        default:
            return (regs.w(0x10A) >> 8) & 0x1F;
    }
}

void common_layer_setup(Layer& li, int index, const RegView& regs) {
    const u16 sfprmd = regs.w(0xEA);
    li.specialprimode = (sfprmd >> (2 * index)) & 0x3;
    li.cc_enable = (regs.w(0xEC) & (1u << index)) != 0;
    li.specialcolormode = (regs.w(0xEE) >> (2 * index)) & 0x3;
    li.ccr = scroll_color_ratio(regs, index);
    const u16 sfsel = regs.w(0x24);
    const u16 sfcode = regs.w(0x26);
    if ((sfsel & (1u << index)) != 0) {
        li.specialcode = (sfcode >> 8) & 0xFF;
    } else {
        li.specialcode = sfcode & 0xFF;
    }
    const u16 mzctl = regs.w(0x22);
    if ((mzctl & (1u << index)) != 0) {
        li.mosaicxmask = ((mzctl >> 8) & 0xF) + 1;
        li.mosaicymask = ((mzctl >> 12) & 0xF) + 1;
    } else {
        li.mosaicxmask = 1;
        li.mosaicymask = 1;
    }
    const u16 wctla = regs.w(0xD0);
    const u16 wctlb = regs.w(0xD2);
    if (index == 0) {
        li.wctl = wctla & 0xFF;
    } else if (index == 1) {
        li.wctl = (wctla >> 8) & 0xFF;
    } else if (index == 2) {
        li.wctl = wctlb & 0xFF;
    } else {
        li.wctl = (wctlb >> 8) & 0xFF;
    }
}

void read_line_scroll_data(Layer& li, u16 mask, u32 lsta) {
    if ((mask & 0xEu) != 0) {
        li.islinescroll = (mask >> 1) & 0x7;
        li.linescrolltbl = (lsta & 0x7FFFEu) << 1;
        li.lineinc = 1 << ((mask >> 4) & 0x3);
    } else {
        li.islinescroll = 0;
        li.linescrolltbl = 0;
        li.lineinc = 1;
    }
}

}  // namespace

Vdp2::Vdp2() = default;

void Vdp2::reset() {
    regs_.clear();
    odd_frame_ = false;
}

void Vdp2::bind_memory(std::span<u8> vram_512k, std::span<u8> cram_4k) {
    vram_ = vram_512k;
    cram_ = cram_4k;
}

u16 Vdp2::read_word(u32 offset) {
    const u32 o = offset & 0x1FEu;
    switch (o) {
        case 0x04: {
            // TVSTAT: reading clears the external latch/sync flags (bits
            // 8-9). When display is disabled (TVMD.DISP = 0) the VBLANK flag
            // reads as 1.
            u16 tvstat = static_cast<u16>(regs_.read(0x04, AccessSize::Word));
            regs_.write(0x04, static_cast<u16>(tvstat & 0xFCFFu), AccessSize::Word);
            const u16 tvmd = static_cast<u16>(regs_.read(0x00, AccessSize::Word));
            if ((tvmd & 0x8000u) != 0) {
                return tvstat;
            }
            return static_cast<u16>(tvstat | 0x0008u);
        }
        default:
            return static_cast<u16>(regs_.read(o, AccessSize::Word));
    }
}

u32 Vdp2::read(u32 offset, AccessSize size) {
    const u32 o = offset & 0x1FFu;
    if (size == AccessSize::Long) {
        const u32 high = read_word(o & 0x1FEu);
        const u32 low = read_word((o + 2u) & 0x1FEu);
        return (high << 16) | low;
    }
    if (size == AccessSize::Word) {
        return read_word(o);
    }
    const u16 word = static_cast<u16>(regs_.read(o & 0x1FEu, AccessSize::Word));
    return (o & 1u) != 0 ? (word & 0xFFu) : ((word >> 8) & 0xFFu);
}

void Vdp2::write(u32 offset, u32 value, AccessSize size) {
    const u32 o = offset & 0x1FFu;
    const std::size_t n = static_cast<std::size_t>(size);
    // TVSTAT (offset 0x04) and HCNT/VCNT (0x08-0x0B) are read-only status;
    // ignore bytes that fall there.
    for (std::size_t i = 0; i < n; ++i) {
        const u32 byte_offset = (o + static_cast<u32>(i)) & 0x1FFu;
        if ((byte_offset >= 0x04u && byte_offset < 0x06u) || (byte_offset >= 0x08u && byte_offset < 0x0Cu)) {
            continue;
        }
        const std::size_t shift = 8u * (n - 1u - i);
        regs_.write(byte_offset, static_cast<u8>((value >> shift) & 0xFFu), AccessSize::Byte);
    }
}

void Vdp2::vblank_in() {
    const u16 stat = static_cast<u16>(regs_.read(0x04, AccessSize::Word) | 0x0008u);
    regs_.write(0x04, stat, AccessSize::Word);
}

void Vdp2::vblank_out() {
    // Toggle the odd/even field flag and clear VBLANK at the end of the frame.
    odd_frame_ = !odd_frame_;
    u16 stat = static_cast<u16>(regs_.read(0x04, AccessSize::Word) & ~0x000Au);
    if (odd_frame_) {
        stat |= 0x0002u;
    }
    regs_.write(0x04, stat, AccessSize::Word);
}

void Vdp2::hblank_in() {
    const u16 stat = static_cast<u16>(regs_.read(0x04, AccessSize::Word) | 0x0004u);
    regs_.write(0x04, stat, AccessSize::Word);
}

void Vdp2::hblank_out() {
    const u16 stat = static_cast<u16>(regs_.read(0x04, AccessSize::Word) & ~0x0004u);
    regs_.write(0x04, stat, AccessSize::Word);
}

void Vdp2::native_resolution(u32& width, u32& height) const {
    const u16 tvmd = static_cast<u16>(regs_.read(0x00, AccessSize::Word));
    switch (tvmd & 0x7u) {
        case 0:
        case 4:
            width = 320;
            break;
        case 1:
        case 5:
            width = 352;
            break;
        case 2:
        case 6:
            width = 640;
            break;
        default:
            width = 704;
            break;
    }
    switch ((tvmd >> 4) & 0x3u) {
        case 1:
            height = 240;
            break;
        case 2:
            height = 256;
            break;
        default:
            height = 224;
            break;
    }
    if (((tvmd >> 6) & 0x3u) == 3u) {
        height *= 2;  // double-density interlace (262/524 lines)
    }
}

void Vdp2::render(video::FrameBuffer& target, const Vdp1& vdp1) const {
    u32 width = 0;
    u32 height = 0;
    native_resolution(width, height);
    if (width == 0 || height == 0) {
        target.resize(0, 0);
        return;
    }
    if (target.width != width || target.height != height || target.pixels.size() != static_cast<std::size_t>(width) * height) {
        target.resize(width, height);
    }
    if (target.pixels.size() != static_cast<std::size_t>(width) * height) {
        return;
    }
    const RegView regs{regs_.bytes().data()};
    // Display disabled: VDP2 outputs black (video timing keeps running).
    if ((regs.w(0x00) & 0x8000u) == 0u) {
        target.clear(0xFF000000u);
        return;
    }

    const int iwidth = static_cast<int>(width);
    const int iheight = static_cast<int>(height);
    const std::size_t pixel_count = static_cast<std::size_t>(width) * height;
    std::vector<LayerPixel> candidates(pixel_count * kSlotCount);
    Layer layers[4];
    for (int i = 0; i < 4; ++i) layers[i].layer_index = i;

    const u16 bgon = regs.w(0x20);
    const u16 chctla = regs.w(0x28);
    const u16 chctlb = regs.w(0x2A);
    const u16 plsz = regs.w(0x3A);
    const u16 scrctl = regs.w(0x9A);

    // NBG0 (or RBG1 when BGON bit 5 is set; rotated screens are TODO(re)).
    {
        Layer& li = layers[0];
        li.enable = (bgon & 0x1u) != 0;
        if ((bgon & 0x20u) != 0) {
            li.enable = false;  // TODO(re): RBG1 rotation mode
        }
        li.transparencyenable = ((bgon & 0x100u) == 0) ? 1 : 0;
        li.colornumber = (chctla & 0x70u) >> 4;
        li.isbitmap = (chctla & 0x2u) != 0;
        if (li.isbitmap) {
            read_bitmap_size(li, static_cast<u16>(chctla >> 2), 0x3);
            li.x = regs.w(0x70) & 0x7FF;
            li.y = regs.w(0x74) & 0x7FF;
            li.base_charaddr = static_cast<int>(regs.w(0x3C) & 0x7u) * 0x20000;
            li.base_paladdr = static_cast<int>(regs.w(0x2C) & 0x7u) << 8;
            li.specialcolorfunction = (regs.w(0x2C) & 0x10u) >> 4;
        } else {
            li.mapwh = 2;
            read_plane_size(li, plsz);
            li.x = regs.w(0x70) & 0x7FF;
            li.y = regs.w(0x74) & 0x7FF;
            read_pattern_data(li, regs.w(0x30), (chctla & 0x1u) != 0);
        }
        li.coordincx = static_cast<double>(regs.l(0x78) & 0x7FF00u) / 65536.0;
        li.coordincy = static_cast<double>(regs.l(0x7C) & 0x7FF00u) / 65536.0;
        li.coloroffset = static_cast<int>(regs.w(0xE4) & 0x7u) << 8;
        li.priority = regs.w(0xF8) & 0x7u;
        common_layer_setup(li, 0, regs);
        read_line_scroll_data(li, scrctl & 0xFFu, regs.l(0xA0));
        if (!li.isbitmap) make_planetbl(li, regs);
    }
    // NBG1
    {
        Layer& li = layers[1];
        li.enable = (bgon & 0x2u) != 0;
        li.transparencyenable = ((bgon & 0x200u) == 0) ? 1 : 0;
        li.colornumber = (chctla & 0x3000u) >> 12;
        li.isbitmap = (chctla & 0x200u) != 0;
        if (li.isbitmap) {
            read_bitmap_size(li, static_cast<u16>(chctla >> 10), 0x3);
            li.x = regs.w(0x80) & 0x7FF;
            li.y = regs.w(0x84) & 0x7FF;
            li.base_charaddr = static_cast<int>((regs.w(0x3C) & 0x70u) >> 4) * 0x20000;
            // NOTE: Yabause reads BMPNA bits 8-10 here (vidsoft.c NBG1 bitmap);
            // kept for parity pending hardware/manual confirmation.
            li.base_paladdr = regs.w(0x2C) & 0x700;
            li.specialcolorfunction = (regs.w(0x2C) & 0x1000u) >> 12;
        } else {
            li.mapwh = 2;
            read_plane_size(li, static_cast<u16>(plsz >> 2));
            li.x = regs.w(0x80) & 0x7FF;
            li.y = regs.w(0x84) & 0x7FF;
            read_pattern_data(li, regs.w(0x32), (chctla & 0x100u) != 0);
        }
        li.coordincx = static_cast<double>(regs.l(0x88) & 0x7FF00u) / 65536.0;
        li.coordincy = static_cast<double>(regs.l(0x8C) & 0x7FF00u) / 65536.0;
        li.coloroffset = static_cast<int>(regs.w(0xE4) & 0x70u) << 4;
        li.priority = (regs.w(0xF8) >> 8) & 0x7u;
        common_layer_setup(li, 1, regs);
        read_line_scroll_data(li, static_cast<u16>(scrctl >> 8), regs.l(0xA4));
        if (!li.isbitmap) make_planetbl(li, regs);
        if ((bgon & 0x1u) != 0 && ((chctla & 0x70u) >> 4) == 4) li.enable = false;
    }
    // NBG2
    {
        Layer& li = layers[2];
        li.enable = (bgon & 0x4u) != 0;
        li.transparencyenable = ((bgon & 0x400u) == 0) ? 1 : 0;
        li.colornumber = (chctlb & 0x2u) >> 1;
        li.mapwh = 2;
        li.isbitmap = false;
        read_plane_size(li, static_cast<u16>(plsz >> 4));
        li.x = regs.w(0x90) & 0x7FF;
        li.y = regs.w(0x92) & 0x7FF;
        read_pattern_data(li, regs.w(0x34), (chctlb & 0x1u) != 0);
        li.coordincx = 1.0;
        li.coordincy = 1.0;
        li.coloroffset = regs.w(0xE4) & 0x700u;
        li.priority = regs.w(0xFA) & 0x7u;
        common_layer_setup(li, 2, regs);
        make_planetbl(li, regs);
        if ((bgon & 0x1u) != 0 && ((chctla & 0x70u) >> 4) >= 2) li.enable = false;
    }
    // NBG3
    {
        Layer& li = layers[3];
        li.enable = (bgon & 0x8u) != 0;
        li.transparencyenable = ((bgon & 0x800u) == 0) ? 1 : 0;
        li.colornumber = (chctlb & 0x20u) >> 5;
        li.mapwh = 2;
        li.isbitmap = false;
        read_plane_size(li, static_cast<u16>(plsz >> 6));
        li.x = regs.w(0x94) & 0x7FF;
        li.y = regs.w(0x96) & 0x7FF;
        read_pattern_data(li, regs.w(0x36), (chctlb & 0x10u) != 0);
        li.coordincx = 1.0;
        li.coordincy = 1.0;
        li.coloroffset = static_cast<int>(regs.w(0xE4) & 0x7000u) >> 4;
        li.priority = (regs.w(0xFA) >> 8) & 0x7u;
        common_layer_setup(li, 3, regs);
        make_planetbl(li, regs);
        if (((bgon & 0x1u) != 0 && ((chctla & 0x70u) >> 4) == 4) ||
            ((bgon & 0x2u) != 0 && ((chctla & 0x3000u) >> 12) >= 2)) {
            li.enable = false;
        }
    }

    const int color_mode_actual = (regs.w(0x0E) >> 12) & 0x3;
    LayerPixel* const base = candidates.data();
    draw_scroll_layer(layers[0], regs, vram_, cram_, iwidth, iheight, color_mode_actual,
                      base + pixel_count * kSlotNbg0);
    draw_scroll_layer(layers[1], regs, vram_, cram_, iwidth, iheight, color_mode_actual,
                      base + pixel_count * kSlotNbg1);
    draw_scroll_layer(layers[2], regs, vram_, cram_, iwidth, iheight, color_mode_actual,
                      base + pixel_count * kSlotNbg2);
    draw_scroll_layer(layers[3], regs, vram_, cram_, iwidth, iheight, color_mode_actual,
                      base + pixel_count * kSlotNbg3);
    draw_sprite_layer(regs, vram_, cram_, color_mode_actual, vdp1, iwidth, iheight,
                      base + pixel_count * kSlotSprite);
    // kSlotRbg0 stays empty until rotated screens are implemented.

    // Resolve priorities per dot: higher 3-bit priority wins; equal priorities
    // follow the fixed hardware order sprite > RBG0 > NBG0 > NBG1 > NBG2 > NBG3.
    // When the top screen enables color calculation, blend it with the second
    // screen (or the back screen when there is no lower opaque layer).
    const u16 ccctl = regs.w(0xEC);
    const bool cc_add_as_is = (ccctl & 0x100u) != 0;     // CCMD = 1
    const bool cc_bottom_ratio = (ccctl & 0x200u) != 0;  // CCRTMD = 1
    const int back_ratio = (regs.w(0x10E) >> 8) & 0x1F;
    for (int y = 0; y < iheight; ++y) {
        const u32 back = back_screen_color(regs, vram_, y);
        for (int x = 0; x < iwidth; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
            int top_slot = -1;
            int top_priority = 0;
            int second_slot = -1;
            int second_priority = 0;
            auto better = [](int slot, int priority, int other_slot, int other_priority) {
                return priority > other_priority ||
                       (priority == other_priority && slot < other_slot);
            };
            for (int slot = 0; slot < kSlotCount; ++slot) {
                const LayerPixel& lp =
                    candidates[static_cast<std::size_t>(slot) * pixel_count + idx];
                if (lp.valid == 0 || lp.priority == 0) continue;
                const int priority = static_cast<int>(lp.priority);
                if (top_slot < 0 || better(slot, priority, top_slot, top_priority)) {
                    second_slot = top_slot;
                    second_priority = top_priority;
                    top_slot = slot;
                    top_priority = priority;
                } else if (second_slot < 0 ||
                           better(slot, priority, second_slot, second_priority)) {
                    second_slot = slot;
                    second_priority = priority;
                }
            }
            u32 color = back;
            if (top_slot >= 0) {
                const LayerPixel& top =
                    candidates[static_cast<std::size_t>(top_slot) * pixel_count + idx];
                color = top.color;
                if (top.colorcalc != 0) {
                    u32 second_color = back;
                    int second_ratio = back_ratio;
                    if (second_slot >= 0) {
                        const LayerPixel& second =
                            candidates[static_cast<std::size_t>(second_slot) * pixel_count + idx];
                        second_color = second.color;
                        second_ratio = static_cast<int>(second.ratio);
                    }
                    if (cc_add_as_is) {
                        const auto add = [](u32 a, u32 b) {
                            const u32 c = a + b;
                            return c > 0xFFu ? 0xFFu : c;
                        };
                        const u32 r = add((color >> 16) & 0xFFu, (second_color >> 16) & 0xFFu);
                        const u32 g = add((color >> 8) & 0xFFu, (second_color >> 8) & 0xFFu);
                        const u32 b = add(color & 0xFFu, second_color & 0xFFu);
                        color = 0xFF000000u | (r << 16) | (g << 8) | b;
                    } else {
                        const int ratio = cc_bottom_ratio ? second_ratio
                                                          : static_cast<int>(top.ratio);
                        const u32 top_weight = static_cast<u32>(31 - ratio);
                        const u32 second_weight = static_cast<u32>(ratio + 1);
                        const auto mix = [&](int shift) {
                            const u32 a = (color >> shift) & 0xFFu;
                            const u32 b = (second_color >> shift) & 0xFFu;
                            return ((a * top_weight + b * second_weight + 16u) >> 5) & 0xFFu;
                        };
                        color = 0xFF000000u | (mix(16) << 16) | (mix(8) << 8) | mix(0);
                    }
                }
            }
            target.pixels[idx] = color;
        }
    }
}

}  // namespace wach
