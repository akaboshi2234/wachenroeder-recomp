// launcher_ui.cpp - SDL3 + Dear ImGui view for the Wachenröder launcher.
//
// Layout mirrors the London Recompiled launcher: a double gold frame with
// corner jewels, a left panel with the brand and a clock (plus the disc
// artwork captured by --prepare), and an icon-button menu in the right column.
// Colours come from the Wachenröder title screen (see launcher_core.hpp).
// Keyboard and gamepad navigation run through Dear ImGui's nav + manual pad
// mapping, and the launcher wraps the same prepare/play flow as the CLI.
#define SDL_MAIN_HANDLED
#include "app/launcher.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#include "app/launcher_core.hpp"
#include "app/portable.hpp"
#include "platform/fs.hpp"

#ifndef WACH_VERSION
#define WACH_VERSION "0.0.0-dev"
#endif

namespace wach::app::launcher {

namespace {

ImU32 C(Rgb rgb, int alpha = 255) { return IM_COL32(rgb.r, rgb.g, rgb.b, alpha); }

std::string join(const std::string& base, const std::string& name) { return fs::resolve_path(base, name); }

bool file_exists(const std::string& path) { return fs::is_regular_file(path); }

std::string url_encode_path(std::string path) {
    std::string out;
    for (const char raw : path) {
        const unsigned char ch = static_cast<unsigned char>(raw);
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '/' ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~' || ch == ':') {
            out.push_back(raw);
        } else {
            char buffer[4];
            std::snprintf(buffer, sizeof(buffer), "%%%02X", ch);
            out += buffer;
        }
    }
    return out;
}

void local_now(std::tm& out) {
    const std::time_t now = std::time(nullptr);
    out = std::tm{};
#ifdef _WIN32
    localtime_s(&out, &now);
#else
    localtime_r(&now, &out);
#endif
}

// ---------------------------------------------------------------------------
// Prepare worker state shared with the background thread. The thread only
// touches this block, so closing the launcher mid-prepare stays safe.
// ---------------------------------------------------------------------------
struct PrepShared {
    std::mutex mutex;
    float fraction = 0.0f;
    std::string message;
    std::string log;
    bool finished = false;
    bool ok = false;
    bool running = false;
};

struct PickedFile {
    std::mutex mutex;
    std::string path;
};

PickedFile g_picked;

void SDLCALL on_disc_picked(void* /*userdata*/, const char* const* files, int /*filter*/) {
    std::lock_guard<std::mutex> guard(g_picked.mutex);
    if (files != nullptr && *files != nullptr) g_picked.path = *files;
}

// ---------------------------------------------------------------------------
// Launcher application
// ---------------------------------------------------------------------------
class Launcher {
public:
    explicit Launcher(const LauncherOptions& options) : options_(options) {}

    int run() {
        if (!init()) return 1;
        loop();
        shutdown();
        return exit_code_;
    }

private:
    // ---- lifecycle --------------------------------------------------------
    bool init();
    void loop();
    void shutdown();

    // ---- state ------------------------------------------------------------
    LauncherOptions options_;
    Config cfg_;
    Page page_ = Page::Home;
    Page last_page_ = Page::Home;
    bool ready_ = false;
    bool has_saves_ = false;
    std::string notice_;
    std::string error_;
    std::vector<SaveFile> saves_;
    std::vector<Chapter> chapters_;

    SDL_Window* win_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    ImFont* display_font_ = nullptr;
    SDL_Texture* art_tex_[3] = {nullptr, nullptr, nullptr};
    bool art_present_[3] = {false, false, false};
    Uint64 start_ticks_ = 0;

    // Gamepad / navigation
    SDL_Gamepad* pad_ = nullptr;
    std::array<bool, SDL_GAMEPAD_BUTTON_COUNT> scripted_buttons_{};
    bool scripted_pad_active_ = false;
    bool nav_armed_ = true;  // neutral state arms the next pad direction
    bool prev_east_ = false;

    // Prepare page
    std::shared_ptr<PrepShared> prep_;
    bool prep_active_ = false;  // a detached worker is still running
    bool prep_seen_ = false;
    std::array<char, 1024> disc_buffer_{};

    // Scripted diagnostics (--launcher-press)
    bool screenshot_mode_ = false;
    bool script_done_ = false;
    std::vector<std::string> script_;
    std::size_t script_index_ = 0;
    int hold_frames_ = 0;
    int cooldown_frames_ = 0;
    enum class ReleaseKind { None, Key, PadButton };
    ReleaseKind release_kind_ = ReleaseKind::None;
    SDL_Keycode release_key_ = 0;
    int release_pad_button_ = 0;
    int settle_frames_ = 0;
    bool capture_issued_ = false;
    bool script_started_ = false;
    int focus_wait_frames_ = 0;
    int exit_code_ = 0;
    bool running_ = true;

    // ---- helpers ----------------------------------------------------------
    const char* T(const char* key) const { return tr(cfg_.ui_language, key); }
    void set_page(Page next);

    bool init_window();
    void init_fonts();
    void init_style();
    void init_script();
    void refresh_state();
    void load_art();

    void events();
    void run_script();
    void release_script_input();
    void poll_prepare();
    void poll_picked_disc();

    void draw_frame(bool& captured);
    void menu_pad();
    ImGuiKey nav_step();
    bool pad_button(SDL_GamepadButton button) const;
    void menu();
    void draw_backdrop(ImVec2 size, float split);
    bool action_button(const char* label, const char* icon, bool primary, float height, bool enabled);
    void handle_menu(MenuId id);
    void draw_home();
    void draw_prepare();
    void draw_settings();
    void draw_controls();
    void draw_language();
    void draw_chapters();
    void draw_saves();
    void draw_bindings(std::span<const BindingRow> rows);

    void start_prepare(bool force);
    bool launch_game(bool continue_save);
    void store_config();
    bool capture_screenshot();
    std::string exe_path() const;
};

std::string Launcher::exe_path() const {
    const std::string exe = fs::executable_path();
    return exe.empty() ? std::string("WachRecomp") : exe;
}

void Launcher::set_page(Page next) {
    page_ = next;
    notice_.clear();
    error_.clear();
}

void Launcher::store_config() { (void)save_config(launcher_config_path(options_.data_dir), cfg_); }

// ---- init -----------------------------------------------------------------
bool Launcher::init_window() {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "error: SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
    if (options_.headless) flags |= SDL_WINDOW_HIDDEN;
    win_ = SDL_CreateWindow("Wachenröder Recompilado", 1040, 720, flags);
    if (win_ == nullptr) {
        std::fprintf(stderr, "error: cannot create launcher window: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetWindowMinimumSize(win_, 420, 260);
    renderer_ = SDL_CreateRenderer(win_, nullptr);
    if (renderer_ == nullptr) {
        std::fprintf(stderr, "error: cannot create launcher renderer: %s\n", SDL_GetError());
        return false;
    }
    return true;
}

void Launcher::init_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    const std::string exe_dir = fs::executable_directory();
    auto first_existing = [&](const std::vector<std::string>& names) -> std::string {
        for (const std::string& name : names) {
            if (file_exists(name)) return name;
            if (!exe_dir.empty()) {
                const std::string beside = join(exe_dir, name);
                if (file_exists(beside)) return beside;
            }
            if (file_exists(join(fs::current_directory(), name))) return join(fs::current_directory(), name);
        }
        return {};
    };
    const std::string ui_font = first_existing({"assets/fonts/ui.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                                "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                                "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
                                                "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
                                                "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf",
                                                "/System/Library/Fonts/Supplemental/Arial.ttf"});
    const std::string brand_font = first_existing({"assets/fonts/display.ttf",
                                                   "/usr/share/fonts/TTF/DejaVuSerif-Bold.ttf",
                                                   "/usr/share/fonts/truetype/dejavu/DejaVuSerif-Bold.ttf",
                                                   "/usr/share/fonts/TTF/LiberationSerif-Bold.ttf",
                                                   "/usr/share/fonts/liberation/LiberationSerif-Bold.ttf",
                                                   "C:/Windows/Fonts/georgiab.ttf", "C:/Windows/Fonts/timesbd.ttf",
                                                   "/System/Library/Fonts/Supplemental/Georgia Bold.ttf"});
    const std::string cjk_font = first_existing({"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                                                 "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                                                 "/usr/share/fonts/noto/NotoSansCJK-Regular.ttc",
                                                 "C:/Windows/Fonts/msgothic.ttc", "C:/Windows/Fonts/msyh.ttc",
                                                 "/system/fonts/NotoSansCJK-Regular.ttc"});
    if (ui_font.empty()) {
        io.Fonts->AddFontDefault();
    } else {
        io.Fonts->AddFontFromFileTTF(ui_font.c_str(), 19.0f);
        ImFontConfig merge;
        merge.MergeMode = true;
        if (!cjk_font.empty() && cjk_font != ui_font) io.Fonts->AddFontFromFileTTF(cjk_font.c_str(), 19.0f, &merge);
    }
    if (!brand_font.empty()) {
        display_font_ = io.Fonts->AddFontFromFileTTF(brand_font.c_str(), 56.0f);
        ImFontConfig merge;
        merge.MergeMode = true;
        if (!cjk_font.empty() && cjk_font != brand_font) io.Fonts->AddFontFromFileTTF(cjk_font.c_str(), 56.0f, &merge);
    }
}

void Launcher::init_style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.FrameRounding = 4.0f;
    s.FrameBorderSize = 1.0f;
    s.FramePadding = ImVec2(12.0f, 7.0f);
    s.ItemSpacing = ImVec2(10.0f, 6.0f);
    s.ScrollbarSize = 10.0f;
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.05f, 0.04f, 0.03f, 1.0f);
    c[ImGuiCol_PopupBg] = c[ImGuiCol_WindowBg];
    c[ImGuiCol_Text] = ImVec4(0.97f, 0.96f, 0.96f, 1.0f);                 // ivory
    c[ImGuiCol_TextDisabled] = ImVec4(0.66f, 0.61f, 0.53f, 1.0f);         // ash
    c[ImGuiCol_Button] = ImVec4(0.165f, 0.122f, 0.094f, 1.0f);            // umber
    c[ImGuiCol_FrameBg] = c[ImGuiCol_Button];
    c[ImGuiCol_ButtonHovered] = ImVec4(0.29f, 0.21f, 0.16f, 1.0f);        // plaque
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_ButtonHovered];
    c[ImGuiCol_HeaderHovered] = c[ImGuiCol_ButtonHovered];
    c[ImGuiCol_ButtonActive] = ImVec4(0.24f, 0.17f, 0.13f, 1.0f);
    c[ImGuiCol_FrameBgActive] = c[ImGuiCol_ButtonActive];
    c[ImGuiCol_Header] = c[ImGuiCol_ButtonActive];
    c[ImGuiCol_HeaderActive] = c[ImGuiCol_ButtonActive];
    c[ImGuiCol_Border] = ImVec4(0.69f, 0.50f, 0.345f, 0.45f);             // brass hairline
    c[ImGuiCol_Separator] = ImVec4(0.69f, 0.50f, 0.345f, 0.35f);
    c[ImGuiCol_CheckMark] = ImVec4(0.94f, 0.78f, 0.53f, 1.0f);            // gold
    c[ImGuiCol_SliderGrab] = c[ImGuiCol_CheckMark];
    c[ImGuiCol_NavCursor] = ImVec4(0.94f, 0.78f, 0.53f, 1.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.50f, 0.42f, 0.32f, 0.8f);
}

void Launcher::init_script() {
    script_.clear();
    script_done_ = true;
    if (options_.press.empty()) return;
    std::size_t start = 0;
    const std::string& text = options_.press;
    while (start <= text.size()) {
        const std::size_t comma = text.find(',', start);
        std::string token = text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) token.erase(token.begin());
        while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) token.pop_back();
        if (!token.empty()) script_.push_back(token);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    script_done_ = script_.empty();
}

bool Launcher::init() {
    start_ticks_ = SDL_GetTicks();
    screenshot_mode_ = !options_.screenshot_path.empty();
    if (!init_window()) return false;
    (void)load_config(launcher_config_path(options_.data_dir), cfg_, nullptr);
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // Keep the navigation cursor visible so a single Down + Enter activates the
    // focused button immediately (Dear ImGui hides the cursor after mouse use
    // and ignores activation while it is hidden).
    io.ConfigNavCursorVisibleAlways = true;
    init_fonts();
    init_style();
    if (!ImGui_ImplSDL3_InitForSDLRenderer(win_, renderer_) || !ImGui_ImplSDLRenderer3_Init(renderer_)) {
        std::fprintf(stderr, "error: Dear ImGui backend failed to initialise\n");
        return false;
    }
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);
    init_script();
    refresh_state();
    if (!options_.disc_path.empty() && options_.disc_path.size() < disc_buffer_.size()) {
        std::snprintf(disc_buffer_.data(), disc_buffer_.size(), "%s", options_.disc_path.c_str());
    }
    bool parsed = false;
    if (!options_.page.empty()) parsed = parse_page(options_.page, page_);
    if (!parsed) page_ = ready_ ? Page::Home : Page::Prepare;
    last_page_ = page_;
    if (page_ == Page::Saves) {
        std::string ignored;
        saves_ = list_saves(options_.data_dir, &ignored);
    }
    if (page_ == Page::Chapters) chapters_ = list_chapters(options_.data_dir);
    if (!options_.press.empty()) {
        // Scripted diagnostics must not be perturbed by wherever the mouse is.
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        io.AddFocusEvent(true);
    }
    return true;
}

void Launcher::shutdown() {
    for (SDL_Texture*& tex : art_tex_) {
        if (tex != nullptr) SDL_DestroyTexture(tex);
        tex = nullptr;
    }
    if (pad_ != nullptr) SDL_CloseGamepad(pad_);
    if (ImGui::GetCurrentContext() != nullptr) {
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
    if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
    if (win_ != nullptr) SDL_DestroyWindow(win_);
    SDL_Quit();
}

// ---- state ----------------------------------------------------------------
void Launcher::refresh_state() {
    std::string ignored;
    ready_ = portable::check_play_ready(options_.data_dir, nullptr, nullptr, &ignored);
    saves_ = list_saves(options_.data_dir, &ignored);
    has_saves_ = false;
    for (const SaveFile& save : saves_) {
        if (save.size > 0) has_saves_ = true;
    }
    chapters_ = list_chapters(options_.data_dir);
    load_art();
}

void Launcher::load_art() {
    const std::string dir = art_directory(options_.data_dir);
    const std::span<const ArtSlot> slots = art_slots();
    for (std::size_t i = 0; i < slots.size() && i < 3; ++i) {
        const std::string path = join(dir, slots[i].filename);
        if (art_tex_[i] != nullptr) {
            art_present_[i] = true;
            continue;
        }
        if (!file_exists(path)) {
            art_present_[i] = false;
            continue;
        }
        Image image;
        if (!load_ppm(path, image, nullptr)) {
            art_present_[i] = false;
            continue;
        }
        std::vector<u8> rgba(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4);
        for (std::size_t p = 0; p < rgba.size() / 4; ++p) {
            rgba[p * 4 + 0] = image.rgb[p * 3 + 0];
            rgba[p * 4 + 1] = image.rgb[p * 3 + 1];
            rgba[p * 4 + 2] = image.rgb[p * 3 + 2];
            rgba[p * 4 + 3] = 0xFF;
        }
        SDL_Texture* tex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, image.width,
                                             image.height);
        if (tex == nullptr) continue;
        if (!SDL_UpdateTexture(tex, nullptr, rgba.data(), image.width * 4)) {
            SDL_DestroyTexture(tex);
            continue;
        }
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
        art_tex_[i] = tex;
        art_present_[i] = true;
    }
}

// ---- prepare worker -------------------------------------------------------
void Launcher::start_prepare(bool force) {
    if (prep_active_ || disc_buffer_[0] == '\0') return;
    auto shared = std::make_shared<PrepShared>();
    shared->running = true;
    shared->message = T("prepare.phase.validating");
    prep_ = shared;
    prep_active_ = true;
    prep_seen_ = false;
    notice_.clear();
    error_.clear();
    const std::string disc = std::string(disc_buffer_.data());
    const std::string data_dir = options_.data_dir;
    std::thread([shared, disc, data_dir, force]() {
        portable::PrepareCallbacks callbacks;
        callbacks.progress = [shared](double fraction, const std::string& label) {
            std::lock_guard<std::mutex> guard(shared->mutex);
            shared->fraction = static_cast<float>(fraction);
            shared->message = label;
        };
        callbacks.log = [shared](const std::string& line) {
            std::lock_guard<std::mutex> guard(shared->mutex);
            shared->log += line;
            shared->log.push_back('\n');
            if (shared->log.size() > 4000) shared->log.erase(0, shared->log.size() - 4000);
        };
        const int code = portable::prepare(disc, data_dir, force, &callbacks);
        std::lock_guard<std::mutex> guard(shared->mutex);
        shared->fraction = code == 0 ? 1.0f : shared->fraction;
        shared->ok = code == 0;
        shared->running = false;
        shared->finished = true;
    }).detach();
}

void Launcher::poll_prepare() {
    if (!prep_ || !prep_active_) return;
    bool finished = false;
    bool ok = false;
    {
        std::lock_guard<std::mutex> guard(prep_->mutex);
        finished = prep_->finished;
        ok = prep_->ok;
    }
    if (!finished) return;
    prep_active_ = false;
    if (ok) {
        notice_ = T("prepare.done");
        refresh_state();
        if (page_ == Page::Prepare && ready_) notice_ = T("prepare.done");
    } else {
        error_ = T("notice.prepare_failed");
        refresh_state();
    }
}

// ---- input ----------------------------------------------------------------
void Launcher::poll_picked_disc() {
    std::lock_guard<std::mutex> guard(g_picked.mutex);
    if (g_picked.path.empty()) return;
    const std::string path = g_picked.path;
    g_picked.path.clear();
    if (path.size() < disc_buffer_.size()) {
        std::snprintf(disc_buffer_.data(), disc_buffer_.size(), "%s", path.c_str());
    }
}

void Launcher::events() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        ImGui_ImplSDL3_ProcessEvent(&e);
        if (e.type == SDL_EVENT_QUIT) {
            running_ = false;
        } else if (e.type == SDL_EVENT_GAMEPAD_ADDED && pad_ == nullptr) {
            pad_ = SDL_OpenGamepad(e.gdevice.which);
        } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED && pad_ != nullptr && SDL_GetGamepadID(pad_) == e.gdevice.which) {
            SDL_CloseGamepad(pad_);
            pad_ = nullptr;
        } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
            if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_BACKSPACE) {
                if (page_ != Page::Home) {
                    set_page(Page::Home);
                }
            }
        }
    }
    poll_picked_disc();
    poll_prepare();
}

void Launcher::release_script_input() {
    if (release_kind_ == ReleaseKind::Key) {
        SDL_Event ev{};
        ev.type = SDL_EVENT_KEY_UP;
        ev.key.windowID = SDL_GetWindowID(win_);
        ev.key.key = release_key_;
        ev.key.scancode = SDL_GetScancodeFromKey(release_key_, nullptr);
        ev.key.down = false;
        SDL_PushEvent(&ev);
    } else if (release_kind_ == ReleaseKind::PadButton) {
        if (release_pad_button_ >= 0 && release_pad_button_ < SDL_GAMEPAD_BUTTON_COUNT) {
            scripted_buttons_[static_cast<std::size_t>(release_pad_button_)] = false;
        }
        scripted_pad_active_ = false;
        for (const bool pressed : scripted_buttons_) {
            if (pressed) scripted_pad_active_ = true;
        }
    }
    release_kind_ = ReleaseKind::None;
}

void Launcher::run_script() {
    if (script_done_) return;
    // On a real display wait for the window to take keyboard focus before the
    // first scripted token, otherwise focus-loss events would swallow it. The
    // dummy driver never focuses a window, so it starts immediately.
    if (!script_started_) {
        const char* driver = SDL_GetCurrentVideoDriver();
        const bool dummy_driver = driver != nullptr && std::strcmp(driver, "dummy") == 0;
        if (!dummy_driver && (SDL_GetWindowFlags(win_) & SDL_WINDOW_INPUT_FOCUS) == 0 && focus_wait_frames_ < 600) {
            ++focus_wait_frames_;
            return;
        }
        script_started_ = true;
    }
    if (hold_frames_ > 0) {
        if (--hold_frames_ == 0) release_script_input();
        return;
    }
    if (cooldown_frames_ > 0) {
        --cooldown_frames_;
        return;
    }
    if (script_index_ >= script_.size()) {
        script_done_ = true;
        return;
    }
    const std::string token = script_[script_index_++];
    const auto press_key = [&](SDL_Keycode key) {
        SDL_Event ev{};
        ev.type = SDL_EVENT_KEY_DOWN;
        ev.key.windowID = SDL_GetWindowID(win_);
        ev.key.key = key;
        ev.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
        ev.key.repeat = false;
        ev.key.down = true;
        SDL_PushEvent(&ev);
        release_kind_ = ReleaseKind::Key;
        release_key_ = key;
        hold_frames_ = 2;
        cooldown_frames_ = 6;
    };
    if (token == "up") press_key(SDLK_UP);
    else if (token == "down") press_key(SDLK_DOWN);
    else if (token == "left") press_key(SDLK_LEFT);
    else if (token == "right") press_key(SDLK_RIGHT);
    else if (token == "return" || token == "enter") press_key(SDLK_RETURN);
    else if (token == "escape") press_key(SDLK_ESCAPE);
    else if (token == "backspace") press_key(SDLK_BACKSPACE);
    else if (token == "space") press_key(SDLK_SPACE);
    else if (token == "wait" || token.rfind("wait:", 0) == 0) {
        int frames = 8;
        if (token.rfind("wait:", 0) == 0) frames = std::max(1, std::atoi(token.c_str() + 5));
        cooldown_frames_ = frames;
    } else if (token.rfind("pad:", 0) == 0) {
        const std::string button = token.substr(4);
        int code = -1;
        if (button == "up") code = SDL_GAMEPAD_BUTTON_DPAD_UP;
        else if (button == "down") code = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
        else if (button == "left") code = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
        else if (button == "right") code = SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
        else if (button == "a") code = SDL_GAMEPAD_BUTTON_SOUTH;
        else if (button == "b") code = SDL_GAMEPAD_BUTTON_EAST;
        if (code >= 0 && code < SDL_GAMEPAD_BUTTON_COUNT) {
            scripted_buttons_[static_cast<std::size_t>(code)] = true;
            scripted_pad_active_ = true;
            release_kind_ = ReleaseKind::PadButton;
            release_pad_button_ = code;
            hold_frames_ = 3;
            cooldown_frames_ = 6;
        }
    }
}

bool Launcher::pad_button(SDL_GamepadButton button) const {
    if (static_cast<int>(button) >= 0 && static_cast<int>(button) < SDL_GAMEPAD_BUTTON_COUNT &&
        scripted_buttons_[static_cast<std::size_t>(button)]) {
        return true;
    }
    return pad_ != nullptr && SDL_GetGamepadButton(pad_, button);
}

ImGuiKey Launcher::nav_step() {
    if (pad_ == nullptr && !scripted_pad_active_) {
        nav_armed_ = true;  // neutral state arms the next pad direction
        return ImGuiKey_None;
    }
    const int x = pad_ != nullptr ? SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTX) : 0;
    const int y = pad_ != nullptr ? SDL_GetGamepadAxis(pad_, SDL_GAMEPAD_AXIS_LEFTY) : 0;
    constexpr int kLimit = 16000;
    bool up = pad_button(SDL_GAMEPAD_BUTTON_DPAD_UP);
    bool down = pad_button(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    bool left = pad_button(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    bool right = pad_button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    if (!up && !down && !left && !right && std::max(std::abs(x), std::abs(y)) < kLimit * 3 / 4) {
        nav_armed_ = true;
        return ImGuiKey_None;
    }
    if (!nav_armed_) return ImGuiKey_None;
    if (!up && !down && !left && !right) {
        if (std::max(std::abs(x), std::abs(y)) < kLimit) return ImGuiKey_None;
        if (std::abs(x) > std::abs(y)) {
            left = x < 0;
            right = x > 0;
        } else {
            up = y < 0;
            down = y > 0;
        }
    }
    nav_armed_ = false;
    return up ? ImGuiKey_GamepadDpadUp
              : down ? ImGuiKey_GamepadDpadDown : left ? ImGuiKey_GamepadDpadLeft : ImGuiKey_GamepadDpadRight;
}

void Launcher::menu_pad() {
    ImGuiIO& io = ImGui::GetIO();
    // Back (east face button) leaves the current page, like Escape on the keyboard.
    if (pad_ != nullptr || scripted_pad_active_) {
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    } else {
        io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    }
    const bool east = pad_button(SDL_GAMEPAD_BUTTON_EAST);
    if (east && !prev_east_ && page_ != Page::Home) set_page(Page::Home);
    prev_east_ = east;
    if (page_ != last_page_) nav_armed_ = false;
    if (SDL_GetMouseState(nullptr, nullptr) != 0) nav_armed_ = false;
    const ImGuiKey step = nav_step();
    for (const ImGuiKey key : {ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft,
                               ImGuiKey_GamepadDpadRight}) {
        io.AddKeyEvent(key, key == step);
    }
    const auto map = [&](ImGuiKey key, SDL_GamepadButton button) { io.AddKeyEvent(key, pad_button(button)); };
    map(ImGuiKey_GamepadFaceDown, SDL_GAMEPAD_BUTTON_SOUTH);
    map(ImGuiKey_GamepadFaceRight, SDL_GAMEPAD_BUTTON_EAST);
    map(ImGuiKey_GamepadFaceLeft, SDL_GAMEPAD_BUTTON_WEST);
    map(ImGuiKey_GamepadFaceUp, SDL_GAMEPAD_BUTTON_NORTH);
    map(ImGuiKey_GamepadL1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    map(ImGuiKey_GamepadR1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
}

// ---- drawing helpers ------------------------------------------------------
void draw_jewel(ImDrawList* d, float x, float y, float r, ImU32 color) {
    d->AddQuadFilled(ImVec2(x - r, y), ImVec2(x, y - r), ImVec2(x + r, y), ImVec2(x, y + r), color);
}

void draw_cog(ImDrawList* d, float cx, float cy, float radius, float teeth, ImU32 color, ImU32 fill) {
    constexpr float kTau = 6.2831853f;
    d->AddCircleFilled(ImVec2(cx, cy), radius * 0.82f, fill, 32);
    d->AddCircle(ImVec2(cx, cy), radius, color, 40, 2.0f);
    d->AddCircle(ImVec2(cx, cy), radius * 0.35f, color, 24, 2.0f);
    for (int i = 0; i < static_cast<int>(teeth); ++i) {
        const float a = i * kTau / teeth;
        const float dx = std::cos(a);
        const float dy = std::sin(a);
        d->AddLine(ImVec2(cx + dx * radius, cy + dy * radius), ImVec2(cx + dx * radius * 1.22f, cy + dy * radius * 1.22f),
                   color, 5.0f);
    }
}

void draw_clock(ImDrawList* d, float cx, float cy, float radius, ImU32 face, ImU32 line, ImU32 hand) {
    constexpr float kTau = 6.2831853f;
    d->AddCircleFilled(ImVec2(cx, cy), radius, face, 48);
    d->AddCircle(ImVec2(cx, cy), radius, line, 48, std::max(1.5f, radius * 0.035f));
    d->AddCircle(ImVec2(cx, cy), radius * 0.88f, ImU32(IM_COL32(176, 128, 88, 90)), 48, 1.0f);
    for (int i = 0; i < 60; ++i) {
        const float a = i * kTau / 60.0f;
        const float dx = std::cos(a);
        const float dy = std::sin(a);
        const float inner = (i % 5 == 0) ? 0.79f : 0.86f;
        d->AddLine(ImVec2(cx + dx * radius * inner, cy + dy * radius * inner), ImVec2(cx + dx * radius * 0.92f, cy + dy * radius * 0.92f),
                   (i % 5 == 0) ? line : ImU32(IM_COL32(176, 128, 88, 120)), (i % 5 == 0) ? 2.0f : 1.0f);
    }
    std::tm now{};
    local_now(now);
    const float second = static_cast<float>(now.tm_sec);
    const float minute = static_cast<float>(now.tm_min) + second / 60.0f;
    const float hour = static_cast<float>(now.tm_hour % 12) + minute / 60.0f;
    const auto hand_line = [&](float angle, float length, ImU32 color, float thickness) {
        d->AddLine(ImVec2(cx, cy), ImVec2(cx + std::cos(angle) * radius * length, cy + std::sin(angle) * radius * length), color,
                   thickness);
    };
    hand_line(hour * kTau / 12.0f - 1.5707963f, 0.48f, hand, std::max(2.5f, radius * 0.06f));
    hand_line(minute * kTau / 60.0f - 1.5707963f, 0.68f, hand, std::max(2.0f, radius * 0.045f));
    hand_line(second * kTau / 60.0f - 1.5707963f, 0.74f, C(kPromptBlue), std::max(1.0f, radius * 0.02f));
    d->AddCircleFilled(ImVec2(cx, cy), std::max(2.5f, radius * 0.07f), hand);
}

void centered_text(ImDrawList* d, ImFont* font, float size, float cx, float y, ImU32 color, const char* text,
                   float max_width) {
    if (font == nullptr) font = ImGui::GetFont();
    float height = size;
    float width = font->CalcTextSizeA(height, 10000.0f, 0.0f, text).x;
    if (max_width > 0.0f && width > max_width) {
        height *= max_width / width;
        width = font->CalcTextSizeA(height, 10000.0f, 0.0f, text).x;
    }
    d->AddText(font, height, ImVec2(cx - width * 0.5f, y), color, text);
}

void Launcher::draw_backdrop(ImVec2 size, float split) {
    ImDrawList* d = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetWindowPos();
    const float x = o.x, y = o.y, r = x + size.x, b = y + size.y;
    d->AddRectFilledMultiColor(ImVec2(x, y), ImVec2(r, b), C(kUmber), C(kCharcoal), C(kObsidian), C(Rgb{0x1c, 0x15, 0x10}));
    const ImU32 hair = C(kBrass, 110);
    for (const float inset : {12.0f, 16.0f}) d->AddRect(ImVec2(x + inset, y + inset), ImVec2(r - inset, b - inset), hair);
    for (const float xx : {x + 14.0f, r - 14.0f}) {
        for (const float yy : {y + 14.0f, b - 14.0f}) draw_jewel(d, xx, yy, 5.0f, C(kGold));
    }
    if (split <= 0.0f) return;
    const float mid = x + split;
    const float cx = (x + mid) * 0.5f;
    const float cy = (y + b) * 0.5f;
    d->AddLine(ImVec2(mid, y + 40.0f), ImVec2(mid, b - 40.0f), hair);
    for (const float yy : {y + 40.0f, b - 40.0f}) draw_jewel(d, mid, yy, 4.0f, C(kGold));
    const float scale = std::min({(split - 82.0f) / 440.0f, (size.y - 100.0f) / 540.0f, 1.45f});

    centered_text(d, display_font_ != nullptr ? display_font_ : ImGui::GetFont(), 46.0f * scale, cx, cy - 268.0f * scale,
                  C(kIvory), T("brand.title"), split - 110.0f);

    std::tm now{};
    local_now(now);
    char clock_text[64];
    std::snprintf(clock_text, sizeof(clock_text), "%02d:%02d:%02d   %04d-%02d-%02d", now.tm_hour, now.tm_min, now.tm_sec,
                  now.tm_year + 1900, now.tm_mon + 1, now.tm_mday);

    if (page_ == Page::Home) {
        const float top = cy - 135.0f * scale;
        const float bottom = cy + 185.0f * scale;
        const float half = 220.0f * scale;
        // Pick the home artwork: prefer the extracted disc slideshow, else fallback emblem.
        int chosen = -1;
        for (int i = 0; i < 3; ++i) {
            if (art_tex_[i] != nullptr) {
                chosen = i;
                break;
            }
        }
        if (chosen >= 0) {
            const Uint64 elapsed = (SDL_GetTicks() - start_ticks_) / 7000u;
            const std::array<int, 3> order = {0, 1, 2};
            std::vector<int> available;
            for (const int idx : order) {
                if (art_tex_[idx] != nullptr) available.push_back(idx);
            }
            if (!available.empty()) chosen = available[static_cast<std::size_t>(elapsed % available.size())];
        }
        d->AddRectFilled(ImVec2(cx - half - 8.0f, top - 8.0f), ImVec2(cx + half + 8.0f, bottom + 8.0f), C(kObsidian));
        for (const float v : {2.0f, 8.0f}) {
            d->AddRect(ImVec2(cx - half - v, top - v), ImVec2(cx + half + v, bottom + v), C(kBrass));
        }
        if (chosen >= 0) {
            // Fit the 10:7 artwork inside the frame box preserving aspect ratio.
            float iw = 320.0f, ih = 224.0f;
            (void)SDL_GetTextureSize(art_tex_[chosen], &iw, &ih);
            const int tw = static_cast<int>(iw);
            const int th = static_cast<int>(ih);
            const float box_w = half * 2.0f;
            const float box_h = bottom - top;
            const float ratio = (tw > 0 && th > 0) ? static_cast<float>(tw) / static_cast<float>(th) : 320.0f / 224.0f;
            float draw_w = box_w, draw_h = box_w / ratio;
            if (draw_h > box_h) {
                draw_h = box_h;
                draw_w = box_h * ratio;
            }
            const float ix = cx - draw_w * 0.5f;
            const float iy = top + (box_h - draw_h) * 0.5f;
            d->AddImage(reinterpret_cast<ImTextureID>(art_tex_[chosen]), ImVec2(ix, iy), ImVec2(ix + draw_w, iy + draw_h),
                         ImVec2(0, 0), ImVec2(1, 1));
        } else {
            draw_cog(d, cx - 58.0f * scale, top + (bottom - top) * 0.48f, 70.0f * scale, 12, C(kBrass), C(kUmber));
            draw_cog(d, cx + 74.0f * scale, bottom - 78.0f * scale, 42.0f * scale, 9, C(kBronze), C(kPlaque));
            draw_jewel(d, cx, top + (bottom - top) * 0.48f, 7.0f * scale, C(kGold));
        }
        for (const float xx : {cx - half - 5.0f, cx + half + 5.0f}) {
            for (const float yy : {top - 5.0f, bottom + 5.0f}) draw_jewel(d, xx, yy, 6.0f, C(kBrass));
        }
        const char* caption = (chosen >= 0) ? T(art_slots()[static_cast<std::size_t>(chosen)].caption_key) : T("home.caption.fallback");
        centered_text(d, nullptr, 16.0f, cx, bottom + 14.0f, C(kAsh), caption, split - 120.0f);
        centered_text(d, nullptr, 18.0f * scale, cx, cy + 222.0f * scale, C(kIvory), T("brand.subtitle"), split - 150.0f);
        for (const float sign : {-1.0f, 1.0f}) {
            const float yy = cy + 232.0f * scale;
            d->AddLine(ImVec2(cx + sign * 110.0f * scale, yy), ImVec2(cx + sign * 190.0f * scale, yy), hair);
            draw_jewel(d, cx + sign * 190.0f * scale, yy, 4.0f, C(kBrass));
        }
        // Compact clock: analogue face + digital time/date.
        const float clock_y = cy + 292.0f * scale;
        draw_clock(d, cx - 118.0f, clock_y, 16.0f * scale, C(kUmber, 235), C(kGold), C(kIvory));
        if (ImFont* font = ImGui::GetFont()) {
            const float height = 19.0f;
            const float width = font->CalcTextSizeA(height, 10000.0f, 0.0f, clock_text).x;
            d->AddText(font, height, ImVec2(cx - 94.0f, clock_y - height * 0.55f), C(kGold), clock_text);
            (void)width;
        }
    } else {
        // Sub-pages show the large antique clock face, like the London launcher.
        const float clock_cy = cy + 14.0f * scale;
        const float radius = 142.0f * scale;
        draw_clock(d, cx, clock_cy, radius, C(kUmber, 240), C(kGold), C(kIvory));
        centered_text(d, nullptr, 26.0f * scale, cx, clock_cy + radius + 16.0f * scale, C(kGold), clock_text, split - 120.0f);
        centered_text(d, nullptr, 18.0f * scale, cx, cy + 228.0f * scale, C(kIvory), T("brand.subtitle"), split - 150.0f);
        for (const float sign : {-1.0f, 1.0f}) {
            const float yy = cy + 238.0f * scale;
            d->AddLine(ImVec2(cx + sign * 95.0f * scale, yy), ImVec2(cx + sign * 170.0f * scale, yy), hair);
            draw_jewel(d, cx + sign * 170.0f * scale, yy, 4.0f, C(kBrass));
        }
    }
}

void draw_icon(ImDrawList* d, ImVec2 center, const char* icon, ImU32 color, bool enabled) {
    const float x = center.x;
    const float y = center.y;
    (void)enabled;
    if (std::strcmp(icon, "play") == 0) {
        d->AddTriangleFilled(ImVec2(x - 5, y - 8), ImVec2(x - 5, y + 8), ImVec2(x + 7, y), color);
    } else if (std::strcmp(icon, "continue") == 0) {
        d->AddCircle(ImVec2(x, y), 8, color, 22, 1.6f);
        d->AddLine(ImVec2(x, y), ImVec2(x, y - 5), color, 1.6f);
        d->AddLine(ImVec2(x, y), ImVec2(x + 4, y + 2), color, 1.6f);
    } else if (std::strcmp(icon, "settings") == 0) {
        for (int i = -1; i <= 1; ++i) {
            d->AddLine(ImVec2(x - 8, y + i * 6.0f), ImVec2(x + 8, y + i * 6.0f), color, 1.5f);
            d->AddCircleFilled(ImVec2(x + (i != 0 ? -3.0f : 3.0f), y + i * 6.0f), 2.5f, color);
        }
    } else if (std::strcmp(icon, "controls") == 0) {
        d->AddRect(ImVec2(x - 10, y - 6), ImVec2(x + 10, y + 6), color, 4.0f, 0, 1.6f);
        d->AddLine(ImVec2(x - 7, y), ImVec2(x - 2, y), color, 1.5f);
        d->AddLine(ImVec2(x - 4.5f, y - 2.5f), ImVec2(x - 4.5f, y + 2.5f), color, 1.5f);
        d->AddCircleFilled(ImVec2(x + 4, y - 1.5f), 1.7f, color);
        d->AddCircleFilled(ImVec2(x + 6.6f, y + 1.5f), 1.7f, color);
    } else if (std::strcmp(icon, "language") == 0) {
        d->AddCircle(ImVec2(x, y), 8, color, 24, 1.5f);
        d->AddEllipse(ImVec2(x, y), ImVec2(3.5f, 8), color, 0.0f, 20, 1.3f);
        d->AddLine(ImVec2(x - 8, y), ImVec2(x + 8, y), color, 1.2f);
    } else if (std::strcmp(icon, "chapters") == 0) {
        d->AddRect(ImVec2(x - 9, y - 7), ImVec2(x + 9, y + 7), color, 1.0f, 0, 1.6f);
        d->AddLine(ImVec2(x, y - 7), ImVec2(x, y + 7), color, 1.4f);
        for (int i = -1; i <= 1; ++i) {
            d->AddLine(ImVec2(x - 6, y + i * 3.0f), ImVec2(x - 2, y + i * 3.0f), color, 1.0f);
            d->AddLine(ImVec2(x + 3, y + i * 3.0f), ImVec2(x + 6, y + i * 3.0f), color, 1.0f);
        }
    } else if (std::strcmp(icon, "saves") == 0) {
        d->AddRect(ImVec2(x - 7, y - 8), ImVec2(x + 7, y + 8), color, 1.0f, 0, 1.6f);
        d->AddRect(ImVec2(x - 4, y + 2), ImVec2(x + 4, y + 8), color);
        d->AddLine(ImVec2(x - 4, y - 4), ImVec2(x + 3, y - 4), color, 2.0f);
    } else if (std::strcmp(icon, "quit") == 0) {
        d->PathArcTo(ImVec2(x, y + 1), 7, -1.0f, 4.14f);
        d->PathStroke(color, 0, 1.6f);
        d->AddLine(ImVec2(x, y - 9), ImVec2(x, y - 1), color, 1.6f);
    } else {
        d->AddRectFilled(ImVec2(x - 6, y - 6), ImVec2(x + 6, y + 6), color);
    }
}

bool Launcher::action_button(const char* label, const char* icon, bool primary, float height, bool enabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(44.0f, 6.0f));
    const bool gold_style = primary && enabled;
    if (gold_style) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.94f, 0.78f, 0.53f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.88f, 0.68f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.82f, 0.65f, 0.38f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.04f, 0.05f, 0.05f, 1.0f));
    }
    if (!enabled) ImGui::BeginDisabled(true);
    const bool pressed = ImGui::Button(label, ImVec2(-1.0f, height));
    if (!enabled) ImGui::EndDisabled();
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    ImDrawList* d = ImGui::GetWindowDrawList();
    const ImU32 icon_color = gold_style ? IM_COL32(20, 22, 22, 255) : (enabled ? C(kGold) : C(kAsh, 160));
    draw_icon(d, ImVec2(a.x + 24.0f, (a.y + b.y) * 0.5f), icon, icon_color, enabled);
    if (enabled && (ImGui::IsItemHovered() || ImGui::IsItemFocused())) {
        draw_jewel(d, b.x - 18.0f, (a.y + b.y) * 0.5f, 4.0f, gold_style ? C(kObsidian) : C(kSkyBlue));
    }
    if (gold_style) ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    return pressed && enabled;
}

// ---- pages ----------------------------------------------------------------
void Launcher::handle_menu(MenuId id) {
    switch (id) {
        case MenuId::Play:
            if (ready_) {
                launch_game(false);
            } else {
                set_page(Page::Prepare);
            }
            break;
        case MenuId::Continue:
            if (has_saves_) {
                launch_game(true);
            } else {
                notice_ = T("notice.continue_missing");
            }
            break;
        case MenuId::Settings: set_page(Page::Settings); break;
        case MenuId::Controls: set_page(Page::Controls); break;
        case MenuId::Language: set_page(Page::Language); break;
        case MenuId::Chapters:
            set_page(Page::Chapters);
            chapters_ = list_chapters(options_.data_dir);
            break;
        case MenuId::Saves: {
            set_page(Page::Saves);
            std::string ignored;
            saves_ = list_saves(options_.data_dir, &ignored);
            break;
        }
        case MenuId::Quit: running_ = false; break;
    }
}

void Launcher::draw_home() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    if (ready_) {
        ImGui::TextColored(gold, "%s", T("status.ready"));
    } else {
        ImGui::TextColored(ImVec4(0.63f, 0.63f, 0.97f, 1.0f), "%s", T("status.unprepared"));
        ImGui::TextWrapped("%s", T("home.lead"));
    }
    if (!notice_.empty()) ImGui::TextColored(gold, "%s", notice_.c_str());
    if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());
    ImGui::Separator();
    for (const MenuEntry& entry : home_menu()) {
        const bool enabled = entry.id != MenuId::Continue || has_saves_;
        const float height = entry.primary ? 50.0f : 38.0f;
        if (action_button(T(entry.label_key), entry.icon, entry.primary, height, enabled)) {
            handle_menu(entry.id);
        }
    }
    if (!has_saves_) ImGui::TextDisabled("%s", T("home.saves_none"));
}

void Launcher::draw_prepare() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    bool running = false;
    float fraction = 0.0f;
    std::string message;
    std::string log;
    if (prep_ != nullptr) {
        std::lock_guard<std::mutex> guard(prep_->mutex);
        running = prep_->running;
        fraction = prep_->fraction;
        message = prep_->message;
        log = prep_->log;
    }
    if (prep_active_ && !running) running = true;
    if (!error_.empty()) {
        ImGui::TextWrapped("%s", error_.c_str());
        if (!log.empty()) {
            ImGui::TextDisabled("%s", T("prepare.log"));
            std::string tail = log;
            if (tail.size() > 1400) tail = tail.substr(tail.size() - 1400);
            ImGui::TextWrapped("%s", tail.c_str());
        }
        ImGui::Separator();
    }
    if (ready_ && !prep_active_) {
        ImGui::TextColored(gold, "%s", T("prepare.done"));
        if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
        ImGui::TextWrapped("%s", T("prepare.intro"));
    } else {
        ImGui::TextWrapped("%s", T("prepare.intro"));
    }
    ImGui::Separator();
    ImGui::TextUnformatted(T("prepare.disc_label"));
    const bool editable = !prep_active_;
    ImGui::BeginDisabled(!editable);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##disc", disc_buffer_.data(), disc_buffer_.size())) {
        disc_buffer_[disc_buffer_.size() - 1] = '\0';
    }
    if (disc_buffer_[0] == '\0') ImGui::TextDisabled("%s", T("prepare.none"));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.66f, 0.61f, 0.53f, 1.0f));
    ImGui::TextWrapped("%s", T("prepare.manual_hint"));
    ImGui::PopStyleColor();
    if (ImGui::Button(T("prepare.choose"), ImVec2(-1.0f, 34.0f))) {
        static const SDL_DialogFileFilter filters[2] = {{"Wachenröder disc", "chd;cue;bin;iso"}, {"All files", "*"}};
        SDL_ShowOpenFileDialog(on_disc_picked, nullptr, win_, filters, 2, nullptr, false);
    }
    ImGui::Spacing();
    const bool can_start = disc_buffer_[0] != '\0' && !prep_active_;
    if (ready_) {
        if (action_button(T("prepare.rebuild"), "play", false, 40.0f, can_start)) start_prepare(true);
    } else {
        if (action_button(T("prepare.start"), "play", true, 46.0f, can_start)) start_prepare(false);
    }
    ImGui::EndDisabled();
    if (prep_active_) {
        ImGui::Spacing();
        ImGui::TextColored(gold, "%s", T("prepare.running"));
        ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f));
        if (!message.empty()) ImGui::TextUnformatted(message.c_str());
        if (!log.empty()) {
            std::string tail = log;
            if (tail.size() > 1200) tail = tail.substr(tail.size() - 1200);
            ImGui::Separator();
            ImGui::TextWrapped("%s", tail.c_str());
        }
    }
}

void Launcher::draw_settings() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    if (ImGui::Checkbox(T("settings.fullscreen"), &cfg_.fullscreen)) store_config();
    ImGui::TextWrapped("%s", T("settings.note"));
    ImGui::Separator();
    ImGui::TextColored(gold, "%s", T("settings.data_dir"));
    ImGui::TextWrapped("%s", options_.data_dir.c_str());
    if (ImGui::Button(T("settings.open_folder"), ImVec2(-1.0f, 32.0f))) {
        const std::string url = "file://" + url_encode_path(options_.data_dir);
        SDL_OpenURL(url.c_str());
    }
    ImGui::Separator();
    int art_count = 0;
    for (const bool present : art_present_) {
        if (present) ++art_count;
    }
    ImGui::TextWrapped("%s: %d / %zu", T("settings.art_status"), art_count, art_slots().size());
    const bool module_present = fs::is_regular_file(join(options_.data_dir, portable::module_filename()));
    ImGui::TextWrapped("%s", module_present ? T("settings.module_present") : T("settings.module_absent"));
    ImGui::TextWrapped("%s: %s", T("settings.version"), WACH_VERSION);
}

void Launcher::draw_bindings(std::span<const BindingRow> rows) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 2.0f));
    for (const BindingRow& row : rows) {
        ImGui::BulletText("%s", T(row.action_key));
        ImGui::Indent(22.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.69f, 0.50f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s: %s    |    %s: %s", T("controls.column.keyboard"), T(row.keyboard_key),
                           T("controls.column.gamepad"), T(row.gamepad_key));
        ImGui::PopStyleColor();
        ImGui::Unindent(22.0f);
    }
    ImGui::PopStyleVar();
}

void Launcher::draw_controls() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    ImGui::TextColored(gold, "%s", T("controls.launcher"));
    ImGui::Separator();
    draw_bindings(launcher_bindings());
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(gold, "%s", T("controls.game"));
    ImGui::Separator();
    draw_bindings(game_bindings());
    ImGui::Spacing();
    ImGui::TextWrapped("%s", T("controls.note"));
}

void Launcher::draw_language() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    ImGui::TextColored(gold, "%s", T("language.ui"));
    ImGui::Separator();
    for (const UiLocale& locale : ui_locales()) {
        const bool selected = cfg_.ui_language == locale.id;
        if (ImGui::Selectable(locale.name, selected, 0, ImVec2(0.0f, 30.0f))) {
            cfg_.ui_language = locale.id;
            store_config();
        }
    }
    ImGui::TextWrapped("%s", T("language.ui_note"));
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(gold, "%s", T("language.game"));
    ImGui::Separator();
    struct GameLocale {
        const char* id;
        const char* label_key;
    };
    static constexpr GameLocale kGameLocales[3] = {
        {"pt-BR", "language.pt"},
        {"en-US", "language.en"},
        {"ja-JP", "language.ja"},
    };
    for (const GameLocale& locale : kGameLocales) {
        const bool selected = cfg_.game_language == locale.id;
        char label[128];
        std::snprintf(label, sizeof(label), "%s   (%s)", T(locale.label_key), locale.id);
        if (ImGui::Selectable(label, selected, 0, ImVec2(0.0f, 30.0f))) {
            cfg_.game_language = locale.id;
            store_config();
        }
    }
    ImGui::TextWrapped("%s", T("language.game_note"));
}

void Launcher::draw_chapters() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    if (chapters_.empty()) ImGui::TextWrapped("%s", T("chapters.empty"));
    for (const Chapter& chapter : chapters_) {
        char label[256];
        std::snprintf(label, sizeof(label), "%d. %s", chapter.index + 1, chapter.title.c_str());
        if (chapter.unlocked) {
            ImGui::BulletText("%s", label);
        } else {
            ImGui::TextDisabled("%s", label);
        }
    }
    if (art_tex_[1] != nullptr) {
        ImGui::Separator();
        ImGui::TextColored(gold, "%s", T("chapters.art_caption"));
        const float width = std::min(320.0f, ImGui::GetContentRegionAvail().x);
        ImGui::Image(reinterpret_cast<ImTextureID>(art_tex_[1]), ImVec2(width, width * 224.0f / 320.0f));
    }
}

void Launcher::draw_saves() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    if (saves_.empty()) {
        ImGui::TextWrapped("%s", T("saves.empty"));
    } else {
        const float col_size = 138.0f;
        const float col_time = 218.0f;
        ImGui::TextDisabled("%s", T("saves.name"));
        ImGui::SameLine(col_size);
        ImGui::TextDisabled("%s", T("saves.size"));
        ImGui::SameLine(col_time);
        ImGui::TextDisabled("%s", T("saves.modified"));
        ImGui::Separator();
        for (const SaveFile& save : saves_) {
            ImGui::TextUnformatted(save.name.c_str());
            ImGui::SameLine(col_size);
            ImGui::TextUnformatted(format_byte_size(save.size, cfg_.ui_language).c_str());
            ImGui::SameLine(col_time);
            ImGui::TextColored(ImVec4(0.69f, 0.50f, 0.35f, 1.0f), "%s", save.modified.c_str());
        }
    }
    ImGui::Spacing();
    ImGui::TextWrapped("%s", T("saves.note"));
    if (ImGui::Button(T("saves.refresh"), ImVec2(-1.0f, 32.0f))) {
        std::string ignored;
        saves_ = list_saves(options_.data_dir, &ignored);
    }
    (void)gold;
}

void Launcher::menu() {
    poll_prepare();
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    if (page_ != last_page_) ImGui::GetIO().ClearInputKeys();
    menu_pad();
    ImGui::NewFrame();
    const ImVec2 dim(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(dim);
    ImGui::Begin("WachenroderLauncher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    draw_backdrop(dim, dim.x >= 820.0f && dim.y >= 540.0f
                           ? dim.x - std::clamp(dim.x * 0.43f, 390.0f, 570.0f)
                           : 0.0f);
    const bool home = page_ == Page::Home;
    const float split = dim.x >= 820.0f && dim.y >= 540.0f ? dim.x - std::clamp(dim.x * 0.43f, 390.0f, 570.0f) : 0.0f;
    const float w = std::min(home ? 460.0f : 555.0f, dim.x - split - 64.0f);
    const float top = std::max(26.0f, (dim.y - (home ? (split > 0.0f ? 560.0f : 615.0f) : 670.0f)) * 0.5f);
    ImGui::SetCursorPos(ImVec2(split + (dim.x - split - w) * 0.5f, top));
    const char* shown = page_id(page_);
    // NavFlattened lets keyboard/gamepad navigation cross into the scrolling
    // child window (Dear ImGui 1.92 moved this from window to child flags).
    ImGui::BeginChild(shown, ImVec2(w, dim.y - top - 26.0f), ImGuiChildFlags_NavFlattened, 0);
    if (page_ != last_page_) ImGui::SetScrollY(0.0f);
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    if (home && split <= 0.0f) {
        ImGui::PushFont(display_font_ != nullptr ? display_font_ : ImGui::GetFont(), dim.x < 600.0f ? 30.0f : 40.0f);
        ImGui::TextColored(gold, "%s", T("brand.title"));
        ImGui::PopFont();
        ImGui::TextDisabled("%s", T("brand.subtitle"));
        ImGui::Separator();
    }
    if (page_ != Page::Home) {
        if (ImGui::Button(T("back"), ImVec2(96.0f, 32.0f))) set_page(Page::Home);
        ImGui::SameLine();
        ImGui::TextColored(gold, "%s", T(page_title_key(page_)));
        ImGui::Spacing();
    }
    switch (page_) {
        case Page::Home: draw_home(); break;
        case Page::Prepare: draw_prepare(); break;
        case Page::Settings: draw_settings(); break;
        case Page::Controls: draw_controls(); break;
        case Page::Language: draw_language(); break;
        case Page::Chapters: draw_chapters(); break;
        case Page::Saves: draw_saves(); break;
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.74f, 0.68f, 0.58f, 1.0f));
    ImGui::TextWrapped("%s", T("footer.hint"));
    ImGui::PopStyleColor();
    ImGui::EndChild();
    ImGui::End();
    last_page_ = page_;
}

// ---- prepare UI helpers ---------------------------------------------------
void Launcher::draw_frame(bool& captured) {
    captured = false;
    menu();
    ImGui::Render();
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    if (screenshot_mode_ && script_done_ && settle_frames_ >= 4 && !capture_issued_) {
        capture_issued_ = true;
        captured = capture_screenshot();
        exit_code_ = captured ? 0 : 2;
        running_ = false;
    }
    SDL_RenderPresent(renderer_);
}

bool Launcher::capture_screenshot() {
    SDL_Surface* raw = SDL_RenderReadPixels(renderer_, nullptr);
    if (raw == nullptr) {
        std::fprintf(stderr, "error: launcher screenshot read failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_Surface* rgba = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(raw);
    if (rgba == nullptr) {
        std::fprintf(stderr, "error: launcher screenshot conversion failed: %s\n", SDL_GetError());
        return false;
    }
    bool ok = false;
    std::string error;
    if (rgba->format == SDL_PIXELFORMAT_RGBA32 && rgba->pitch == rgba->w * 4) {
        const auto* bytes = static_cast<const u8*>(rgba->pixels);
        ok = write_png(options_.screenshot_path, rgba->w, rgba->h,
                       std::span<const u8>(bytes, static_cast<std::size_t>(rgba->w) * rgba->h * 4), &error);
    } else {
        std::vector<u8> packed(static_cast<std::size_t>(rgba->w) * rgba->h * 4);
        for (int y = 0; y < rgba->h; ++y) {
            std::memcpy(packed.data() + static_cast<std::size_t>(y) * rgba->w * 4,
                        static_cast<const u8*>(rgba->pixels) + static_cast<std::size_t>(y) * rgba->pitch,
                        static_cast<std::size_t>(rgba->w) * 4);
        }
        ok = write_png(options_.screenshot_path, rgba->w, rgba->h, packed, &error);
    }
    SDL_DestroySurface(rgba);
    if (!ok) {
        std::fprintf(stderr, "error: cannot write launcher screenshot: %s\n", error.c_str());
        return false;
    }
    std::printf("launcher screenshot: %s\n", options_.screenshot_path.c_str());
    std::fflush(stdout);
    return true;
}

// ---- play -----------------------------------------------------------------
bool Launcher::launch_game(bool continue_save) {
    (void)continue_save;
    if (screenshot_mode_) return false;
    std::vector<std::string> args = {exe_path(), "--play", "--data", options_.data_dir, "--language", cfg_.game_language};
    if (cfg_.fullscreen) args.push_back("--fullscreen");
    std::vector<const char*> cargs;
    cargs.reserve(args.size() + 1);
    for (const std::string& arg : args) cargs.push_back(arg.c_str());
    cargs.push_back(nullptr);
    SDL_HideWindow(win_);
    SDL_Process* process = SDL_CreateProcess(cargs.data(), false);
    if (process == nullptr) {
        SDL_ShowWindow(win_);
        error_ = T("notice.game_failed");
        std::fprintf(stderr, "error: cannot start game: %s\n", SDL_GetError());
        return false;
    }
    int exit_code = 0;
    SDL_WaitProcess(process, true, &exit_code);
    SDL_DestroyProcess(process);
    SDL_ShowWindow(win_);
    SDL_RaiseWindow(win_);
    notice_ = T("notice.game_closed");
    refresh_state();
    if (page_ == Page::Saves) {
        std::string ignored;
        saves_ = list_saves(options_.data_dir, &ignored);
    }
    return exit_code == 0;
}

void Launcher::loop() {
    while (running_) {
        const Uint64 frame_start = SDL_GetTicks();
        events();
        run_script();
        if (screenshot_mode_ && script_done_ && !capture_issued_) ++settle_frames_;
        bool captured = false;
        draw_frame(captured);
        (void)captured;
        const Uint64 elapsed = SDL_GetTicks() - frame_start;
        if (!screenshot_mode_ && elapsed < 16) SDL_Delay(static_cast<Uint32>(16 - elapsed));
    }
}

}  // namespace

int run(const LauncherOptions& options) {
    Launcher launcher(options);
    return launcher.run();
}

}  // namespace wach::app::launcher
