#include "app/saves.hpp"
#include "platform/fs.hpp"
#include "runtime/state.hpp"
#include <algorithm>
#include <cstring>
#include <fstream>
namespace wach::saves {
namespace {
using Path = std::filesystem::path;
// "WCHSAVR" little-endian tag in the low 56 bits; version byte on top.
constexpr u64 format_tag = 0x0052564153484357ULL;
constexpr u64 magic = format_tag | (static_cast<u64>(format_version) << 56);
constexpr u32 width = 160, height = 112;
constexpr size_t thumb = width * height * sizeof(u32);
struct Header {
    u64 checksum, format, identity, frame;
    u32 countdown, flags;
    char scene[32];
};
constexpr size_t start = sizeof(Header) + thumb;
constexpr size_t maxSize = 64 * 1024 * 1024;
struct File {
    Header h{};
    std::vector<u8> data;
    std::span<const u8> state() const { return std::span(data).subspan(start); }
    u64 checksum() const { return verify::fnv1a64(std::span(data).subspan(sizeof(u64))); }
    bool read(const Path& path) {
        std::error_code ec;
        auto n = std::filesystem::file_size(path, ec);
        if (ec || n <= start || n > maxSize)
            return false;
        data.resize(static_cast<size_t>(n));
        std::ifstream f(path, std::ios::binary);
        if (!f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(n)))
            return false;
        std::memcpy(&h, data.data(), sizeof h);
        const u32 file_version = static_cast<u32>((h.format >> 56) & 0xFFu);
        return h.format == magic && file_version >= format_min_version && file_version <= format_version &&
               h.checksum == checksum() && h.scene[31] == 0 && h.countdown <= 90;
    }
};
// Preserve a valid current generation until the replacement is closed
// and verified. Never rotate a damaged file over a good previous one.
bool replace(const Path& from, const Path& to) {
    return fs::replace_file(fs::utf8_from_path(from), fs::utf8_from_path(to));
}
} // namespace
Store::Store(Path dir, System& s) : root(std::move(dir)), machine(s) {
    identity = verify::kFnvOffsetBasis;
    for (auto v : {s.disc().sector_count(), static_cast<u32>(s.using_hle_bios())})
        identity = verify::fnv1a64_update_u32(identity, v);
    for (auto& e : s.disc().iso_root()) {
        identity = verify::fnv1a64_update_u32(identity, e.lba);
        identity = verify::fnv1a64_update_u32(identity, e.size);
    }
}
bool protect(const Path& path) {
    auto backup = path;
    backup += ".legacy";
    std::error_code ec;
    if (std::filesystem::is_regular_file(backup, ec))
        return true;
    auto tmp = backup;
    tmp += ".tmp";
    return std::filesystem::copy_file(path, tmp, std::filesystem::copy_options::overwrite_existing, ec) &&
           replace(tmp, backup);
}
// Observe CD resources, not fixed frame numbers. Coalesce adjacent reads
// and wait through the fade before capturing the new scene.
bool Store::scene(std::string_view file) {
    file = file.substr(0, file.find(';'));
    if (file == "TITLE.PAC" || file == "GOVER.PAC") {
        area.clear();
        tactical = finished = false;
        delay = 0;
        return false;
    }
    const bool map = file.starts_with("MM") && file.ends_with(".PS");
    const bool story = file.starts_with("EVTTK") || file.starts_with("INTR_") || file.starts_with("OP_") ||
                       file.starts_with("KT_") || file == "BIGMAP.PAC" || file == "SHOPBG.PAC" ||
                       file == "FINBG.PS";
    if (file == "TACTEVT.PAC" || file.starts_with("RAND"))
        tactical = true;
    if ((!map && !story) || (area == file && !(tactical && story)))
        return false;
    finished = tactical && story;
    tactical = map;
    area = file;
    delay = 90;
    return true;
}
void Store::tick() {
    auto next = machine.cd_block().file_fad();
    if (next != fad && next > 150) {
        fad = next;
        auto lba = fad - 151;
        for (const auto& e : machine.disc().iso_root())
            if (lba >= e.lba && lba - e.lba < (e.size + 2047) / 2048) {
                scene(e.name);
                break;
            }
    }
    if (delay && !--delay) {
        bool ok = write(1);
        std::fprintf(stderr, "autosave: %s frame %u (%s) %s\n", area.c_str(), machine.frame(),
                     finished ? "battle exit" : "scene", ok ? "OK" : "FAILED");
    }
}
bool Store::write(int slot) {
    auto& fb = machine.framebuffer();
    if (fb.empty())
        return false;
    const auto dir = root / std::to_string(slot), cur = dir / "current.lstr", tmp = dir / "new.tmp";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec)
        return false;
    File file;
    file.h = {0, magic, identity, machine.frame(), delay, (tactical ? 1u : 0u) | (finished ? 2u : 0u), {}};
    area.copy(file.h.scene, sizeof(file.h.scene) - 1);
    file.data.resize(start);
    for (u32 y = 0; y < height; y++)
        for (u32 x = 0; x < width; x++) {
            auto pixel = fb.pixels[(y * fb.height / height) * fb.width + x * fb.width / width];
            std::memcpy(file.data.data() + sizeof(Header) + (y * width + x) * 4, &pixel, 4);
        }
    try {
        auto state = capture_state(machine);
        file.data.insert(file.data.end(), state.begin(), state.end());
    } catch (const std::invalid_argument&) {
        return false;
    }
    std::memcpy(file.data.data(), &file.h, sizeof(Header));
    file.h.checksum = file.checksum();
    std::memcpy(file.data.data(), &file.h, sizeof(Header));
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(file.data.data()), static_cast<std::streamsize>(file.data.size()));
    f.close();
    File check;
    if (!f || !check.read(tmp) || !restore_state(machine, check.state(), false))
        return false;
    if (check.read(cur)) {
        if (check.h.identity != identity || !restore_state(machine, check.state(), false))
            return false;
        if (!replace(cur, dir / "previous.lstr"))
            return false;
    }
    return replace(tmp, cur);
}
void Store::remember() {
    // At most eight seconds at two snapshots per second. Never touch disk.
    if (history.size() >= 16) history.pop_front();
    try {
        history.push_back({capture_state(machine), area, tactical, finished, fad, delay, machine.frame()});
    } catch (const std::invalid_argument&) {
        // A transient device state may not be serializable.
    }
}
bool Store::rewind() {
    while (!history.empty() && history.back().frame >= machine.frame()) history.pop_back();
    if (history.empty()) return false;
    auto p = std::move(history.back());
    history.pop_back();
    if (!restore_state(machine, p.state)) return false;
    area = std::move(p.area);
    tactical = p.tactical;
    finished = p.finished;
    fad = p.fad;
    delay = p.delay;
    return true;
}
bool Store::load(int slot) {
    recovered = false;
    if (slot < 1 || slot > slots)
        return false;
    File f;
    for (bool old : {false, true})
        if (f.read(root / std::to_string(slot) / (old ? "previous.lstr" : "current.lstr")) &&
            f.h.identity == identity && restore_state(machine, f.state())) {
            recovered = old;
            history.clear();
            delay = f.h.countdown;
            area = f.h.scene;
            tactical = (f.h.flags & 1) != 0;
            finished = (f.h.flags & 2) != 0;
            fad = machine.cd_block().file_fad();
            return true;
        }
    return false;
}
std::vector<Preview> previews(const Path& root) {
    std::vector<Preview> result;
    File f;
    for (int slot = 1; slot <= slots; ++slot)
        for (bool old : {false, true}) {
            auto path = root / std::to_string(slot) / (old ? "previous.lstr" : "current.lstr");
            if (!f.read(path))
                continue;
            std::error_code ec;
            auto& p = result.emplace_back();
            p.slot = slot;
            p.previous = old;
            p.frame = static_cast<u32>(f.h.frame);
            p.modified = std::filesystem::last_write_time(path, ec);
            p.image.resize(width, height);
            std::memcpy(p.image.data(), f.data.data() + sizeof(Header), thumb);
            break;
        }
    std::sort(result.begin(), result.end(), [](auto& a, auto& b) { return a.modified > b.modified; });
    return result;
}
} // namespace wach::saves
