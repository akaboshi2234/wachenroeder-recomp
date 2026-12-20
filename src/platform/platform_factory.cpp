#include "platform/platform_factory.hpp"

#include "platform/null_platform.hpp"
#ifdef WACH_HAVE_SDL3
#include "platform/sdl3_platform.hpp"
#endif

namespace wach::platform {

bool sdl3_backend_compiled() {
#ifdef WACH_HAVE_SDL3
    return true;
#else
    return false;
#endif
}

std::unique_ptr<Platform> create_platform(bool headless) {
#ifdef WACH_HAVE_SDL3
    if (!headless) {
        return std::make_unique<Sdl3Platform>();
    }
#else
    (void)headless;
#endif
    return std::make_unique<NullPlatform>();
}

}  // namespace wach::platform
