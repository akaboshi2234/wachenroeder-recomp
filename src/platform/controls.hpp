#pragma once
#include <array>
#include <algorithm>

namespace wach::platform {
// Stable SDL3 scancodes and standard gamepad button IDs, also used by
// SDL-free config tools. Negative IDs denote analog triggers.
using Bindings = std::array<int, 13>;
inline constexpr int left_trigger = -1, right_trigger = -2;
inline constexpr Bindings default_keys{40,82,81,80,79,29,27,6,4,22,7,20,8};
inline constexpr Bindings default_pads{6,11,12,13,14,0,1,10,2,3,9,left_trigger,right_trigger};
inline constexpr const char* actions[]{"Start","Up","Down","Left","Right","A","B","C","X","Y","Z","L","R"};
inline bool allowed_key(int code) {
    // Reserve Escape, F2/F3 and the four snapshot shortcuts.
    return code > 0 && code < 512 && code != 41 && code != 59 && code != 60 &&
           code != 62 && code != 63 && code != 66 && code != 67;
}
inline void assign(Bindings& map, std::size_t index, int code) {
    auto old = std::find(map.begin(), map.end(), code);
    if (old != map.end()) *old = map[index];
    map[index] = code;
}
} // namespace wach::platform
