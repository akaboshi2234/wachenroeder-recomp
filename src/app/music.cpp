// music.cpp - Wachenröder music library, ADX/CD-DA extraction and playlist model.
#include "app/music.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <numeric>
#include <random>
#include <sstream>
#include <system_error>

#include "i18n/json_mini.hpp"
#include "platform/fs.hpp"
#include "runtime/disc_image.hpp"

namespace wach::app::music {

namespace {

constexpr const char* kMusicDirName = "music";
constexpr const char* kTracksSubdir = "tracks";
constexpr const char* kManifestName = "manifest.json";
constexpr const char* kCompleteName = "complete";
constexpr int kBgmMainCount = 51;  // BGM.ACX entries 0..50 -> album tracks 2..52
constexpr int kCddaTrackCount = 3; // CD-DA tracks 3, 4, 5 (track 2 is the warning message)

std::string join_path(const std::string& base, const std::string& rel) { return fs::resolve_path(base, rel); }

u16 be16(const u8* p) { return static_cast<u16>((static_cast<u16>(p[0]) << 8) | p[1]); }
u32 be32(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) |
           static_cast<u32>(p[3]);
}
u16 le16(const u8* p) { return static_cast<u16>(p[0] | (static_cast<u16>(p[1]) << 8)); }
u32 le32(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}

std::string json_escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char raw : text) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                    out += buffer;
                } else {
                    out.push_back(raw);
                }
                break;
        }
    }
    return out;
}

bool write_atomic(const std::string& path, const void* data, std::size_t size, std::string* error) {
    const std::string tmp = path + ".tmp";
    if (!fs::write_binary_file(tmp, std::span<const u8>(static_cast<const u8*>(data), size), error)) return false;
    return fs::replace_file(tmp, path, error);
}

std::string hex_id(int value, int width) {
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setw(width) << std::setfill('0') << value;
    return out.str();
}

std::string dec_id(int value, int width) {
    std::ostringstream out;
    out << std::setw(width) << std::setfill('0') << value;
    return out.str();
}

std::string shell_quote(const std::string& arg) {
#ifdef _WIN32
    std::string out = "\"";
    for (char ch : arg) {
        if (ch == '"') out += "\\\"";
        else out += ch;
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char ch : arg) {
        if (ch == '\'') out += "'\\''";
        else out += ch;
    }
    out += "'";
    return out;
#endif
}

// ---------------------------------------------------------------------------
// Official soundtrack catalogue (MJCA-00028, 1998-08-05) in VGMdb/Sega Retro
// order. Titles are kept in their official English spelling; Japanese titles
// are recorded for reference. Credits come from the album/game credits and
// Sega Retro's per-track CD-DA credits (see docs/music.md).
// ---------------------------------------------------------------------------
const char* const kAlbumTitles[54] = {
    "DAY DREAM",
    "Main Title",
    "Forbidden Room",
    "Lake",
    "Lake 2",
    "The Stolen Melody",
    "Swift One, The Name is...",
    "My Rude Dream",
    "Divided Heaven",
    "The Year of Sweet Illusions",
    "Irreverent Dealings",
    "People without space",
    "Raw Dream",
    "Hopeless Misfortune",
    "The Will to Power",
    "Crows in the Grass",
    "Long Absence",
    "Patterns of Childhood",
    "The Dead Stay Young",
    "The Stars Above the Deforested Woods",
    "The Aesthetics of Resistance",
    "No Place on Earth",
    "Breaking Wave",
    "There is Nobody Else",
    "Just the Memories of a Man that Once Was a Guest",
    "Merely Living",
    "Desolate and Beautiful World",
    "The Double Life",
    "Vertigo",
    "The Frost Saints",
    "The Work of Art in the Age of Mechanical Reproduction",
    "Before the Rampage",
    "Unsinful Sin",
    "The No-One's Rose",
    "Journey on the Sleepless Night",
    "The Seventh Cross",
    "Investigation",
    "You are Already an Enemy of the Constitution...",
    "A Man in the Midst of Currents",
    "Ranked Love",
    "The Numbered",
    "And Pibba Dances",
    "The Sleepwalkers",
    "Unequal World",
    "Soul of Work",
    "If We are Reduced, Oh Fate, Look Deeply into Us",
    "The Art-Work of the Future",
    "The Left-Handed Woman",
    "Juvenile Change",
    "Two Sceneries",
    "For Whom",
    "CATASTROPHE",
    "Blind Girl",
    "Edvard's Song of Praise",
};

const char* const kAlbumTitlesJa[54] = {
    "DAY DREAM～白昼夢～",
    "メインタイトル",
    "禁じられた部屋",
    "みずうみ",
    "みずうみ２",
    "盗まれたメロディー",
    "疾き者，その名は…",
    "私のふとどきな夢",
    "引き裂かれた空",
    "美しき惑いの年",
    "遠慮のないつきあい",
    "土地なき民",
    "夢が生",
    "望みなき不幸",
    "力への意志",
    "草の中の鴉",
    "長き不在",
    "幼年期の構図",
    "死者はいつまでも若い",
    "伐り開かれた森の上の星",
    "抵抗の美学",
    "どこにも場所はない",
    "砕ける波",
    "ほかの誰でもない",
    "わずか一日客となった人の想い出",
    "ただ生きるのみ",
    "荒々しい美しい世界",
    "二重生活",
    "眩暈",
    "氷の聖人たち",
    "技術複製時代の芸術",
    "荒らしの前",
    "罪なき罪",
    "誰でもない者の薔薇",
    "眠られぬ夜の旅",
    "第七の十字架",
    "追究",
    "…君ももう憲法の敵なのだ…",
    "流れの中の男",
    "階級愛",
    "猶予された者たち",
    "そしてピッバは舞う",
    "夢遊病者たち",
    "等しくない世界",
    "魂の仕事",
    "以下なれば，運命よ，われらに深きまなざしを",
    "未来芸術",
    "左利きの女",
    "少年変転",
    "二つの風景",
    "誰がために",
    "CATASTROPHE～崩壊～",
    "Blind Girl",
    "エドヴァルド讃歌",
};

const char* kBgmCollectiveComposer =
    "Takayuki Negishi; Kennosuke Suemura (Studio PJ); Satoshi Miyashita; CHAMY (T's MUSIC)";

Track make_bgm_track(int entry, bool main_track, int album_track) {
    Track track;
    track.id = "bgm_" + dec_id(entry, 3);
    track.kind = TrackKind::BgmAdx;
    track.category = main_track ? TrackCategory::Main : TrackCategory::ShortCue;
    track.source_index = entry;
    track.album_track = album_track;
    track.file = "tracks/bgm_" + dec_id(entry, 3) + ".adx";
    track.format = "adx";
    track.sample_rate = 44100;
    track.channels = 2;
    track.source_label = "BGM 0x" + hex_id(entry, 2);
    if (main_track && album_track >= 1 && album_track <= 54) {
        track.title = kAlbumTitles[album_track - 1];
        track.title_ja = kAlbumTitlesJa[album_track - 1];
        if (album_track == 2) {
            track.composer = "Ian McDonald";
            track.credit_status = "main-theme";
        } else if (album_track == 13) {
            track.composer = "Johann Sebastian Bach";
            track.credit_status = "arrangement";
        } else {
            track.composer = kBgmCollectiveComposer;
            track.credit_status = "collective";
        }
    } else {
        track.title = "BGM 0x" + hex_id(entry, 2);
        track.title_ja.clear();
        track.composer.clear();
        track.credit_status = "unconfirmed";
    }
    return track;
}

Track make_cdda_track(int cdda_track, int album_track) {
    Track track;
    track.id = "cdda_" + dec_id(cdda_track, 2);
    track.kind = TrackKind::CddaWav;
    track.category = TrackCategory::Main;
    track.source_index = cdda_track;
    track.album_track = album_track;
    track.file = "tracks/cdda_" + dec_id(cdda_track, 2) + ".wav";
    track.format = "wav";
    track.sample_rate = 44100;
    track.channels = 2;
    track.source_label = "CD-DA faixa " + std::to_string(cdda_track);
    track.title = kAlbumTitles[album_track - 1];
    track.title_ja = kAlbumTitlesJa[album_track - 1];
    track.composer = "Ian McDonald";
    track.credit_status = "confirmed";
    return track;
}

// ---------------------------------------------------------------------------
// Extraction helpers
// ---------------------------------------------------------------------------
struct CueIndex {
    u64 frames = 0;
    bool present = false;
};

struct CueTrack {
    int number = 0;
    bool audio = false;
    std::string file;
    CueIndex index00;
    CueIndex index01;
};

u64 parse_msf(const std::string& text) {
    int mm = 0, ss = 0, ff = 0;
    char c1 = 0, c2 = 0;
    if (std::sscanf(text.c_str(), "%d%c%d%c%d", &mm, &c1, &ss, &c2, &ff) != 5) return 0;
    if (c1 != ':' || c2 != ':') return 0;
    if (mm < 0 || ss < 0 || ss >= 60 || ff < 0 || ff >= 75) return 0;
    return static_cast<u64>(mm * 60 + ss) * 75u + static_cast<u64>(ff);
}

bool parse_cue(const std::string& cue_path, std::vector<CueTrack>& tracks, std::string* error) {
    tracks.clear();
    std::ifstream input(fs::path_from_utf8(cue_path));
    if (!input) {
        if (error != nullptr) *error = "cannot open CUE sheet: " + cue_path;
        return false;
    }
    std::string line;
    std::string current_file;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream row(line);
        std::string key;
        row >> key;
        if (key == "FILE") {
            std::string file;
            if (row.peek() == ' ' || row.peek() == '\t') row.get();
            if (row.peek() == '"') {
                row >> std::quoted(file);
            } else {
                row >> file;
            }
            if (!file.empty()) current_file = file;
        } else if (key == "TRACK") {
            int number = 0;
            std::string type;
            row >> number >> type;
            CueTrack track;
            track.number = number;
            track.audio = type == "AUDIO";
            track.file = current_file;
            tracks.push_back(track);
        } else if (key == "INDEX" && !tracks.empty()) {
            int index = -1;
            std::string msf;
            row >> index >> msf;
            const u64 frames = parse_msf(msf);
            if (index == 0) {
                tracks.back().index00.frames = frames;
                tracks.back().index00.present = true;
            } else if (index == 1) {
                tracks.back().index01.frames = frames;
                tracks.back().index01.present = true;
            }
        }
    }
    if (tracks.empty()) {
        if (error != nullptr) *error = "CUE sheet has no tracks: " + cue_path;
        return false;
    }
    return true;
}

bool file_exists_with_size(const std::string& path, u64 expected) {
    std::error_code ec;
    if (!fs::is_regular_file(path)) return false;
    const auto size = std::filesystem::file_size(fs::path_from_utf8(path), ec);
    if (ec || static_cast<u64>(size) != expected) return false;
    return true;
}

bool wav_file_matches(const std::string& path, u64 expected_bytes) {
    if (!file_exists_with_size(path, expected_bytes)) return false;
    std::ifstream in(fs::path_from_utf8(path), std::ios::binary);
    if (!in) return false;
    u8 header[12];
    if (!in.read(reinterpret_cast<char*>(header), 12)) return false;
    return std::memcmp(header, "RIFF", 4) == 0 && std::memcmp(header + 8, "WAVE", 4) == 0;
}

void append_le16(std::vector<u8>& out, u16 value) {
    out.push_back(static_cast<u8>(value & 0xFF));
    out.push_back(static_cast<u8>((value >> 8) & 0xFF));
}
void append_le32(std::vector<u8>& out, u32 value) {
    out.push_back(static_cast<u8>(value & 0xFF));
    out.push_back(static_cast<u8>((value >> 8) & 0xFF));
    out.push_back(static_cast<u8>((value >> 16) & 0xFF));
    out.push_back(static_cast<u8>((value >> 24) & 0xFF));
}

bool write_wav_header(std::ofstream& out, u32 data_bytes) {
    std::vector<u8> header;
    header.insert(header.end(), {'R', 'I', 'F', 'F'});
    append_le32(header, 36u + data_bytes);
    header.insert(header.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    append_le32(header, 16u);
    append_le16(header, 1u);       // PCM
    append_le16(header, 2u);       // stereo
    append_le32(header, 44100u);   // sample rate
    append_le32(header, 176400u);  // byte rate
    append_le16(header, 4u);       // block align
    append_le16(header, 16u);      // bits per sample
    header.insert(header.end(), {'d', 'a', 't', 'a'});
    append_le32(header, data_bytes);
    out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    return static_cast<bool>(out);
}

std::string log_tail(const std::string& path, std::size_t max_bytes);

bool cleanup_temp_chd(const std::string& work_dir) {
    std::error_code ec;
    for (const char* name : {"cue.cue", "cue.bin", "cue.cue.tmp", "cue.bin.tmp"}) {
        std::filesystem::remove(fs::path_from_utf8(join_path(work_dir, name)), ec);
    }
    return true;
}

bool chd_to_cue(const std::string& chd_path, const std::string& work_dir, std::string& cue_out,
                std::string* error) {
    const char* env = std::getenv("WACH_CHDMAN");
    const std::string chdman = (env != nullptr && *env != '\0') ? std::string(env) : std::string("chdman");
    if (!fs::ensure_directory(work_dir, error)) return false;
    cleanup_temp_chd(work_dir);
    cue_out = join_path(work_dir, "cue.cue");
    const std::string bin_out = join_path(work_dir, "cue.bin");
    const std::string log = join_path(work_dir, "chdman.log");
    std::string command = shell_quote(chdman) + " extractcd -i " + shell_quote(chd_path) + " -o " +
                          shell_quote(cue_out) + " -ob " + shell_quote(bin_out) + " > " + shell_quote(log) + " 2>&1";
    std::fflush(stdout);
    std::fflush(stderr);
    const int status = std::system(command.c_str());
    if (status != 0 || !fs::is_regular_file(cue_out)) {
        if (error != nullptr) {
            const std::string tail = log_tail(log, 300);
            *error = "CHD conversion failed (install MAME chdman on PATH or pass a CUE/BIN dump)" +
                     (tail.empty() ? std::string() : ": " + tail);
        }
        cleanup_temp_chd(work_dir);
        return false;
    }
    return true;
}

struct CddaExtractOutcome {
    bool ok = false;
    int tracks_found = 0;
    std::string error;
};

// Copies one CD-DA track (raw 2,352-byte red-book frames) into a 44.1 kHz
// stereo 16-bit WAV, skipping the pregap by starting at INDEX 01.
bool extract_cdda_track(const std::string& input_path, u64 start_frame, u64 frames, const std::string& out_path,
                        const ProgressFn& on_progress, std::string* error) {
    const u64 expected_bytes = 44u + frames * 2352u;
    if (wav_file_matches(out_path, expected_bytes)) {
        if (on_progress) on_progress(1.0, "");
        return true;
    }
    std::ifstream in(fs::path_from_utf8(input_path), std::ios::binary);
    if (!in) {
        if (error != nullptr) *error = "cannot open CD-DA track file: " + input_path;
        return false;
    }
    in.seekg(static_cast<std::streamoff>(start_frame * 2352u), std::ios::beg);
    if (!in) {
        if (error != nullptr) *error = "cannot seek CD-DA track file: " + input_path;
        return false;
    }
    const std::string tmp = out_path + ".tmp";
    if (!fs::ensure_parent_directory(tmp, error)) return false;
    std::ofstream out(fs::path_from_utf8(tmp), std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error != nullptr) *error = "cannot create WAV track: " + tmp;
        return false;
    }
    const u32 data_bytes = static_cast<u32>(frames * 2352u);
    if (!write_wav_header(out, data_bytes)) {
        if (error != nullptr) *error = "cannot write WAV header: " + tmp;
        return false;
    }
    std::vector<u8> buffer(2352u * 128u);
    u64 done = 0;
    while (done < frames) {
        const u64 chunk = std::min<u64>(128u, frames - done);
        const std::size_t want = static_cast<std::size_t>(chunk * 2352u);
        if (!in.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(want)) ||
            static_cast<std::size_t>(in.gcount()) != want) {
            if (error != nullptr) *error = "short read in CD-DA track file (expected " + std::to_string(frames) + " frames)";
            out.close();
            std::error_code ec;
            std::filesystem::remove(fs::path_from_utf8(tmp), ec);
            return false;
        }
        // Red-book audio is big-endian signed 16-bit; WAV needs little-endian.
        for (std::size_t i = 0; i < want; i += 2) {
            const u8 a = buffer[i];
            buffer[i] = buffer[i + 1];
            buffer[i + 1] = a;
        }
        out.write(reinterpret_cast<const char*>(buffer.data()), static_cast<std::streamsize>(want));
        if (!out) {
            if (error != nullptr) *error = "write failed for WAV track: " + tmp;
            out.close();
            std::error_code ec;
            std::filesystem::remove(fs::path_from_utf8(tmp), ec);
            return false;
        }
        done += chunk;
        if (on_progress) on_progress(static_cast<double>(done) / static_cast<double>(frames), "");
    }
    out.close();
    if (!out) {
        if (error != nullptr) *error = "cannot close WAV track: " + tmp;
        return false;
    }
    if (!fs::replace_file(tmp, out_path, error)) return false;
    return true;
}

std::string log_tail(const std::string& path, std::size_t max_bytes) {
    std::string text;
    std::string ignored;
    if (!fs::read_text_file(path, text, &ignored)) return {};
    if (text.size() > max_bytes) text = text.substr(text.size() - max_bytes);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

}  // namespace

// ---------------------------------------------------------------------------
// Catalogue
// ---------------------------------------------------------------------------
const std::vector<Track>& catalog_tracks() {
    static const std::vector<Track> tracks = [] {
        std::vector<Track> main_tracks;
        // CD-DA songs on the disc: track 4 DAY DREAM (album 1), track 3
        // Blind Girl (album 53, bonus/unused), track 5 CATASTROPHE (album 52).
        main_tracks.push_back(make_cdda_track(4, 1));
        main_tracks.push_back(make_cdda_track(3, 53));
        main_tracks.push_back(make_cdda_track(5, 52));
        for (int entry = 0; entry < kBgmMainCount; ++entry) {
            // Official sources do not publish a per-entry title map for
            // BGM.ACX. Entries 0x00-0x31 follow the album order (tracks
            // 2-51), checked by order/duration and spot audio checks; entry
            // 0x32 (3:49) does not match any album track and stays
            // identifier-only/unconfirmed.
            const int album_track = entry + 2 <= 51 ? entry + 2 : 0;
            main_tracks.push_back(make_bgm_track(entry, true, album_track));
        }
        std::stable_sort(main_tracks.begin(), main_tracks.end(), [](const Track& a, const Track& b) {
            const int ka = a.album_track > 0 ? a.album_track : 1000 + a.source_index;
            const int kb = b.album_track > 0 ? b.album_track : 1000 + b.source_index;
            if (ka != kb) return ka < kb;
            if (a.kind != b.kind) return a.kind == TrackKind::BgmAdx;
            return a.source_index < b.source_index;
        });
        std::vector<Track> all;
        all.reserve(main_tracks.size() + 41);
        for (Track& track : main_tracks) all.push_back(std::move(track));
        for (int entry = kBgmMainCount; entry < 92; ++entry) {
            all.push_back(make_bgm_track(entry, false, 0));
        }
        return all;
    }();
    return tracks;
}

std::string music_directory(const std::string& data_dir) { return fs::resolve_path(data_dir, kMusicDirName); }

std::string format_time(double seconds) {
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return "0:00";
    const long long total = static_cast<long long>(seconds + 0.5);
    const long long h = total / 3600;
    const long long m = (total % 3600) / 60;
    const long long s = total % 60;
    char buffer[32];
    if (h > 0) {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld:%02lld", h, m, s);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld", m, s);
    }
    return buffer;
}

// ---------------------------------------------------------------------------
// Playlist state
// ---------------------------------------------------------------------------
const char* repeat_mode_id(RepeatMode mode) {
    switch (mode) {
        case RepeatMode::Off: return "off";
        case RepeatMode::All: return "all";
        case RepeatMode::One: return "one";
    }
    return "all";
}

bool parse_repeat_mode(const std::string& id, RepeatMode& out) {
    if (id == "off") {
        out = RepeatMode::Off;
        return true;
    }
    if (id == "all") {
        out = RepeatMode::All;
        return true;
    }
    if (id == "one") {
        out = RepeatMode::One;
        return true;
    }
    return false;
}

void PlaylistState::reset(int track_count, int seed) {
    count = track_count > 0 ? track_count : 0;
    current = count > 0 ? 0 : -1;
    order.resize(static_cast<std::size_t>(count));
    std::iota(order.begin(), order.end(), 0);
    cursor = current;
    (void)seed;
}

void PlaylistState::set_shuffle(bool on, int seed, int keep_current) {
    const int keep = keep_current == -2 ? current : keep_current;
    shuffle = on;
    order.resize(static_cast<std::size_t>(count));
    std::iota(order.begin(), order.end(), 0);
    if (shuffle && count > 1) {
        std::mt19937 rng(static_cast<std::mt19937::result_type>(seed != 0 ? seed : 1));
        std::shuffle(order.begin(), order.end(), rng);
        if (keep >= 0 && keep < count) {
            const auto it = std::find(order.begin(), order.end(), keep);
            if (it != order.end()) std::iter_swap(order.begin(), it);
        }
    }
    cursor = -1;
    for (int i = 0; i < count; ++i) {
        if (order[static_cast<std::size_t>(i)] == keep) {
            cursor = i;
            break;
        }
    }
    if (keep >= 0 && keep < count && cursor < 0) cursor = 0;
}

void PlaylistState::select(int index) {
    if (index < 0 || index >= count) return;
    current = index;
    for (int i = 0; i < count; ++i) {
        if (order[static_cast<std::size_t>(i)] == index) {
            cursor = i;
            return;
        }
    }
    cursor = order.size() == static_cast<std::size_t>(count) ? index : -1;
}

int PlaylistState::index_in_order(int position) const {
    if (position < 0 || position >= static_cast<int>(order.size())) return -1;
    return order[static_cast<std::size_t>(position)];
}

int PlaylistState::next_manual() const {
    if (count <= 0 || order.empty()) return -1;
    const int next_cursor = (cursor + 1) % count;
    return order[static_cast<std::size_t>(next_cursor)];
}

int PlaylistState::prev_manual() const {
    if (count <= 0 || order.empty()) return -1;
    const int prev_cursor = (cursor - 1 + count) % count;
    return order[static_cast<std::size_t>(prev_cursor)];
}

int PlaylistState::on_finished() const {
    if (count <= 0 || order.empty()) return -1;
    if (repeat == RepeatMode::One) return current;
    if (cursor + 1 < count) return order[static_cast<std::size_t>(cursor + 1)];
    if (repeat == RepeatMode::All) return order.front();
    return -1;
}

// ---------------------------------------------------------------------------
// ADX decoder
// ---------------------------------------------------------------------------
bool parse_adx_header(const u8* data, std::size_t size, AdxInfo& out) {
    out = AdxInfo{};
    if (data == nullptr || size < 24) return false;
    if (be16(data) != 0x8000) return false;
    const u32 offset = static_cast<u32>(be16(data + 2)) + 4u;
    if (offset < 24 || offset > size || offset < 6) return false;
    if (std::memcmp(data + offset - 6, "(c)CRI", 6) != 0) return false;
    if (data[4] != 3 || data[5] != 18 || data[6] != 4) return false;
    const int channels = data[7];
    if (channels < 1 || channels > 6) return false;
    const u32 rate = be32(data + 8);
    if (rate < 1000 || rate > 192000) return false;
    const u32 samples = be32(data + 12);
    if (samples == 0) return false;
    out.encoding = data[4];
    out.block_size = data[5];
    out.bit_depth = data[6];
    out.channels = channels;
    out.sample_rate = static_cast<int>(rate);
    out.cutoff = be16(data + 16);
    out.samples = samples;
    out.data_offset = offset;
    out.duration = static_cast<double>(samples) / static_cast<double>(rate);
    out.valid = true;
    return true;
}

bool AdxDecoder::open_file(const std::string& path, std::string* error) {
    std::vector<u8> bytes;
    std::string read_error;
    if (!fs::read_binary_file(path, bytes, &read_error)) {
        if (error != nullptr) *error = read_error;
        return false;
    }
    return open_memory(std::move(bytes), error);
}

bool AdxDecoder::open_memory(std::vector<u8> bytes, std::string* error) {
    info_ = AdxInfo{};
    data_.clear();
    if (!parse_adx_header(bytes.data(), bytes.size(), info_)) {
        if (error != nullptr) *error = "invalid CRI ADX header";
        return false;
    }
    const std::size_t data_bytes = bytes.size() - info_.data_offset;
    if (data_bytes < static_cast<std::size_t>(info_.block_size) * static_cast<std::size_t>(info_.channels)) {
        if (error != nullptr) *error = "ADX stream has no audio blocks";
        return false;
    }
    data_ = std::move(bytes);
    // LPC coefficients derived from the cutoff frequency (ADX fixed formula).
    const double pi = 3.14159265358979323846;
    const double a = std::sqrt(2.0) - std::cos(2.0 * pi * static_cast<double>(info_.cutoff) /
                                                 static_cast<double>(info_.sample_rate));
    const double b = std::sqrt(2.0) - 1.0;
    const double c = (a - std::sqrt((a + b) * (a - b))) / b;
    coeff0_ = static_cast<int>(std::lrintf(static_cast<float>(c * 2.0 * 4096.0)));
    coeff1_ = static_cast<int>(std::lrintf(static_cast<float>(-(c * c) * 4096.0)));
    s1_.assign(static_cast<std::size_t>(info_.channels), 0);
    s2_.assign(static_cast<std::size_t>(info_.channels), 0);
    reset_state();
    return true;
}

void AdxDecoder::reset_state() {
    std::fill(s1_.begin(), s1_.end(), 0);
    std::fill(s2_.begin(), s2_.end(), 0);
    block_pos_ = info_.data_offset;
    decoded_samples_ = 0;
}

void AdxDecoder::rewind() { reset_state(); }

bool AdxDecoder::decode_block(std::size_t block_offset, std::int16_t* out_frames, std::size_t& frames_out) {
    const std::size_t channels = static_cast<std::size_t>(info_.channels);
    const std::size_t block_bytes = static_cast<std::size_t>(info_.block_size) * channels;
    if (block_offset + block_bytes > data_.size()) return false;
    std::array<std::array<std::int16_t, 32>, 6> channel_samples{};
    for (std::size_t ch = 0; ch < channels; ++ch) {
        const u8* block = data_.data() + block_offset + ch * static_cast<std::size_t>(info_.block_size);
        const int scale = static_cast<std::int16_t>(be16(block));
        if (scale == 0 && block[2] == 0 && block[3] == 0 && s1_[ch] == 0 && s2_[ch] == 0) {
            // Silent first block: zero samples without changing state.
        }
        if ((be16(block) & 0x8000u) != 0) return false;  // EOF marker block
        int s1 = s1_[ch];
        int s2 = s2_[ch];
        for (int i = 0; i < 32; ++i) {
            const u8 byte = block[2 + i / 2];
            const int nibble = (i & 1) == 0 ? (byte >> 4) : (byte & 0x0F);
            const int delta = (nibble & 0x08) != 0 ? nibble - 16 : nibble;
            int s0 = delta * scale + ((coeff0_ * s1 + coeff1_ * s2) >> 12);
            if (s0 > 32767) s0 = 32767;
            else if (s0 < -32768) s0 = -32768;
            s2 = s1;
            s1 = s0;
            channel_samples[ch][static_cast<std::size_t>(i)] = static_cast<std::int16_t>(s1);
        }
        s1_[ch] = s1;
        s2_[ch] = s2;
    }
    const u32 remaining = info_.samples - decoded_samples_;
    const std::size_t count = std::min<std::size_t>(32, remaining);
    for (std::size_t i = 0; i < count; ++i) {
        if (channels == 1) {
            const std::int16_t sample = channel_samples[0][i];
            out_frames[i * 2 + 0] = sample;
            out_frames[i * 2 + 1] = sample;
        } else {
            out_frames[i * 2 + 0] = channel_samples[0][i];
            out_frames[i * 2 + 1] = channel_samples[1][i];
        }
    }
    frames_out = count;
    return true;
}

std::size_t AdxDecoder::decode(std::vector<std::int16_t>& out, std::size_t max_frames) {
    if (!info_.valid || max_frames == 0) return 0;
    const std::size_t channels = static_cast<std::size_t>(info_.channels);
    const std::size_t block_bytes = static_cast<std::size_t>(info_.block_size) * channels;
    const std::size_t start = out.size();
    out.resize(start + max_frames * 2);
    std::size_t produced = 0;
    std::array<std::int16_t, 64> temporary{};
    while (produced < max_frames && decoded_samples_ < info_.samples) {
        std::size_t block_frames = 0;
        if (!decode_block(block_pos_, temporary.data(), block_frames)) break;
        if (block_frames == 0) break;
        block_pos_ += block_bytes;
        const std::size_t take = std::min(block_frames, max_frames - produced);
        std::memcpy(out.data() + start + produced * 2, temporary.data(), take * 2 * sizeof(std::int16_t));
        produced += take;
        decoded_samples_ += static_cast<u32>(block_frames);
    }
    out.resize(start + produced * 2);
    return produced;
}

bool AdxDecoder::seek(double seconds) {
    if (!info_.valid) return false;
    if (seconds < 0.0) seconds = 0.0;
    const u64 target = static_cast<u64>(seconds * static_cast<double>(info_.sample_rate));
    rewind();
    if (target == 0) return true;
    std::vector<std::int16_t> discard;
    u64 produced = 0;
    while (produced < target && decoded_samples_ < info_.samples) {
        const std::size_t want = static_cast<std::size_t>(std::min<u64>(4096, target - produced));
        const std::size_t got = decode(discard, want);
        if (got == 0) break;
        produced += got;
        discard.clear();
    }
    return true;
}

void AdxDecoder::decode_all(std::vector<std::int16_t>& out) {
    out.clear();
    if (!info_.valid) return;
    out.reserve(static_cast<std::size_t>(info_.samples) * 2);
    while (decoded_samples_ < info_.samples) {
        const std::size_t got = decode(out, 8192);
        if (got == 0) break;
    }
}

// ---------------------------------------------------------------------------
// WAV header parser
// ---------------------------------------------------------------------------
bool parse_wav_header(std::ifstream& in, WavInfo& out) {
    out = WavInfo{};
    in.clear();
    in.seekg(0, std::ios::beg);
    char riff[12];
    if (!in.read(riff, 12)) return false;
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) return false;
    bool have_fmt = false;
    while (in) {
        char chunk[8];
        if (!in.read(chunk, 8)) break;
        const u32 size = le32(reinterpret_cast<const u8*>(chunk + 4));
        const std::streampos next = in.tellg() + static_cast<std::streamoff>(size + (size & 1u));
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            u8 fmt[16];
            if (size < 16 || !in.read(reinterpret_cast<char*>(fmt), 16)) return false;
            out.channels = le16(fmt + 2);
            out.sample_rate = static_cast<int>(le32(fmt + 4));
            out.bits = le16(fmt + 14);
            if (le16(fmt) != 1) return false;  // PCM only
            have_fmt = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            out.data_offset = static_cast<u64>(in.tellg());
            out.data_bytes = size;
            if (out.channels > 0 && out.sample_rate > 0 && out.bits == 16) {
                const u64 block = static_cast<u64>(out.channels * 2);
                out.frames = out.data_bytes / block;
                out.duration = static_cast<double>(out.frames) / static_cast<double>(out.sample_rate);
                out.valid = have_fmt;
            }
            return out.valid;
        }
        in.seekg(next, std::ios::beg);
    }
    return false;
}

// ---------------------------------------------------------------------------
// Manifest / library inspection
// ---------------------------------------------------------------------------
std::string source_from_disc_json(const std::string& data_dir) {
    const std::string path = join_path(data_dir, "disc.json");
    std::string text;
    if (!fs::read_text_file(path, text, nullptr)) return {};
    i18n::Json root;
    if (!i18n::parse_json(text, root, nullptr) || !root.is_object()) return {};
    const i18n::Json* source = root.find("source");
    if (source == nullptr || !source->is_string()) return {};
    return source->as_string();
}

Library inspect_library(const std::string& data_dir) {
    Library library;
    const std::string dir = music_directory(data_dir);
    const std::string manifest_path = join_path(dir, kManifestName);
    library.total_tracks = static_cast<int>(catalog_tracks().size());
    if (!fs::is_regular_file(manifest_path)) {
        library.error = "music library not extracted yet";
        return library;
    }
    std::string text;
    std::string read_error;
    if (!fs::read_text_file(manifest_path, text, &read_error)) {
        library.error = "cannot read music manifest: " + read_error;
        return library;
    }
    i18n::Json root;
    std::string parse_error;
    if (!i18n::parse_json(text, root, &parse_error) || !root.is_object()) {
        library.error = "invalid music manifest: " + parse_error;
        return library;
    }
    const i18n::Json* schema = root.find("schema");
    if (schema == nullptr || !schema->is_string() || schema->as_string().rfind("wach.music/", 0) != 0) {
        library.error = "unsupported music manifest schema";
        return library;
    }
    library.present = true;
    if (const i18n::Json* src = root.find("source"); src != nullptr && src->is_string()) library.source = src->as_string();
    const i18n::Json* tracks_json = root.find("tracks");
    if (tracks_json == nullptr || !tracks_json->is_array()) {
        library.error = "music manifest has no track list";
        return library;
    }
    auto get_string = [](const i18n::Json& object, const char* key, const char* fallback = "") {
        const i18n::Json* value = object.find(key);
        return (value != nullptr && value->is_string()) ? value->as_string() : std::string(fallback);
    };
    for (const i18n::Json& item : tracks_json->items()) {
        if (!item.is_object()) continue;
        Track track;
        track.id = get_string(item, "id");
        track.title = get_string(item, "title");
        track.title_ja = get_string(item, "title_ja");
        track.composer = get_string(item, "composer");
        track.credit_status = get_string(item, "credit_status");
        track.source_label = get_string(item, "source_label");
        track.file = get_string(item, "file");
        track.format = get_string(item, "format");
        if (const i18n::Json* value = item.find("source_index"); value != nullptr) {
            track.source_index = static_cast<int>(value->as_number());
        }
        if (const i18n::Json* value = item.find("album_track"); value != nullptr) {
            track.album_track = static_cast<int>(value->as_number());
        }
        if (const i18n::Json* value = item.find("bytes"); value != nullptr) {
            track.bytes = static_cast<u64>(value->as_number());
        }
        if (const i18n::Json* value = item.find("sample_rate"); value != nullptr) {
            track.sample_rate = static_cast<int>(value->as_number());
        }
        if (const i18n::Json* value = item.find("channels"); value != nullptr) {
            track.channels = static_cast<int>(value->as_number());
        }
        if (const i18n::Json* value = item.find("duration"); value != nullptr) {
            track.duration = value->as_number();
        }
        const std::string kind = get_string(item, "kind");
        track.kind = kind == "cdda_wav" ? TrackKind::CddaWav : TrackKind::BgmAdx;
        const std::string category = get_string(item, "category");
        track.category = category == "short_cue" ? TrackCategory::ShortCue : TrackCategory::Main;
        // Verify the file exists, is inside the music directory and has the recorded size.
        if (!track.file.empty() && track.bytes > 0 && track.file.find("..") == std::string::npos) {
            const std::string path = join_path(dir, track.file);
            bool ok = file_exists_with_size(path, track.bytes);
            if (ok && track.format == "wav") ok = wav_file_matches(path, track.bytes);
            track.available = ok;
        }
        if (track.available) ++library.valid_tracks;
        library.tracks.push_back(std::move(track));
    }
    library.total_tracks = static_cast<int>(library.tracks.size());
    library.usable = library.valid_tracks > 0;
    const bool marker = fs::is_regular_file(join_path(dir, kCompleteName));
    library.complete = marker && !library.tracks.empty() && library.valid_tracks == library.total_tracks;
    if (!library.complete) {
        if (!library.usable) {
            library.error = "music library has no verified track files";
        } else {
            library.error = "music library is incomplete (" + std::to_string(library.valid_tracks) + "/" +
                            std::to_string(library.total_tracks) + " tracks verified)";
        }
    }
    return library;
}

bool remove_library(const std::string& data_dir, std::string* error) {
    std::error_code ec;
    const std::string dir = music_directory(data_dir);
    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    if (ec) {
        if (error != nullptr) *error = ec.message();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Extraction
// ---------------------------------------------------------------------------
namespace {

struct ExtractionState {
    std::vector<Track> tracks;
    std::vector<std::string> warnings;
    std::string source;
    bool bgm_ok = false;
    bool cdda_ok = false;
    ProgressFn progress;
    LogFn log;
    void report(double fraction, const std::string& label) {
        if (progress) progress(std::clamp(fraction, 0.0, 1.0), label);
    }
    void note(const std::string& line) {
        if (log) log(line);
    }
};

void extract_bgm(const std::string& data_dir, const std::string& music_dir, const std::string& tracks_dir,
                 ExtractionState& state) {
    (void)tracks_dir;
    const std::string iso_path = join_path(data_dir, "track1.iso");
    if (!fs::is_regular_file(iso_path)) {
        state.warnings.push_back("cooked Track 1 image (track1.iso) is missing; BGM.ACX cannot be read");
        return;
    }
    DiscImage image;
    std::string error;
    if (!image.open(iso_path, &error)) {
        state.warnings.push_back("cannot open track1.iso: " + error);
        return;
    }
    std::vector<u8> acx;
    if (!image.iso_read_file("BGM.ACX", acx, &error)) {
        state.warnings.push_back("cannot read BGM.ACX from Track 1: " + error);
        return;
    }
    if (acx.size() < 16) {
        state.warnings.push_back("BGM.ACX is too small");
        return;
    }
    const u32 count = be32(acx.data() + 4);
    if (count != 92) {
        state.warnings.push_back("BGM.ACX has an unexpected entry count (" + std::to_string(count) + ")");
        return;
    }
    state.note("  BGM.ACX: CRI ADX container with " + std::to_string(count) + " entries");
    bool all_ok = true;
    for (Track& track : state.tracks) {
        if (track.kind != TrackKind::BgmAdx) continue;
        const int entry = track.source_index;
        if (entry < 0 || static_cast<u32>(entry) >= count) {
            all_ok = false;
            state.warnings.push_back("BGM entry out of range: " + std::to_string(entry));
            continue;
        }
        const std::size_t table_offset = 8u + static_cast<std::size_t>(entry) * 8u;
        if (table_offset + 8u > acx.size()) {
            all_ok = false;
            state.warnings.push_back("BGM table truncated at entry " + std::to_string(entry));
            continue;
        }
        const u32 offset = be32(acx.data() + table_offset);
        const u32 size = be32(acx.data() + table_offset + 4);
        if (static_cast<u64>(offset) + size > acx.size() || size < 24) {
            all_ok = false;
            state.warnings.push_back("BGM entry " + std::to_string(entry) + " lies outside BGM.ACX");
            continue;
        }
        AdxInfo info;
        if (!parse_adx_header(acx.data() + offset, size, info)) {
            all_ok = false;
            state.warnings.push_back("BGM entry " + std::to_string(entry) + " is not a valid ADX stream");
            continue;
        }
        track.bytes = size;
        track.sample_rate = info.sample_rate;
        track.channels = info.channels;
        track.duration = info.duration;
        track.format = "adx";
        const std::string out_path = join_path(music_dir, track.file);
        bool valid = file_exists_with_size(out_path, size);
        if (valid) {
            std::ifstream existing(fs::path_from_utf8(out_path), std::ios::binary);
            u8 head[32];
            if (!existing.read(reinterpret_cast<char*>(head), 32) || std::memcmp(head, acx.data() + offset, 32) != 0) {
                valid = false;
            }
        }
        if (!valid) {
            if (!fs::ensure_parent_directory(out_path, &error) ||
                !write_atomic(out_path, acx.data() + offset, size, &error)) {
                all_ok = false;
                state.warnings.push_back("cannot write " + track.file + ": " + error);
                continue;
            }
        }
        track.available = true;
        const double done = static_cast<double>(entry + 1) / static_cast<double>(kBgmMainCount + 41);
        state.report(done, "Extracting music from disc");
    }
    state.bgm_ok = all_ok;
    state.note("  BGM.ACX: extracted 51 main tracks and 41 short cues as CRI ADX (4-bit ADPCM)");
}

void preserve_existing_cdda(const std::string& music_dir, ExtractionState& state) {
    for (Track& track : state.tracks) {
        if (track.kind != TrackKind::CddaWav) continue;
        const std::string path = join_path(music_dir, track.file);
        std::ifstream in(fs::path_from_utf8(path), std::ios::binary);
        if (!in) continue;
        WavInfo info;
        if (!parse_wav_header(in, info) || info.channels != 2 || info.sample_rate != 44100 || info.bits != 16) continue;
        std::error_code ec;
        const auto size = std::filesystem::file_size(fs::path_from_utf8(path), ec);
        if (ec || size < 48) continue;
        track.bytes = static_cast<u64>(size);
        track.sample_rate = 44100;
        track.channels = 2;
        track.format = "wav";
        track.duration = info.duration;
        track.available = true;
        state.note("  CD-DA preservado do cache existente: " + track.file);
    }
}

void extract_cdda(const std::string& data_dir, const std::string& music_dir, const std::string& tracks_dir,
                  ExtractionState& state, bool& cdda_complete) {
    (void)tracks_dir;
    cdda_complete = false;
    auto finish_with_cache = [&](const std::string& warning) {
        preserve_existing_cdda(music_dir, state);
        cdda_complete = true;
        for (const Track& track : state.tracks) {
            if (track.kind == TrackKind::CddaWav && !track.available) cdda_complete = false;
        }
        if (!cdda_complete && !warning.empty()) state.warnings.push_back(warning);
        state.cdda_ok = cdda_complete;
    };
    std::string source = state.source;
    if (source.empty()) {
        finish_with_cache("no source disc path recorded; CD-DA tracks not extracted");
        return;
    }
    if (!fs::is_regular_file(source)) {
        finish_with_cache("original disc dump not found (" + source + "); CD-DA tracks not extracted");
        return;
    }
    std::string ext = fs::utf8_from_path(fs::path_from_utf8(source).extension());
    for (char& ch : ext) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    std::string cue_path = source;
    std::string chd_work;
    bool temp_chd = false;
    if (ext == ".CHD") {
        chd_work = join_path(join_path(data_dir, "work"), "music_chd");
        std::string chd_error;
        if (!chd_to_cue(source, chd_work, cue_path, &chd_error)) {
            finish_with_cache(chd_error);
            return;
        }
        temp_chd = true;
    } else if (ext != ".CUE") {
        finish_with_cache("source disc has no CUE/CD-DA tracks (pass a .cue or .chd dump): " + source);
        return;
    }
    struct Cleanup {
        bool active = false;
        std::string dir;
        ~Cleanup() {
            if (active) cleanup_temp_chd(dir);
        }
    } cleanup{temp_chd, chd_work};

    std::vector<CueTrack> cue_tracks;
    std::string error;
    if (!parse_cue(cue_path, cue_tracks, &error)) {
        finish_with_cache(error);
        return;
    }
    const std::filesystem::path cue_dir = fs::path_from_utf8(cue_path).parent_path();
    struct Resolved {
        int number = 0;
        std::string input_path;
        u64 start_frame = 0;
        u64 frames = 0;
    };
    std::vector<Resolved> audio_tracks;
    for (std::size_t i = 0; i < cue_tracks.size(); ++i) {
        const CueTrack& track = cue_tracks[i];
        if (!track.audio || !track.index01.present) continue;
        const std::string input_path = fs::utf8_from_path(cue_dir / fs::path_from_utf8(track.file));
        std::error_code ec;
        const auto size = std::filesystem::file_size(fs::path_from_utf8(input_path), ec);
        if (ec) {
            state.warnings.push_back("CD-DA track file missing: " + input_path);
            continue;
        }
        const u64 file_frames = static_cast<u64>(size) / 2352u;
        const u64 start = track.index01.frames;
        if (start >= file_frames) {
            state.warnings.push_back("CD-DA track " + std::to_string(track.number) + " starts past end of file");
            continue;
        }
        u64 end = file_frames;
        for (std::size_t j = i + 1; j < cue_tracks.size(); ++j) {
            if (cue_tracks[j].file == track.file) {
                end = cue_tracks[j].index00.present ? cue_tracks[j].index00.frames : cue_tracks[j].index01.frames;
                break;
            }
        }
        if (end <= start || end > file_frames) end = file_frames;
        if (end <= start) continue;
        // Track 2 on the Wachenröder discs is the "CD Warning message
        // (special)" audio track, not music. It is intentionally excluded.
        if (track.number == 2) {
            state.note("  CD-DA faixa 2 ignorada: CD Warning message (special) (aviso/voz, não é música)");
            continue;
        }
        audio_tracks.push_back(Resolved{track.number, input_path, start, end - start});
    }
    if (audio_tracks.empty()) {
        finish_with_cache("CUE sheet has no usable CD-DA music tracks");
        return;
    }
    int done_tracks = 0;
    for (Track& track : state.tracks) {
        if (track.kind != TrackKind::CddaWav) continue;
        const auto found = std::find_if(audio_tracks.begin(), audio_tracks.end(), [&](const Resolved& entry) {
            return entry.number == track.source_index;
        });
        if (found == audio_tracks.end()) {
            state.warnings.push_back("CD-DA faixa " + std::to_string(track.source_index) + " não encontrada no CUE");
            continue;
        }
        const u64 expected_bytes = 44u + found->frames * 2352u;
        std::string write_error;
        const std::string out_path = join_path(music_dir, track.file);
        const double base = static_cast<double>(done_tracks) / static_cast<double>(kCddaTrackCount);
        const ProgressFn sub = [&](double fraction, const std::string&) {
            state.report((base + fraction / kCddaTrackCount) * 0.99, "Extracting music from disc");
        };
        if (!extract_cdda_track(found->input_path, found->start_frame, found->frames, out_path, sub, &write_error)) {
            state.warnings.push_back("CD-DA faixa " + std::to_string(track.source_index) + ": " + write_error);
            ++done_tracks;
            continue;
        }
        track.bytes = expected_bytes;
        track.sample_rate = 44100;
        track.channels = 2;
        track.duration = static_cast<double>(found->frames) / 75.0;
        track.format = "wav";
        track.available = true;
        state.note("  CD-DA faixa " + std::to_string(track.source_index) + " -> " + track.file + " (" +
                   format_time(track.duration) + ")");
        ++done_tracks;
        state.report(static_cast<double>(done_tracks) / static_cast<double>(kCddaTrackCount) * 0.99,
                     "Extracting music from disc");
    }
    cdda_complete = true;
    for (const Track& track : state.tracks) {
        if (track.kind == TrackKind::CddaWav && !track.available) cdda_complete = false;
    }
    state.cdda_ok = cdda_complete;
}

}  // namespace

int extract(const std::string& data_dir, const std::string& disc, const Callbacks* callbacks) {
    ExtractionState state;
    state.tracks = catalog_tracks();
    if (callbacks != nullptr) {
        state.progress = callbacks->progress;
        state.log = callbacks->log;
    }
    const std::string dir = music_directory(data_dir);
    const std::string tracks_dir = join_path(dir, kTracksSubdir);
    std::string error;
    if (!fs::ensure_directory(dir, &error) || !fs::ensure_directory(tracks_dir, &error)) {
        if (state.log) state.log("error: " + error);
        return 2;
    }
    // Remove the completion marker first: it is only written again after every
    // track is verified, so an interrupted run is detected as incomplete.
    std::error_code ec;
    std::filesystem::remove(fs::path_from_utf8(join_path(dir, kCompleteName)), ec);

    state.source = !disc.empty() ? disc : source_from_disc_json(data_dir);
    state.report(0.0, "Extracting music from disc");
    state.note("music: extracting from " + (state.source.empty() ? std::string("(no disc source)") : state.source));
    extract_bgm(data_dir, dir, tracks_dir, state);
    state.report(0.35, "Extracting music from disc");
    bool cdda_complete = false;
    extract_cdda(data_dir, dir, tracks_dir, state, cdda_complete);
    state.report(0.99, "Extracting music from disc");

    // Integrity re-check: only files that exist with the expected size count.
    int valid = 0;
    for (Track& track : state.tracks) {
        bool ok = track.bytes > 0 && file_exists_with_size(join_path(dir, track.file), track.bytes);
        if (ok && track.format == "wav") ok = wav_file_matches(join_path(dir, track.file), track.bytes);
        track.available = ok;
        if (ok) ++valid;
    }
    const bool complete = valid == static_cast<int>(state.tracks.size()) && !state.tracks.empty();

    std::ostringstream meta;
    meta << "{\n";
    meta << "  \"schema\": \"wach.music/1\",\n";
    meta << "  \"complete\": " << (complete ? "true" : "false") << ",\n";
    meta << "  \"source\": \"" << json_escape(state.source) << "\",\n";
    meta << "  \"tracks_total\": " << state.tracks.size() << ",\n";
    meta << "  \"tracks_valid\": " << valid << ",\n";
    meta << "  \"formats\": {\n";
    meta << "    \"bgm\": \"CRI ADX (encoding 3, 18-byte blocks, 4-bit ADPCM, 32 samples/block) in BGM.ACX: 92 entries = 51 main BGM + 41 short cues\",\n";
    meta << "    \"cdda\": \"Red Book CD-DA audio (2,352-byte frames, big-endian S16 stereo 44.1 kHz), converted to WAV S16LE; music on tracks 3-5\",\n";
    meta << "    \"sequenced\": \"none - Wachenroder has no sequenced music format (no PSG/SCSP sequence files); BGM is streamed ADX\",\n";
    meta << "    \"excluded_voice\": \"VOICE.ACX (729 mono ADX entries) - character voices, not music\",\n";
    meta << "    \"excluded_effects\": \"SE_ALL1/2/3.BIN + SOUND.HED - sound effects and sound driver, not music\",\n";
    meta << "    \"excluded_cdda_track\": \"CD-DA faixa 2: CD Warning message (special) - warning/voice, not music; CD-DA faixa 1 is data\"\n";
    meta << "  },\n";
    meta << "  \"sources\": [\n";
    meta << "    \"https://vgmdb.net/album/4365 (WACHENRODER MJCA-00028 tracklist and per-track credit notes)\",\n";
    meta << "    \"https://vgmdb.net/product/9660 (game credits: Main Theme Ian McDonald; BGM Takayuki Negishi, Studio PJ Kennosuke Suemura, T's MUSIC Satoshi Miyashita/CHAMY)\",\n";
    meta << "    \"https://segaretro.org/Wachenroder/Technical_information (track list: CD Warning message, Blind Girl, DAY DREAM, CATASTOROPHE; per-track composer Ian McDonald)\",\n";
    meta << "    \"https://en.wikipedia.org/wiki/Wachenroder (composers Ian McDonald, Satoshi Miyashita, Takayuki Negishi)\",\n";
    meta << "    \"https://www.zophar.net/music/sega-saturn-ssf/wachenroeder and https://downloads.khinsider.com/game-soundtracks/album/wachenroeder-1998-saturn-gamerip (identifier-only gamerip BGM_xx / GS-9183_03-05, used only for spot audio/index checks)\"\n";
    meta << "  ],\n";
    meta << "  \"pending\": [\n";
    meta << "    \"Official sources publish no per-entry title/composer map for the 51 BGM.ACX main streams. Album titles MJCA-00028 #2-#51 are associated with entries BGM 0x00-0x31 by order/duration and spot audio checks (the opening entries match album durations within about two seconds; later game streams are differently edited loops). This is an OST correspondence, not an officially published per-stream mapping.\",\n";
    meta << "    \"Per-track composer split among Takayuki Negishi, Kennosuke Suemura (Studio PJ), Satoshi Miyashita and CHAMY (T\'s MUSIC) is not published; BGM entries use the official collective BGM credit.\",\n";
    meta << "    \"BGM 0x32 (3:49) matches no album track duration and its audio differs from the CD-DA CATASTROPHE, so it is kept identifier-only with title and credit unconfirmed.\",\n";
    meta << "    \"BGM 0x02 Main Title uses the album title mapped by order/duration; the main theme credit comes from the game credits. Album track 13 Raw Dream is an arrangement of J. S. Bach\'s Prelude No. 1 in C major, BWV 846; the official credits do not name the arranger.\",\n";
    meta << "    \"CD-DA tracks 3-5 are confirmed by the Sega Retro game-disc track list (Blind Girl 3:51, DAY DREAM 2:42, CATASTOROPHE 2:36, composed by Ian McDonald); extracted durations are 3:49, 2:40 and 2:36. Album versions of these and other tracks have different lengths/edits.\",\n";
    meta << "    \"The 41 short cues (BGM 0x33-0x5B) have no title or credit in the official album; they keep identifier-only titles and unconfirmed status.\",\n";
    meta << "    \"CD-DA track 2 is the CD Warning message (special), excluded as non-music.\",\n";
    meta << "    \"Album track 54 Edvard\'s Song of Praise is a bonus/unused track with no matching stream or CD-DA track on the disc and is therefore not in the playlist.\"\n";
    meta << "  ],\n";
    meta << "  \"tracks\": [\n";
    for (std::size_t i = 0; i < state.tracks.size(); ++i) {
        const Track& track = state.tracks[i];
        meta << "    {\n";
        meta << "      \"id\": \"" << json_escape(track.id) << "\",\n";
        meta << "      \"kind\": \"" << (track.kind == TrackKind::CddaWav ? "cdda_wav" : "bgm_adx") << "\",\n";
        meta << "      \"category\": \"" << (track.category == TrackCategory::ShortCue ? "short_cue" : "main") << "\",\n";
        meta << "      \"source_index\": " << track.source_index << ",\n";
        meta << "      \"album_track\": " << track.album_track << ",\n";
        meta << "      \"file\": \"" << json_escape(track.file) << "\",\n";
        meta << "      \"format\": \"" << json_escape(track.format) << "\",\n";
        meta << "      \"bytes\": " << track.bytes << ",\n";
        meta << "      \"sample_rate\": " << track.sample_rate << ",\n";
        meta << "      \"channels\": " << track.channels << ",\n";
        meta << "      \"duration\": " << std::fixed << std::setprecision(3) << track.duration << std::defaultfloat << ",\n";
        meta << "      \"title\": \"" << json_escape(track.title) << "\",\n";
        meta << "      \"title_ja\": \"" << json_escape(track.title_ja) << "\",\n";
        meta << "      \"composer\": \"" << json_escape(track.composer) << "\",\n";
        meta << "      \"credit_status\": \"" << json_escape(track.credit_status) << "\",\n";
        meta << "      \"source_label\": \"" << json_escape(track.source_label) << "\",\n";
        meta << "      \"available\": " << (track.available ? "true" : "false") << "\n";
        meta << "    }" << (i + 1 == state.tracks.size() ? "\n" : ",\n");
    }
    meta << "  ]\n";
    meta << "}\n";

    const std::string manifest_text = meta.str();
    if (!write_atomic(join_path(dir, kManifestName), manifest_text.data(), manifest_text.size(), &error)) {
        if (state.log) state.log("error: cannot write music manifest: " + error);
        return 2;
    }
    if (complete) {
        const std::string marker = "WachenroederRecomp music library\nschema wach.music/1\ntracks " +
                                   std::to_string(state.tracks.size()) + "\nsource " + state.source + "\n";
        if (!write_atomic(join_path(dir, kCompleteName), marker.data(), marker.size(), &error)) {
            if (state.log) state.log("error: cannot write music complete marker: " + error);
            return 2;
        }
    }
    for (const std::string& warning : state.warnings) state.note("  warning: " + warning);
    if (!state.warnings.empty() && state.log) {
        for (const std::string& warning : state.warnings) state.log("music warning: " + warning);
    }
    state.report(1.0, "Music ready");
    if (state.log) {
        state.log("music: " + std::to_string(valid) + "/" + std::to_string(state.tracks.size()) +
                  " track files valid" + (complete ? " (complete)" : " (incomplete, will be repaired on next extract)"));
    }
    return complete ? 0 : 2;
}

}  // namespace wach::app::music
