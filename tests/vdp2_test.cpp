// vdp2_test.cpp - synthetic, deterministic VDP2 compositor tests.
//
// Covers color calculation (ratios, CCMD add mode, CCRTMD second-screen
// ratio, color calculation window, special color calculation modes) and
// transparency/line-window clipping. No game assets are required.
#include <array>
#include <cstdint>
#include <cstdio>
#include <span>

#include "runtime/types.hpp"
#include "runtime/vdp1.hpp"
#include "runtime/vdp2.hpp"
#include "video/framebuffer.hpp"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto va = (a);                                                               \
        const auto vb = (b);                                                               \
        if (!(va == vb)) {                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s (0x%08X != 0x%08X)\n", __FILE__,    \
                         __LINE__, #a, #b, static_cast<unsigned>(va),                       \
                         static_cast<unsigned>(vb));                                        \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

constexpr wach::u32 kRed80 = 0xFF800000u;    // CRAM BGR555 0x0010
constexpr wach::u32 kBlue80 = 0xFF000080u;   // CRAM BGR555 0x4000
constexpr wach::u32 kGreen80 = 0xFF008000u;  // CRAM BGR555 0x0200
constexpr wach::u32 kMixRedBlue = 0xFF400040u;
constexpr wach::u32 kMixRedBlue31_1 = 0xFF7C0004u;
constexpr wach::u32 kBlack = 0xFF000000u;

struct Rig {
    wach::Vdp2 vdp2;
    wach::Vdp1 vdp1;
    std::array<wach::u8, 0x80000> vram{};
    std::array<wach::u8, 0x1000> cram{};
    std::array<wach::u8, 0x40000> fb{};
    wach::video::FrameBuffer target;

    Rig() {
        vdp2.reset();
        vdp1.reset();
        vdp2.bind_memory(vram, cram);
        vdp1.bind_memory(vram, fb);
    }

    void w16(wach::u32 offset, wach::u16 value) {
        vdp2.write(offset, value, wach::AccessSize::Word);
    }
    void w32(wach::u32 offset, wach::u32 value) {
        vdp2.write(offset, value, wach::AccessSize::Long);
    }
    void cram555(wach::u32 index, wach::u16 word) {
        const wach::u32 a = (index << 1) & 0xFFFu;
        cram[a] = static_cast<wach::u8>(word >> 8);
        cram[a + 1u] = static_cast<wach::u8>(word & 0xFFu);
    }
    void vram16(wach::u32 offset, wach::u16 word) {
        const wach::u32 a = offset & 0x7FFFFu;
        vram[a] = static_cast<wach::u8>(word >> 8);
        vram[(a + 1u) & 0x7FFFFu] = static_cast<wach::u8>(word & 0xFFu);
    }
    wach::u32 pixel(int x, int y) {
        return target.pixels[static_cast<std::size_t>(y) * target.width +
                             static_cast<std::size_t>(x)];
    }
    void render() { vdp2.render(target, vdp1); }
};

void setup_two_bitmaps(Rig& r) {
    r.w16(0x00, 0x8000);  // TVMD: display on, 320x224 normal
    r.w16(0x20, 0x0003);  // BGON: NBG0 + NBG1 enabled, transparency on
    // CHCTLA: NBG0 8bpp bitmap (0x12), NBG1 8bpp bitmap (0x1200).
    r.w16(0x28, 0x1212);
    r.w16(0x3C, 0x0010);  // NBG0 char base 0, NBG1 char base 0x20000
    r.w16(0x2C, 0x0000);  // BMPNA palette base 0, special CC function bits 0
    r.w16(0xE4, 0x0000);  // color RAM address offset 0
    r.w16(0xAC, 0x0003);  // BKTAU/BKTAL point to zeroed back-screen word at 0x7FF00
    r.w16(0xAE, 0xFF80);
    r.w16(0x70, 0);
    r.w16(0x74, 0);
    r.w16(0x80, 0);
    r.w16(0x84, 0);
    r.w32(0x78, 0x00010000u);  // NBG0 ZMXN = 1.0
    r.w32(0x7C, 0x00010000u);  // NBG0 ZMYN = 1.0
    r.w32(0x88, 0x00010000u);  // NBG1 ZMXN = 1.0
    r.w32(0x8C, 0x00010000u);  // NBG1 ZMYN = 1.0
    r.w16(0xF8, 0x0204);  // NBG0 priority 4, NBG1 priority 2
    for (int y = 0; y < 224; ++y) {
        for (int x = 0; x < 320; ++x) {
            r.vram[static_cast<std::size_t>(y) * 512u + static_cast<std::size_t>(x)] = 1;
            r.vram[0x20000u + static_cast<std::size_t>(y) * 512u + static_cast<std::size_t>(x)] = 2;
        }
    }
    r.cram555(1, 0x0010);  // red 16 -> 0x80
    r.cram555(2, 0x4000);  // blue 16 -> 0x80
}

void setup_single_bitmap(Rig& r) {
    r.w16(0x00, 0x8000);
    r.w16(0x20, 0x0001);  // NBG0 only, transparency enabled
    r.w16(0x28, 0x0012);  // NBG0 8bpp bitmap
    r.w16(0x3C, 0x0000);
    r.w16(0x2C, 0x0000);
    r.w16(0xE4, 0x0000);
    r.w16(0xAC, 0x0003);
    r.w16(0xAE, 0xFF80);
    r.w16(0x70, 0);
    r.w16(0x74, 0);
    r.w32(0x78, 0x00010000u);
    r.w32(0x7C, 0x00010000u);
    r.w16(0xF8, 0x0004);
    for (int y = 0; y < 224; ++y) {
        for (int x = 0; x < 320; ++x) {
            r.vram[static_cast<std::size_t>(y) * 512u + static_cast<std::size_t>(x)] = 1;
        }
    }
    r.cram555(0, 0x0200);  // palette 0 green
    r.cram555(1, 0x0010);  // palette 1 red
}

void test_color_calculation_ratios() {
    Rig r;
    setup_two_bitmaps(r);
    r.render();
    CHECK_EQ(r.pixel(10, 10), kRed80);  // no CCCTL enable: top red unchanged

    // Enable NBG0 color calculation only, per-screen mode (SFCCMD=0).
    r.w16(0xEC, 0x0001);
    r.w16(0x108, 0x0000);  // N0CCRT = 0 -> 31:1 top:second
    r.render();
    CHECK_EQ(r.pixel(10, 10), kMixRedBlue31_1);

    r.w16(0x108, 0x000F);  // N0CCRT = 15 -> 16:16
    r.render();
    CHECK_EQ(r.pixel(10, 10), kMixRedBlue);

    r.w16(0x108, 0x001F);  // N0CCRT = 31 -> 0:32
    r.render();
    CHECK_EQ(r.pixel(10, 10), kBlue80);

    // Disabling color calculation restores the opaque top screen.
    r.w16(0xEC, 0x0000);
    r.render();
    CHECK_EQ(r.pixel(10, 10), kRed80);
}

void test_color_calculation_modes_and_second_ratio() {
    Rig r;
    setup_two_bitmaps(r);
    r.w16(0x108, 0x1F00);  // N0CCRT=0 (top), N1CCRT=31 (second)
    r.w16(0xEC, 0x0001);   // CCRTMD=0: ratio from top screen
    r.render();
    CHECK_EQ(r.pixel(20, 20), kMixRedBlue31_1);

    r.w16(0xEC, 0x0201);  // CCRTMD=1: ratio from second screen (N1=31 -> 0:32)
    r.render();
    CHECK_EQ(r.pixel(20, 20), kBlue80);

    r.w16(0xEC, 0x0101);  // CCMD=1 add-as-is: red + blue
    r.render();
    CHECK_EQ(r.pixel(20, 20), 0xFF800080u);

    // Saturation in add-as-is mode.
    r.w16(0x3C, 0x0010);
    r.cram555(2, 0x001C);  // blue layer red 0xE0
    r.cram555(1, 0x001C);  // top red 0xE0; 0xE0+0xE0 saturates to 0xFF
    r.render();
    CHECK_EQ(r.pixel(20, 20), 0xFFFF0000u);
}

void test_color_calculation_window() {
    Rig r;
    setup_two_bitmaps(r);
    r.w16(0x108, 0x000F);  // 16:16
    r.w16(0xEC, 0x0001);   // NBG0 color calculation
    r.render();
    CHECK_EQ(r.pixel(50, 50), kMixRedBlue);

    // CC window W0 enabled with area bit 0: window-active (inside) disables CC.
    r.w16(0xD6, 0x0200);  // WCTLD high byte: W0E=1, W0A=0
    r.w16(0xC0, 0);       // WPSX0
    r.w16(0xC2, 0);       // WPSY0
    r.w16(0xC4, 20);      // WPEX0 -> scaled /2 = x 0..10
    r.w16(0xC6, 20);      // WPEY0 -> y 0..20
    r.render();
    CHECK_EQ(r.pixel(5, 5), kRed80);        // inside active CC window: no CC
    CHECK_EQ(r.pixel(50, 50), kMixRedBlue); // outside: CC applies
}

void test_line_windows() {
    Rig r;
    setup_two_bitmaps(r);
    r.w16(0x108, 0x000F);
    r.w16(0xEC, 0x0001);
    r.w16(0xD6, 0x0200);  // CC W0 enabled, active inside
    r.w16(0xC2, 0);
    r.w16(0xC6, 223);
    // Line window table at VRAM 0x70000: each row x 0..20 (scaled 0..10).
    constexpr wach::u32 kTable = 0x070000u;
    for (int y = 0; y < 224; ++y) {
        r.vram16(kTable + static_cast<wach::u32>(y) * 4u, 0);
        r.vram16(kTable + static_cast<wach::u32>(y) * 4u + 2u, 20);
    }
    r.w32(0xD8, 0x80000000u | (kTable >> 1));  // W0LWE + table address
    r.render();
    CHECK_EQ(r.pixel(5, 5), kRed80);         // inside per-line window
    CHECK_EQ(r.pixel(50, 5), kMixRedBlue);   // outside per-line window

    // Change only line 100 to x 100..160 (scaled 50..80).
    r.vram16(kTable + 100u * 4u, 100);
    r.vram16(kTable + 100u * 4u + 2u, 160);
    r.render();
    CHECK_EQ(r.pixel(5, 100), kMixRedBlue);
    CHECK_EQ(r.pixel(60, 100), kRed80);
    CHECK_EQ(r.pixel(5, 101), kRed80);  // other lines unchanged

    // Single-density interlace shares one table entry for 2 lines: TVMD=0x8080.
    r.w16(0x00, 0x8080);  // display on, 320x224, single-density interlace
    r.render();
    CHECK_EQ(r.pixel(5, 100), kRed80);       // line 100/101 share table row 50
    CHECK_EQ(r.pixel(60, 101), kMixRedBlue); // row 50 is default x 0..10
}

void test_transparency_and_layer_windows() {
    Rig r;
    setup_single_bitmap(r);
    // Clear a block of dots to 0 (transparent / palette 0 depending on BGON).
    for (int y = 50; y < 70; ++y) {
        for (int x = 50; x < 70; ++x) {
            r.vram[static_cast<std::size_t>(y) * 512u + static_cast<std::size_t>(x)] = 0;
        }
    }
    r.render();
    CHECK_EQ(r.pixel(10, 10), kRed80);
    CHECK_EQ(r.pixel(60, 60), kBlack);  // transparent dot shows black back screen

    r.w16(0x20, 0x0101);  // BGON bit 8: transparency disabled, dot 0 drawn
    r.render();
    CHECK_EQ(r.pixel(60, 60), kGreen80);

    r.w16(0x20, 0x0001);
    // Rectangular transparent-process window on NBG0: draw inside only.
    r.w16(0xD0, 0x0003);  // WCTLA: W0E bit1 + W0A bit0
    r.w16(0xC0, 0);
    r.w16(0xC2, 0);
    r.w16(0xC4, 20);  // x 0..10
    r.w16(0xC6, 20);  // y 0..20
    r.render();
    CHECK_EQ(r.pixel(5, 5), kRed80);
    CHECK_EQ(r.pixel(50, 50), kBlack);  // outside active window

    // Replace the rectangular window by a per-line window (W0).
    constexpr wach::u32 kTable = 0x070000u;
    for (int y = 0; y < 224; ++y) {
        r.vram16(kTable + static_cast<wach::u32>(y) * 4u, 2);   // scaled -> x 1
        r.vram16(kTable + static_cast<wach::u32>(y) * 4u + 2u, 20);  // scaled -> x 10
    }
    r.w32(0xD8, 0x80000000u | (kTable >> 1));
    r.render();
    CHECK_EQ(r.pixel(5, 5), kRed80);
    CHECK_EQ(r.pixel(0, 5), kBlack);
    CHECK_EQ(r.pixel(50, 5), kBlack);

    // ST-058-R2: start coordinate greater than end => whole screen outside.
    // With W0A=0 (active inside) the empty window masks nothing.
    r.w16(0xD0, 0x0002);
    r.vram16(kTable, 100);
    r.vram16(kTable + 2u, 20);
    r.render();
    CHECK_EQ(r.pixel(0, 0), kRed80);
    CHECK_EQ(r.pixel(200, 0), kRed80);
}

void test_special_color_calculation_modes() {
    Rig r;
    setup_two_bitmaps(r);
    r.w16(0x108, 0x000F);
    r.w16(0xEC, 0x0001);
    r.w16(0xEE, 0x0003);  // NBG0 mode 3: palette color-data MSB
    r.render();
    CHECK_EQ(r.pixel(10, 10), kRed80);  // CRAM bit15 clear -> no CC

    r.cram555(1, 0x8010);  // bit 15 set (color bits still red 16)
    r.render();
    CHECK_EQ(r.pixel(10, 10), kMixRedBlue);

    // Mode 1: special color calculation bit per character/bitmap register.
    r.cram555(1, 0x0010);
    r.w16(0xEE, 0x0001);
    r.w16(0x2C, 0x0000);  // NBG0 BMPCC = 0 -> disabled
    r.render();
    CHECK_EQ(r.pixel(10, 10), kRed80);
    r.w16(0x2C, 0x0010);  // NBG0 BMPCC = 1 -> enabled
    r.render();
    CHECK_EQ(r.pixel(10, 10), kMixRedBlue);
}

}  // namespace

int main() {
    test_color_calculation_ratios();
    test_color_calculation_modes_and_second_ratio();
    test_color_calculation_window();
    test_line_windows();
    test_transparency_and_layer_windows();
    test_special_color_calculation_modes();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d VDP2 test(s) failed\n", g_failures);
        return 1;
    }
    std::printf("VDP2 tests passed\n");
    return 0;
}
