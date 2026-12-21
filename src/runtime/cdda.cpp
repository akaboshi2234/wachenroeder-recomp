#include "runtime/cdda.hpp"
#include <filesystem>
#include <sstream>
#include <iomanip>
#include <algorithm>

#include "platform/fs.hpp"

namespace wach {

Cdda::Cdda() = default;

void Cdda::reset() {
    stop();
    files_.fill({});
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

bool Cdda::play(u8 track_number, bool loop, u32 offset, u32 length) {
    for (const CddaTrack& track : tracks_) {
        if (track.number == track_number && offset < track.frames && track_number < files_.size()) {
            stop();
            if (!files_[track_number].empty()) {
                stream_.open(fs::path_from_utf8(files_[track_number]), std::ios::binary);
                if (!stream_) return false;
            }
            playing_ = true;
            loop_ = loop;
            current_track_ = track_number;
            begin_ = position_ = offset;
            end_ = length ? offset + std::min(track.frames - offset, length) : track.frames;
            return true;
        }
    }
    return false;
}

void Cdda::stop() {
    if (stream_.is_open()) stream_.close();
    buffered_ = false;
    sample_ = 0;
    playing_ = false;
    loop_ = false;
    current_track_ = 0;
    position_ = 0;
}

bool Cdda::advance(u32 frames) {
    if (!playing_) return false;
    buffered_ = false;
    if (frames < end_ - position_) position_ += frames;
    else if (loop_) position_ = begin_ + (frames - (end_ - position_)) % (end_ - begin_);
    else stop();
    return playing_;
}

void Cdda::open_cue(const std::string& path, u32 lba) {
    reset();
    const std::filesystem::path cue = fs::path_from_utf8(path);
    if (cue.extension() != ".cue" && cue.extension() != ".CUE") return;
    std::ifstream input(cue);
    std::string line, file, mode;
    u32 number = 0;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::string key;
        row >> key;
        if (key == "FILE") row >> std::quoted(file);
        if (key == "TRACK") row >> number >> mode;
        if (key != "INDEX" || mode != "AUDIO") continue;
        u32 index, m, s, f;
        char a, b;
        if (!(row >> index >> m >> a >> s >> b >> f) || index != 1) continue;
        if (number != tracks_.size() + 2 || number > 99 || a != ':' || b != ':' || m > 99 || s >= 60 || f >= 75) return;
        const auto bin = cue.parent_path() / fs::path_from_utf8(file);
        std::error_code ec;
        const auto bytes = std::filesystem::file_size(bin, ec);
        const u32 gap = (m * 60 + s) * 75 + f;
        if (ec || bytes % 2352 || bytes / 2352 <= gap || bytes / 2352 > 450000) return;
        const auto total = static_cast<u32>(bytes / 2352);
        files_[number] = fs::utf8_from_path(bin);
        tracks_.push_back({static_cast<u8>(number), lba + gap, total - gap, gap});
        lba += total;
    }
}

void Cdda::render(std::span<std::int16_t> out, u32 rate, u32 channels) {
    std::fill(out.begin(), out.end(), std::int16_t{0});
    if (!playing_ || !rate || (channels != 1 && channels != 2)) return;
    u32 gap = 0;
    for (const auto& t : tracks_) if (t.number == current_track_) gap = t.pregap;
    for (std::size_t i = 0; playing_ && i + channels <= out.size(); i += channels) {
        if (!buffered_ && stream_.is_open()) {
            stream_.seekg(static_cast<std::streamoff>(gap + position_) * 2352);
            if (!stream_.read(reinterpret_cast<char*>(sector_.data()), 2352)) { stop(); return; }
            buffered_ = true;
        }
        if (buffered_) {
            auto read = [&](u32 j) { return static_cast<std::int16_t>(sector_[j] | (sector_[j+1] << 8)); };
            const u32 j = static_cast<u32>(sample_) * 4;
            if (channels == 1) out[i] = static_cast<std::int16_t>((read(j) + read(j+2)) / 2);
            else { out[i] = read(j); out[i+1] = read(j+2); }
        }
        sample_ += 44100.0 / rate;
        while (sample_ >= 588) { sample_ -= 588; advance(1); }
    }
}

}  // namespace wach
