#pragma once
#include "runtime/system.hpp"
#include <filesystem>
#include <deque>
namespace wach::saves {
inline constexpr int slots = 10;
struct Preview {
    int slot = 0;
    u32 frame = 0;
    bool previous = false;
    std::filesystem::file_time_type modified{};
    video::FrameBuffer image;
};
std::vector<Preview> previews(const std::filesystem::path& root);
bool protect(const std::filesystem::path&);
class Store {
    std::filesystem::path root;
    System& machine;
    u64 identity;
    std::string area;
    bool tactical = false, finished = false;
    u32 fad = 0, delay = 0;
    bool write(int slot);
    struct Point {
        std::vector<u8> state;
        std::string area;
        bool tactical, finished;
        u32 fad, delay, frame;
    };
    std::deque<Point> history;

  public:
    Store(std::filesystem::path dir, System& s);
    bool save(int slot) { return slot >= 2 && slot <= slots && write(slot); }
    bool load(int slot);
    bool recovered = false;
    bool scene(std::string_view file);
    bool battle_finished() const { return finished; }
    void tick();
    void remember();
    bool rewind();
};
} // namespace wach::saves
