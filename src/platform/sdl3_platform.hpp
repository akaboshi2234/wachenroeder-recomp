// sdl3_platform.hpp - optional SDL3 window/renderer/audio backend.
//
// Compiled only when CMake finds SDL3 (WACH_HAVE_SDL3); the implementation
// defines SDL_MAIN_HANDLED and calls SDL_SetMainReady() itself.
#pragma once

#include <cstdint>
#include <span>
#include <string>

#include "platform/platform.hpp"

struct SDL_Window;
struct SDL_Gamepad;
struct SDL_Renderer;
struct SDL_Texture;
struct SDL_AudioStream;

namespace wach::platform {

class Sdl3Platform final : public Platform {
public:
    Sdl3Platform();
    ~Sdl3Platform() override;
    Sdl3Platform(const Sdl3Platform&) = delete;
    Sdl3Platform& operator=(const Sdl3Platform&) = delete;

    const char* name() const override { return "sdl3"; }
    bool init(const PlatformConfig& config, std::string* error) override;
    void shutdown() override;
    void poll(InputState& input) override;
    void slot_message(const std::string&, const video::FrameBuffer*, bool) override;
    void present(const video::FrameBuffer& fb) override;
    void push_audio(std::span<const std::int16_t> interleaved) override;
    u64 now_ms() const override;
    bool audio_active() const override { return audio_stream_ != nullptr; }
    bool save_screenshot(const std::string& path, std::string* error) override;

private:
    PlatformConfig config_;
    SDL_Gamepad* pad_ = nullptr;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* texture_ = nullptr;
    SDL_AudioStream* audio_stream_ = nullptr;
    video::FrameBuffer last_frame_;
    video::FrameBuffer preview_;
    std::string message_;
    u64 until_ = 0;
    u32 texture_width_ = 0;
    u32 texture_height_ = 0;
    bool sdl_initialized_ = false;
};

}  // namespace wach::platform
