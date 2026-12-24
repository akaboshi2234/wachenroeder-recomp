#include "runtime/state.hpp"
#include "runtime/system.hpp"
#include <bit>
#include <cstring>
#include <stdexcept>

namespace wach {
// Local, little-endian v1. Only value fields; never persist host objects,
// pointers, callbacks, paths or AOT code. Validate the entire shape before
// touching the live machine. Fixed buffers stay bound to the bus.
class StateArchive {
    static_assert(std::endian::native == std::endian::little);
    std::vector<u8>* out = nullptr;
    std::span<const u8> in;
    bool apply = false;
    void bytes(void* data, size_t n, bool local = false) {
        if (!n)
            return;
        if (out) {
            auto p = static_cast<u8*>(data);
            out->insert(out->end(), p, p + n);
            return;
        }
        if (n > in.size())
            throw std::invalid_argument("truncated");
        if (apply || local)
            std::memcpy(data, in.data(), n);
        in = in.subspan(n);
    }
    template <class T> void field(T& v) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        bytes(&v, sizeof v);
    }
    void field(bool& v) {
        u8 b = v;
        bytes(&b, 1, true);
        if (b > 1)
            throw std::invalid_argument("bool");
        if (apply)
            v = b != 0;
    }
    void fields(auto&... args) { (field(args), ...); }
    void fixed(std::span<u8> v) { bytes(v.data(), v.size()); }
    size_t count(size_t n, size_t limit) {
        u32 val = static_cast<u32>(n);
        bytes(&val, 4, true);
        if (val > limit || (out && n > limit))
            throw std::invalid_argument("length");
        return val;
    }
    template <class C> void blob(C& v, size_t limit) {
        auto n = count(v.size(), limit);
        if (apply)
            v.resize(n);
        bytes(out || apply ? v.data() : nullptr, n * sizeof(typename C::value_type));
    }
    template <class T> void list(std::vector<T>& v, size_t limit, auto visit) {
        auto n = count(v.size(), limit);
        if (apply)
            v.resize(n);
        T tmp{};
        for (size_t i = 0; i < n; ++i)
            visit(out || apply ? v[i] : tmp);
    }
    void cpu(Sh2& c) {
        auto& r = c.state_;
        fields(r.r, r.pc, r.pr, r.gbr, r.vbr, r.mach, r.macl, r.macs, r.sr, r.in_delay_slot, r.delay_target,
               c.onchip_, c.sleeping_, c.cycles_, c.step_attempts_, c.instructions_, c.illegal_instructions_);
        blob(c.interrupts_, 65536);
    }
    void cd(CdBlock& c) {
        fields(c.hirq_, c.hirqmask_, c.cr1_, c.cr2_, c.cr3_, c.cr4_, c.mpegrgb_, c.status_, c.options_, c.repcnt_,
               c.ctrladdr_, c.track_, c.index_, c.fad_, c.play_fad_, c.play_end_fad_, c.max_repeat_,
               c.get_sector_size_, c.put_sector_size_, c.calc_size_, c.disk_changed_, c.buffer_full_,
               c.one_sector_stored_, c.block_free_space_, c.play_type_, c.last_buffer_, c.info_type_,
               c.transfer_count_, c.cdwnum_, c.trans_fileinfo_, c.toc_, c.data_type_, c.data_partition_,
               c.data_sector_pos_, c.data_sector_count_, c.data_sector_index_, c.data_sector_offset_,
               c.data_transfer_partition_, c.data_delete_on_finish_, c.filters_, c.out_con_filter_, c.cur_dir_lba_,
               c.cur_dir_size_, c.cur_dir_fid_offset_, c.num_files_, c.file_read_active_, c.file_filter_,
               c.file_end_fad_, c.file_sector_size_, c.last_command_, c.command_count_, c.command_hits_);
        for (auto& p : c.partitions_) {
            field(p.size);
            list(p.sectors, CdBlock::kMaxBlocks, [&](auto& s) {
                fields(s.fad, s.fn, s.cn, s.sm, s.ci, s.size);
                blob(s.data, 2448);
            });
        }
        auto record = [&](auto& r) {
            fields(r.record_size, r.xa_record_size, r.lba, r.size, r.flags, r.unit_size, r.interleave,
                   r.volume_seq);
            blob(r.name, 255);
        };
        list(c.dir_entries_, 65536, record);
        for (auto& r : c.fileinfo_)
            record(r);
    }
    void sound(Scsp& a, Cdda& d) {
        fixed(a.regs_.bytes_);
        for (auto& v : a.voices_)
            fields(v.keyed, v.ended, v.backward, v.phase);
        fields(a.scieb_, a.scipd_, a.mcieb_, a.mcipd_, a.scilv0_, a.scilv1_, a.scilv2_, a.mem4b_, a.mvol_,
               a.timacnt_, a.timbcnt_, a.timccnt_, a.timasd_, a.timbsd_, a.timcsd_, a.midflag_, a.sound_irq_level_,
               a.sample_accum_);
        if (apply)
            d.stop();
        fields(d.playing_, d.loop_, d.current_track_, d.position_, d.begin_, d.end_, d.sample_);
        if (apply && d.playing_) {
            auto pos = d.position_;
            auto sample = d.sample_;
            d.play(d.current_track_, d.loop_, d.begin_, d.end_ - d.begin_);
            d.position_ = pos;
            d.sample_ = sample;
        }
    }
    void video_state(Vdp1& v, Vdp2& w) {
        fixed(v.front_);
        fixed(w.regs_.bytes_);
        fields(w.odd_frame_, v.tvr_, v.fbcr_, v.ptmr_, v.ewdr_, v.ewlr_, v.ewrr_, v.edsr_, v.lopr_, v.copr_,
               v.modr_, v.addr_, v.local_x_, v.local_y_, v.user_x1_, v.user_y1_, v.user_x2_, v.user_y2_,
               v.system_x1_, v.system_y1_, v.system_x2_, v.system_y2_, v.manual_change_, v.manual_erase_,
               v.display_toggle_, v.width_, v.height_, v.pixel_size_, v.interlace_, v.char_width_, v.char_height_);
    }

  public:
    explicit StateArchive(std::vector<u8>* dst) : out(dst) {}
    StateArchive(std::span<const u8> src, bool commit) : in(src), apply(commit) {}
    bool visit(System& s) {
        auto& fb = s.framebuffer_;
        auto& b = s.bus_;
        fields(s.frame_, s.slave_running_, s.m68k_running_, s.blocks_->dirty_code_pages_);
        // An open interpreter block suppresses AOT dispatch until its end.
        for (auto* t : {&s.master_fallback_, &s.slave_fallback_})
            fields(t->open, t->start_pc, t->size);
        fixed(b.wram_l());
        fixed(b.wram_h());
        fixed(b.sound_ram());
        fixed(b.vdp1_vram());
        fixed(b.vdp1_fb());
        fixed(b.vdp2_vram());
        fixed(b.cram());
        fixed(s.backup_.bytes());
        auto width = count(fb.width, 4096), height = count(fb.height, 4096);
        if (!width || !height)
            return false;
        if (apply)
            fb.resize(static_cast<u32>(width), static_cast<u32>(height));
        bytes(fb.data(), width * height * sizeof(u32));
        cpu(s.master_);
        cpu(s.slave_);
        auto& m = s.m68k_;
        fields(m.state_.a, m.state_.d, m.state_.pc, m.state_.sr, m.usp_, m.ssp_, m.irq_line_, m.irq_pending_,
               m.stopped_, m.step_attempts_, m.unknown_opcodes_, m.last_unknown_pc_, m.last_unknown_op_);
        auto& p = s.smpc_;
        fields(p.regs_, p.slave_enabled_, p.sound_enabled_, p.resd_, p.intback_, p.first_peri_, p.smem_, p.pad1_,
               p.clock_mode_, p.command_count_, p.last_command_);
        auto& u = s.scu_;
        fields(u.regs_, u.timer0_, u.interrupts_delivered_, u.dma_transfers_);
        blob(u.pending_, 65536);
        auto& h = s.hle_bios_;
        fields(h.sh2_masks_, h.scu_masks_, h.clock_352_, h.service_calls_, h.scu_interrupt_calls_,
               h.unhandled_calls_, h.last_unhandled_pc_, h.bup_calls_, h.service_hits_);
        cd(s.cd_block_);
        sound(s.scsp_, s.cdda_);
        video_state(s.vdp1_, s.vdp2_);
        if (apply)
            s.backup_.clear_dirty();
        return in.empty();
    }
};
std::vector<u8> capture_state(System& s) {
    std::vector<u8> data;
    data.reserve(6 * 1024 * 1024);
    StateArchive(&data).visit(s);
    return data;
}
bool restore_state(System& s, std::span<const u8> src, bool apply) {
    try {
        return StateArchive(src, false).visit(s) && (!apply || StateArchive(src, true).visit(s));
    } catch (const std::invalid_argument&) {
        return false;
    }
}
} // namespace wach
