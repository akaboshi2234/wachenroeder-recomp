#include "app/saves.hpp"
#include "platform/fs.hpp"
#include "runtime/system.hpp"
#include "runtime/verify.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
using namespace wach;
namespace fsys = std::filesystem;
#define CHECK(x)                                                                                                  \
    do {                                                                                                          \
        if (!(x)) {                                                                                               \
            std::cerr << __LINE__ << ": " #x "\n";                                                                \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (false)
int main() {
    System s;
    CHECK(s.reset({}));
    const auto dir =
        fsys::current_path() /
        ("test-save-slots-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fsys::create_directory(dir));
    saves::Store store(dir, s);
    s.run_frame();
    s.bus().wram_h()[32] = 7;
    s.master().state().r[3] = 99;
    auto hash = s.framebuffer().content_hash();
    auto first_pixel = s.framebuffer().pixels.front();
    store.remember();
    s.run_frame();
    s.bus().wram_h()[32] = 0;
    CHECK(store.rewind() && s.frame() == 1 && s.bus().wram_h()[32] == 7);
    CHECK(!store.rewind());
    store.remember();
    CHECK(store.save(2));
    s.run_frame();
    s.bus().wram_h()[32] = 3;
    s.master().state().r[3] = 0;
    CHECK(store.load(2));
    CHECK(!store.rewind());
    CHECK(s.frame() == 1 && s.master().state().r[3] == 99 && s.bus().wram_h()[32] == 7 &&
          s.framebuffer().content_hash() == hash);
    s.run_frame();
    CHECK(store.save(2));
    const auto slot = dir / "2";
    CHECK(fsys::exists(slot / "previous.lstr"));
    // Save format is versioned in the top byte of the 8-byte format word.
    {
        std::ifstream in(slot / "current.lstr", std::ios::binary);
        unsigned char head[16] = {};
        CHECK(in.read(reinterpret_cast<char*>(head), sizeof(head)));
        CHECK(head[8] == 'W' && head[9] == 'C' && head[10] == 'H' && head[11] == 'S' &&
              head[12] == 'A' && head[13] == 'V' && head[14] == 'R');
        CHECK(head[15] == saves::format_version);
    }
    std::fstream bad(slot / "current.lstr", std::ios::binary | std::ios::in | std::ios::out);
    bad.seekg(100000);
    const auto original = bad.get();
    bad.seekp(100000);
    bad.put(static_cast<char>(original ^ 1));
    bad.close();
    auto p = saves::previews(dir);
    CHECK(p.size() == 1 && p[0].previous && p[0].frame == 1 && p[0].image.width == 160 &&
          p[0].image.pixels[0] == first_pixel);
    s.framebuffer().resize(320, 224);
    CHECK(store.load(2) && store.recovered && s.frame() == 1 && s.framebuffer().content_hash() == hash);
    CHECK(store.save(2));
    fsys::resize_file(slot / "current.lstr", 8);
    CHECK(store.load(2));
    fsys::resize_file(slot / "previous.lstr", 3);
    s.run_frame();
    CHECK(!store.load(2) && s.frame() == 2);
    // A future format version with a valid checksum is rejected, not misread.
    CHECK(store.save(2));
    {
        const std::string save_file = wach::fs::utf8_from_path(slot / "current.lstr");
        std::vector<wach::u8> bytes;
        CHECK(wach::fs::read_binary_file(save_file, bytes));
        CHECK(bytes.size() > 64);
        bytes[15] = static_cast<wach::u8>(saves::format_version + 1);
        const wach::u64 sum = wach::verify::fnv1a64(std::span<const wach::u8>(bytes).subspan(8));
        for (int i = 0; i < 8; ++i) bytes[static_cast<std::size_t>(i)] = static_cast<wach::u8>((sum >> (i * 8)) & 0xFFu);
        CHECK(wach::fs::write_binary_file(save_file, bytes));
        CHECK(!store.load(2));
        CHECK(s.frame() == 2);  // rejected file leaves the running machine unchanged
    }
    CHECK(!store.save(1) && !store.save(0) && !store.save(11));
    CHECK(store.scene("OP_02.PS;1"));
    CHECK(!store.scene("OP_02.PS;1"));
    CHECK(!store.scene("BGM.ACX;1"));
    CHECK(!store.scene("TITLE.PAC;1"));
    CHECK(store.scene("MM01.PS;1"));
    CHECK(!store.scene("GOVER.PAC;1"));
    CHECK(store.scene("MM01.PS;1"));
    CHECK(store.save(3));
    CHECK(!store.scene("GOVER.PAC;1"));
    CHECK(store.load(3));
    CHECK(store.scene("EVTTK02.PAC;1"));
    CHECK(store.battle_finished());
    for (int i = 0; i < 90; ++i)
        store.tick();
    CHECK(!store.save(1));
    s.run_frame();
    CHECK(store.load(1) && s.frame() == 2);
    CHECK(store.scene("EVTTK03.PAC;1"));
    CHECK(!store.scene("TACTEVT.PAC;1"));
    CHECK(store.scene("EVTTK03.PAC;1") && store.battle_finished());
    auto legacy = dir / "backup_ram.bin";
    std::ofstream(legacy) << "legacy";
    CHECK(saves::protect(legacy));
    std::ofstream(legacy) << "new";
    CHECK(saves::protect(legacy));
    CHECK(fsys::file_size(dir / "backup_ram.bin.legacy") == 6 && fsys::file_size(legacy) == 3);
    fsys::remove_all(dir);
}
