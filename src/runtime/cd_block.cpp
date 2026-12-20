#include "runtime/cd_block.hpp"

#include <algorithm>
#include <cstring>

namespace wach {

namespace {

constexpr u32 kRegHirq = 0x90008u;
constexpr u32 kRegHirqMask = 0x9000Cu;
constexpr u32 kRegCr1 = 0x90018u;
constexpr u32 kRegCr2 = 0x9001Cu;
constexpr u32 kRegCr3 = 0x90020u;
constexpr u32 kRegCr4 = 0x90024u;
constexpr u32 kRegMpegRgb = 0x90028u;
constexpr u32 kPortInfo = 0x98000u;
constexpr u32 kPortData = 0x18000u;

// Status (CR1 high byte).
constexpr u8 kStatBusy [[maybe_unused]] = 0x00;
constexpr u8 kStatPause = 0x01;
constexpr u8 kStatPlay = 0x03;
constexpr u8 kStatOpen = 0x06;
constexpr u8 kStatNoDisc = 0x07;
constexpr u8 kStatPeri = 0x20;
constexpr u8 kStatReject = 0xFF;

// HIRQ bits.
constexpr u16 kHirqCmok = 0x0001;
constexpr u16 kHirqDrdy = 0x0002;
constexpr u16 kHirqCsct = 0x0004;
constexpr u16 kHirqBful = 0x0008;
constexpr u16 kHirqPend = 0x0010;
constexpr u16 kHirqDchg = 0x0020;
constexpr u16 kHirqEsel = 0x0040;
constexpr u16 kHirqEhst = 0x0080;
constexpr u16 kHirqEcpy [[maybe_unused]] = 0x0100;
constexpr u16 kHirqEfls = 0x0200;
constexpr u16 kHirqScdq = 0x0400;

constexpr u32 kFadOffset = 150u;

template <typename T>
T load_be(const u8* p) {
    T value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        value = static_cast<T>((value << 8) | p[i]);
    }
    return value;
}

}  // namespace

CdBlock::CdBlock() { reset(); }

void CdBlock::reset() {
    hirq_ = 0xFFFF;
    hirqmask_ = 0xFFFF;
    cr1_ = 0x0043;
    cr2_ = 0x4442;
    cr3_ = 0x4C4F;
    cr4_ = 0x434B;
    mpegrgb_ = 0;
    status_ = kStatPause;
    options_ = 0;
    repcnt_ = 0;
    ctrladdr_ = 0x41;
    track_ = 1;
    index_ = 1;
    fad_ = kFadOffset;

    play_fad_ = 0xFFFFFFFFu;
    play_end_fad_ = 0xFFFFFFFFu;
    max_repeat_ = 0;
    get_sector_size_ = 2048;
    put_sector_size_ = 2048;
    calc_size_ = 0;
    disk_changed_ = false;
    buffer_full_ = false;
    one_sector_stored_ = false;
    block_free_space_ = kMaxBlocks;
    play_type_ = 0;
    last_buffer_ = 0xFF;

    info_type_ = -1;
    transfer_count_ = 0;
    cdwnum_ = 0;
    trans_fileinfo_.fill(0);
    toc_.fill(0xFFFFFFFFu);

    data_type_ = -1;
    data_partition_ = 0;
    data_sector_pos_ = 0;
    data_sector_count_ = 0;
    data_sector_index_ = 0;
    data_sector_offset_ = 0;
    data_transfer_partition_ = 0;
    data_delete_on_finish_ = false;

    for (Filter& f : filters_) {
        f = Filter{};
    }
    for (Partition& p : partitions_) {
        p.sectors.clear();
        p.size = -1;
    }
    out_con_filter_ = 0xFF;

    cur_dir_lba_ = 0;
    cur_dir_size_ = 0;
    cur_dir_fid_offset_ = 0;
    num_files_ = 0;
    dir_entries_.clear();
    for (DirRecord& d : fileinfo_) {
        d = DirRecord{};
    }

    file_read_active_ = false;
    file_filter_ = 0;
    file_end_fad_ = 0;
    file_sector_size_ = 2048;

    last_command_ = 0;
    command_count_ = 0;
    command_hits_.fill(0);
}

u16 CdBlock::read_hirq() const {
    u16 val = hirq_;
    if (buffer_full_) val |= kHirqBful;
    else val &= static_cast<u16>(~kHirqBful);
    if (disk_changed_) val |= kHirqDchg;
    else val &= static_cast<u16>(~kHirqDchg);
    if (one_sector_stored_) val |= kHirqCsct;
    else val &= static_cast<u16>(~kHirqCsct);
    return val;
}

void CdBlock::write_hirq(u16 value) {
    // HIRQ bits are cleared by writing 0 (read-modify-write AND mask).
    hirq_ = static_cast<u16>(hirq_ & value);
    if ((value & kHirqBful) == 0u) buffer_full_ = false;
}

void CdBlock::do_cd_report(u8 status) {
    cr1_ = static_cast<u16>((static_cast<u16>(status) << 8) |
                            (static_cast<u16>(options_ & 0x0Fu) << 4) | (repcnt_ & 0x0Fu));
    cr2_ = static_cast<u16>((static_cast<u16>(ctrladdr_) << 8) | track_);
    cr3_ = static_cast<u16>((static_cast<u16>(index_) << 8) | ((fad_ >> 16) & 0xFFu));
    cr4_ = static_cast<u16>(fad_ & 0xFFFFu);
}

u16 CdBlock::read_reg(u32 aligned) const {
    switch (aligned) {
        case kRegHirq: return read_hirq();
        case kRegHirqMask: return hirqmask_;
        case kRegCr1: return cr1_;
        case kRegCr2: return cr2_;
        case kRegCr3: return cr3_;
        case kRegCr4: return cr4_;
        case kRegMpegRgb: return mpegrgb_;
        default: return 0;
    }
}

void CdBlock::write_reg(u32 aligned, u16 value) {
    switch (aligned) {
        case kRegHirq:
            write_hirq(value);
            break;
        case kRegHirqMask:
            hirqmask_ = value;
            break;
        case kRegCr1:
            status_ = static_cast<u8>(status_ & static_cast<u8>(~kStatPeri));
            cr1_ = value;
            break;
        case kRegCr2:
            cr2_ = value;
            break;
        case kRegCr3:
            cr3_ = value;
            break;
        case kRegCr4:
            cr4_ = value;
            execute_command(static_cast<u8>(cr1_ >> 8));
            break;
        case kRegMpegRgb:
            mpegrgb_ = value;
            break;
        default:
            break;
    }
}

u32 CdBlock::read(u32 offset, AccessSize size) {
    const u32 off = offset & 0xFFFFFu;
    if (off >= kRegHirq && off < 0x90100u) {
        const u32 aligned = off & ~3u;
        const u16 word = read_reg(aligned);
        if (size == AccessSize::Long) {
            return (static_cast<u32>(word) << 16) | word;
        }
        if (size == AccessSize::Word) {
            return word;
        }
        return (off & 1u) != 0u ? (word & 0xFFu) : ((word >> 8) & 0xFFu);
    }
    if (off >= kPortData && off < kPortData + 8u) {
        return read_data_port(size);
    }
    if (off >= kPortInfo && off < kPortInfo + 8u) {
        return read_info_port(size);
    }
    return 0;
}

void CdBlock::write(u32 offset, u32 value, AccessSize size) {
    const u32 off = offset & 0xFFFFFu;
    if (off >= kRegHirq && off < 0x90100u) {
        if (size == AccessSize::Word) {
            write_reg(off & ~3u, static_cast<u16>(value & 0xFFFFu));
        } else if (size == AccessSize::Byte) {
            const u32 aligned = off & ~3u;
            const bool odd = (off & 1u) != 0u || (off & 2u) != 0u;
            u16 current = read_reg(aligned);
            if (odd) {
                current = static_cast<u16>((current & 0xFF00u) | (value & 0xFFu));
            } else {
                current = static_cast<u16>((current & 0x00FFu) | ((value & 0xFFu) << 8));
            }
            write_reg(aligned, current);
        }
        // Longword writes to the register file are ignored, matching the B-bus
        // word-only CD register interface.
        return;
    }
    if (off >= kPortData && off < kPortData + 8u) {
        write_data_port(value, size);
        return;
    }
    // Info port and unmapped CS2 offsets ignore writes.
}

u32 CdBlock::read_info_port(AccessSize size) {
    const auto next_word = [this]() -> u16 {
        u16 out = 0;
        if (info_type_ == 0) {  // TOC (102 x 32-bit words)
            const u32 idx = transfer_count_ >> 2;
            if (idx >= toc_.size()) {
                info_type_ = -1;
                transfer_count_ = 0;
                return 0;
            }
            out = ((transfer_count_ & 3u) == 0u) ? static_cast<u16>((toc_[idx] >> 16) & 0xFFFFu)
                                                 : static_cast<u16>(toc_[idx] & 0xFFFFu);
            transfer_count_ += 2u;
            cdwnum_ += 2u;
            if (transfer_count_ >= toc_.size() * 4u) {
                info_type_ = -1;
                transfer_count_ = 0;
            }
        } else if (info_type_ == 1) {  // one file info record (12 bytes)
            if (transfer_count_ >= trans_fileinfo_.size()) {
                info_type_ = -1;
                transfer_count_ = 0;
                return 0;
            }
            out = static_cast<u16>((static_cast<u16>(trans_fileinfo_[transfer_count_]) << 8) |
                                   trans_fileinfo_[transfer_count_ + 1u]);
            transfer_count_ += 2u;
            cdwnum_ += 2u;
            if (transfer_count_ >= trans_fileinfo_.size()) {
                info_type_ = -1;
                transfer_count_ = 0;
            }
        } else if (info_type_ == 2) {  // 254 directory file info records
            constexpr u32 kRecords = 254u;
            constexpr u32 kRecordBytes = 12u;
            if (transfer_count_ >= kRecords * kRecordBytes) {
                info_type_ = -1;
                transfer_count_ = 0;
                return 0;
            }
            if ((transfer_count_ % kRecordBytes) == 0u) {
                const u32 fid = 2u + (transfer_count_ / kRecordBytes);
                setup_file_info(fid);
            }
            const u32 idx = transfer_count_ % kRecordBytes;
            out = static_cast<u16>((static_cast<u16>(trans_fileinfo_[idx]) << 8) |
                                   trans_fileinfo_[idx + 1u]);
            transfer_count_ += 2u;
            cdwnum_ += 2u;
            if (transfer_count_ >= kRecords * kRecordBytes) {
                info_type_ = -1;
                transfer_count_ = 0;
            }
        } else if (info_type_ == 3 || info_type_ == 4) {  // subcode Q / RW
            transfer_count_ += 2u;
            cdwnum_ += 2u;
            const u32 limit = (info_type_ == 3 ? 5u : 12u) * 2u;
            if (transfer_count_ >= limit) {
                info_type_ = -1;
                transfer_count_ = 0;
            }
            return 0;
        }
        return out;
    };

    switch (size) {
        case AccessSize::Word:
            return next_word();
        case AccessSize::Long: {
            const u16 hi = next_word();
            const u16 lo = next_word();
            return (static_cast<u32>(hi) << 16) | lo;
        }
        case AccessSize::Byte:
            return next_word() & 0xFFu;
    }
    return 0;
}

u32 CdBlock::read_data_port(AccessSize size) {
    if (data_type_ != 0 && data_type_ != 2) {
        return 0;
    }
    if (data_partition_ >= kMaxSelectors) {
        return 0;
    }
    Partition& part = partitions_[data_partition_];
    const u32 bytes = static_cast<u32>(size);
    u32 result = 0;
    for (u32 i = 0; i < bytes; ++i) {
        if (data_sector_index_ >= data_sector_count_) {
            break;
        }
        const u32 sector_index = data_sector_pos_ + data_sector_index_;
        if (sector_index >= part.sectors.size()) {
            break;
        }
        const Sector& sec = part.sectors[sector_index];
        if (data_sector_offset_ >= sec.data.size()) {
            data_sector_offset_ = 0;
            ++data_sector_index_;
            --i;  // retry this byte on the next sector
            continue;
        }
        result = (result << 8) | sec.data[data_sector_offset_];
        ++data_sector_offset_;
        ++cdwnum_;
        if (data_sector_offset_ >= sec.data.size()) {
            data_sector_offset_ = 0;
            ++data_sector_index_;
        }
    }
    return result;
}

void CdBlock::write_data_port(u32 /*value*/, AccessSize /*size*/) {
    // PutSectorData writes are not used by the boot/GFS read path.
}

bool CdBlock::read_sector_user(u32 lba, std::vector<u8>& out) const {
    out.assign(2048, 0);
    if (disc_ == nullptr) {
        return false;
    }
    if (lba >= disc_->sector_count()) {
        return false;
    }
    std::span<u8> span(out.data(), out.size());
    return disc_->read_user_sector(lba, span);
}

bool CdBlock::read_sector_fad(u32 fad, std::vector<u8>& out, u32 size) const {
    std::vector<u8> user;
    const u32 lba = fad >= kFadOffset ? fad - kFadOffset : 0u;
    if (!read_sector_user(lba, user)) {
        return false;
    }
    if (size == 0u) {
        size = 2048u;
    }
    out.assign(size, 0);
    if (size == 2048u) {
        out = std::move(user);
        return true;
    }
    // Raw-sector lengths: expose the 2,048 user bytes at the Mode 1 offset
    // (+16) for 2,336/2,352-byte reads; other areas stay zero.
    const u32 offset = (size == 2336u || size == 2352u) ? 16u : (size == 2340u ? 12u : 24u);
    if (offset < size) {
        const u32 copy = std::min<u32>(2048u, size - offset);
        std::memcpy(out.data() + offset, user.data(), copy);
    }
    return true;
}

bool CdBlock::parse_dir_record(const u8* record, DirRecord& out) const {
    const u8 len = record[0];
    if (len < 34) {
        return false;
    }
    out.record_size = len;
    out.xa_record_size = record[1];
    out.lba = load_be<u32>(record + 6);
    out.size = load_be<u32>(record + 14);
    out.flags = record[25];
    out.unit_size = record[26];
    out.interleave = record[27];
    out.volume_seq = load_be<u16>(record + 32);
    const u8 name_len = record[36];
    if (static_cast<u32>(len) < 34u + static_cast<u32>(name_len)) {
        return false;
    }
    const u32 n = std::min<u32>(name_len, 32u);
    out.name.assign(reinterpret_cast<const char*>(record + 37), n);
    return true;
}

bool CdBlock::read_root_directory_info(u32& dir_lba, u32& dir_size) const {
    std::vector<u8> pvd;
    if (!read_sector_user(16, pvd)) {
        return false;
    }
    if (std::memcmp(pvd.data() + 1, "CD001", 5) != 0) {
        return false;
    }
    DirRecord root;
    if (!parse_dir_record(pvd.data() + 156, root)) {
        return false;
    }
    dir_lba = root.lba;
    dir_size = root.size;
    return true;
}

bool CdBlock::load_directory(u32 dir_lba, u32 dir_size, std::vector<DirRecord>& out) const {
    out.clear();
    if (dir_size == 0u) {
        return false;
    }
    const u32 sectors = (dir_size + 2047u) / 2048u;
    if (sectors == 0u || sectors > 1024u) {
        return false;
    }
    for (u32 s = 0; s < sectors; ++s) {
        std::vector<u8> data;
        if (!read_sector_user(dir_lba + s, data)) {
            return false;
        }
        u32 offset = 0;
        while (offset < 2048u) {
            const u8 len = data[offset];
            if (len == 0u || len < 34u || offset + len > 2048u) {
                break;
            }
            DirRecord rec;
            if (parse_dir_record(data.data() + offset, rec)) {
                if (out.size() < 4096u) {
                    out.push_back(std::move(rec));
                }
            }
            offset += len;
        }
    }
    return !out.empty();
}

void CdBlock::fill_directory_entries(bool is_offset, u32 fid) {
    for (DirRecord& d : fileinfo_) {
        d = DirRecord{};
    }
    const auto copy_entry = [](DirRecord& dst, const DirRecord& src) {
        dst = src;
        dst.lba += kFadOffset;  // GFS file records carry FAD (LBA + 150)
    };
    const u32 entry_count = static_cast<u32>(dir_entries_.size());
    if (entry_count > 0u) {
        copy_entry(fileinfo_[0], dir_entries_[0]);
    }
    if (entry_count > 1u) {
        copy_entry(fileinfo_[1], dir_entries_[1]);
    }
    u32 first = 2u;
    if (is_offset) {
        first = fid;
        if (first < 2u) {
            first = 2u;
        }
        cur_dir_fid_offset_ = fid >= 2u ? fid - 2u : 0u;
    } else {
        cur_dir_fid_offset_ = 0u;
    }
    for (u32 i = 2u; i < kMaxFiles; ++i) {
        const u32 entry_index = first + (i - 2u);
        if (entry_index < entry_count) {
            copy_entry(fileinfo_[i], dir_entries_[entry_index]);
        } else {
            num_files_ = i;
            return;
        }
    }
    num_files_ = kMaxFiles;
}

void CdBlock::setup_file_info(u32 fid) {
    trans_fileinfo_.fill(0);
    if (fid >= kMaxFiles) {
        return;
    }
    const DirRecord& rec = fileinfo_[fid];
    trans_fileinfo_[0] = static_cast<u8>((rec.lba >> 24) & 0xFFu);
    trans_fileinfo_[1] = static_cast<u8>((rec.lba >> 16) & 0xFFu);
    trans_fileinfo_[2] = static_cast<u8>((rec.lba >> 8) & 0xFFu);
    trans_fileinfo_[3] = static_cast<u8>(rec.lba & 0xFFu);
    trans_fileinfo_[4] = static_cast<u8>((rec.size >> 24) & 0xFFu);
    trans_fileinfo_[5] = static_cast<u8>((rec.size >> 16) & 0xFFu);
    trans_fileinfo_[6] = static_cast<u8>((rec.size >> 8) & 0xFFu);
    trans_fileinfo_[7] = static_cast<u8>(rec.size & 0xFFu);
    trans_fileinfo_[8] = rec.interleave;
    trans_fileinfo_[9] = rec.unit_size;
    trans_fileinfo_[10] = static_cast<u8>(fid & 0xFFu);
    trans_fileinfo_[11] = rec.flags;
}

u32 CdBlock::filter_partition_index(u32 filternum) const {
    if (filternum >= kMaxSelectors) {
        return 0;
    }
    u32 current = filternum;
    for (int hop = 0; hop < static_cast<int>(kMaxSelectors); ++hop) {
        const Filter& f = filters_[current];
        if (f.condtrue < kMaxSelectors) {
            return f.condtrue;
        }
        if (f.condfalse == 0xFFu || f.condfalse >= kMaxSelectors) {
            break;
        }
        current = f.condfalse;
    }
    return 0;
}

CdBlock::Partition* CdBlock::filter_target_partition(u32 filternum) {
    const u32 index = filter_partition_index(filternum);
    if (index >= kMaxSelectors) {
        return nullptr;
    }
    return &partitions_[index];
}

bool CdBlock::read_file_sectors(u32 filternum, u32 start_fad, u32 sector_count) {
    Partition* part = filter_target_partition(filternum);
    if (part == nullptr) {
        return false;
    }
    if (part->size < 0) {
        part->size = 0;
    }
    bool any = false;
    for (u32 i = 0; i < sector_count; ++i) {
        Sector sec;
        sec.fad = start_fad + i;
        sec.size = get_sector_size_;
        if (!read_sector_fad(sec.fad, sec.data, sec.size)) {
            break;
        }
        part->size += static_cast<i32>(sec.size);
        part->sectors.push_back(std::move(sec));
        any = true;
    }
    return any || sector_count == 0u;
}

void CdBlock::bind_audio(Cdda* audio) {
    audio_ = audio;
    toc_.fill(0xffffffff);
    toc_[0] = 0x41000000 | kFadOffset;
    toc_[99] = toc_[100] = 0x41010000;
    toc_[101] = 0x41000000 | (kFadOffset + (disc_ ? disc_->sector_count() : 0));
    if (!audio_) return;
    for (const auto& t : audio_->tracks()) {
        if (t.number < 2 || t.number > 99) continue;
        toc_[t.number - 1] = 0x01000000 | (t.start_lba + kFadOffset);
        toc_[100] = 0x01000000 | (static_cast<u32>(t.number) << 16);
        toc_[101] = 0x01000000 | (t.start_lba + kFadOffset + t.frames);
    }
}

void CdBlock::tick() {
    if (play_type_ == 3 && audio_) {
        if (audio_->playing()) fad_ = play_fad_ + audio_->position_frames();
        else {
            status_ = kStatPause;
            play_type_ = 0;
            hirq_ |= kHirqPend;
        }
    }
    // One scheduler tick corresponds to a periodic CD report. While PLAY is
    // active the sector range is delivered to the configured output selector
    // (selector routing for PlayDisc, file selector for ReadFile). Delivering
    // the whole range here keeps the boot/GFS loader deterministic; precise
    // 150-sector/s pacing and CD-DA decoding are TODO(re).
    const u8 drive_status = static_cast<u8>(status_ & 0x0Fu);
    if (drive_status == kStatPlay && (play_type_ == 1 || play_type_ == 2)) {
        const u32 remaining = play_end_fad_ > fad_ ? (play_end_fad_ - fad_) : 0u;
        if (remaining > 0u) {
            const u32 filternum = (play_type_ == 1) ? static_cast<u32>(out_con_filter_)
                                                     : file_filter_;
            read_file_sectors(filternum, fad_, remaining);
            fad_ = play_end_fad_;
            one_sector_stored_ = true;
        }
        const bool was_file = (play_type_ == 2);
        status_ = kStatPause;
        play_type_ = 0;
        file_read_active_ = false;
        hirq_ |= kHirqPend;
        if (was_file) hirq_ |= kHirqEfls;
    }
    // Periodic status report: PERI marks a report as available and refreshes
    // CR1-CR4 with the current status. SGL's status polling waits for the PERI
    // flag in the CR1 high byte.
    status_ = static_cast<u8>(status_ | kStatPeri);
    do_cd_report(status_);
    hirq_ |= kHirqScdq;
}

void CdBlock::execute_command(u8 cmd) {
    last_command_ = cmd;
    ++command_count_;
    ++command_hits_[cmd];
    hirq_ = static_cast<u16>(hirq_ & static_cast<u16>(~kHirqCmok));
    switch (cmd) {
        case 0x00: cmd_get_status(); break;
        case 0x01: cmd_get_hardware_info(); break;
        case 0x02: cmd_get_toc(); break;
        case 0x03: cmd_get_session_info(); break;
        case 0x04: cmd_initialize_cd_system(); break;
        case 0x05: cmd_open_tray(); break;
        case 0x06: cmd_end_data_transfer(); break;
        case 0x10: cmd_play_disc(); break;
        case 0x11: cmd_seek_disc(); break;
        case 0x12:  // ScanDisc: acknowledge as a completed seek/pause.
            status_ = kStatPause;
            do_cd_report(status_);
            hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
            break;
        case 0x20: cmd_get_subcode(); break;
        case 0x30: cmd_set_device_connection(); break;
        case 0x31: cmd_get_device_connection(); break;
        case 0x32: cmd_get_last_buffer_destination(); break;
        case 0x40: cmd_set_filter_range(); break;
        case 0x41: cmd_get_filter_range(); break;
        case 0x42: cmd_set_filter_subheader(); break;
        case 0x43: cmd_get_filter_subheader(); break;
        case 0x44: cmd_set_filter_mode(); break;
        case 0x45: cmd_get_filter_mode(); break;
        case 0x46: cmd_set_filter_connection(); break;
        case 0x47: cmd_get_filter_connection(); break;
        case 0x48: cmd_reset_selector(); break;
        case 0x50: cmd_get_buffer_size(); break;
        case 0x51: cmd_get_sector_number(); break;
        case 0x52: cmd_calculate_actual_size(); break;
        case 0x53: cmd_get_actual_size(); break;
        case 0x54:  // GetSectorInfo: not needed for the boot path.
            cr1_ = static_cast<u16>((static_cast<u16>(kStatReject) << 8) | (cr1_ & 0xFFu));
            hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
            break;
        case 0x55:
        case 0x56:
            do_cd_report(status_);
            hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
            break;
        case 0x60: cmd_set_sector_length(); break;
        case 0x61: cmd_get_sector_data(); break;
        case 0x62: cmd_delete_sector_data(); break;
        case 0x63: cmd_get_then_delete_sector_data(); break;
        case 0x64: cmd_put_sector_data(); break;
        case 0x65:
        case 0x66:
        case 0x67:
            hirq_ |= kHirqCmok;
            break;
        case 0x70: cmd_change_directory(); break;
        case 0x71: cmd_read_directory(); break;
        case 0x72: cmd_get_filesystem_scope(); break;
        case 0x73: cmd_get_file_info(); break;
        case 0x74: cmd_read_file(); break;
        case 0x75: cmd_abort_file(); break;
        default:
            // MPEG / unknown commands: report current status and acknowledge.
            do_cd_report(status_);
            hirq_ |= kHirqCmok;
            break;
    }
}

void CdBlock::cmd_get_status() {
    // CR1 writes clear the PERI flag; GetStatus simply returns the current
    // drive status in CR1-CR4. The next periodic tick sets PERI again.
    do_cd_report(static_cast<u8>(status_ & static_cast<u8>(~kStatPeri)));
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_get_hardware_info() {
    if ((status_ & 0x0Fu) != kStatOpen && (status_ & 0x0Fu) != kStatNoDisc) {
        disk_changed_ = false;
    }
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = 0x0201;
    cr3_ = 0;
    cr4_ = 0x0400;
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_get_toc() {
    info_type_ = 0;
    transfer_count_ = 0;
    status_ = kStatPause;
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = 0x00CC;
    cr3_ = 0;
    cr4_ = 0;
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqDrdy);
}

void CdBlock::cmd_get_session_info() {
    switch (cr1_ & 0xFFu) {
        case 0:
            cr3_ = static_cast<u16>(0x0100u | ((toc_[101] >> 16) & 0xFFu));
            cr4_ = static_cast<u16>(toc_[101] & 0xFFFFu);
            break;
        case 1:
            cr3_ = 0x0100;
            cr4_ = 0;
            break;
        default:
            cr3_ = 0xFFFF;
            cr4_ = 0xFFFF;
            break;
    }
    status_ = kStatPause;
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = 0;
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_initialize_cd_system() {
    const u8 initflag = static_cast<u8>(cr1_ & 0xFFu);
    if ((status_ & 0x0Fu) != kStatOpen && (status_ & 0x0Fu) != kStatNoDisc) {
        status_ = kStatPause;
        fad_ = kFadOffset;
    }
    (void)initflag;
    u16 val = static_cast<u16>(hirq_ & 0xFFE5u);
    buffer_full_ = false;
    if (disk_changed_) val |= kHirqDchg;
    else val &= static_cast<u16>(~kHirqDchg);
    do_cd_report(status_);
    hirq_ = static_cast<u16>(val | kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_open_tray() {
    status_ = kStatOpen;
    do_cd_report(status_);
    hirq_ = static_cast<u16>(kHirqCmok | kHirqDchg);
}

void CdBlock::cmd_end_data_transfer() {
    if (cdwnum_ != 0u) {
        cr1_ = static_cast<u16>((static_cast<u16>(status_) << 8) | ((cdwnum_ >> 17) & 0xFFu));
        cr2_ = static_cast<u16>((cdwnum_ >> 1) & 0xFFFFu);
        cr3_ = 0;
        cr4_ = 0;
    } else {
        cr1_ = static_cast<u16>((static_cast<u16>(status_) << 8) | 0xFFu);
        cr2_ = 0xFFFF;
        cr3_ = 0;
        cr4_ = 0;
    }
    if (data_type_ == 0 || data_type_ == 2) {
        if (data_type_ == 2 && data_partition_ < kMaxSelectors) {
            Partition& part = partitions_[data_partition_];
            const u32 first = data_sector_pos_;
            const u32 last = std::min<u32>(first + data_sector_count_, static_cast<u32>(part.sectors.size()));
            if (first < last) {
                part.sectors.erase(part.sectors.begin() + static_cast<std::ptrdiff_t>(first),
                                   part.sectors.begin() + static_cast<std::ptrdiff_t>(last));
                i32 remaining_size = 0;
                for (const Sector& s : part.sectors) {
                    remaining_size += static_cast<i32>(s.size);
                }
                if (part.sectors.empty()) {
                    part.size = -1;
                    one_sector_stored_ = false;
                } else {
                    part.size = remaining_size;
                }
            }
        }
        hirq_ |= kHirqEhst;
    }
    data_type_ = -1;
    data_delete_on_finish_ = false;
    cdwnum_ = 0;
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_play_disc() {
    const u32 start = ((static_cast<u32>(cr1_) & 0xFFu) << 16) | cr2_;
    const u32 end = ((static_cast<u32>(cr3_) & 0xFFu) << 16) | cr4_;
    const u32 mode = cr3_ >> 8;
    if (audio_) {
        audio_->stop();
        for (const auto& t : audio_->tracks()) {
            const u32 first = t.start_lba + kFadOffset;
            const u32 target = (start & 0x800000) ? start & 0xfffff :
                               ((start >> 8) == t.number ? first : 0);
            if (target < first || target >= first + t.frames) continue;
            const u32 length = (end & 0x800000) ? end & 0xfffff : 0;
            if (!audio_->play(t.number, (mode & 15) == 15, target - first, length)) break;
            track_ = t.number;
            ctrladdr_ = 1;
            play_fad_ = first;
            fad_ = target;
            play_type_ = 3;
            file_read_active_ = false;
            status_ = kStatPlay;
            do_cd_report(status_);
            hirq_ |= kHirqCmok;
            return;
        }
    }
    ctrladdr_ = 0x41;
    track_ = 1;
    if (start != 0xFFFFFFu && (start & 0x800000u) != 0u) {
        play_fad_ = start & 0xFFFFFu;
        if ((mode & 0x80u) == 0u) {
            fad_ = play_fad_;
        }
    }
    if (end == 0xFFFFFFu) {
        if (play_end_fad_ == 0xFFFFFFFFu) {
            play_end_fad_ = play_fad_ + 75u;
        }
    } else if ((end & 0x800000u) != 0u) {
        play_end_fad_ = play_fad_ + (end & 0xFFFFFu);
    } else {
        const u32 sectors = disc_ != nullptr ? disc_->sector_count() : 0u;
        play_end_fad_ = kFadOffset + sectors;
    }
    if (play_fad_ == 0xFFFFFFFFu) {
        play_fad_ = fad_;
    }
    if (play_end_fad_ <= play_fad_) {
        play_end_fad_ = play_fad_ + 1u;
    }
    status_ = kStatPlay;
    play_type_ = 1;
    file_read_active_ = false;
    do_cd_report(status_);
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_seek_disc() {
    if (audio_) audio_->stop();
    play_type_ = 0;
    u32 target = 0;
    const u32 track = cr2_ >> 8;
    const bool fad_mode = (cr1_ & 0x80u) != 0u;
    if (fad_mode) {
        target = ((static_cast<u32>(cr1_) & 0x7Fu) << 16) | cr2_;
    } else {
        target = track && track <= 99 && toc_[track-1] != 0xffffffff ? toc_[track-1] & 0xffffff : kFadOffset;
    }
    fad_ = target;
    status_ = kStatPause;
    do_cd_report(status_);
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_get_subcode() {
    info_type_ = 3;
    transfer_count_ = 0;
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = 0x0005;
    cr3_ = 0;
    cr4_ = 0;
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqDrdy);
}

void CdBlock::cmd_set_device_connection() {
    const u32 sel = cr3_ >> 8;
    if (sel == 0xFFu) {
        out_con_filter_ = 0xFF;
    } else if (sel < kMaxSelectors) {
        out_con_filter_ = static_cast<u8>(sel);
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_device_connection() {
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = 0;
    cr3_ = static_cast<u16>(static_cast<u16>(out_con_filter_) << 8);
    cr4_ = 0;
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_get_last_buffer_destination() {
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = 0;
    cr3_ = static_cast<u16>(static_cast<u16>(last_buffer_) << 8);
    cr4_ = 0;
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_set_filter_range() {
    const u32 sel = cr3_ >> 8;
    if (sel < kMaxSelectors) {
        Filter& f = filters_[sel];
        f.fad = ((static_cast<u32>(cr1_) & 0xFFu) << 16) | cr2_;
        f.range = ((static_cast<u32>(cr3_) & 0xFFu) << 16) | cr4_;
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_filter_range() {
    const u32 sel = cr3_ >> 8;
    if (sel < kMaxSelectors) {
        const Filter& f = filters_[sel];
        cr1_ = static_cast<u16>((static_cast<u16>(status_) << 8) | ((f.fad >> 16) & 0xFFu));
        cr2_ = static_cast<u16>(f.fad & 0xFFFFu);
        cr3_ = static_cast<u16>((f.range >> 16) & 0xFFu);
        cr4_ = static_cast<u16>(f.range & 0xFFFFu);
    } else {
        cr1_ = static_cast<u16>((static_cast<u16>(kStatReject) << 8));
        cr2_ = cr3_ = cr4_ = 0;
    }
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_set_filter_subheader() {
    const u32 sel = cr3_ >> 8;
    if (sel < kMaxSelectors) {
        Filter& f = filters_[sel];
        f.chan = static_cast<u8>(cr1_ & 0xFFu);
        f.smmask = static_cast<u8>(cr2_ >> 8);
        f.cimask = static_cast<u8>(cr2_ & 0xFFu);
        f.fid = static_cast<u8>(cr3_ & 0xFFu);
        f.smval = static_cast<u8>(cr4_ >> 8);
        f.cival = static_cast<u8>(cr4_ & 0xFFu);
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_filter_subheader() {
    const u32 sel = cr3_ >> 8;
    if (sel < kMaxSelectors) {
        const Filter& f = filters_[sel];
        cr1_ = static_cast<u16>((static_cast<u16>(status_) << 8) | f.chan);
        cr2_ = static_cast<u16>((static_cast<u16>(f.smmask) << 8) | f.cimask);
        cr3_ = f.fid;
        cr4_ = static_cast<u16>((static_cast<u16>(f.smval) << 8) | f.cival);
    } else {
        cr1_ = static_cast<u16>(static_cast<u16>(kStatReject) << 8);
        cr2_ = cr3_ = cr4_ = 0;
    }
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_set_filter_mode() {
    const u32 sel = cr3_ >> 8;
    if (sel < kMaxSelectors) {
        Filter& f = filters_[sel];
        f.mode = static_cast<u8>(cr1_ & 0xFFu);
        if ((f.mode & 0x80u) != 0u) {
            f.mode = 0;
            f.fad = 0;
            f.range = 0;
            f.chan = 0;
            f.smmask = 0;
            f.cimask = 0;
            f.smval = 0;
            f.cival = 0;
        }
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_filter_mode() {
    const u32 sel = cr3_ >> 8;
    if (sel < kMaxSelectors) {
        cr1_ = static_cast<u16>((static_cast<u16>(status_) << 8) | filters_[sel].mode);
    } else {
        cr1_ = static_cast<u16>(static_cast<u16>(kStatReject) << 8);
    }
    cr2_ = cr3_ = cr4_ = 0;
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_set_filter_connection() {
    const u32 sel = cr3_ >> 8;
    if (sel < kMaxSelectors) {
        Filter& f = filters_[sel];
        if ((cr1_ & 0x1u) != 0u) f.condtrue = static_cast<u8>(cr2_ >> 8);
        if ((cr1_ & 0x2u) != 0u) f.condfalse = static_cast<u8>(cr2_ & 0xFFu);
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_filter_connection() {
    const u32 sel = cr3_ >> 8;
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    if (sel < kMaxSelectors) {
        const Filter& f = filters_[sel];
        cr2_ = static_cast<u16>((static_cast<u16>(f.condtrue) << 8) | f.condfalse);
    } else {
        cr2_ = 0;
    }
    cr3_ = cr4_ = 0;
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_reset_selector() {
    const u8 flags = static_cast<u8>(cr1_ & 0xFFu);
    if (flags == 0u) {
        const u32 bufno = cr3_ >> 8;
        if (bufno < kMaxSelectors) {
            partitions_[bufno].sectors.clear();
            partitions_[bufno].size = -1;
        }
        block_free_space_ = kMaxBlocks;
        buffer_full_ = false;
        if (data_partition_ == bufno) {
            data_type_ = -1;
        }
        bool any = false;
        for (const Partition& p : partitions_) {
            if (!p.sectors.empty()) any = true;
        }
        one_sector_stored_ = any;
        do_cd_report(status_);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
        return;
    }
    if ((flags & 0x80u) != 0u) {
        for (Filter& f : filters_) f.condfalse = 0xFF;
    }
    if ((flags & 0x40u) != 0u) {
        for (u32 i = 0; i < kMaxSelectors; ++i) {
            filters_[i].condtrue = static_cast<u8>(i);
        }
    }
    if ((flags & 0x10u) != 0u) {
        for (Filter& f : filters_) {
            f.fad = 0;
            f.range = 0xFFFFFFFFu;
            f.mode = 0;
            f.chan = 0;
            f.smmask = 0;
            f.cimask = 0;
            f.fid = 0;
            f.smval = 0;
            f.cival = 0;
        }
    }
    if ((flags & 0x04u) != 0u) {
        for (Partition& p : partitions_) {
            p.sectors.clear();
            p.size = -1;
        }
        block_free_space_ = kMaxBlocks;
        buffer_full_ = false;
        one_sector_stored_ = false;
        data_type_ = -1;
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_buffer_size() {
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = static_cast<u16>(block_free_space_ & 0xFFFFu);
    cr3_ = static_cast<u16>(kMaxSelectors << 8);
    cr4_ = static_cast<u16>(kMaxBlocks);
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_get_sector_number() {
    const u32 bufno = cr3_ >> 8;
    u32 sectors = 0;
    if (bufno < kMaxSelectors && partitions_[bufno].size >= 0) {
        sectors = static_cast<u32>(partitions_[bufno].sectors.size());
    }
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = 0;
    cr3_ = 0;
    cr4_ = static_cast<u16>(sectors & 0xFFFFu);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqDrdy);
}

void CdBlock::cmd_calculate_actual_size() {
    const u32 offset = cr2_;
    const u32 bufno = cr3_ >> 8;
    const u32 count = cr4_;
    calc_size_ = 0;
    if (bufno < kMaxSelectors) {
        const Partition& p = partitions_[bufno];
        const u32 available = offset < p.sectors.size() ? static_cast<u32>(p.sectors.size()) - offset : 0u;
        const u32 n = std::min<u32>(count, available);
        for (u32 i = 0; i < n; ++i) {
            calc_size_ += p.sectors[offset + i].size / 2u;
        }
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_actual_size() {
    cr1_ = static_cast<u16>((static_cast<u16>(status_) << 8) | ((calc_size_ >> 16) & 0xFFu));
    cr2_ = static_cast<u16>(calc_size_ & 0xFFFFu);
    cr3_ = 0;
    cr4_ = 0;
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_set_sector_length() {
    switch (cr1_ & 0xFFu) {
        case 0: get_sector_size_ = 2048; break;
        case 1: get_sector_size_ = 2336; break;
        case 2: get_sector_size_ = 2340; break;
        case 3: get_sector_size_ = 2352; break;
        default: break;
    }
    switch (cr2_ >> 8) {
        case 0: put_sector_size_ = 2048; break;
        case 1: put_sector_size_ = 2336; break;
        case 2: put_sector_size_ = 2340; break;
        case 3: put_sector_size_ = 2352; break;
        default: break;
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEsel);
}

void CdBlock::cmd_get_sector_data() {
    const u32 offset = cr2_;
    const u32 bufno = cr3_ >> 8;
    u32 count = cr4_;
    if (bufno >= kMaxSelectors || partitions_[bufno].sectors.empty()) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEhst);
        return;
    }
    const u32 total = static_cast<u32>(partitions_[bufno].sectors.size());
    if (offset >= total) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEhst);
        return;
    }
    if (count == 0xFFFFu) {
        count = total - offset;
    }
    if (count > total - offset) {
        count = total - offset;
    }
    data_type_ = 0;
    data_partition_ = bufno;
    data_transfer_partition_ = bufno;
    data_sector_pos_ = offset;
    data_sector_count_ = count;
    data_sector_index_ = 0;
    data_sector_offset_ = 0;
    cdwnum_ = 0;
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqDrdy | kHirqEhst);
}

void CdBlock::cmd_delete_sector_data() {
    const u32 offset = cr2_;
    const u32 bufno = cr3_ >> 8;
    u32 count = cr4_;
    if (bufno >= kMaxSelectors) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEhst);
        return;
    }
    Partition& part = partitions_[bufno];
    const u32 total = static_cast<u32>(part.sectors.size());
    if (offset < total) {
        if (count == 0xFFFFu || count > total - offset) {
            count = total - offset;
        }
        if (count > 0u) {
            part.sectors.erase(part.sectors.begin() + static_cast<std::ptrdiff_t>(offset),
                               part.sectors.begin() + static_cast<std::ptrdiff_t>(offset + count));
            part.size = 0;
            for (const Sector& s : part.sectors) {
                part.size += static_cast<i32>(s.size);
            }
            if (part.sectors.empty()) {
                part.size = -1;
            }
        }
    }
    bool any = false;
    for (const Partition& p : partitions_) {
        if (!p.sectors.empty()) {
            any = true;
            break;
        }
    }
    one_sector_stored_ = any;
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEhst);
}

void CdBlock::cmd_get_then_delete_sector_data() {
    const u32 offset = cr2_;
    const u32 bufno = cr3_ >> 8;
    u32 count = cr4_;
    if (bufno >= kMaxSelectors || partitions_[bufno].sectors.empty()) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEhst);
        return;
    }
    const u32 total = static_cast<u32>(partitions_[bufno].sectors.size());
    if (offset >= total) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEhst);
        return;
    }
    if (count == 0xFFFFu) count = total - offset;
    if (count > total - offset) count = total - offset;
    data_type_ = 2;
    data_partition_ = bufno;
    data_transfer_partition_ = bufno;
    data_sector_pos_ = offset;
    data_sector_count_ = count;
    data_sector_index_ = 0;
    data_sector_offset_ = 0;
    cdwnum_ = 0;
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqDrdy | kHirqEhst);
}

void CdBlock::cmd_put_sector_data() {
    data_type_ = 3;
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqDrdy | kHirqEhst);
}

void CdBlock::cmd_change_directory() {
    const u32 filternum = cr3_ >> 8;
    const u32 fid = ((static_cast<u32>(cr3_) & 0xFFu) << 16) | cr4_;
    if (filternum == 0xFFu) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
        return;
    }
    if (filternum < kMaxSelectors) {
        out_con_filter_ = static_cast<u8>(filternum);
        bool ok = false;
        if (fid == 0xFFFFFFu) {
            u32 root_lba = 0;
            u32 root_size = 0;
            if (read_root_directory_info(root_lba, root_size)) {
                cur_dir_lba_ = root_lba;
                cur_dir_size_ = root_size;
                cur_dir_fid_offset_ = 0;
                dir_entries_.clear();
                ok = load_directory(root_lba, root_size, dir_entries_);
                if (ok) fill_directory_entries(false, 0);
            }
        } else if (cur_dir_lba_ != 0u) {
            const u32 idx = fid - cur_dir_fid_offset_;
            if (idx < kMaxFiles && fileinfo_[idx].record_size != 0) {
                const u32 dir_lba = fileinfo_[idx].lba >= kFadOffset ? fileinfo_[idx].lba - kFadOffset : 0u;
                const u32 dir_size = fileinfo_[idx].size;
                cur_dir_lba_ = dir_lba;
                cur_dir_size_ = dir_size;
                cur_dir_fid_offset_ = 0;
                dir_entries_.clear();
                ok = load_directory(dir_lba, dir_size, dir_entries_);
                if (ok) fill_directory_entries(false, 0);
            }
        }
        if (!ok) {
            do_cd_report(kStatReject);
            hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
            return;
        }
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
}

void CdBlock::cmd_read_directory() {
    const u32 filternum = cr3_ >> 8;
    const u32 fid = ((static_cast<u32>(cr3_) & 0xFFu) << 8) | cr4_;
    if (filternum == 0xFFu) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
        return;
    }
    if (filternum < kMaxSelectors) {
        out_con_filter_ = static_cast<u8>(filternum);
        if (cur_dir_lba_ == 0u) {
            do_cd_report(kStatReject);
            hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
            return;
        }
        if (dir_entries_.empty()) {
            if (!load_directory(cur_dir_lba_, cur_dir_size_, dir_entries_)) {
                do_cd_report(kStatReject);
                hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
                return;
            }
        }
        fill_directory_entries(true, fid);
    }
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
}

void CdBlock::cmd_get_filesystem_scope() {
    cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
    cr2_ = static_cast<u16>(num_files_ >= 2u ? (num_files_ - 2u) : 0u);
    cr3_ = 0x0100;
    cr4_ = 0x0002;
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
}

void CdBlock::cmd_get_file_info() {
    const u32 gfifid = ((static_cast<u32>(cr3_) & 0xFFu) << 16) | cr4_;
    if (gfifid == 0xFFFFFFu) {
        transfer_count_ = 0;
        info_type_ = 2;
        cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
        cr2_ = 0x05F4;
        cr3_ = 0;
        cr4_ = 0;
    } else {
        setup_file_info(gfifid < kMaxFiles ? gfifid : 0u);
        transfer_count_ = 0;
        info_type_ = 1;
        cr1_ = static_cast<u16>(static_cast<u16>(status_) << 8);
        cr2_ = 0x0006;
        cr3_ = 0;
        cr4_ = 0;
    }
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqDrdy);
}

void CdBlock::cmd_read_file() {
    if (audio_) audio_->stop();
    ctrladdr_ = 0x41;
    track_ = 1;
    const u32 offset = ((static_cast<u32>(cr1_) & 0xFFu) << 8) | cr2_;
    const u32 filternum = cr3_ >> 8;
    const u32 fid = ((static_cast<u32>(cr3_) & 0xFFu) << 8) | cr4_;
    if (filternum >= kMaxSelectors || fid >= kMaxFiles || fileinfo_[fid].record_size == 0) {
        do_cd_report(kStatReject);
        hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
        return;
    }
    const u32 sector_size = get_sector_size_ == 0u ? 2048u : get_sector_size_;
    const u32 total_sectors = (fileinfo_[fid].size + sector_size - 1u) / sector_size;
    const u32 start_fad = fileinfo_[fid].lba + offset;
    play_fad_ = start_fad;
    fad_ = start_fad;
    play_end_fad_ = start_fad + (offset < total_sectors ? (total_sectors - offset) : 0u);
    play_type_ = 2;
    out_con_filter_ = static_cast<u8>(filternum);
    file_filter_ = filternum;
    file_end_fad_ = play_end_fad_;
    file_sector_size_ = sector_size;
    file_read_active_ = true;
    one_sector_stored_ = false;
    status_ = kStatPlay;
    do_cd_report(status_);
    hirq_ |= kHirqCmok;
}

void CdBlock::cmd_abort_file() {
    if ((status_ & 0x0Fu) != kStatOpen && (status_ & 0x0Fu) != kStatNoDisc) {
        status_ = kStatPause;
    }
    file_read_active_ = false;
    play_type_ = 0;
    one_sector_stored_ = false;
    data_type_ = -1;
    cdwnum_ = 0;
    do_cd_report(status_);
    hirq_ |= static_cast<u16>(kHirqCmok | kHirqEfls);
}

}  // namespace wach
