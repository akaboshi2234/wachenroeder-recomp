// Optional local integration check: pass a split-BIN CUE (no assets in tree).
#include "runtime/system.hpp"
#include <iostream>
#include <algorithm>
int main(int argc, char** argv) {
    using namespace wach;
    if (argc != 2) return 2;
    System s;
    SystemConfig config;
    config.disc_path = argv[1];
    std::string error;
    if (!s.reset(config, &error)) { std::cerr << error; return 3; }
    auto& cd = s.cdda();
    std::cout << "Audio tracks: " << cd.tracks().size() << '\n';
    if (cd.tracks().size() != 4) return 4;
    for (const auto& t : cd.tracks()) {
        auto command = [&](u16 op, u16 arg) {
            s.bus().write16(addr::CD_BLOCK_BASE + 0x90018, op);
            s.bus().write16(addr::CD_BLOCK_BASE + 0x9001c, arg);
            s.bus().write16(addr::CD_BLOCK_BASE + 0x90020, 0);
            s.bus().write16(addr::CD_BLOCK_BASE + 0x90024, 0);
        };
        command(0x1000, static_cast<u16>((t.number << 8) | 1));
        if (cd.current_track() != t.number) return 5;
        std::vector<std::int16_t> audio(44100 * 6);
        cd.render(audio, 44100, 2);
        s.cd_block().tick();
        const auto count = std::count_if(audio.begin(), audio.end(), [](auto x){ return x != 0; });
        std::cout << "Track " << int(t.number) << ": " << count << " nonzero samples\n";
        if (!count || s.cd_block().file_fad() != t.start_lba + 150 + 225) return 6;
        command(0x1100, 0);
        if (cd.playing()) return 7;
    }
}
