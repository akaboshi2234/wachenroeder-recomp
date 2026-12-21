// cd_block.hpp - Saturn CD block (A-bus CS2 window 0x05800000-0x058FFFFF).
//
// Implements the register interface (HIRQ/HIRQMASK, CR1-CR4, MPEGRGB), the
// data transfer ports (0x05818000 long / 0x05898000 word), the command
// protocol used by the BIOS/SGL GFS file-system layer (status/info/TOC,
// selectors/filters, sector data transfer, directory/file commands) and a
// streaming file reader backed by the user's disc image (DiscAccess).
//
// The implementation is behaviour-driven from hardware documentation and
// trace evidence; unsupported/optional commands (MPEG, subcode, write/copy)
// are acknowledged with CMOK and documented as TODO(re).
#pragma once

#include <array>
#include <span>
#include <string>
#include <vector>

#include "runtime/device.hpp"
#include "runtime/cdda.hpp"
#include "runtime/types.hpp"

namespace wach {

// Sector source used by the CD block: 2,048-byte user sectors of the data
// track. DiscImage implements this for cooked .iso and CUE/BIN dumps.
class DiscAccess {
public:
    virtual ~DiscAccess() = default;
    virtual u32 sector_count() const = 0;
    virtual bool read_user_sector(u32 lba, std::span<u8> out_2048) = 0;
};

class CdBlock final : public MmioDevice {
    friend class StateArchive;
public:
    static constexpr u32 kMaxSelectors = 24;
    static constexpr u32 kMaxBlocks = 200;
    static constexpr u32 kMaxFiles = 256;

    CdBlock();

    void reset() override;
    u32 read(u32 offset, AccessSize size) override;
    void write(u32 offset, u32 value, AccessSize size) override;

    // Not owned; nullptr means "no disc".
    void set_disc(DiscAccess* disc) { disc_ = disc; }
    DiscAccess* disc() const { return disc_; }
    void bind_audio(Cdda* audio);

    // Called by the System scheduler once per frame for streaming playback.
    void tick();

    // Diagnostics for bring-up tracers and tests.
    u16 hirq() const { return hirq_; }
    u16 hirqmask() const { return hirqmask_; }
    u16 cr1() const { return cr1_; }
    u16 cr2() const { return cr2_; }
    u16 cr3() const { return cr3_; }
    u16 cr4() const { return cr4_; }
    u8 status() const { return status_; }
    u8 last_command() const { return last_command_; }
    u64 command_count() const { return command_count_; }
    u64 command_hits(u8 cmd) const { return command_hits_[cmd]; }
    bool file_read_active() const { return file_read_active_; }
    u32 file_fad() const { return fad_; }

private:
    struct Filter {
        u32 fad = 0;
        u32 range = 0xFFFFFFFFu;
        u8 mode = 0;
        u8 chan = 0;
        u8 smmask = 0;
        u8 cimask = 0;
        u8 fid = 0;
        u8 smval = 0;
        u8 cival = 0;
        u8 condtrue = 0;
        u8 condfalse = 0xFF;
    };

    struct Sector {
        u32 fad = 0;
        u8 fn = 0;
        u8 cn = 0;
        u8 sm = 0;
        u8 ci = 0;
        u32 size = 2048;
        std::vector<u8> data;
    };

    struct Partition {
        std::vector<Sector> sectors;
        i32 size = -1;
    };

    struct DirRecord {
        u8 record_size = 0;
        u8 xa_record_size = 0;
        u32 lba = 0;  // 0-based logical block address from the ISO record
        u32 size = 0;
        u8 flags = 0;
        u8 unit_size = 0;
        u8 interleave = 0;
        u16 volume_seq = 0;
        std::string name;
    };

    // Register file (offset relative to the 0x05800000 CS2 window).
    u16 read_reg(u32 aligned) const;
    void write_reg(u32 aligned, u16 value);
    u16 read_hirq() const;
    void write_hirq(u16 value);
    void do_cd_report(u8 status);

    // Data ports.
    u32 read_info_port(AccessSize size);
    u32 read_data_port(AccessSize size);
    void write_data_port(u32 value, AccessSize size);

    // Command execution.
    void execute_command(u8 cmd);
    void cmd_get_status();
    void cmd_get_hardware_info();
    void cmd_get_toc();
    void cmd_get_session_info();
    void cmd_initialize_cd_system();
    void cmd_open_tray();
    void cmd_end_data_transfer();
    void cmd_play_disc();
    void cmd_seek_disc();
    void cmd_get_subcode();
    void cmd_set_device_connection();
    void cmd_get_device_connection();
    void cmd_get_last_buffer_destination();
    void cmd_set_filter_range();
    void cmd_get_filter_range();
    void cmd_set_filter_subheader();
    void cmd_get_filter_subheader();
    void cmd_set_filter_mode();
    void cmd_get_filter_mode();
    void cmd_set_filter_connection();
    void cmd_get_filter_connection();
    void cmd_reset_selector();
    void cmd_get_buffer_size();
    void cmd_get_sector_number();
    void cmd_calculate_actual_size();
    void cmd_get_actual_size();
    void cmd_get_sector_info();
    void cmd_set_sector_length();
    void cmd_get_sector_data();
    void cmd_delete_sector_data();
    void cmd_get_then_delete_sector_data();
    void cmd_put_sector_data();
    void cmd_change_directory();
    void cmd_read_directory();
    void cmd_get_filesystem_scope();
    void cmd_get_file_info();
    void cmd_read_file();
    void cmd_abort_file();

    // Disc / filesystem helpers.
    bool read_sector_user(u32 lba, std::vector<u8>& out) const;
    bool read_sector_fad(u32 fad, std::vector<u8>& out, u32 size) const;
    bool read_root_directory_info(u32& dir_lba, u32& dir_size) const;
    bool load_directory(u32 dir_lba, u32 dir_size, std::vector<DirRecord>& out) const;
    bool parse_dir_record(const u8* record, DirRecord& out) const;
    void fill_directory_entries(bool is_offset, u32 fid);
    void setup_file_info(u32 fid);
    u32 filter_partition_index(u32 filternum) const;
    Partition* filter_target_partition(u32 filternum);
    bool read_file_sectors(u32 filternum, u32 start_fad, u32 sector_count);

    DiscAccess* disc_ = nullptr;
    Cdda* audio_ = nullptr;

    // Registers / status.
    u16 hirq_ = 0xFFFF;
    u16 hirqmask_ = 0xFFFF;
    u16 cr1_ = 0x0043;
    u16 cr2_ = 0x4442;
    u16 cr3_ = 0x4C4F;
    u16 cr4_ = 0x434B;
    u16 mpegrgb_ = 0;
    u8 status_ = 0x01;
    u8 options_ = 0;
    u8 repcnt_ = 0;
    u8 ctrladdr_ = 0x41;
    u8 track_ = 1;
    u8 index_ = 1;
    u32 fad_ = 150;

    // Drive / transfer state.
    u32 play_fad_ = 0xFFFFFFFFu;
    u32 play_end_fad_ = 0xFFFFFFFFu;
    u32 max_repeat_ = 0;
    u32 get_sector_size_ = 2048;
    u32 put_sector_size_ = 2048;
    u32 calc_size_ = 0;
    bool disk_changed_ = true;
    bool buffer_full_ = false;
    bool one_sector_stored_ = false;
    u32 block_free_space_ = kMaxBlocks;
    i32 play_type_ = 0;
    u8 last_buffer_ = 0xFF;

    // Info transfer port (0x98000).
    i32 info_type_ = -1;
    u32 transfer_count_ = 0;
    u32 cdwnum_ = 0;
    std::array<u8, 12> trans_fileinfo_{};
    std::array<u32, 102> toc_{};

    // Sector data transfer port (0x18000).
    i32 data_type_ = -1;
    u32 data_partition_ = 0;
    u32 data_sector_pos_ = 0;
    u32 data_sector_count_ = 0;
    u32 data_sector_index_ = 0;
    u32 data_sector_offset_ = 0;
    u32 data_transfer_partition_ = 0;  // partition to delete after get-then-delete
    bool data_delete_on_finish_ = false;

    // Filter/selector and buffer model.
    std::array<Filter, kMaxSelectors> filters_{};
    std::array<Partition, kMaxSelectors> partitions_{};
    u8 out_con_filter_ = 0xFF;

    // GFS directory state.
    u32 cur_dir_lba_ = 0;
    u32 cur_dir_size_ = 0;
    u32 cur_dir_fid_offset_ = 0;
    u32 num_files_ = 0;
    std::vector<DirRecord> dir_entries_;
    std::array<DirRecord, kMaxFiles> fileinfo_{};

    // Streaming file read.
    bool file_read_active_ = false;
    u32 file_filter_ = 0;
    u32 file_end_fad_ = 0;
    u32 file_sector_size_ = 2048;

    // Diagnostics.
    u8 last_command_ = 0;
    u64 command_count_ = 0;
    std::array<u64, 256> command_hits_{};
};

}  // namespace wach
