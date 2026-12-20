#include "audio/mixer.hpp"

#include <algorithm>

namespace wach::audio {

namespace {

inline std::int16_t scale_sample(std::int16_t sample, u32 percent) {
    // Symmetric rounding: +0.5 rounds away from zero on both signs.
    const std::int32_t product = static_cast<std::int32_t>(sample) * static_cast<std::int32_t>(percent);
    const std::int32_t biased = product + (product >= 0 ? 50 : -50);
    const std::int32_t scaled = biased / 100;
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(scaled, -32768, 32767));
}

inline std::int16_t sum_saturate(std::int32_t a, std::int32_t b) {
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(a + b, -32768, 32767));
}

}  // namespace

Mixer::Mixer() = default;

void Mixer::configure(u32 sample_rate, u32 channels) {
    sample_rate_ = (sample_rate == 0) ? 44100u : sample_rate;
    channels_ = (channels == 1 || channels == 2) ? channels : 2u;
}

void Mixer::set_cdda_volume(u32 percent) { cdda_volume_ = std::min(percent, 100u); }

void Mixer::set_scsp_volume(u32 percent) { scsp_volume_ = std::min(percent, 100u); }

std::size_t Mixer::mix(std::span<std::int16_t> out, std::span<const std::int16_t> scsp,
                       std::span<const std::int16_t> cdda) const {
    const std::size_t ch = channels_;
    const std::size_t frames = out.size() / ch;
    const std::size_t samples = frames * ch;
    for (std::size_t i = 0; i < samples; ++i) {
        const std::int32_t a =
            i < scsp.size() ? static_cast<std::int32_t>(scale_sample(scsp[i], scsp_volume_)) : 0;
        const std::int32_t b =
            i < cdda.size() ? static_cast<std::int32_t>(scale_sample(cdda[i], cdda_volume_)) : 0;
        out[i] = sum_saturate(a, b);
    }
    // Zero any trailing partial frame (odd sample count for stereo output).
    for (std::size_t i = samples; i < out.size(); ++i) {
        out[i] = 0;
    }
    return frames;
}

}  // namespace wach::audio
