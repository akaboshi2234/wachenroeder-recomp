// mixer.hpp - mixes SCSP and CD-DA stereo audio into interleaved S16 output.
//
// M0 implements the mixing arithmetic (volume, summation with saturation);
// the actual SCSP/CD-DA sources are TODO(M3) and are passed in as already
// rendered interleaved stereo S16 buffers at the mixer sample rate.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "runtime/types.hpp"

namespace wach::audio {

class Mixer {
public:
    Mixer();

    void configure(u32 sample_rate, u32 channels);
    u32 sample_rate() const { return sample_rate_; }
    u32 channels() const { return channels_; }

    // Volumes are percentages (0..100); values above 100 are clamped.
    void set_cdda_volume(u32 percent);
    void set_scsp_volume(u32 percent);
    u32 cdda_volume() const { return cdda_volume_; }
    u32 scsp_volume() const { return scsp_volume_; }

    // Mixes *scsp* and *cdda* (interleaved S16 at channels()/sample_rate())
    // into *out*. Sources may be empty or shorter than *out* (missing frames
    // count as silence). Returns the number of frames written.
    std::size_t mix(std::span<std::int16_t> out, std::span<const std::int16_t> scsp,
                    std::span<const std::int16_t> cdda) const;

private:
    u32 sample_rate_ = 44100;
    u32 channels_ = 2;
    u32 cdda_volume_ = 100;
    u32 scsp_volume_ = 100;
};

}  // namespace wach::audio
