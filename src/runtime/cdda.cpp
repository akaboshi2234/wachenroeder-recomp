#include "runtime/cdda.hpp"

namespace wach {

Cdda::Cdda() = default;

void Cdda::reset() {
    tracks_.clear();
    playing_ = false;
    loop_ = false;
    current_track_ = 0;
    position_ = 0;
}

void Cdda::set_tracks(std::span<const CddaTrack> tracks) {
    tracks_.assign(tracks.begin(), tracks.end());
    stop();
}

bool Cdda::play(u8 track_number, bool loop) {
    for (const CddaTrack& track : tracks_) {
        if (track.number == track_number) {
            playing_ = true;
            loop_ = loop;
            current_track_ = track_number;
            position_ = 0;
            return true;
        }
    }
    return false;
}

void Cdda::stop() {
    playing_ = false;
    loop_ = false;
    current_track_ = 0;
    position_ = 0;
}

bool Cdda::advance(u32) {
    // TODO(M3): CD-DA streaming. Transport state is bookkeeping only for now.
    return false;
}

}  // namespace wach
