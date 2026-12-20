#include "runtime/disc_image.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <sstream>

#include "platform/fs.hpp"

namespace wach {

namespace {

std::string trim(std::string text) {
    const auto not_space = [](unsigned char ch) { return std::isspace(ch) == 0; };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), not_space));
    text.erase(std::find_if(text.rbegin(), text.rend(), not_space).base(), text.end());
    return text;
}

std::string upper(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return text;
}

// Normalises an ISO9660 file identifier for comparison: upper-case, without a
// trailing ";<version>" suffix.
std::string normalize_iso_name(const std::string& name) {
    std::string out = upper(name);
    const std::size_t semicolon = out.find(';');
    if (semicolon != std::string::npos) {
        out.erase(semicolon);
    }
    return out;
}

u32 le32(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}

}  // namespace

DiscImage::~DiscImage() { close(); }

void DiscImage::close() {
    if (file_.is_open()) {
        file_.close();
    }
    file_.clear();
    sectors_ = 0;
    root_.clear();
    iso_probed_ = false;
    path_.clear();
}

bool DiscImage::parse_cue_track1(const std::string& cue_path, std::string& bin_path, std::string& mode,
                                  u64& index01_frames, u64& track_frames, std::string& error) {
    track_frames = 0;
    std::ifstream cue(fs::path_from_utf8(cue_path));
    if (!cue) {
        error = "cannot open CUE sheet: " + cue_path;
        return false;
    }
    const std::filesystem::path cue_dir = fs::path_from_utf8(cue_path).parent_path();
    struct CueTrack {
        int number = 0;
        std::string file;
        std::string mode;
        bool has_index00 = false;
        u64 index00 = 0;
        bool has_index01 = false;
        u64 index01 = 0;
    };
    std::vector<CueTrack> tracks;
    std::string current_file;
    std::string line;
    while (std::getline(cue, line)) {
        // Strip a UTF-8 BOM on the first line if present.
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        line = trim(line);
        if (line.empty() || line[0] == ';') {
            continue;
        }
        std::istringstream iss(line);
        std::string keyword;
        iss >> keyword;
        keyword = upper(keyword);
        if (keyword == "FILE") {
            // FILE "name" BINARY  (name may be quoted or unquoted)
            const std::size_t first_quote = line.find('"');
            if (first_quote != std::string::npos) {
                const std::size_t last_quote = line.find('"', first_quote + 1);
                if (last_quote == std::string::npos) {
                    error = "malformed FILE line in CUE sheet: " + line;
                    return false;
                }
                current_file = line.substr(first_quote + 1, last_quote - first_quote - 1);
            } else {
                std::istringstream file_stream(line.substr(keyword.size()));
                file_stream >> current_file;
            }
        } else if (keyword == "TRACK") {
            int number = 0;
            std::string track_mode;
            iss >> number >> track_mode;
            CueTrack track;
            track.number = number;
            track.file = current_file;
            track.mode = upper(track_mode);
            tracks.push_back(track);
        } else if (keyword == "INDEX" && !tracks.empty()) {
            int index = 0;
            std::string mmssff;
            iss >> index >> mmssff;
            int mm = 0, ss = 0, ff = 0;
            char colon1 = 0, colon2 = 0;
            std::istringstream time_stream(mmssff);
            if (!(time_stream >> mm >> colon1 >> ss >> colon2 >> ff) || colon1 != ':' || colon2 != ':' || mm < 0 ||
                ss < 0 || ff < 0) {
                error = "malformed INDEX time in CUE sheet: " + line;
                return false;
            }
            const u64 frames = static_cast<u64>(mm) * 60u * 75u + static_cast<u64>(ss) * 75u + static_cast<u64>(ff);
            if (index == 0) {
                tracks.back().has_index00 = true;
                tracks.back().index00 = frames;
            } else if (index == 1) {
                tracks.back().has_index01 = true;
                tracks.back().index01 = frames;
            }
        }
    }
    for (const CueTrack& track : tracks) {
        if (track.number == 1) {
            if (!track.has_index01 || track.file.empty()) {
                error = "CUE sheet has no track 1 with FILE/INDEX 01: " + cue_path;
                return false;
            }
            bin_path = track.file;
            mode = track.mode;
            index01_frames = track.index01;
            const u64 start = track.has_index00 ? track.index00 : track.index01;
            u64 end = 0;
            for (const CueTrack& other : tracks) {
                if (other.number == track.number || other.file != track.file) {
                    continue;
                }
                const u64 other_start = other.has_index00 ? other.index00 : other.index01;
                if (other_start > start && (end == 0 || other_start < end)) {
                    end = other_start;
                }
            }
            if (end > start) {
                track_frames = end - start;
            }
            break;
        }
    }
    if (bin_path.empty()) {
        error = "CUE sheet has no track 1 with FILE/INDEX 01: " + cue_path;
        return false;
    }
    if (!bin_path.empty() && bin_path[0] != '/' && bin_path[0] != '\\' && !(bin_path.size() > 1 && bin_path[1] == ':')) {
        bin_path = fs::utf8_from_path(cue_dir / fs::path_from_utf8(bin_path));
    }
    return true;
}

bool DiscImage::open(const std::string& path, std::string* error_out) {
    close();
    std::string error;
    path_ = path;
    const std::string ext = upper(fs::utf8_from_path(fs::path_from_utf8(path).extension()));
    std::string data_path = path;
    u64 index01 = 0;
    u64 cue_track_frames = 0;
    std::string cue_mode;

    if (ext == ".CUE") {
        if (!parse_cue_track1(path, data_path, cue_mode, index01, cue_track_frames, error)) {
            // Also accept cooked images mistakenly supplied via CUE.
            if (error_out != nullptr) {
                *error_out = error;
            }
            return false;
        }
        if (cue_mode == "MODE1/2048") {
            format_ = Format::Cooked2048;
        } else if (cue_mode == "MODE1/2352") {
            format_ = Format::Mode1Raw2352;
        } else if (cue_mode == "MODE2/2352") {
            format_ = Format::Mode2Raw2352;
        } else {
            if (error_out != nullptr) {
                *error_out = "unsupported data track mode '" + cue_mode + "' in " + path +
                             " (supported: MODE1/2352, MODE1/2048, MODE2/2352)";
            }
            return false;
        }
    } else if (ext == ".ISO" || ext == ".IMG") {
        format_ = Format::Cooked2048;
    } else if (ext == ".BIN") {
        // Bare track-1 dump: detect MODE1/2352 raw sectors (12-byte sync
        // pattern, or IP.BIN at LBA 16 user data offset 16) vs cooked 2048.
        std::ifstream probe(fs::path_from_utf8(path), std::ios::binary);
        auto read_at = [&probe](std::streamoff offset, char* out, std::streamsize size) {
            probe.clear();
            probe.seekg(offset, std::ios::beg);
            return probe.read(out, size).gcount() == size;
        };
        static constexpr char kSync[12] = {0, (char)0xFF, (char)0xFF, (char)0xFF, (char)0xFF, (char)0xFF,
                                           (char)0xFF, (char)0xFF, (char)0xFF, (char)0xFF, (char)0xFF, 0};
        char head[12] = {};
        char ip_raw[16] = {};
        char ip_cooked[16] = {};
        const bool has_sync = read_at(0, head, 12) && std::memcmp(head, kSync, 12) == 0;
        const bool raw_ip = read_at(16LL * 2352LL + 16LL, ip_raw, 16) && std::memcmp(ip_raw, "SEGA SEGASATURN", 15) == 0;
        const bool cooked_ip =
            read_at(16LL * 2048LL, ip_cooked, 16) && std::memcmp(ip_cooked, "SEGA SEGASATURN", 15) == 0;
        if (has_sync || raw_ip) {
            format_ = Format::Mode1Raw2352;
        } else if (cooked_ip) {
            format_ = Format::Cooked2048;
        } else {
            if (error_out != nullptr) {
                *error_out = "unrecognised .bin disc layout (expected a MODE1/2352 track 1 dump or a cooked 2048 image): " +
                             path;
            }
            return false;
        }
    } else if (ext == ".CHD") {
        if (error_out != nullptr) {
            *error_out = "CHD files are converted by the launcher into a local cooked track image; "
                         "pass the generated .iso or run tools/recomp/launcher.py with --disc <file.chd>";
        }
        return false;
    } else {
        if (error_out != nullptr) {
            *error_out = "unsupported disc image extension '" + ext + "' (expected .iso or .cue)";
        }
        return false;
    }

    file_.open(fs::path_from_utf8(data_path), std::ios::binary);
    if (!file_) {
        if (error_out != nullptr) {
            *error_out = "cannot open track image: " + data_path;
        }
        return false;
    }
    file_.seekg(0, std::ios::end);
    const std::streamoff file_size = file_.tellg();
    if (file_size < 0) {
        if (error_out != nullptr) {
            *error_out = "cannot determine size of track image: " + data_path;
        }
        file_.close();
        return false;
    }
    const u64 logical_size = static_cast<u64>(file_size);
    u64 sector_bytes = 2048;
    data_offset_ = 0;
    switch (format_) {
        case Format::Cooked2048:
            sector_bytes = 2048;
            data_offset_ = index01 * 2048u;
            break;
        case Format::Mode1Raw2352:
            sector_bytes = 2352;
            data_offset_ = index01 * 2352u + 16u;
            break;
        case Format::Mode2Raw2352:
            sector_bytes = 2352;
            data_offset_ = index01 * 2352u + 24u;
            break;
    }
    const u64 track_start = index01 * sector_bytes;
    if (logical_size < track_start + (format_ == Format::Cooked2048 ? 0u : 16u)) {
        if (error_out != nullptr) {
            *error_out = "track image is smaller than its INDEX 01 offset: " + data_path;
        }
        file_.close();
        return false;
    }
    // Count complete sectors from the start of the track (user data starts at
    // +16/+24 inside each raw sector, so the last sector is still complete).
    // For CUE sheets the data track ends at the next track in the same file
    // (single-BIN dumps contain CD-DA tracks after Track 1).
    const u64 track_bytes = logical_size - track_start;
    sectors_ = static_cast<u32>(track_bytes / sector_bytes);
    if (cue_track_frames > 0 && cue_track_frames < sectors_) {
        sectors_ = static_cast<u32>(cue_track_frames);
    }
    if (sectors_ == 0) {
        if (error_out != nullptr) {
            *error_out = "track image contains no complete sectors: " + data_path;
        }
        file_.close();
        return false;
    }
    file_.clear();
    return true;
}

bool DiscImage::read_user_sector_to(u32 lba, u8* out_2048) {
    if (!file_.is_open() || lba >= sectors_ || out_2048 == nullptr) {
        return false;
    }
    u64 offset = 0;
    switch (format_) {
        case Format::Cooked2048: offset = data_offset_ + static_cast<u64>(lba) * 2048u; break;
        case Format::Mode1Raw2352:
        case Format::Mode2Raw2352:
            offset = data_offset_ + static_cast<u64>(lba) * 2352u;
            break;
    }
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!file_) {
        return false;
    }
    file_.read(reinterpret_cast<char*>(out_2048), 2048);
    return file_.gcount() == 2048;
}

bool DiscImage::read_user_sector(u32 lba, std::span<u8> out_2048) {
    if (out_2048.size() < 2048) {
        return false;
    }
    return read_user_sector_to(lba, out_2048.data());
}

bool DiscImage::iso_probe(std::string* error_out) {
    if (iso_probed_) {
        return true;
    }
    root_.clear();
    std::vector<u8> sector(2048, 0);
    if (!read_user_sector_to(16, sector.data())) {
        if (error_out != nullptr) {
            *error_out = "cannot read ISO9660 primary volume descriptor at sector 16";
        }
        return false;
    }
    if (std::memcmp(sector.data() + 1, "CD001", 5) != 0 || sector[0] != 1) {
        if (error_out != nullptr) {
            *error_out = "disc is not ISO9660 (missing CD001 primary volume descriptor)";
        }
        return false;
    }
    // Root directory record lives at offset 156 of the PVD.
    const u8* root_record = sector.data() + 156;
    const u32 root_lba = le32(root_record + 2);
    const u32 root_size = le32(root_record + 10);
    if (root_size == 0 || static_cast<u64>(root_lba) + (root_size + 2047u) / 2048u > sectors_) {
        if (error_out != nullptr) {
            *error_out = "ISO9660 root directory record is out of range";
        }
        return false;
    }
    std::vector<u8> dir(2048, 0);
    u32 consumed = 0;
    while (consumed < root_size) {
        if (!read_user_sector_to(root_lba + consumed / 2048u, dir.data())) {
            if (error_out != nullptr) {
                *error_out = "cannot read ISO9660 root directory sector";
            }
            return false;
        }
        const u32 sector_base = consumed;
        u32 offset = 0;
        while (offset < 2048 && sector_base + offset < root_size) {
            const u8 length = dir[offset];
            if (length == 0) {
                break;  // rest of this sector is padding
            }
            if (length < 34 || offset + length > 2048) {
                break;  // malformed record: stop scanning this sector
            }
            const u8* rec = dir.data() + offset;
            const u32 extent = le32(rec + 2);
            const u32 data_size = le32(rec + 10);
            const u8 flags = rec[25];
            const u8 name_len = rec[32];
            std::string name(reinterpret_cast<const char*>(rec + 33), name_len);
            if (name.size() == 1 && (name[0] == '\0' || name[0] == '\x01')) {
                // "." / ".." entries: skip
            } else {
                IsoEntry entry;
                entry.name = name;
                entry.lba = extent;
                entry.size = data_size;
                entry.is_dir = (flags & 0x02u) != 0;
                root_.push_back(std::move(entry));
            }
            offset += length;
        }
        consumed += 2048;
    }
    iso_probed_ = true;
    return true;
}

const DiscImage::IsoEntry* DiscImage::iso_find(const std::string& name) const {
    const std::string wanted = normalize_iso_name(name);
    for (const IsoEntry& entry : root_) {
        if (entry.is_dir) {
            continue;
        }
        if (normalize_iso_name(entry.name) == wanted) {
            return &entry;
        }
    }
    return nullptr;
}

bool DiscImage::iso_read_file(const std::string& name, std::vector<u8>& out, std::string* error_out) {
    if (!iso_probed_ && !iso_probe(error_out)) {
        return false;
    }
    const IsoEntry* entry = iso_find(name);
    if (entry == nullptr) {
        if (error_out != nullptr) {
            *error_out = "file not found in ISO9660 root directory: " + name;
        }
        return false;
    }
    if (entry->size == 0) {
        out.clear();
        return true;
    }
    const u64 end_sector = static_cast<u64>(entry->lba) + (static_cast<u64>(entry->size) + 2047u) / 2048u;
    if (end_sector > sectors_) {
        if (error_out != nullptr) {
            *error_out = "file '" + name + "' points outside the data track (audio-area placeholder?)";
        }
        return false;
    }
    out.resize(entry->size);
    std::vector<u8> sector(2048, 0);
    u32 written = 0;
    u32 lba = entry->lba;
    while (written < entry->size) {
        if (!read_user_sector_to(lba, sector.data())) {
            if (error_out != nullptr) {
                *error_out = "I/O error while reading '" + name + "'";
            }
            out.clear();
            return false;
        }
        const u32 take = std::min<u32>(2048, entry->size - written);
        std::memcpy(out.data() + written, sector.data(), take);
        written += take;
        ++lba;
    }
    return true;
}

}  // namespace wach
