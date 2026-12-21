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
    SDL_SetRenderVSync(renderer_, config.vsync ? 1 : 0);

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
        } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            input.fast = input.rewind = false;
        } else if (event.type == SDL_EVENT_KEY_UP) {
            if (event.key.key == SDLK_F2) input.rewind = false;
            if (event.key.key == SDLK_F3) input.fast = false;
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
                    case SDLK_F2: input.rewind = true; break;
                    case SDLK_F3: input.fast = true; break;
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
    constexpr u32 masks[]{Smpc::kPadStart, Smpc::kPadUp, Smpc::kPadDown, Smpc::kPadLeft, Smpc::kPadRight,
                         Smpc::kPadA, Smpc::kPadB, Smpc::kPadC, Smpc::kPadX, Smpc::kPadY, Smpc::kPadZ,
                         Smpc::kPadL, Smpc::kPadR};
    auto pressed = [&](int id) {
        if (!pad_) return false;
        if (id < 0) return SDL_GetGamepadAxis(pad_, id == left_trigger ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER
                                                                       : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000;
        return id < SDL_GAMEPAD_BUTTON_COUNT && SDL_GetGamepadButton(pad_, static_cast<SDL_GamepadButton>(id));
    };
    for (std::size_t i = 0; i < config_.keys.size(); ++i) {
        if (keys[config_.keys[i]] || pressed(config_.pads[i])) input.buttons |= masks[i];
    }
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
        SDL_SetTextureScaleMode(texture_, config_.nearest ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    }
    const int w = static_cast<int>(fb.width);
    const int h = config_.aspect == "4:3" ? w * 3 / 4 : static_cast<int>(fb.height);
    int out_w = 0, out_h = 0;
    SDL_GetRenderOutputSize(renderer_, &out_w, &out_h);
    auto mode = SDL_LOGICAL_PRESENTATION_LETTERBOX;
    if (config_.aspect == "stretch") mode = SDL_LOGICAL_PRESENTATION_STRETCH;
    else if (config_.integer_scale && out_w >= w && out_h >= h) mode = SDL_LOGICAL_PRESENTATION_INTEGER_SCALE;
    SDL_SetRenderLogicalPresentation(renderer_, w, h, mode);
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
