// cdda.hpp - Redbook CD-DA track table and transport skeleton.
//
// Both known dumps carry a data track (Track 1) plus four audio tracks
// (Tracks 2-5, reported as CDDA1..CDDA4 placeholders in the ISO root; see
// docs/translation-format.md). Decoding/mixing the audio is TODO(M3).
#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "runtime/types.hpp"

namespace wach {

struct CddaTrack {
    u8 number = 0;      // logical CD-DA index (e.g. 2..5 from the CUE sheet)
    u32 start_lba = 0;  // absolute disc frame (75 frames per second)
    u32 frames = 0;     // track length in frames
    u32 pregap = 0;     // INDEX 00 pregap frames (TODO(hw): validate against CUE sheets)
};

class Cdda {
public:
    Cdda();

    void reset();
    void set_tracks(std::span<const CddaTrack> tracks);
    const std::vector<CddaTrack>& tracks() const { return tracks_; }

    bool play(u8 track_number, bool loop = false);
    void stop();
    bool playing() const { return playing_; }
    u8 current_track() const { return current_track_; }
    u32 position_frames() const { return position_; }

    // TODO(M3): advance playback by *frames* and stream Redbook PCM through
    // audio::Mixer. Returns false while audio decoding is not implemented.
    bool advance(u32 frames);

private:
    std::vector<CddaTrack> tracks_;
    bool playing_ = false;
    bool loop_ = false;
    u8 current_track_ = 0;
    u32 position_ = 0;
};

}  // namespace wach
