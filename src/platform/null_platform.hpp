// null_platform.hpp - headless platform backend (CI, tooling, --headless runs).
#pragma once

#include <cstdint>
#include <span>
#include <string>

#include "platform/platform.hpp"

namespace wach::platform {

class NullPlatform final : public Platform {
public:
    const char* name() const override { return "null"; }
    bool init(const PlatformConfig& config, std::string* error) override;
    void shutdown() override;
    void poll(InputState& input) override;
    void present(const video::FrameBuffer& fb) override;
    void push_audio(std::span<const std::int16_t> interleaved) override;
    u64 now_ms() const override;
    bool save_screenshot(const std::string& path, std::string* error) override;

    u32 frames_presented() const { return frames_presented_; }
    u64 audio_frames_pushed() const { return audio_frames_pushed_; }
    const video::FrameBuffer& last_frame() const { return last_frame_; }

private:
    PlatformConfig config_;
    bool initialized_ = false;
    video::FrameBuffer last_frame_;
    u32 frames_presented_ = 0;
    u64 audio_samples_pushed_ = 0;
    u64 audio_frames_pushed_ = 0;
};

}  // namespace wach::platform
