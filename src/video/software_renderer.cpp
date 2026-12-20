#include "video/software_renderer.hpp"

#include <algorithm>
#include <array>

namespace wach::video {

namespace {

constexpr u32 kBackground = 0xFF0E1116u;
constexpr u32 kBarColor = 0xFF1B2430u;
constexpr u32 kMarkerColor = 0xFFE0A030u;
constexpr u32 kGridColor = 0xFF2A3648u;

constexpr std::array<u32, 16> kPalette = {
    0xFF000000u, 0xFF1D2B53u, 0xFF7E2553u, 0xFF008751u, 0xFFAB5236u, 0xFF5F574Fu, 0xFFC2C3C7u,
    0xFFFFF1E8u, 0xFFFF004Du, 0xFFFFA300u, 0xFFFFEC27u, 0xFF00E436u, 0xFF29ADFFu, 0xFF83769Cu,
    0xFFFF77A8u, 0xFFFFCCAAu,
};

void fill_rect(FrameBuffer& fb, i64 x, i64 y, i64 rw, i64 rh, u32 argb) {
    const i64 w = static_cast<i64>(fb.width);
    const i64 h = static_cast<i64>(fb.height);
    const i64 x0 = std::max<i64>(0, x);
    const i64 y0 = std::max<i64>(0, y);
    const i64 x1 = std::min<i64>(w, x + rw);
    const i64 y1 = std::min<i64>(h, y + rh);
    for (i64 py = y0; py < y1; ++py) {
        for (i64 px = x0; px < x1; ++px) {
            fb.pixels[static_cast<std::size_t>(py * w + px)] = argb;
        }
    }
}

}  // namespace

void SoftwareRenderer::render_placeholder(FrameBuffer& fb, u32 frame) const {
    if (fb.empty()) {
        return;
    }
    const i64 w = static_cast<i64>(fb.width);
    const i64 h = static_cast<i64>(fb.height);
    fb.clear(kBackground);

    // Letterbox bars.
    const i64 bar = std::max<i64>(4, h / 20);
    fill_rect(fb, 0, 0, w, bar, kBarColor);
    fill_rect(fb, 0, h - bar, w, bar, kBarColor);

    // 16-colour test palette strip under the top bar.
    const i64 swatch = std::max<i64>(1, w / 16);
    const i64 swatch_h = std::max<i64>(4, h / 24);
    for (std::size_t i = 0; i < kPalette.size(); ++i) {
        fill_rect(fb, static_cast<i64>(i) * swatch, bar + 4, swatch, swatch_h, kPalette[i]);
    }

    // Sparse reference grid in the middle of the frame.
    const i64 cell = std::max<i64>(16, std::min<i64>(w, h) / 16);
    const i64 origin_x = (w / 2) - cell * 4;
    const i64 origin_y = (h / 2) - cell * 2;
    for (i64 gy = 0; gy < 5; ++gy) {
        for (i64 gx = 0; gx < 9; ++gx) {
            const i64 dot = std::max<i64>(1, cell / 8);
            fill_rect(fb, origin_x + gx * cell, origin_y + gy * cell, dot, dot, kGridColor);
        }
    }

    // Moving marker whose position depends on the frame number (animation check).
    const i64 marker = std::max<i64>(8, std::min<i64>(w, h) / 10);
    const i64 guide_w = std::max<i64>(2, cell / 4);
    const i64 track_w = w - marker - guide_w * 2;
    const i64 marker_x = guide_w + (track_w > 0 ? static_cast<i64>((static_cast<u64>(frame) * 7u) % static_cast<u64>(track_w)) : 0);
    const i64 marker_y = h / 2 - marker / 2;
    fill_rect(fb, marker_x, marker_y, marker, marker, kMarkerColor);
    // Inner cut-out so the marker reads as a frame, not a solid block.
    const i64 inner = std::max<i64>(2, marker / 3);
    fill_rect(fb, marker_x + inner, marker_y + inner, marker - inner * 2, marker - inner * 2, kBarColor);

    // Bottom progress ticks: one tick per frame modulo 64.
    const i64 tick_w = std::max<i64>(2, w / 176);
    const i64 tick_y = h - bar - std::max<i64>(4, h / 60);
    const i64 tick_h = std::max<i64>(2, h / 80);
    const u32 ticks = (frame % 64u) + 1u;
    fill_rect(fb, 4, tick_y, static_cast<i64>(ticks) * tick_w * 2, tick_h, kGridColor);
}

}  // namespace wach::video
