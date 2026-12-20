// Keep our own main() on every platform: SDL_main.h otherwise renames main to
// SDL_main on Windows when SDL.h is included.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include "platform/sdl3_platform.hpp"
#include "runtime/smpc.hpp"
#include <iostream>
int main() {
    wach::platform::Sdl3Platform platform;
    wach::platform::InputState input;
    std::string error;
    if (!platform.init({}, &error)) { std::cerr << error; return 2; }
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return 3;
    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    auto id = SDL_AttachVirtualJoystick(&desc);
    auto* joy = SDL_OpenJoystick(id);
    if (!joy || !SDL_IsGamepad(id)) return 4;
    platform.poll(input);
    if (!SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_START, true)) return 5;
    platform.poll(input);
    std::cout << "Start mask: " << input.buttons << '\n';
    if (input.buttons != wach::Smpc::kPadStart) return 1;
    SDL_CloseJoystick(joy);
    SDL_DetachVirtualJoystick(id);
    platform.poll(input);
    return input.buttons ? 6 : 0;
}
