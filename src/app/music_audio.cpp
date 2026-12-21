// music_audio.cpp - SDL3 playback engine for the launcher music section.
#define SDL_MAIN_HANDLED
#include "app/music_audio.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

#include "app/music.hpp"
#include "platform/fs.hpp"

namespace wach::app::music {

namespace {

constexpr int kOutputRate = 44100;
constexpr int kOutputChannels = 2;

std::vector<std::int16_t> resample_stereo(const std::vector<std::int16_t>& input, int src_rate, int channels,
                                          u64 src_frames) {
    std::vector<std::int16_t> stereo;
    stereo.reserve(static_cast<std::size_t>(src_frames * 2));
    for (u64 i = 0; i < src_frames; ++i) {
        const std::int16_t left = input[static_cast<std::size_t>(i * static_cast<u64>(channels))];
        const std::int16_t right =
            channels > 1 ? input[static_cast<std::size_t>(i * static_cast<u64>(channels) + 1)] : left;
        stereo.push_back(left);
        stereo.push_back(right);
    }
    if (src_rate == kOutputRate || stereo.empty()) return stereo;
    const u64 out_frames = static_cast<u64>(static_cast<double>(src_frames) * kOutputRate / src_rate);
    std::vector<std::int16_t> out(static_cast<std::size_t>(out_frames * 2));
    for (u64 i = 0; i < out_frames; ++i) {
        const double pos = static_cast<double>(i) * static_cast<double>(src_rate) / kOutputRate;
        const u64 idx0 = std::min<u64>(static_cast<u64>(pos), src_frames - 1);
        const u64 idx1 = std::min<u64>(idx0 + 1, src_frames - 1);
        const double frac = pos - static_cast<double>(idx0);
        for (int ch = 0; ch < 2; ++ch) {
            const double a = stereo[static_cast<std::size_t>(idx0 * 2 + static_cast<u64>(ch))];
            const double b = stereo[static_cast<std::size_t>(idx1 * 2 + static_cast<u64>(ch))];
            const double value = a + (b - a) * frac;
            out[static_cast<std::size_t>(i * 2 + static_cast<u64>(ch))] =
                static_cast<std::int16_t>(std::clamp(std::lrint(value), -32768L, 32767L));
        }
    }
    return out;
}

bool load_wav(const std::string& path, std::vector<std::int16_t>& out, std::string* error) {
    std::ifstream in(fs::path_from_utf8(path), std::ios::binary);
    if (!in) {
        if (error != nullptr) *error = "cannot open WAV track: " + path;
        return false;
    }
    WavInfo info;
    if (!parse_wav_header(in, info) || info.channels < 1 || info.channels > 2) {
        if (error != nullptr) *error = "invalid WAV track: " + path;
        return false;
    }
    std::vector<u8> bytes(static_cast<std::size_t>(info.data_bytes));
    in.seekg(static_cast<std::streamoff>(info.data_offset), std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        if (error != nullptr) *error = "truncated WAV track: " + path;
        return false;
    }
    const u64 frames = info.frames;
    std::vector<std::int16_t> raw(static_cast<std::size_t>(frames * static_cast<u64>(info.channels)));
    for (std::size_t i = 0; i < raw.size(); ++i) {
        raw[i] = static_cast<std::int16_t>(static_cast<u16>(bytes[i * 2]) |
                                           (static_cast<u16>(bytes[i * 2 + 1]) << 8));
    }
    out = resample_stereo(raw, info.sample_rate, info.channels, frames);
    return true;
}

bool load_adx(const std::string& path, std::vector<std::int16_t>& out, std::string* error) {
    AdxDecoder decoder;
    if (!decoder.open_file(path, error)) return false;
    std::vector<std::int16_t> decoded;
    decoder.decode_all(decoded);
    if (decoded.empty()) {
        if (error != nullptr) *error = "ADX track decoded no samples: " + path;
        return false;
    }
    const u64 frames = decoded.size() / 2;
    out = resample_stereo(decoded, decoder.info().sample_rate, 2, frames);
    return true;
}

}  // namespace

struct MusicAudio::Impl {
    SDL_AudioStream* stream = nullptr;
    std::vector<std::int16_t> pcm;  // 44.1 kHz stereo S16
    u64 total_frames = 0;
    u64 sent_frames = 0;
    float volume = 0.8f;
    bool have_track = false;
    bool playing = false;
    bool paused = false;
    bool finished = false;
    bool draining = false;
    Uint64 drain_start = 0;
    std::string error;

    bool open_stream() {
        if (stream != nullptr) return true;
        if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
            if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
                const char* detail = SDL_GetError();
                error = std::string("audio subsystem unavailable: ") + (detail != nullptr ? detail : "unknown error");
                return false;
            }
        }
        SDL_AudioSpec spec;
        SDL_zero(spec);
        spec.format = SDL_AUDIO_S16;
        spec.channels = kOutputChannels;
        spec.freq = kOutputRate;
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (stream == nullptr) {
            const char* detail = SDL_GetError();
            error = std::string("audio device unavailable: ") + (detail != nullptr ? detail : "unknown error");
            return false;
        }
        SDL_SetAudioStreamGain(stream, volume);
        return true;
    }

    void release_stream() {
        if (stream != nullptr) {
            SDL_DestroyAudioStream(stream);
            stream = nullptr;
        }
    }

    double position_seconds() const {
        if (total_frames == 0) return 0.0;
        if (finished || sent_frames >= total_frames) {
            const int queued = stream != nullptr ? SDL_GetAudioStreamQueued(stream) : 0;
            const u64 queued_frames = queued > 0 ? static_cast<u64>(queued) / 4u : 0;
            const u64 rendered = sent_frames > queued_frames ? sent_frames - queued_frames : 0;
            const double pos = static_cast<double>(std::min(rendered, total_frames)) / kOutputRate;
            if (finished) return static_cast<double>(total_frames) / kOutputRate;
            return pos;
        }
        const int queued = stream != nullptr ? SDL_GetAudioStreamQueued(stream) : 0;
        const u64 queued_frames = queued > 0 ? static_cast<u64>(queued) / 4u : 0;
        const u64 rendered = sent_frames > queued_frames ? sent_frames - queued_frames : 0;
        return static_cast<double>(std::min(rendered, total_frames)) / kOutputRate;
    }
};

MusicAudio::MusicAudio() : impl_(std::make_unique<Impl>()) {}
MusicAudio::~MusicAudio() { shutdown(); }

bool MusicAudio::play(const std::string& path, const std::string& format, double start_seconds) {
    impl_->error.clear();
    impl_->finished = false;
    impl_->draining = false;
    impl_->playing = false;
    impl_->paused = false;
    impl_->have_track = false;
    if (!impl_->open_stream()) return false;
    std::vector<std::int16_t> pcm;
    std::string load_error;
    const bool ok = format == "wav" ? load_wav(path, pcm, &load_error) : load_adx(path, pcm, &load_error);
    if (!ok) {
        impl_->error = load_error;
        return false;
    }
    if (pcm.empty()) {
        impl_->error = "track is empty: " + path;
        return false;
    }
    impl_->pcm = std::move(pcm);
    impl_->total_frames = impl_->pcm.size() / 2;
    const u64 start = start_seconds > 0.0 ? static_cast<u64>(start_seconds * kOutputRate) : 0;
    impl_->sent_frames = std::min(start, impl_->total_frames);
    SDL_ClearAudioStream(impl_->stream);
    SDL_SetAudioStreamGain(impl_->stream, impl_->volume);
    impl_->have_track = true;
    impl_->playing = true;
    impl_->paused = false;
    impl_->finished = false;
    pump();
    SDL_ResumeAudioStreamDevice(impl_->stream);
    return true;
}

void MusicAudio::pause() {
    if (!impl_->playing || impl_->paused) return;
    impl_->paused = true;
    if (impl_->stream != nullptr) SDL_PauseAudioStreamDevice(impl_->stream);
}

void MusicAudio::resume() {
    if (!impl_->playing || !impl_->paused) return;
    impl_->paused = false;
    pump();
    if (impl_->stream != nullptr) SDL_ResumeAudioStreamDevice(impl_->stream);
}

void MusicAudio::stop() {
    impl_->playing = false;
    impl_->paused = false;
    impl_->finished = false;
    impl_->draining = false;
    impl_->have_track = false;
    impl_->pcm.clear();
    impl_->total_frames = 0;
    impl_->sent_frames = 0;
    if (impl_->stream != nullptr) {
        SDL_ClearAudioStream(impl_->stream);
        SDL_PauseAudioStreamDevice(impl_->stream);
    }
}

void MusicAudio::seek(double seconds) {
    if (!impl_->have_track || impl_->total_frames == 0) return;
    const double clamped = std::clamp(seconds, 0.0, static_cast<double>(impl_->total_frames) / kOutputRate);
    impl_->sent_frames = std::min<u64>(static_cast<u64>(clamped * kOutputRate), impl_->total_frames);
    impl_->finished = false;
    impl_->draining = false;
    if (impl_->stream != nullptr) SDL_ClearAudioStream(impl_->stream);
    if (impl_->playing && !impl_->paused) pump();
}

void MusicAudio::set_volume(float volume) {
    impl_->volume = std::clamp(volume, 0.0f, 1.0f);
    if (impl_->stream != nullptr) SDL_SetAudioStreamGain(impl_->stream, impl_->volume);
}

void MusicAudio::pump() {
    Impl& s = *impl_;
    if (!s.playing || s.paused || s.finished || s.stream == nullptr || s.total_frames == 0) return;
    int queued = SDL_GetAudioStreamQueued(s.stream);
    constexpr int kTargetQueuedBytes = kOutputRate * 4 / 4;  // 0.25 s of S16 stereo
    while (s.sent_frames < s.total_frames && queued < kTargetQueuedBytes) {
        const u64 chunk = std::min<u64>(4096, s.total_frames - s.sent_frames);
        const std::size_t bytes = static_cast<std::size_t>(chunk * 4);
        if (!SDL_PutAudioStreamData(s.stream, s.pcm.data() + s.sent_frames * 2, static_cast<int>(bytes))) {
            const char* detail = SDL_GetError();
            s.error = std::string("audio output failed: ") + (detail != nullptr ? detail : "unknown error");
            s.playing = false;
            return;
        }
        s.sent_frames += chunk;
        queued += static_cast<int>(bytes);
    }
    if (s.sent_frames >= s.total_frames) {
        queued = SDL_GetAudioStreamQueued(s.stream);
        if (queued <= 2048) {
            s.finished = true;
            s.playing = false;
            s.draining = false;
        } else if (!s.draining) {
            s.draining = true;
            s.drain_start = SDL_GetTicks();
        } else if (SDL_GetTicks() - s.drain_start > 500) {
            s.finished = true;
            s.playing = false;
            s.draining = false;
        }
    }
}

void MusicAudio::shutdown() {
    stop();
    impl_->release_stream();
    impl_->pcm.clear();
    impl_->pcm.shrink_to_fit();
}

bool MusicAudio::has_track() const { return impl_->have_track; }
bool MusicAudio::playing() const { return impl_->playing && !impl_->paused && !impl_->finished; }
bool MusicAudio::paused() const { return impl_->playing && impl_->paused; }
bool MusicAudio::finished() const { return impl_->finished; }
void MusicAudio::clear_finished() { impl_->finished = false; }

double MusicAudio::position() const { return impl_->position_seconds(); }
double MusicAudio::duration() const {
    return impl_->total_frames > 0 ? static_cast<double>(impl_->total_frames) / kOutputRate : 0.0;
}
const std::string& MusicAudio::error() const { return impl_->error; }

}  // namespace wach::app::music
