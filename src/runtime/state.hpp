#pragma once
#include "runtime/types.hpp"
#include <span>
#include <vector>
namespace wach {
class System;
std::vector<u8> capture_state(System&);
bool restore_state(System&, std::span<const u8>, bool apply = true);
} // namespace wach
