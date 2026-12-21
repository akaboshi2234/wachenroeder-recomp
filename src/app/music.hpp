// music.hpp - local music library, ADX/CD-DA extraction and playlist model.
//
// Wachenröder stores its music in two real formats found inside the user's own
// disc: 92 CRI ADX streams in BGM.ACX (51 main BGM tracks + 41 short cues) and
// three Red Book CD-DA audio tracks (Blind Girl, DAY DREAM, CATASTROPHE).
// VOICE.ACX (729 mono ADX entries) holds voices and SE_ALL1/2/3.BIN /
// SOUND.HED hold effects and the sound driver, so those are deliberately not
// part of the music library. There is no sequenced (PSG/SCSP sequence) music
// format in this title.
//
// Everything extracted stays inside <data>/music in the user's private data
// folder and is never shipped or committed. Extraction is resumable: valid
// files are kept and missing ones are rebuilt. Any failure only disables the
// music section and never blocks playing.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "runtime/types.hpp"

namespace wach::app::music {

using ProgressFn = std::function<void(double fraction, const std::string& label)>;
using LogFn = std::function<void(const std::string& line)>;

struct Callbacks {
    ProgressFn progress;
    LogFn log;
};

enum class TrackKind { BgmAdx, CddaWav };
enum class TrackCategory { Main, ShortCue };

struct Track {
    std::string id;            // "bgm_000", "cdda_04"
    TrackKind kind = TrackKind::BgmAdx;
    TrackCategory category = TrackCategory::Main;
    int source_index = 0;      // BGM.ACX entry index (0..91) or CD-DA track number (2..5)
    int album_track = 0;       // official MJCA-00028 track number (0 = none)
    std::string file;          // relative to <data>/music, e.g. "tracks/bgm_000.adx"
    u64 bytes = 0;             // expected file size on disk
    std::string title;         // official album title (English); short cues use "BGM 0xNN"
    std::string title_ja;      // official Japanese title when applicable
    std::string composer;      // display credit; empty when unconfirmed
    std::string credit_status; // confirmed | main-theme | arrangement | collective | unconfirmed
    std::string source_label;  // "BGM 0x00" | "CD-DA faixa 4"
    std::string format;        // "adx" | "wav"
    int sample_rate = 44100;
    int channels = 2;
    double duration = 0.0;     // seconds
    bool available = false;    // runtime-only: file verified on disk (never serialised)
};

struct Library {
    bool present = false;   // manifest.json exists and is readable
    bool complete = false;  // complete marker present and every track file verified
    bool usable = false;    // at least one track file is playable
    int valid_tracks = 0;
    int total_tracks = 0;
    std::string source;     // disc path recorded when the library was built
    std::string error;      // user-facing explanation when not complete
    std::vector<Track> tracks;
};

// Built-in catalogue in playlist order: 54 main tracks (official album order,
// with the CD-DA songs DAY DREAM and Blind Girl plus the two CATASTROPHE
// versions) followed by 41 short cues of BGM.ACX. Durations/bytes are filled
// in by extraction.
const std::vector<Track>& catalog_tracks();

std::string music_directory(const std::string& data_dir);  // <data>/music
std::string format_time(double seconds);                   // "m:ss" (or "h:mm:ss")

// Verifies the manifest, every track file and the complete marker.
Library inspect_library(const std::string& data_dir);

// Source disc path recorded by --prepare/--disc inside <data>/disc.json.
std::string source_from_disc_json(const std::string& data_dir);

// Extracts (or repairs) <data>/music. *disc* empty falls back to the source in
// disc.json. Returns 0 when the library is complete, 2 when something could
// not be extracted (valid files already written are kept for the next retry).
int extract(const std::string& data_dir, const std::string& disc, const Callbacks* callbacks = nullptr);

// Removes <data>/music recursively (tests / diagnostics).
bool remove_library(const std::string& data_dir, std::string* error = nullptr);

// ---- Playlist state (pure model, shared by the UI and the tests) --------
enum class RepeatMode { Off, All, One };
const char* repeat_mode_id(RepeatMode mode);
bool parse_repeat_mode(const std::string& id, RepeatMode& out);

struct PlaylistState {
    int count = 0;
    int current = -1;       // selected/playing track index, -1 = none
    bool shuffle = false;
    RepeatMode repeat = RepeatMode::All;
    int volume = 80;        // 0..100
    std::vector<int> order; // playback order (identity, or a shuffle permutation)
    int cursor = -1;        // position of *current* inside order

    void reset(int track_count, int seed = 1);
    void set_shuffle(bool on, int seed = 1, int keep_current = -2);
    void select(int index);
    int next_manual() const;    // wraps around; -1 when empty
    int prev_manual() const;    // wraps around; -1 when empty
    int on_finished() const;    // RepeatMode-aware: next index or -1 (stop) or current (One)
    int index_in_order(int position) const;
};

// ---- CRI ADX decoder (ADX v3: 4-bit ADPCM, 18-byte blocks, 32 samples) ---
struct AdxInfo {
    int encoding = 0;
    int block_size = 0;
    int bit_depth = 0;
    int channels = 0;
    int sample_rate = 0;
    u32 cutoff = 0;
    u32 samples = 0;
    u32 data_offset = 0;
    double duration = 0.0;
    bool valid = false;
};

bool parse_adx_header(const u8* data, std::size_t size, AdxInfo& out);

class AdxDecoder {
public:
    bool open_file(const std::string& path, std::string* error = nullptr);
    bool open_memory(std::vector<u8> bytes, std::string* error = nullptr);
    const AdxInfo& info() const { return info_; }
    bool valid() const { return info_.valid; }
    void rewind();
    // Decodes up to *max_frames* stereo frames into *out* (interleaved S16).
    // Returns the number of frames appended; 0 once the stream is exhausted.
    std::size_t decode(std::vector<std::int16_t>& out, std::size_t max_frames);
    bool seek(double seconds);
    void decode_all(std::vector<std::int16_t>& out);

private:
    void reset_state();
    bool decode_block(std::size_t block_offset, std::int16_t* out_frames, std::size_t& frames_out);

    std::vector<u8> data_;
    AdxInfo info_;
    int coeff0_ = 0;
    int coeff1_ = 0;
    std::vector<int> s1_;
    std::vector<int> s2_;
    std::size_t block_pos_ = 0;
    u32 decoded_samples_ = 0;
};

// ---- WAV helpers (library CD-DA tracks are stereo S16LE PCM) -------------
struct WavInfo {
    int channels = 0;
    int sample_rate = 0;
    int bits = 0;
    u64 frames = 0;
    u64 data_offset = 0;
    u64 data_bytes = 0;
    double duration = 0.0;
    bool valid = false;
};

bool parse_wav_header(std::ifstream& in, WavInfo& out);

}  // namespace wach::app::music
