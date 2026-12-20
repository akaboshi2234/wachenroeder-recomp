// software_renderer.hpp - deterministic reference renderer (M0 placeholder).
//
// M3 will turn this into the golden-image reference compositor; for M0 it
// draws a deterministic placeholder test card so the video/platform pipeline
// can be exercised end to end (frames, --screenshot, headless runs).
#pragma once

#include "video/framebuffer.hpp"

namespace wach::video {

class SoftwareRenderer {
public:
    // Renders the placeholder frame for *frame* into *fb*. Output depends only
    // on (width, height, frame): identical inputs give identical pixels.
    void render_placeholder(FrameBuffer& fb, u32 frame) const;
};

}  // namespace wach::video
