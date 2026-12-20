// disc_image.hpp - in-process disc image access for the Saturn CD block.
//
// Supports a cooked 2,048-byte/sector track-1 image produced by the launcher
// from the user's own dump (.iso) and user-supplied CUE/BIN dumps directly
// (MODE1/2352 or MODE2/2352 data track 1). CHD files are converted to a local
// cooked image by tools/recomp/launcher.py; no game data ships with this
// project. Also contains a small ISO9660 reader for the flat root directory
// Saturn discs use (boot executable lookup and IP.BIN facts).
#pragma once

#include <cstdint>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "runtime/cd_block.hpp"
#include "runtime/types.hpp"

namespace wach {

class DiscImage final : public DiscAccess {
public:
    enum class Format : u8 {
        Cooked2048,  // 2,048-byte user sectors (.iso cooked image)
        Mode1Raw2352,  // raw 2,352-byte sectors, user data at +16
        Mode2Raw2352,  // raw 2,352-byte sectors, user data at +24 (Form 1)
    };

    struct IsoEntry {
        std::string name;  // raw ISO identifier, e.g. "0;1" or "EVTTK01.PAC;1"
        u32 lba = 0;
        u32 size = 0;
        bool is_dir = false;
    };

    DiscImage() = default;
    ~DiscImage() override;
    DiscImage(const DiscImage&) = delete;
    DiscImage& operator=(const DiscImage&) = delete;

    // Opens a disc image: ".iso" (cooked 2,048) or ".cue" (track 1 BIN/CUE).
    // Returns false and fills *error on unsupported formats or IO errors.
    bool open(const std::string& path, std::string* error = nullptr);
    void close();
    bool is_open() const { return sectors_ != 0 && file_.is_open(); }
    const std::string& path() const { return path_; }
    Format format() const { return format_; }

    // DiscAccess (2,048-byte user sectors of the data track).
    u32 sector_count() const override { return sectors_; }
    bool read_user_sector(u32 lba, std::span<u8> out_2048) override;

    // Reads raw track-1 data (2,048 user bytes) with validation.
    bool read_user_sector_to(u32 lba, u8* out_2048);

    // ISO9660 helpers ------------------------------------------------------
    // Reads sector 16 (PVD) and the root directory; returns false if the
    // image is not ISO9660.
    bool iso_probe(std::string* error = nullptr);
    const std::vector<IsoEntry>& iso_root() const { return root_; }
    // Finds a root entry by name, ignoring case and the ";1" version suffix.
    const IsoEntry* iso_find(const std::string& name) const;
    // Reads a whole file from the ISO into *out (bounds-checked against the
    // data track; audio-area placeholder records are rejected).
    bool iso_read_file(const std::string& name, std::vector<u8>& out, std::string* error = nullptr);

private:
    bool parse_cue_track1(const std::string& cue_path, std::string& bin_path, std::string& mode,
                          u64& index01_frames, std::string& error);

    std::string path_;
    Format format_ = Format::Cooked2048;
    mutable std::ifstream file_;
    u64 data_offset_ = 0;  // byte offset of LBA 0 in the track file
    u32 sectors_ = 0;
    bool iso_probed_ = false;
    std::vector<IsoEntry> root_;
};

}  // namespace wach
