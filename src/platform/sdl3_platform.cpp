// SDL3 backend. This translation unit is only built when find_package(SDL3)
// succeeds (see CMakeLists.txt); the header is also guarded by WACH_HAVE_SDL3
// at the factory include site.
#define SDL_MAIN_HANDLED
#include "platform/sdl3_platform.hpp"
#include "runtime/smpc.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>  // SDL_SetMainReady (not pulled in by SDL.h)

namespace wach::platform {

namespace {

std::string sdl_error(const char* what) {
    const char* detail = SDL_GetError();
    return std::string(what) + ": " + (detail != nullptr ? detail : "unknown SDL error");
}

}  // namespace

Sdl3Platform::Sdl3Platform() = default;

Sdl3Platform::~Sdl3Platform() { shutdown(); }

bool Sdl3Platform::init(const PlatformConfig& config, std::string* error) {
    config_ = config;
    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        if (error != nullptr) {
            *error = sdl_error("SDL_Init failed");
        }
        return false;
    }
    sdl_initialized_ = true;
    int gamepad_count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&gamepad_count)) {
        if (gamepad_count > 0) pad_ = SDL_OpenGamepad(ids[0]);
        SDL_free(ids);
    }

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (config.fullscreen) {
        flags = static_cast<SDL_WindowFlags>(flags | SDL_WINDOW_FULLSCREEN);
    }
    window_ = SDL_CreateWindow(config.title.c_str(), static_cast<int>(config.width),
                               static_cast<int>(config.height), flags);
    if (window_ == nullptr) {
        if (error != nullptr) {
            *error = sdl_error("SDL_CreateWindow failed");
        }
        shutdown();
        return false;
    }

    renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (renderer_ == nullptr) {
        if (error != nullptr) {
            *error = sdl_error("SDL_CreateRenderer failed");
        }
        shutdown();
        return false;
    }
    SDL_SetRenderVSync(renderer_, 1);

    if (config.integer_scale) {
        SDL_SetRenderLogicalPresentation(renderer_, static_cast<int>(config.width),
                                         static_cast<int>(config.height),
                                         SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
    } else {
        // SDL3 3.4 has no SDL_LOGICAL_PRESENTATION_LINEAR; LETTERBOX scales with
        // linear filtering while preserving the 4:3 aspect ratio.
        SDL_SetRenderLogicalPresentation(renderer_, static_cast<int>(config.width),
                                         static_cast<int>(config.height), SDL_LOGICAL_PRESENTATION_LETTERBOX);
    }

    // Audio is best-effort: if no device can be opened the game still runs
    // video-only (documented graceful fallback).
    if (config.audio_enabled) {
        SDL_AudioSpec spec;
        SDL_zero(spec);
        spec.format = SDL_AUDIO_S16;
        spec.channels = static_cast<int>(config.audio_channels == 0 ? 2u : config.audio_channels);
        spec.freq = static_cast<int>(config.audio_sample_rate == 0 ? 44100u : config.audio_sample_rate);
        audio_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (audio_stream_ != nullptr) {
            SDL_ResumeAudioStreamDevice(audio_stream_);
        }
    }
    return true;
}

void Sdl3Platform::shutdown() {
    if (pad_) {
        SDL_CloseGamepad(pad_);
        pad_ = nullptr;
    }
    if (audio_stream_ != nullptr) {
        SDL_DestroyAudioStream(audio_stream_);
        audio_stream_ = nullptr;
    }
    if (texture_ != nullptr) {
        SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }
    if (renderer_ != nullptr) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    if (window_ != nullptr) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    if (sdl_initialized_) {
        SDL_Quit();
        sdl_initialized_ = false;
    }
    texture_width_ = 0;
    texture_height_ = 0;
}

void Sdl3Platform::poll(InputState& input) {
    input.quit_requested = false;
    input.action = SlotAction::None;
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_GAMEPAD_ADDED && !pad_) {
            pad_ = SDL_OpenGamepad(event.gdevice.which);
        } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED && pad_ &&
                   event.gdevice.which == SDL_GetGamepadID(pad_)) {
            SDL_CloseGamepad(pad_);
            pad_ = nullptr;
        } else if (event.type == SDL_EVENT_QUIT) {
            input.quit_requested = true;
        } else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
            using A = SlotAction;
            if (input.choosing) {
                switch (event.key.key) {
                    case SDLK_UP: case SDLK_LEFT: input.action = A::Prev; break;
                    case SDLK_DOWN: case SDLK_RIGHT: input.action = A::Next; break;
                    case SDLK_RETURN: input.action = A::Accept; break;
                    case SDLK_ESCAPE: input.action = A::Cancel; break;
                }
            } else {
                switch (event.key.key) {
                    case SDLK_F5: input.action = A::Save; break;
                    case SDLK_F6: input.action = A::ChooseSave; break;
                    case SDLK_F9: input.action = A::Load; break;
                    case SDLK_F10: input.action = A::ChooseLoad; break;
                    case SDLK_ESCAPE: input.quit_requested = true; break;
                }
            }
        }
    }
    input.buttons = 0;
    const bool* keys = SDL_GetKeyboardState(nullptr);
    auto bind = [&](SDL_Scancode key, SDL_GamepadButton button, u32 mask) {
        if (keys[key] || (pad_ && SDL_GetGamepadButton(pad_, button))) input.buttons |= mask;
    };
    bind(SDL_SCANCODE_RETURN, SDL_GAMEPAD_BUTTON_START, Smpc::kPadStart);
    bind(SDL_SCANCODE_UP, SDL_GAMEPAD_BUTTON_DPAD_UP, Smpc::kPadUp);
    bind(SDL_SCANCODE_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN, Smpc::kPadDown);
    bind(SDL_SCANCODE_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT, Smpc::kPadLeft);
    bind(SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, Smpc::kPadRight);
    bind(SDL_SCANCODE_Z, SDL_GAMEPAD_BUTTON_SOUTH, Smpc::kPadA);
    bind(SDL_SCANCODE_X, SDL_GAMEPAD_BUTTON_EAST, Smpc::kPadB);
    bind(SDL_SCANCODE_C, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, Smpc::kPadC);
    bind(SDL_SCANCODE_A, SDL_GAMEPAD_BUTTON_WEST, Smpc::kPadX);
    bind(SDL_SCANCODE_S, SDL_GAMEPAD_BUTTON_NORTH, Smpc::kPadY);
    bind(SDL_SCANCODE_D, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, Smpc::kPadZ);
    if (keys[SDL_SCANCODE_Q] || (pad_ && SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000)) input.buttons |= Smpc::kPadL;
    if (keys[SDL_SCANCODE_E] || (pad_ && SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000)) input.buttons |= Smpc::kPadR;
}

void Sdl3Platform::slot_message(const std::string& text, const video::FrameBuffer* thumb, bool paused) {
    message_ = text;
    preview_ = thumb ? *thumb : video::FrameBuffer{};
    until_ = paused ? 0 : now_ms() + 2400;
    if (audio_stream_) SDL_ClearAudioStream(audio_stream_);
}

void Sdl3Platform::present(const video::FrameBuffer& fb) {
    if (renderer_ == nullptr || fb.empty()) {
        return;
    }
    if (texture_ == nullptr || texture_width_ != fb.width || texture_height_ != fb.height) {
        if (texture_ != nullptr) {
            SDL_DestroyTexture(texture_);
            texture_ = nullptr;
        }
        texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                     static_cast<int>(fb.width), static_cast<int>(fb.height));
        if (texture_ == nullptr) {
            return;
        }
        texture_width_ = fb.width;
        texture_height_ = fb.height;
    }
    SDL_UpdateTexture(texture_, nullptr, fb.data(), static_cast<int>(fb.width * 4u));
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    SDL_RenderClear(renderer_);
    SDL_RenderTexture(renderer_, texture_, nullptr, nullptr);
    if (!message_.empty() && (!until_ || now_ms() < until_)) {
        const SDL_FRect panel{8, 8, 304, preview_.empty() ? 36.f : 156.f};
        SDL_SetRenderDrawColor(renderer_, 30, 23, 18, 255);
        SDL_RenderFillRect(renderer_, &panel);
        SDL_SetRenderDrawColor(renderer_, 240, 200, 136, 255);
        SDL_RenderRect(renderer_, &panel);
        SDL_RenderDebugText(renderer_, 16, 15, message_.c_str());
        if (!preview_.empty()) {
            auto* t = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 160, 112);
            if (t) {
                SDL_UpdateTexture(t, nullptr, preview_.data(), 160 * 4);
                const SDL_FRect dest{80, 44, 160, 112};
                SDL_RenderTexture(renderer_, t, nullptr, &dest);
                SDL_DestroyTexture(t);
            }
        }
        if (!until_) SDL_Delay(16);
    }
    SDL_RenderPresent(renderer_);
    last_frame_ = fb;
}

void Sdl3Platform::push_audio(std::span<const std::int16_t> interleaved) {
    if (audio_stream_ == nullptr || interleaved.empty()) {
        return;
    }
    SDL_PutAudioStreamData(audio_stream_, interleaved.data(),
                           static_cast<int>(interleaved.size() * sizeof(std::int16_t)));
}

u64 Sdl3Platform::now_ms() const { return static_cast<u64>(SDL_GetTicks()); }

bool Sdl3Platform::save_screenshot(const std::string& path, std::string* error) {
    if (last_frame_.empty()) {
        if (error != nullptr) {
            *error = "no frame has been presented yet; run at least one frame before --screenshot";
        }
        return false;
    }
    SDL_Surface* surface = SDL_CreateSurfaceFrom(
        static_cast<int>(last_frame_.width), static_cast<int>(last_frame_.height), SDL_PIXELFORMAT_ARGB8888,
        last_frame_.data(), static_cast<int>(last_frame_.width * 4u));
    if (surface == nullptr) {
        if (error != nullptr) {
            *error = sdl_error("SDL_CreateSurfaceFrom failed");
        }
        return false;
    }
    const bool saved = SDL_SaveBMP(surface, path.c_str());
    SDL_DestroySurface(surface);
    if (!saved) {
        if (error != nullptr) {
            *error = sdl_error("SDL_SaveBMP failed");
        }
        return false;
    }
    return true;
}

}  // namespace wach::platform
