// music_audio.hpp - SDL3 audio output for the launcher music player.
//
// Decodes a library track (CRI ADX or CD-DA WAV) into 44.1 kHz stereo S16 and
// streams it through an SDL3 audio stream. Used only by the graphical
// launcher; all playlist decisions live in the platform-neutral music model.
#pragma once

#include <memory>
#include <string>

namespace wach::app::music {

class MusicAudio {
public:
    MusicAudio();
    ~MusicAudio();
    MusicAudio(const MusicAudio&) = delete;
    MusicAudio& operator=(const MusicAudio&) = delete;

    // Loads *path* ("adx" or "wav") and starts playback from start_seconds.
    bool play(const std::string& path, const std::string& format, double start_seconds = 0.0);
    void pause();
    void resume();
    void stop();
    void seek(double seconds);
    void set_volume(float volume);
    // Feeds the SDL stream; call once per UI frame.
    void pump();
    // Releases the audio device (used before spawning the game to avoid any
    // chance of overlapping audio).
    void shutdown();

    bool has_track() const;
    bool playing() const;
    bool paused() const;
    bool finished() const;
    void clear_finished();
    double position() const;
    double duration() const;
    const std::string& error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wach::app::music
