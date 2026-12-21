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
    wach::platform::PlatformConfig cfg;
    cfg.pads[5] = SDL_GAMEPAD_BUTTON_BACK;
    if (!platform.init(cfg, &error)) { std::cerr << error; return 2; }
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return 3;
    using Action = wach::platform::SlotAction;
    auto key = [&](SDL_Keycode code, Action expected) {
        SDL_Event event{};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.key = code;
        SDL_PushEvent(&event);
        platform.poll(input);
        if (input.action != expected) return false;
        platform.poll(input);
        return input.action == Action::None;
    };
    if (!key(SDLK_F5, Action::Save) || !key(SDLK_F6, Action::ChooseSave) ||
        !key(SDLK_F9, Action::Load) || !key(SDLK_F10, Action::ChooseLoad)) return 7;
    input.choosing = true;
    if (!key(SDLK_DOWN, Action::Next) || !key(SDLK_UP, Action::Prev) ||
        !key(SDLK_RETURN, Action::Accept) || !key(SDLK_ESCAPE, Action::Cancel)) return 8;
    input.choosing = false;
    for (auto code : {SDLK_F2, SDLK_F3}) {
        SDL_Event event{};
        event.key.key = code;
        event.type = SDL_EVENT_KEY_DOWN;
        SDL_PushEvent(&event);
        platform.poll(input);
        if (input.fast != (code == SDLK_F3) || input.rewind != (code == SDLK_F2)) return 10;
        event.type = SDL_EVENT_KEY_UP;
        SDL_PushEvent(&event);
        platform.poll(input);
        if (input.fast || input.rewind) return 11;
    }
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
    SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_START, false);
    SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_BACK, true);
    platform.poll(input);
    if (input.buttons != wach::Smpc::kPadA) return 9;
    SDL_CloseJoystick(joy);
    SDL_DetachVirtualJoystick(id);
    platform.poll(input);
    return input.buttons ? 6 : 0;
}
