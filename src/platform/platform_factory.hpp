// platform_factory.hpp - selects the platform backend at run time.
#pragma once

#include <memory>

#include "platform/platform.hpp"

namespace wach::platform {

// headless=true always returns NullPlatform. headless=false returns
// Sdl3Platform when SDL3 support was compiled in, otherwise NullPlatform.
std::unique_ptr<Platform> create_platform(bool headless);

// True when this build includes the SDL3 backend (WACH_HAVE_SDL3).
bool sdl3_backend_compiled();

}  // namespace wach::platform
