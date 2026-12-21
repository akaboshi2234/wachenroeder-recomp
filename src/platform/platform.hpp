// platform.hpp - portable platform abstraction (window, input, video, audio, time).
//
// The Saturn core never calls OS APIs directly: everything host-specific goes
// through this interface. NullPlatform always builds (headless/CI); the SDL3
// backend is optional (WACH_HAVE_SDL3).
#pragma once

#include <cstdint>
#include <span>
#include <string>

#include "runtime/types.hpp"
#include "platform/controls.hpp"
#include "video/framebuffer.hpp"

namespace wach::platform {

struct PlatformConfig {
    std::string title = "Wachenroder Recomp";
    u32 width = 704;
    u32 height = 480;
    bool fullscreen = false;
    bool integer_scale = true;
    bool nearest = true, vsync = true;
    std::string aspect = "native";
    Bindings keys = default_keys, pads = default_pads;
    bool headless = false;
    u32 audio_sample_rate = 44100;
    u32 audio_channels = 2;
    bool audio_enabled = true;
};

enum class SlotAction { None, Save, Load, ChooseSave, ChooseLoad, Prev, Next, Accept, Cancel };
struct InputState {
    SlotAction action = SlotAction::None;
    bool choosing = false;
    bool fast = false, rewind = false;
    bool quit_requested = false;
    // Active-high Smpc::PadButton bits, converted to active-low by INTBACK.
    u32 buttons = 0;
};

class Platform {
public:
    virtual ~Platform() = default;

    // Human-readable backend name ("null", "sdl3").
    virtual const char* name() const = 0;
    virtual bool init(const PlatformConfig& config, std::string* error) = 0;
    virtual void shutdown() = 0;

    // Drains host events into *input* and returns immediately (non-blocking).
    virtual void poll(InputState& input) = 0;
    virtual void slot_message(const std::string&, const video::FrameBuffer* = nullptr, bool = false) {}
    // Presents a finished ARGB8888 frame.
    virtual void present(const video::FrameBuffer& fb) = 0;
    // Queues interleaved S16 stereo PCM at the configured sample rate.
    virtual void push_audio(std::span<const std::int16_t> interleaved) = 0;
    // Monotonic milliseconds. NullPlatform returns a deterministic virtual clock.
    virtual u64 now_ms() const = 0;

    // True when an audio output device is open.
    virtual bool audio_active() const { return false; }
    // Saves the most recently presented frame (format is backend-specific:
    // PPM for NullPlatform, BMP for SDL3).
    virtual bool save_screenshot(const std::string& /*path*/, std::string* error) {
        if (error != nullptr) {
            *error = "screenshots are not supported by this platform backend";
        }
        return false;
    }
};

}  // namespace wach::platform
