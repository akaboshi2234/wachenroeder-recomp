// framebuffer.hpp - RGBA8888/ARGB8888 software framebuffer shared by renderers and platforms.
#pragma once

#include <cstddef>
#include <vector>

#include "runtime/types.hpp"
#include "runtime/verify.hpp"

namespace wach::video {

// ARGB8888 pixels packed as 0xAARRGGBB (matches SDL_PIXELFORMAT_ARGB8888 on
// little-endian hosts). Row-major, top-left origin, no padding between rows.
struct FrameBuffer {
    u32 width = 0;
    u32 height = 0;
    std::vector<u32> pixels;

    void resize(u32 new_width, u32 new_height) {
        width = new_width;
        height = new_height;
        pixels.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0xFF000000u);
    }

    void clear(u32 argb = 0xFF000000u) {
        for (u32& pixel : pixels) {
            pixel = argb;
        }
    }

    bool empty() const {
        return width == 0 || height == 0 ||
               pixels.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }

    u32* data() { return pixels.data(); }
    const u32* data() const { return pixels.data(); }
    std::size_t pixel_count() const { return pixels.size(); }

    // Deterministic hash over pixel values in row-major order (endian-independent).
    u64 content_hash() const {
        u64 hash = verify::kFnvOffsetBasis;
        for (u32 pixel : pixels) {
            hash = verify::fnv1a64_update_u32(hash, pixel);
        }
        return hash;
    }
};

}  // namespace wach::video
