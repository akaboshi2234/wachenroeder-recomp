#include "platform/null_platform.hpp"

#include <cstdio>
#include <fstream>
#include <vector>

#include "platform/fs.hpp"

namespace wach::platform {

bool NullPlatform::init(const PlatformConfig& config, std::string* error) {
    if (config.width == 0 || config.height == 0) {
        if (error != nullptr) {
            *error = "NullPlatform requires a non-zero frame size";
        }
        return false;
    }
    config_ = config;
    initialized_ = true;
    last_frame_ = video::FrameBuffer{};
    frames_presented_ = 0;
    audio_samples_pushed_ = 0;
    audio_frames_pushed_ = 0;
    return true;
}

void NullPlatform::shutdown() {
    initialized_ = false;
    last_frame_ = video::FrameBuffer{};
}

void NullPlatform::poll(InputState& input) {
    input.quit_requested = false;
    input.buttons = 0;
}

void NullPlatform::present(const video::FrameBuffer& fb) {
    if (!initialized_) {
        return;
    }
    last_frame_ = fb;  // copy so --screenshot can write the last presented frame
    ++frames_presented_;
}

void NullPlatform::push_audio(std::span<const std::int16_t> interleaved) {
    if (!initialized_) {
        return;
    }
    const std::size_t channels = config_.audio_channels == 0 ? 1u : config_.audio_channels;
    audio_samples_pushed_ += interleaved.size();
    audio_frames_pushed_ += interleaved.size() / channels;
}

u64 NullPlatform::now_ms() const {
    // Deterministic virtual clock: 60 presented frames per second.
    return (static_cast<u64>(frames_presented_) * 1000ull) / 60ull;
}

bool NullPlatform::save_screenshot(const std::string& path, std::string* error) {
    if (last_frame_.empty()) {
        if (error != nullptr) {
            *error = "no frame has been presented yet; run at least one frame before --screenshot";
        }
        return false;
    }
    std::ofstream out(fs::path_from_utf8(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) {
            *error = "cannot open screenshot file for writing: " + path;
        }
        return false;
    }
    out << "P6\n" << last_frame_.width << ' ' << last_frame_.height << "\n255\n";
    std::vector<u8> row(static_cast<std::size_t>(last_frame_.width) * 3u);
    for (u32 y = 0; y < last_frame_.height; ++y) {
        const u32* src = last_frame_.data() + static_cast<std::size_t>(y) * last_frame_.width;
        for (u32 x = 0; x < last_frame_.width; ++x) {
            const u32 pixel = src[x];
            row[static_cast<std::size_t>(x) * 3u + 0u] = static_cast<u8>((pixel >> 16) & 0xFFu);
            row[static_cast<std::size_t>(x) * 3u + 1u] = static_cast<u8>((pixel >> 8) & 0xFFu);
            row[static_cast<std::size_t>(x) * 3u + 2u] = static_cast<u8>(pixel & 0xFFu);
        }
        out.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
    }
    if (!out) {
        if (error != nullptr) {
            *error = "failed while writing screenshot: " + path;
        }
        return false;
    }
    return true;
}

}  // namespace wach::platform
