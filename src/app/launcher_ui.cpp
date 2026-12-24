// launcher_ui.cpp - SDL3 + Dear ImGui view for the Wachenröder launcher.
//
// Layout mirrors the London Recompiled launcher: a double gold frame with
// corner jewels, a left panel with the brand and a mechanical gear emblem
// (plus the disc artwork captured by --prepare), and an icon-button menu in the
// right column.
// Colours come from the Wachenröder title screen (see launcher_core.hpp).
// Keyboard and gamepad navigation run through Dear ImGui's nav + manual pad
// mapping, and the launcher wraps the same prepare/play flow as the CLI.
#define SDL_MAIN_HANDLED
#include "app/launcher.hpp"
#include "app/saves.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
#include "app/music.hpp"
#include "app/music_audio.hpp"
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
    int capture_key_ = -1;
    Page page_ = Page::Home;
    Page last_page_ = Page::Home;
    bool ready_ = false;
    bool has_saves_ = false;
    StringTableStatus ptbr_status_;
    std::string notice_;
    std::string error_;
    std::vector<SaveFile> saves_;
    std::vector<saves::Preview> previews_;
    std::array<SDL_Texture*, saves::slots + 1> thumbs_{};
    int resume_ = 0;
    int selected_slot_ = 1;
    bool refresh_slots_ = false;
    music::Library music_lib_;
    music::PlaylistState playlist_;
    std::unique_ptr<music::MusicAudio> audio_;
    std::shared_ptr<PrepShared> music_prep_;
    bool music_prep_active_ = false;
    bool music_prep_seen_ = false;
    bool music_auto_attempted_ = false;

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
    bool pending_focus_ = true;  // focus the first widget of a newly opened page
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
    std::string pt_status_text(bool compact = false) const;
    void set_page(Page next);

    bool init_window();
    void init_fonts();
    void init_style();
    void init_script();
    void refresh_state();
    void load_art();

    void refresh_music(bool initial);
    void poll_music_prepare();
    void start_music_extract(const std::string& disc);
    std::string music_source_path() const;
    void maybe_auto_extract_music();
    const music::Track* selected_music_track() const;
    bool start_music_track(int index);
    void select_music_track(int index, bool autoplay);
    void toggle_music_playback();
    void music_next();
    void music_prev();
    void cycle_music_repeat();
    void toggle_music_shuffle();
    void set_music_volume(int volume);
    void poll_music_end();
    void stop_music_for_game();
    void music_log(const std::string& line) const;

    void events();
    void run_script();
    void release_script_input();
    void poll_prepare();
    void poll_picked_disc();
    void prepare_state(float& fraction, std::string& message, std::string& log) const;
    const saves::Preview* preview_for_slot(int slot) const;
    int default_save_slot() const;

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
    void draw_saves();
    void draw_music();
    void draw_about();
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
    capture_key_ = -1;
    page_ = next;
    notice_.clear();
    error_.clear();
}

void Launcher::store_config() { (void)save_config(launcher_config_path(options_.data_dir), cfg_); }

std::string Launcher::pt_status_text(bool compact) const {
    if (!ptbr_status_.found || ptbr_status_.total <= 0) return {};
    char line[192];
    if (compact) {
        std::snprintf(line, sizeof(line), T("home.pt_status"), ptbr_status_.approved_percent(),
                      ptbr_status_.approved, ptbr_status_.total);
    } else {
        std::snprintf(line, sizeof(line), T("language.pt_status"), ptbr_status_.approved, ptbr_status_.total,
                      ptbr_status_.approved_percent());
    }
    return line;
}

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
    // Let the first frame apply the initial keyboard/pad focus before the
    // scripted input starts, so the first token acts on the focused page item.
    if (!script_.empty()) cooldown_frames_ = 3;
}

bool Launcher::init() {
    start_ticks_ = SDL_GetTicks();
    screenshot_mode_ = !options_.screenshot_path.empty();
    if (!init_window()) return false;
    (void)load_config(launcher_config_path(options_.data_dir), cfg_, nullptr);
    // Read the shipped pt-BR table (package strings/ next to the executable,
    // cwd when running from the repo checkout, or the data folder) so the
    // Language/About/Home pages show the real approval counts.
    ptbr_status_ = find_string_table({fs::executable_directory(), fs::current_directory(), options_.data_dir,
                                      fs::parent_directory(options_.data_dir)},
                                     "pt-BR");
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
    } else if (disc_buffer_[0] == '\0') {
        const std::string recorded = music_source_path();
        if (!recorded.empty() && recorded.size() < disc_buffer_.size()) {
            std::snprintf(disc_buffer_.data(), disc_buffer_.size(), "%s", recorded.c_str());
        }
    }
    bool parsed = false;
    if (!options_.page.empty()) parsed = parse_page(options_.page, page_);
    if (!parsed) page_ = ready_ ? Page::Home : Page::Prepare;
    last_page_ = page_;
    if (page_ == Page::Music) maybe_auto_extract_music();
    if (page_ == Page::Saves) {
        std::string ignored;
        saves_ = list_saves(options_.data_dir, &ignored);
        selected_slot_ = default_save_slot();
    }
    if (!options_.press.empty()) {
        // Scripted diagnostics must not be perturbed by wherever the mouse is.
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        io.AddFocusEvent(true);
    }
    return true;
}

void Launcher::shutdown() {
    audio_.reset();
    for (auto* tex : thumbs_) if (tex) SDL_DestroyTexture(tex);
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
    previews_ = saves::previews(fs::path_from_utf8(saves_directory(options_.data_dir)));
    has_saves_ = !previews_.empty();
    for (auto*& tex : thumbs_) {
        if (tex) SDL_DestroyTexture(tex);
        tex = nullptr;
    }
    for (const auto& p : previews_) {
        auto*& tex = thumbs_[p.slot];
        tex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 160, 112);
        if (tex) {
            SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
            SDL_UpdateTexture(tex, nullptr, p.image.data(), 160 * 4);
        }
    }
    for (const SaveFile& save : saves_) {
        if (save.size > 0 && save.name == "backup_ram.bin") has_saves_ = true;
    }
    load_art();
    refresh_music(false);
}

void Launcher::prepare_state(float& fraction, std::string& message, std::string& log) const {
    fraction = 0.0f;
    message.clear();
    log.clear();
    if (prep_ != nullptr) {
        std::lock_guard<std::mutex> guard(prep_->mutex);
        fraction = prep_->fraction;
        message = prep_->message;
        log = prep_->log;
    }
}

const saves::Preview* Launcher::preview_for_slot(int slot) const {
    for (const saves::Preview& preview : previews_) {
        if (preview.slot == slot) return &preview;
    }
    return nullptr;
}

int Launcher::default_save_slot() const {
    return previews_.empty() ? 1 : previews_.front().slot;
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

// ---- music library / playback --------------------------------------------
void Launcher::music_log(const std::string& line) const {
    std::printf("[music] %s\n", line.c_str());
    std::fflush(stdout);
}

const music::Track* Launcher::selected_music_track() const {
    if (playlist_.current < 0 || playlist_.current >= static_cast<int>(music_lib_.tracks.size())) return nullptr;
    return &music_lib_.tracks[static_cast<std::size_t>(playlist_.current)];
}

std::string Launcher::music_source_path() const {
    if (!options_.disc_path.empty()) return options_.disc_path;
    return music::source_from_disc_json(options_.data_dir);
}

void Launcher::refresh_music(bool initial) {
    (void)initial;
    music_lib_ = music::inspect_library(options_.data_dir);
    const int count = static_cast<int>(music_lib_.tracks.size());
    auto available = [&](int index) {
        return index >= 0 && index < count && music_lib_.tracks[static_cast<std::size_t>(index)].available;
    };
    if (!music::parse_repeat_mode(cfg_.music_repeat, playlist_.repeat)) playlist_.repeat = music::RepeatMode::All;
    playlist_.volume = std::clamp(cfg_.music_volume, 0, 100);
    int want = playlist_.current;
    if (!available(want)) {
        if (available(cfg_.music_track)) {
            want = cfg_.music_track;
        } else {
            want = -1;
            for (int i = 0; i < count; ++i) {
                if (available(i)) {
                    want = i;
                    break;
                }
            }
        }
    }
    const bool order_ok = playlist_.order.size() == static_cast<std::size_t>(count) && playlist_.count == count;
    if (!order_ok) {
        playlist_.count = count;
        playlist_.shuffle = cfg_.music_shuffle;
        playlist_.reset(count, 1);
        if (cfg_.music_shuffle) {
            const int seed = static_cast<int>(SDL_GetTicks() & 0x7FFFFFFFu);
            playlist_.set_shuffle(true, seed != 0 ? seed : 1, want);
        } else {
            playlist_.set_shuffle(false, 1, want);
        }
        playlist_.current = want;
        playlist_.cursor = -1;
        if (want >= 0) {
            for (int i = 0; i < static_cast<int>(playlist_.order.size()); ++i) {
                if (playlist_.order[static_cast<std::size_t>(i)] == want) {
                    playlist_.cursor = i;
                    break;
                }
            }
            if (playlist_.cursor < 0) playlist_.cursor = 0;
        }
    } else {
        playlist_.select(want);
        if (want < 0) {
            playlist_.current = -1;
            playlist_.cursor = -1;
        }
    }
}

void Launcher::start_music_extract(const std::string& disc) {
    if (music_prep_active_ || disc.empty()) return;
    auto shared = std::make_shared<PrepShared>();
    shared->running = true;
    shared->message = T("music.extract.running");
    music_prep_ = shared;
    music_prep_active_ = true;
    music_prep_seen_ = false;
    notice_.clear();
    error_.clear();
    music_log("extracting library from " + disc);
    const std::string data_dir = options_.data_dir;
    std::thread([shared, disc, data_dir]() {
        music::Callbacks callbacks;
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
        const int code = music::extract(data_dir, disc, &callbacks);
        std::lock_guard<std::mutex> guard(shared->mutex);
        shared->fraction = code == 0 ? 1.0f : shared->fraction;
        shared->ok = code == 0;
        shared->running = false;
        shared->finished = true;
    }).detach();
}

void Launcher::poll_music_prepare() {
    if (!music_prep_ || !music_prep_active_) return;
    bool finished = false;
    bool ok = false;
    {
        std::lock_guard<std::mutex> guard(music_prep_->mutex);
        finished = music_prep_->finished;
        ok = music_prep_->ok;
    }
    if (!finished) return;
    music_prep_active_ = false;
    if (ok) {
        notice_ = T("notice.music_extract_done");
        music_log("library extracted");
    } else {
        error_ = T("notice.music_extract_failed");
        music_log("extraction incomplete; the game remains playable");
    }
    refresh_music(false);
}

void Launcher::maybe_auto_extract_music() {
    if (music_auto_attempted_) return;
    music_auto_attempted_ = true;
    if (!ready_ || screenshot_mode_ || music_lib_.complete || music_prep_active_) return;
    const std::string source = music_source_path();
    if (source.empty() || !fs::is_regular_file(source)) return;
    music_log("existing installation: repairing/extracting music library automatically");
    start_music_extract(source);
}

bool Launcher::start_music_track(int index) {
    if (index < 0 || index >= static_cast<int>(music_lib_.tracks.size())) return false;
    const music::Track& track = music_lib_.tracks[static_cast<std::size_t>(index)];
    if (!track.available) {
        error_ = T("notice.music_play_failed");
        return false;
    }
    if (!audio_) audio_ = std::make_unique<music::MusicAudio>();
    audio_->set_volume(static_cast<float>(std::clamp(cfg_.music_volume, 0, 100)) / 100.0f);
    const std::string path = join(music::music_directory(options_.data_dir), track.file);
    if (!audio_->play(path, track.format)) {
        error_ = std::string(T("notice.music_play_failed")) + " " + audio_->error();
        music_log("play failed: " + audio_->error());
        return false;
    }
    playlist_.select(index);
    playlist_.volume = std::clamp(cfg_.music_volume, 0, 100);
    cfg_.music_track = index;
    store_config();
    error_.clear();
    music_log("play track " + std::to_string(index) + ": " + track.title + " [" + track.source_label + "] (" +
              music::format_time(track.duration) + ")");
    return true;
}

void Launcher::select_music_track(int index, bool autoplay) {
    if (index < 0 || index >= static_cast<int>(music_lib_.tracks.size())) return;
    const music::Track& track = music_lib_.tracks[static_cast<std::size_t>(index)];
    if (!track.available) return;
    if (autoplay || (audio_ && (audio_->playing() || audio_->paused()))) {
        start_music_track(index);
        return;
    }
    playlist_.select(index);
    cfg_.music_track = index;
    store_config();
    music_log("select track " + std::to_string(index) + ": " + track.title);
}

void Launcher::toggle_music_playback() {
    if (!audio_) audio_ = std::make_unique<music::MusicAudio>();
    if (audio_->playing()) {
        audio_->pause();
        music_log("pause");
        return;
    }
    if (audio_->paused()) {
        audio_->resume();
        music_log("resume");
        return;
    }
    int index = playlist_.current;
    if (index < 0 || index >= static_cast<int>(music_lib_.tracks.size()) ||
        !music_lib_.tracks[static_cast<std::size_t>(index)].available) {
        index = -1;
        for (int i = 0; i < static_cast<int>(music_lib_.tracks.size()); ++i) {
            if (music_lib_.tracks[static_cast<std::size_t>(i)].available) {
                index = i;
                break;
            }
        }
    }
    if (index >= 0) {
        start_music_track(index);
    } else {
        error_ = T("music.empty");
    }
}

void Launcher::music_next() {
    if (playlist_.count <= 0) return;
    const int next = playlist_.next_manual();
    if (next >= 0) start_music_track(next);
}

void Launcher::music_prev() {
    if (playlist_.count <= 0) return;
    const int prev = playlist_.prev_manual();
    if (prev >= 0) start_music_track(prev);
}

void Launcher::cycle_music_repeat() {
    switch (playlist_.repeat) {
        case music::RepeatMode::Off: playlist_.repeat = music::RepeatMode::All; break;
        case music::RepeatMode::All: playlist_.repeat = music::RepeatMode::One; break;
        case music::RepeatMode::One: playlist_.repeat = music::RepeatMode::Off; break;
    }
    cfg_.music_repeat = music::repeat_mode_id(playlist_.repeat);
    store_config();
    music_log(std::string("repeat mode: ") + cfg_.music_repeat);
}

void Launcher::toggle_music_shuffle() {
    const bool next = !playlist_.shuffle;
    const int seed = static_cast<int>(SDL_GetTicks() & 0x7FFFFFFFu);
    playlist_.set_shuffle(next, seed != 0 ? seed : 1, playlist_.current);
    cfg_.music_shuffle = next;
    store_config();
    music_log(std::string("shuffle: ") + (next ? "on" : "off"));
}

void Launcher::set_music_volume(int volume) {
    const int clamped = std::clamp(volume, 0, 100);
    cfg_.music_volume = clamped;
    playlist_.volume = clamped;
    if (audio_) audio_->set_volume(static_cast<float>(clamped) / 100.0f);
    store_config();
}

void Launcher::poll_music_end() {
    if (!audio_ || !audio_->finished()) return;
    audio_->clear_finished();
    if (playlist_.count <= 0) {
        audio_->stop();
        return;
    }
    const int next = playlist_.on_finished();
    if (next < 0) {
        audio_->stop();
        music_log("playlist ended");
        return;
    }
    start_music_track(next);
}

void Launcher::stop_music_for_game() {
    if (audio_ && (audio_->playing() || audio_->paused() || audio_->has_track())) {
        audio_->stop();
        audio_->shutdown();
        music_log("stopped before launching game");
    } else if (audio_) {
        audio_->shutdown();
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
        if (capture_key_ >= 0 && e.type == SDL_EVENT_KEY_DOWN) {
            if (e.key.repeat) continue;
            if (e.key.key == SDLK_ESCAPE) capture_key_ = -1;
            else if (platform::allowed_key(e.key.scancode)) {
                platform::assign(cfg_.keys, static_cast<std::size_t>(capture_key_), e.key.scancode);
                capture_key_ = -1;
                store_config();
            }
            continue;
        }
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
    poll_music_prepare();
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
    } else if (token == "music:play") {
        toggle_music_playback();
        cooldown_frames_ = 1;
    } else if (token == "music:next") {
        music_next();
        cooldown_frames_ = 1;
    } else if (token == "music:prev") {
        music_prev();
        cooldown_frames_ = 1;
    } else if (token == "music:repeat") {
        cycle_music_repeat();
        cooldown_frames_ = 1;
    } else if (token == "music:shuffle") {
        toggle_music_shuffle();
        cooldown_frames_ = 1;
    } else if (token.rfind("music:volume:", 0) == 0) {
        set_music_volume(std::atoi(token.c_str() + 13));
        cooldown_frames_ = 1;
    } else if (token.rfind("music:select:", 0) == 0) {
        select_music_track(std::atoi(token.c_str() + 13), false);
        cooldown_frames_ = 1;
    } else if (token.rfind("music:seek:", 0) == 0) {
        if (audio_ && audio_->has_track()) audio_->seek(std::atof(token.c_str() + 11));
        cooldown_frames_ = 1;
    } else if (token.rfind("delay:", 0) == 0) {
        const int ms = std::max(1, std::atoi(token.c_str() + 6));
        const Uint64 start = SDL_GetTicks();
        while (SDL_GetTicks() - start < static_cast<Uint64>(ms)) {
            SDL_Delay(10);
            if (audio_) {
                audio_->pump();
                poll_music_end();
            }
        }
        cooldown_frames_ = 1;
    } else if (token == "quit") {
        running_ = false;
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

// ---- mechanical emblem (theme symbol replacing the old clock) --------------
// The home panel and sub-pages show a toothed gear wheel with a meshing pinion,
// spokes and a gold hub jewel, painted entirely with the ImGui draw list in the
// bronze/gold/rust palette of the Wachenröder title screen. It needs no disc
// artwork, scales cleanly and communicates the steampunk machinery of the game.
struct GearStyle {
    ImU32 face;   // recessed disc behind the teeth
    ImU32 metal;  // main tooth/spoke fill
    ImU32 metal_alt;  // alternating tooth fill for depth
    ImU32 line;   // edges and highlights
    ImU32 jewel;  // hub highlight
};

void draw_gear_wheel(ImDrawList* d, float cx, float cy, float radius, int teeth, float rotation, const GearStyle& s,
                     bool jewel, bool detail) {
    constexpr float kTau = 6.2831853f;
    const float pitch = kTau / static_cast<float>(teeth);
    const float root = radius * 0.80f;
    const float edge = std::max(1.0f, radius * 0.035f);

    // Gear face under the teeth and rim.
    d->AddCircleFilled(ImVec2(cx, cy), root, s.face, 48);

    // Teeth as trapezoids around the rim, alternating two rust/bronze tones.
    for (int i = 0; i < teeth; ++i) {
        const float a = rotation + static_cast<float>(i) * pitch;
        const float r0 = a - pitch * 0.29f;
        const float r1 = a + pitch * 0.29f;
        const float t0 = a - pitch * 0.16f;
        const float t1 = a + pitch * 0.16f;
        const ImVec2 pts[4] = {
            ImVec2(cx + std::cos(r0) * (root - edge), cy + std::sin(r0) * (root - edge)),
            ImVec2(cx + std::cos(t0) * radius, cy + std::sin(t0) * radius),
            ImVec2(cx + std::cos(t1) * radius, cy + std::sin(t1) * radius),
            ImVec2(cx + std::cos(r1) * (root - edge), cy + std::sin(r1) * (root - edge)),
        };
        d->AddConvexPolyFilled(pts, 4, (i % 2 == 0) ? s.metal : s.metal_alt);
        d->AddPolyline(pts, 4, s.line, ImDrawFlags_Closed, edge);
    }

    // Rim rings.
    d->AddCircle(ImVec2(cx, cy), root, s.line, 48, std::max(1.5f, radius * 0.055f));
    d->AddCircle(ImVec2(cx, cy), root * 0.89f, s.metal_alt, 48, std::max(1.0f, radius * 0.035f));
    d->AddCircle(ImVec2(cx, cy), root * 0.81f, s.metal, 48, std::max(1.0f, radius * 0.025f));

    // Spokes between hub and rim.
    const int spokes = 5;
    const float inner = radius * 0.30f;
    const float outer = root * 0.84f;
    const float spoke_half = radius * 0.075f;
    for (int i = 0; i < spokes; ++i) {
        const float a = rotation + static_cast<float>(i) * kTau / static_cast<float>(spokes) + pitch * 0.5f;
        const float c = std::cos(a);
        const float sn = std::sin(a);
        const float px = -sn * spoke_half;
        const float py = c * spoke_half;
        const float wide = spoke_half * 1.25f;
        const ImVec2 pts[4] = {
            ImVec2(cx + c * inner + px, cy + sn * inner + py),
            ImVec2(cx + c * outer - sn * wide, cy + sn * outer + c * wide),
            ImVec2(cx + c * outer + sn * wide, cy + sn * outer - c * wide),
            ImVec2(cx + c * inner - px, cy + sn * inner - py),
        };
        d->AddConvexPolyFilled(pts, 4, s.metal);
        d->AddPolyline(pts, 4, s.line, ImDrawFlags_Closed, std::max(0.8f, radius * 0.02f));
    }

    if (detail) {
        // Lightening holes between the spokes (large emblem only).
        for (int i = 0; i < spokes; ++i) {
            const float a = rotation + static_cast<float>(i) * kTau / static_cast<float>(spokes);
            const float wx = cx + std::cos(a) * radius * 0.52f;
            const float wy = cy + std::sin(a) * radius * 0.52f;
            d->AddCircleFilled(ImVec2(wx, wy), radius * 0.085f, s.face, 20);
            d->AddCircle(ImVec2(wx, wy), radius * 0.085f, s.line, 20, std::max(0.8f, radius * 0.018f));
        }
        // Rivets on the rim between teeth.
        for (int i = 0; i < teeth; ++i) {
            const float a = rotation + (static_cast<float>(i) + 0.5f) * pitch;
            const float rx = cx + std::cos(a) * root * 0.95f;
            const float ry = cy + std::sin(a) * root * 0.95f;
            d->AddCircleFilled(ImVec2(rx, ry), std::max(1.0f, radius * 0.022f), s.line, 8);
        }
    }

    // Hub: brass boss with a centre jewel (main wheel) or dark shaft (pinion).
    d->AddCircleFilled(ImVec2(cx, cy), radius * 0.32f, s.metal, 32);
    d->AddCircle(ImVec2(cx, cy), radius * 0.32f, s.line, 32, std::max(1.0f, radius * 0.04f));
    d->AddCircleFilled(ImVec2(cx, cy), radius * 0.21f, s.face, 28);
    if (jewel) {
        d->AddCircleFilled(ImVec2(cx, cy), radius * 0.125f, s.jewel, 24);
        d->AddCircle(ImVec2(cx, cy), radius * 0.125f, s.metal, 24, std::max(0.8f, radius * 0.02f));
    } else {
        d->AddCircleFilled(ImVec2(cx, cy), radius * 0.11f, s.metal, 20);
    }
}

void draw_emblem(ImDrawList* d, float cx, float cy, float radius) {
    const GearStyle wheel{C(kUmber, 250), C(kBronze), C(kPlaque), C(kBrass), C(kGold)};
    const GearStyle pinion{C(kCharcoal, 250), C(kBronze), C(kUmber), C(kBrass), C(kGold)};
    const float pinion_r = radius * 0.45f;
    constexpr float kAngle = 0.62f;  // pinion meshes at the lower right
    const float dist = radius * 1.02f;
    const float px = cx + std::cos(kAngle) * dist;
    const float py = cy + std::sin(kAngle) * dist;

    // Soft dark halo so the emblem sits on the panel without a hard edge.
    d->AddCircleFilled(ImVec2(cx, cy), radius * 1.02f, IM_COL32(10, 12, 12, 80), 48);
    draw_gear_wheel(d, px, py, pinion_r, 10, 0.18f, pinion, false, false);
    draw_gear_wheel(d, cx, cy, radius, 16, 0.0f, wheel, true, true);

    // Sheen on the upper-left rim.
    d->PathArcTo(ImVec2(cx, cy), radius * 0.93f, -2.65f, -1.35f, 16);
    d->PathStroke(IM_COL32(247, 246, 245, 80), 0, std::max(1.0f, radius * 0.028f));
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

float calc_wrapped_height(float font_size, const std::string& text, float wrap_width) {
    if (text.empty()) return 0.0f;
    ImFont* font = ImGui::GetFont();
    if (font == nullptr) return font_size;
    const float width = wrap_width > 24.0f ? wrap_width : 24.0f;
    return font->CalcTextSizeA(font_size, 100000.0f, width, text.c_str()).y * 1.24f;
}

// Draws *text* with word wrap into a window draw list and returns the drawn
// height. Manual drawing keeps wrapped titles/composers inside playlist rows
// from being clipped, even for very long names.
float draw_wrapped(ImDrawList* d, float font_size, ImVec2 pos, ImU32 color, const std::string& text, float wrap_width) {
    ImFont* font = ImGui::GetFont();
    if (font == nullptr || text.empty()) return 0.0f;
    const float width = wrap_width > 24.0f ? wrap_width : 24.0f;
    const float line_h = font_size * 1.24f;
    float y = pos.y;
    const char* start = text.c_str();
    const char* end = start + text.size();
    while (start < end) {
        const char* seg_end = start;
        while (seg_end < end && *seg_end != '\n') ++seg_end;
        const char* p = start;
        if (p == seg_end) {
            y += line_h;
        }
        while (p < seg_end) {
            while (p < seg_end && (*p == ' ' || *p == '\t' || *p == '\r')) ++p;
            if (p >= seg_end) break;
            const char* wrap = font->CalcWordWrapPosition(font_size, p, seg_end, width);
            if (wrap <= p) wrap = p + 1;
            if (wrap < seg_end && *wrap == ' ') ++wrap;
            std::string line(p, wrap);
            while (!line.empty() && (line.back() == ' ' || line.back() == '\r')) line.pop_back();
            if (!line.empty()) {
                d->AddText(font, font_size, ImVec2(pos.x, y), color, line.c_str());
                y += line_h;
            }
            p = wrap;
        }
        if (seg_end >= end) break;
        start = seg_end + 1;
    }
    return y - pos.y;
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
            draw_emblem(d, cx, top + (bottom - top) * 0.5f, 62.0f * scale);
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
        // Compact mechanical emblem under the RECOMPILADO ornament.
        const float emblem_y = cy + 280.0f * scale;
        draw_emblem(d, cx, emblem_y, 22.0f * scale);
    } else {
        // Sub-pages show the large mechanical emblem of the game theme.
        const float emblem_cy = cy + 6.0f * scale;
        draw_emblem(d, cx, emblem_cy, 122.0f * scale);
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
    } else if (std::strcmp(icon, "pause") == 0) {
        d->AddRectFilled(ImVec2(x - 6, y - 8), ImVec2(x - 2, y + 8), color);
        d->AddRectFilled(ImVec2(x + 2, y - 8), ImVec2(x + 6, y + 8), color);
    } else if (std::strcmp(icon, "prev") == 0) {
        d->AddRectFilled(ImVec2(x - 9, y - 7), ImVec2(x - 6, y + 7), color);
        d->AddTriangleFilled(ImVec2(x - 1, y - 7), ImVec2(x - 1, y + 7), ImVec2(x - 7, y), color);
        d->AddTriangleFilled(ImVec2(x + 7, y - 7), ImVec2(x + 7, y + 7), ImVec2(x + 1, y), color);
    } else if (std::strcmp(icon, "next") == 0) {
        d->AddRectFilled(ImVec2(x + 6, y - 7), ImVec2(x + 9, y + 7), color);
        d->AddTriangleFilled(ImVec2(x + 1, y - 7), ImVec2(x + 1, y + 7), ImVec2(x + 7, y), color);
        d->AddTriangleFilled(ImVec2(x - 7, y - 7), ImVec2(x - 7, y + 7), ImVec2(x - 1, y), color);
    } else if (std::strcmp(icon, "music") == 0) {
        d->AddCircleFilled(ImVec2(x - 3.5f, y + 5), 3.6f, color);
        d->AddLine(ImVec2(x, y + 5), ImVec2(x, y - 8.5f), color, 1.8f);
        d->AddLine(ImVec2(x, y - 8.5f), ImVec2(x + 6.5f, y - 5.5f), color, 1.8f);
        d->AddLine(ImVec2(x + 6.5f, y - 5.5f), ImVec2(x + 6.5f, y - 1.5f), color, 1.8f);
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
    } else if (std::strcmp(icon, "prepare") == 0) {
        // Disc/import arrow dropping into a tray (same idea as the London import icon).
        d->AddLine(ImVec2(x, y - 9), ImVec2(x, y + 3), color, 1.8f);
        d->AddTriangleFilled(ImVec2(x - 5, y - 1), ImVec2(x + 5, y - 1), ImVec2(x, y + 5), color);
        d->AddLine(ImVec2(x - 8, y + 8), ImVec2(x + 8, y + 8), color, 1.8f);
    } else if (std::strcmp(icon, "about") == 0) {
        d->AddCircle(ImVec2(x, y), 8.5f, color, 24, 1.5f);
        d->AddCircleFilled(ImVec2(x, y - 4.5f), 1.4f, color);
        d->AddLine(ImVec2(x, y - 1.0f), ImVec2(x, y + 5.0f), color, 1.8f);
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
        case MenuId::Saves: {
            set_page(Page::Saves);
            std::string ignored;
            saves_ = list_saves(options_.data_dir, &ignored);
            refresh_state();
            selected_slot_ = default_save_slot();
            break;
        }
        case MenuId::About: set_page(Page::About); break;
        case MenuId::Music:
            set_page(Page::Music);
            refresh_music(false);
            maybe_auto_extract_music();
            break;
        case MenuId::Quit: running_ = false; break;
    }
}

void Launcher::draw_home() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    const ImVec4 blue(0.63f, 0.63f, 0.97f, 1.0f);
    const std::span<const MenuEntry> menu = home_menu();

    // Main action panel: game status and the two main actions (Play/Prepare and
    // Continue) in a highlighted card, with the launcher pages listed below.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.045f, 0.035f, 0.028f, 0.78f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 6.0f));
    ImGui::BeginChild("home_panel", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, 0);
    if (pending_focus_) {
        ImGui::SetKeyboardFocusHere();
        pending_focus_ = false;
    }
    if (ready_) {
        ImGui::TextColored(gold, "%s", T("status.ready"));
    } else {
        ImGui::TextColored(blue, "%s", T(prep_active_ ? "status.preparing" : "status.unprepared"));
        ImGui::TextWrapped("%s", T("home.lead"));
    }
    if (cfg_.game_language == "pt-BR") {
        const std::string status_line = pt_status_text(true);
        if (!status_line.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(gold, "%s", status_line.c_str());
            ImGui::PopTextWrapPos();
        }
    }
    if (prep_active_) {
        // Progress line for the home card; details stay on the prepare page.
        float fraction = 0.0f;
        std::string message, log;
        prepare_state(fraction, message, log);
        ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f));
        if (!message.empty()) ImGui::TextUnformatted(message.c_str());
    }
    if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
    if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());
    ImGui::Spacing();
    if (!menu.empty()) {
        const MenuEntry& play = menu[0];
        const char* label = T(ready_ ? play.label_key : "menu.prepare");
        if (action_button(label, ready_ ? play.icon : "prepare", true, 52.0f, true)) handle_menu(play.id);
    }
    if (menu.size() > 1) {
        const MenuEntry& cont = menu[1];
        if (action_button(T(cont.label_key), cont.icon, false, 40.0f, has_saves_)) handle_menu(cont.id);
        if (!has_saves_) ImGui::TextDisabled("%s", T("home.saves_none"));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    ImGui::Spacing();
    for (std::size_t i = 2; i < menu.size(); ++i) {
        const MenuEntry& entry = menu[i];
        if (action_button(T(entry.label_key), entry.icon, false, 36.0f, true)) handle_menu(entry.id);
    }
}

void Launcher::draw_prepare() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    const ImVec4 ash(0.66f, 0.61f, 0.53f, 1.0f);
    float fraction = 0.0f;
    std::string message;
    std::string log;
    prepare_state(fraction, message, log);
    const bool busy = prep_active_;

    // Info/warning card: local-only processing, requirements and time.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.045f, 0.035f, 0.028f, 0.78f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 5.0f));
    ImGui::BeginChild("prepare_intro", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, 0);
    ImGui::TextWrapped("%s", T("prepare.intro"));
    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("prepare.requirements"));
    ImGui::PopStyleColor();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    ImGui::Spacing();

    if (!error_.empty()) {
        ImGui::TextWrapped("%s", error_.c_str());
        if (!log.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ash);
            ImGui::TextUnformatted(T("prepare.log"));
            ImGui::PopStyleColor();
            std::string tail = log;
            if (tail.size() > 1400) tail = tail.substr(tail.size() - 1400);
            ImGui::TextWrapped("%s", tail.c_str());
        }
        ImGui::Spacing();
    }

    if (ready_ && !busy) {
        ImGui::PushStyleColor(ImGuiCol_Text, gold);
        ImGui::TextWrapped("%s", notice_.empty() ? T("prepare.done") : notice_.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (action_button(T("menu.play"), "play", true, 46.0f, true)) launch_game(false);
        ImGui::Spacing();
    }

    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextUnformatted(T("prepare.disc_label"));
    ImGui::PopStyleColor();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(T("prepare.choose"), ImVec2(-1.0f, 34.0f))) {
        static const SDL_DialogFileFilter filters[2] = {{"Wachenröder disc", "chd;cue;bin;iso"}, {"All files", "*"}};
        SDL_ShowOpenFileDialog(on_disc_picked, nullptr, win_, filters, 2, nullptr, false);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("prepare.manual_hint"));
    ImGui::PopStyleColor();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##disc", disc_buffer_.data(), disc_buffer_.size())) {
        disc_buffer_[disc_buffer_.size() - 1] = '\0';
    }
    if (disc_buffer_[0] == '\0') ImGui::TextDisabled("%s", T("prepare.none"));
    ImGui::Spacing();
    const bool can_start = disc_buffer_[0] != '\0' && !busy;
    if (ready_) {
        if (action_button(T("prepare.rebuild"), "prepare", false, 38.0f, can_start)) start_prepare(true);
    } else {
        if (action_button(T("prepare.start"), "play", true, 44.0f, can_start)) start_prepare(false);
    }
    ImGui::EndDisabled();

    if (busy) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.045f, 0.035f, 0.028f, 0.78f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 5.0f));
        ImGui::BeginChild("prepare_progress", ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, 0);
        ImGui::TextColored(gold, "%s", T("prepare.running"));
        ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f));
        if (!message.empty()) ImGui::TextWrapped("%s", message.c_str());
        if (!log.empty()) {
            std::string tail = log;
            if (tail.size() > 1200) tail = tail.substr(tail.size() - 1200);
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, ash);
            ImGui::TextWrapped("%s", tail.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
}

void Launcher::draw_settings() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    const ImVec4 ash(0.66f, 0.61f, 0.53f, 1.0f);

    // Display: only the options that matter to players. Integer scaling and
    // sharp pixels are fixed defaults and old launcher.json values stay valid.
    ImGui::SeparatorText(T("settings.display"));
    if (ImGui::Checkbox(T("settings.fullscreen"), &cfg_.fullscreen)) store_config();
    if (ImGui::Checkbox("VSync", &cfg_.vsync)) store_config();
    ImGui::Spacing();
    ImGui::TextUnformatted(T("settings.aspect"));
    const char* aspects[]{T("settings.native"), "4:3", T("settings.stretch")};
    int aspect = cfg_.aspect == "native" ? 0 : cfg_.aspect == "4:3" ? 1 : 2;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##aspect", &aspect, aspects, 3)) {
        cfg_.aspect = aspect == 0 ? "native" : aspect == 1 ? "4:3" : "stretch";
        store_config();
    }
    ImGui::Spacing();
    ImGui::SeparatorText(T("settings.performance"));
    ImGui::TextUnformatted(T("settings.speed"));
    int speed = cfg_.speed == 4 ? 1 : 0;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##speed", &speed, "2x\0" "4x\0")) {
        cfg_.speed = speed ? 4 : 2;
        store_config();
    }
    if (ImGui::Checkbox(T("settings.rewind"), &cfg_.rewind)) store_config();
    if (ImGui::Checkbox(T("settings.states"), &cfg_.states)) store_config();
    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("settings.note"));
    ImGui::PopStyleColor();
    ImGui::Spacing();
    ImGui::SeparatorText(T("settings.audio"));
    int game_volume = cfg_.game_audio_volume;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderInt("##game_audio_volume", &game_volume, 0, 100, "")) {
        cfg_.game_audio_volume = game_volume;
        if (game_volume > 0) cfg_.game_audio_mute = false;
        store_config();
    }
    ImGui::Text("%s: %d%%", T("settings.game_audio_volume"), cfg_.game_audio_mute ? 0 : cfg_.game_audio_volume);
    if (ImGui::Checkbox(T("settings.game_audio_mute"), &cfg_.game_audio_mute)) store_config();
    ImGui::Spacing();
    ImGui::SeparatorText(T("settings.data"));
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
    ImGui::TextColored(gold, "%s", T("controls.game"));
    ImGui::TextWrapped("%s", T("controls.bind"));
    if (ImGui::Button(T("controls.reset"))) {
        capture_key_ = -1;
        cfg_.keys = platform::default_keys;
        cfg_.pads = platform::default_pads;
        store_config();
    }
    auto pad_name = [this](int code) -> std::string { return gamepad_binding_label(code, cfg_.ui_language); };
    if (ImGui::BeginTable("mapping", 3, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Saturn", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn(T("controls.column.keyboard"));
        ImGui::TableSetupColumn(T("controls.column.gamepad"));
        ImGui::TableHeadersRow();
        for (std::size_t i = 0; i < cfg_.keys.size(); ++i) {
            int row = static_cast<int>(i);
            ImGui::PushID(row);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(platform::actions[i]);
            ImGui::TableNextColumn();
            const auto name = SDL_GetScancodeName(static_cast<SDL_Scancode>(cfg_.keys[i]));
            std::string label = capture_key_ == row ? "..." : *name ? name : "?";
            if (ImGui::Button((label + "###key").c_str(), ImVec2(-1, 0))) capture_key_ = row;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            const std::string pad_label = pad_name(cfg_.pads[i]);
            if (ImGui::BeginCombo("##button", pad_label.c_str())) {
                capture_key_ = -1;
                for (int id = platform::right_trigger; id < SDL_GAMEPAD_BUTTON_COUNT; ++id) {
                    const std::string option = pad_name(id);
                    if (ImGui::Selectable((option + "##pad-" + std::to_string(id)).c_str(), cfg_.pads[i] == id)) {
                        platform::assign(cfg_.pads, i, id);
                        store_config();
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    ImGui::TextWrapped("%s", T("controls.note"));
    ImGui::TextColored(gold, "%s", T("controls.launcher"));
    draw_bindings(launcher_bindings());
}

void Launcher::draw_language() {
    const ImVec4 ash(0.66f, 0.61f, 0.53f, 1.0f);
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    ImGui::SeparatorText(T("language.ui"));
    for (const UiLocale& locale : ui_locales()) {
        const bool selected = cfg_.ui_language == locale.id;
        if (ImGui::Selectable(locale.name, selected, 0, ImVec2(0.0f, 32.0f))) {
            cfg_.ui_language = locale.id;
            store_config();
        }
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("language.ui_note"));
    ImGui::PopStyleColor();
    ImGui::Spacing();
    ImGui::SeparatorText(T("language.game"));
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
        std::snprintf(label, sizeof(label), "%s  ·  %s", T(locale.label_key), locale.id);
        if (ImGui::Selectable(label, selected, 0, ImVec2(0.0f, 32.0f))) {
            cfg_.game_language = locale.id;
            store_config();
        }
    }
    if (cfg_.game_language == "pt-BR") {
        ImGui::PushStyleColor(ImGuiCol_Text, gold);
        ImGui::TextWrapped("%s", T("language.ai_notice"));
        const std::string status_line = pt_status_text();
        if (!status_line.empty()) ImGui::TextWrapped("%s", status_line.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("language.game_note"));
    ImGui::TextWrapped("%s", T("language.shared_save"));
    ImGui::PopStyleColor();
}

void Launcher::draw_saves() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    const ImVec4 ash(0.66f, 0.61f, 0.53f, 1.0f);
    if (selected_slot_ < 1 || selected_slot_ > saves::slots) selected_slot_ = default_save_slot();

    if (!notice_.empty()) ImGui::TextWrapped("%s", notice_.c_str());
    if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());

    // Slot list on the left, preview and load action on the right. Widths are
    // proportional so the right column stays readable in the 1040x720 window.
    const float table_w = std::max(240.0f, ImGui::GetContentRegionAvail().x);
    if (ImGui::BeginTable("saves_layout", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody)) {
        ImGui::TableSetupColumn("slots", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableSetupColumn("preview", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableNextColumn();
        for (int slot = 1; slot <= saves::slots; ++slot) {
            const bool has_preview = preview_for_slot(slot) != nullptr;
            const char* kind = slot == 1 ? T("saves.auto") : T("saves.manual");
            char label[128];
            std::snprintf(label, sizeof(label), T("saves.slot_label"), slot, kind);
            if (!has_preview) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.66f, 0.61f, 0.53f, 0.8f));
            if (ImGui::Selectable((std::string(label) + "##slot").c_str(), slot == selected_slot_, 0,
                                  ImVec2(0.0f, 27.0f))) {
                selected_slot_ = slot;
            }
            if (!has_preview) ImGui::PopStyleColor();
        }

        ImGui::TableNextColumn();
        const saves::Preview* chosen = preview_for_slot(selected_slot_);
        if (chosen != nullptr) {
            const int slot = chosen->slot;
            const float w = std::clamp(table_w * 0.36f, 96.0f, 200.0f);
            const float h = w * 112.0f / 160.0f;
            if (thumbs_[slot] != nullptr) {
                ImGui::Image(reinterpret_cast<ImTextureID>(thumbs_[slot]), ImVec2(w, h));
            } else {
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + w, p.y + h), C(kObsidian));
                ImGui::GetWindowDrawList()->AddRect(p, ImVec2(p.x + w, p.y + h), C(kBrass));
                ImGui::Dummy(ImVec2(w, h));
            }
            char frame_line[96];
            std::snprintf(frame_line, sizeof(frame_line), T("saves.frame"), static_cast<unsigned>(chosen->frame));
            ImGui::TextDisabled("%s", frame_line);
            const std::string stamp = format_local_time(chosen->modified);
            if (!stamp.empty()) ImGui::TextDisabled("%s", stamp.c_str());
            if (chosen->previous) {
                ImGui::PushStyleColor(ImGuiCol_Text, gold);
                ImGui::TextWrapped("%s", T("saves.recovered"));
                ImGui::PopStyleColor();
            }
            ImGui::Spacing();
            if (action_button(T("saves.load"), "play", true, 38.0f, true)) resume_ = slot;
        } else {
            ImGui::TextDisabled("%s", T("saves.empty_slot"));
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("saves.note"));
    ImGui::PopStyleColor();
    if (previews_.empty()) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ash);
        ImGui::TextWrapped("%s", T("saves.empty"));
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();
    if (!saves_.empty()) {
        ImGui::SeparatorText(T("saves.files_title"));
        for (const SaveFile& save : saves_) {
            ImGui::TextWrapped("%s", save.name.c_str());
            ImGui::TextDisabled("%s   |   %s", format_byte_size(save.size, cfg_.ui_language).c_str(),
                                save.modified.c_str());
        }
    }
    if (ImGui::Button(T("saves.refresh"), ImVec2(-1.0f, 32.0f))) {
        refresh_slots_ = true;
    }
}

const char* music_credit_key(const std::string& status) {
    if (status == "confirmed") return "music.credit.confirmed";
    if (status == "main-theme") return "music.credit.main_theme";
    if (status == "arrangement") return "music.credit.arrangement";
    if (status == "collective") return "music.credit.collective";
    if (status == "unconfirmed") return "music.credit.unconfirmed";
    return nullptr;
}

void Launcher::draw_music() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    const ImVec4 ash(0.66f, 0.61f, 0.53f, 1.0f);
    const ImVec4 ivory(0.97f, 0.96f, 0.96f, 1.0f);

    if (!notice_.empty()) ImGui::TextColored(gold, "%s", notice_.c_str());
    if (!error_.empty()) ImGui::TextWrapped("%s", error_.c_str());

    // ---- library status / extraction panel (incomplete or missing) --------
    if (music_lib_.complete) {
        char count_line[128];
        std::snprintf(count_line, sizeof(count_line), T("music.library.count"), music_lib_.valid_tracks);
        ImGui::TextColored(ash, "%s", count_line);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, ash);
        ImGui::TextWrapped("%s", T("music.extract.intro"));
        ImGui::PopStyleColor();
        if (music_lib_.present && music_lib_.valid_tracks > 0) {
            char partial[192];
            std::snprintf(partial, sizeof(partial), T("music.library.partial"), music_lib_.valid_tracks,
                          music_lib_.total_tracks);
            ImGui::PushStyleColor(ImGuiCol_Text, gold);
            ImGui::TextWrapped("%s", partial);
            ImGui::PopStyleColor();
        }
        if (!ready_) {
            ImGui::TextWrapped("%s", T("status.unprepared"));
        } else {
            ImGui::TextUnformatted(T("prepare.disc_label"));
            const bool editable = !music_prep_active_;
            ImGui::BeginDisabled(!editable);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##music_disc", disc_buffer_.data(), disc_buffer_.size())) {
                disc_buffer_[disc_buffer_.size() - 1] = '\0';
            }
            if (disc_buffer_[0] == '\0') ImGui::TextDisabled("%s", T("prepare.none"));
            ImGui::PushStyleColor(ImGuiCol_Text, ash);
            ImGui::TextWrapped("%s", T("prepare.manual_hint"));
            ImGui::PopStyleColor();
            if (ImGui::Button(T("prepare.choose"), ImVec2(-1.0f, 32.0f))) {
                static const SDL_DialogFileFilter filters[2] = {{"Wachenröder disc", "chd;cue;bin;iso"},
                                                                {"All files", "*"}};
                SDL_ShowOpenFileDialog(on_disc_picked, nullptr, win_, filters, 2, nullptr, false);
            }
            const bool can_extract = disc_buffer_[0] != '\0' && !music_prep_active_;
            ImGui::Spacing();
            if (action_button(T("music.extract.start"), "music", true, 42.0f, can_extract)) {
                start_music_extract(std::string(disc_buffer_.data()));
            }
            ImGui::EndDisabled();
            if (music_prep_active_) {
                float fraction = 0.0f;
                std::string message;
                std::string log;
                if (music_prep_ != nullptr) {
                    std::lock_guard<std::mutex> guard(music_prep_->mutex);
                    fraction = music_prep_->fraction;
                    message = music_prep_->message;
                    log = music_prep_->log;
                }
                ImGui::Spacing();
                ImGui::TextColored(gold, "%s", T("music.extract.running"));
                ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f));
                if (!message.empty()) ImGui::TextUnformatted(message.c_str());
                if (!log.empty()) {
                    std::string tail = log;
                    if (tail.size() > 900) tail = tail.substr(tail.size() - 900);
                    ImGui::Separator();
                    ImGui::TextWrapped("%s", tail.c_str());
                }
            }
        }
    }

    // ---- now playing / controls --------------------------------------------
    // Empty/missing library: one empty-state line after the extraction panel
    // (no blank playlist box and no repeated message).
    if (music_lib_.tracks.empty()) {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", T("music.empty"));
        return;
    }
    const music::Track* track = selected_music_track();
    if (track != nullptr) {
        if (music_lib_.usable) ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.04f, 0.05f, 0.05f, 0.94f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 9.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 3.0f));
        ImGui::BeginChild("music_now_card", ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened, 0);
        const bool playing = audio_ && audio_->playing();
        const bool paused = audio_ && audio_->paused();
        const char* caption_key = playing ? "music.caption.playing" : (paused ? "music.caption.paused" : "music.caption.selected");
        ImGui::PushFont(ImGui::GetFont(), 15.5f);
        ImGui::TextColored(gold, "%s", T(caption_key));
        ImGui::PopFont();

        ImGui::PushFont(display_font_ != nullptr ? display_font_ : ImGui::GetFont(), 22.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, gold);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(track->title.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::PopFont();

        std::string source_line = track->source_label;
        if (track->album_track > 0) source_line += "  ·  MJCA-00028 nº " + std::to_string(track->album_track);
        const std::string composer_line =
            std::string(T("music.composer")) + ": " +
            (track->composer.empty() ? std::string(T("music.unknown_composer")) : track->composer);
        ImGui::PushFont(ImGui::GetFont(), 14.8f);
        ImGui::PushStyleColor(ImGuiCol_Text, ash);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(source_line.c_str());
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Text, ivory);
        ImGui::TextUnformatted(composer_line.c_str());
        ImGui::PopStyleColor();
        if (const char* credit_key = music_credit_key(track->credit_status)) {
            ImGui::PushFont(ImGui::GetFont(), 13.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, ash);
            ImGui::TextUnformatted(T(credit_key));
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
        ImGui::PopTextWrapPos();
        ImGui::PopFont();

        const double duration = track->duration > 0.0 ? track->duration : (audio_ ? audio_->duration() : 0.0);
        double position = (audio_ && audio_->has_track()) ? audio_->position() : 0.0;
        position = std::clamp(position, 0.0, std::max(duration, 0.0));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(music::format_time(position).c_str());
        ImGui::SameLine();
        const float time_w = 46.0f;
        float slider_w = ImGui::GetContentRegionAvail().x - time_w - 8.0f;
        if (slider_w < 80.0f) slider_w = 80.0f;
        ImGui::SetNextItemWidth(slider_w);
        float value = static_cast<float>(position);
        const float max_value = static_cast<float>(std::max(duration, 0.1));
        if (ImGui::SliderFloat("##music_progress", &value, 0.0f, max_value, "",
                               ImGuiSliderFlags_NoRoundToFormat | ImGuiSliderFlags_AlwaysClamp)) {
            if (audio_ && audio_->has_track()) audio_->seek(static_cast<double>(value));
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(music::format_time(duration).c_str());

        const auto control = [&](const char* id, const char* label, bool primary, float width, float font_size) -> bool {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 6.0f));
            if (primary) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.94f, 0.78f, 0.53f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.88f, 0.68f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.82f, 0.65f, 0.38f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.04f, 0.05f, 0.05f, 1.0f));
            }
            ImGui::PushFont(ImGui::GetFont(), font_size);
            // Hidden label + stable ID: the visible text changes (Reproduzir /
            // Pausar, repeat/shuffle states) without losing keyboard focus.
            const bool pressed = ImGui::Button(id, ImVec2(width, 30.0f));
            ImFont* font = ImGui::GetFont();
            const float fs = ImGui::GetFontSize();
            const ImVec2 a = ImGui::GetItemRectMin();
            const ImVec2 b = ImGui::GetItemRectMax();
            const ImVec2 text_size = font->CalcTextSizeA(fs, 10000.0f, 0.0f, label);
            const ImVec2 text_pos(a.x + (b.x - a.x - text_size.x) * 0.5f, a.y + (b.y - a.y - text_size.y) * 0.5f);
            ImGui::GetWindowDrawList()->AddText(font, fs, text_pos,
                                                 primary ? IM_COL32(15, 17, 17, 255) : C(kGold), label);
            ImGui::PopFont();
            if (primary) ImGui::PopStyleColor(4);
            ImGui::PopStyleVar();
            return pressed;
        };

        const float gap = 8.0f;
        float avail_w = ImGui::GetContentRegionAvail().x;
        if (avail_w < 180.0f) avail_w = 180.0f;
        const float third = (avail_w - gap * 2.0f) / 3.0f;
        if (control("##music_prev", T("music.prev"), false, third, 15.5f)) music_prev();
        ImGui::SameLine(0.0f, gap);
        if (control("##music_play", playing ? T("music.pause") : T("music.play"), true, third, 15.5f)) {
            toggle_music_playback();
        }
        ImGui::SameLine(0.0f, gap);
        if (control("##music_next", T("music.next"), false, third, 15.5f)) music_next();

        ImGui::Spacing();
        const char* repeat_key = playlist_.repeat == music::RepeatMode::Off   ? "music.repeat.off_label"
                                 : playlist_.repeat == music::RepeatMode::One ? "music.repeat.one_label"
                                                                             : "music.repeat.all_label";
        const float half = (avail_w - gap) / 2.0f;
        if (control("##music_repeat", T(repeat_key), false, half, 13.8f)) cycle_music_repeat();
        ImGui::SameLine(0.0f, gap);
        if (control("##music_shuffle",
                    T(playlist_.shuffle ? "music.shuffle.on_label" : "music.shuffle.off_label"), false, half, 13.8f)) {
            toggle_music_shuffle();
        }

        ImGui::Spacing();
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(ImGui::GetFont(), 14.5f);
        ImGui::Text("%s: %d%%", T("music.volume"), cfg_.music_volume);
        ImGui::PopFont();
        ImGui::SameLine();
        float volume_w = ImGui::GetContentRegionAvail().x;
        if (volume_w < 80.0f) volume_w = 80.0f;
        ImGui::SetNextItemWidth(volume_w);
        int volume = cfg_.music_volume;
        if (ImGui::SliderInt("##music_volume", &volume, 0, 100, "")) set_music_volume(volume);
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    } else {
        ImGui::TextWrapped("%s", T("music.empty"));
    }

    // ---- playlist -----------------------------------------------------------
    ImGui::Spacing();
    ImGui::TextColored(gold, "%s", T("music.playlist"));
    ImGui::SameLine();
    ImGui::TextDisabled("(%d)", static_cast<int>(music_lib_.tracks.size()));
    float remaining = ImGui::GetContentRegionAvail().y;
    const float list_h = remaining > 176.0f ? remaining - 62.0f : 114.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
    ImGui::BeginChild("music_list", ImVec2(0.0f, list_h),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened, 0);
    for (std::size_t i = 0; i < music_lib_.tracks.size(); ++i) {
        const music::Track& item = music_lib_.tracks[i];
        if (item.category == music::TrackCategory::ShortCue &&
            (i == 0 || music_lib_.tracks[i - 1].category != music::TrackCategory::ShortCue)) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, gold);
            ImGui::TextWrapped("%s", T("music.short_section"));
            ImGui::PopStyleColor();
            ImGui::Separator();
        }
        const float width = ImGui::GetContentRegionAvail().x;
        const float pad_x = 8.0f, pad_y = 5.0f;
        const float num_w = 32.0f, dur_w = 48.0f;
        const float text_w = std::max(80.0f, width - num_w - dur_w - pad_x * 2.0f - 4.0f);
        const float title_size = 16.5f, comp_size = 13.5f;
        const std::string composer_text = item.composer.empty() ? T("music.unknown_composer") : item.composer;
        const float title_h = calc_wrapped_height(title_size, item.title, text_w);
        const float comp_h = calc_wrapped_height(comp_size, composer_text, text_w);
        const float row_h = std::max(38.0f, pad_y * 2.0f + title_h + 1.0f + comp_h);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const bool selected = static_cast<int>(i) == playlist_.current;
        ImGui::PushID(static_cast<int>(i));
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.24f, 0.17f, 0.13f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.29f, 0.21f, 0.16f, 0.95f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.29f, 0.21f, 0.16f, 1.0f));
        const bool pressed = ImGui::Selectable("##track", selected, ImGuiSelectableFlags_AllowDoubleClick,
                                               ImVec2(width, row_h));
        if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
            // Center the keyboard-focused row so tall wrapped titles/composers
            // are never clipped by the playlist viewport edge.
            ImGui::SetScrollHereY(0.5f);
        }
        ImGui::PopStyleColor(3);
        ImGui::PopID();
        ImDrawList* d = ImGui::GetWindowDrawList();
        if (selected) {
            d->AddRect(pos, ImVec2(pos.x + width, pos.y + row_h), C(kBrass, 160), 2.0f, 0, 1.0f);
            draw_jewel(d, pos.x + 7.0f, pos.y + row_h * 0.5f, 3.5f, C(kGold));
        }
        char number[16];
        std::snprintf(number, sizeof(number), "%d", static_cast<int>(i) + 1);
        ImFont* font = ImGui::GetFont();
        const float num_text_w = font->CalcTextSizeA(15.0f, 10000.0f, 0.0f, number).x;
        d->AddText(font, 15.0f, ImVec2(pos.x + pad_x + (num_w - 8.0f - num_text_w), pos.y + pad_y + 1.0f),
                   C(selected ? kGold : kAsh, 220), number);
        const ImU32 title_color = !item.available ? C(kAsh, 130) : (selected ? C(kGold) : C(kIvory));
        float y = pos.y + pad_y;
        y += draw_wrapped(d, title_size, ImVec2(pos.x + pad_x + num_w, y), title_color, item.title, text_w);
        draw_wrapped(d, comp_size, ImVec2(pos.x + pad_x + num_w, y + 1.0f), C(kAsh, item.available ? 230 : 130),
                     composer_text, text_w);
        const std::string duration_text = music::format_time(item.duration);
        const float dur_text_w = font->CalcTextSizeA(15.0f, 10000.0f, 0.0f, duration_text.c_str()).x;
        d->AddText(font, 15.0f, ImVec2(pos.x + width - dur_w + (dur_w - dur_text_w - 4.0f), pos.y + pad_y + 1.0f),
                   C(kAsh, item.available ? 205 : 130), duration_text.c_str());
        if (pressed && item.available) start_music_track(static_cast<int>(i));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

void Launcher::draw_about() {
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    const ImVec4 ash(0.66f, 0.61f, 0.53f, 1.0f);
    ImGui::TextWrapped("%s", T("about.tagline"));
    ImGui::Spacing();

    ImGui::SeparatorText(T("about.credits"));
    ImGui::TextWrapped("%s", T("about.game"));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", T("about.music"));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", T("about.disclaimer"));
    ImGui::Spacing();

    ImGui::SeparatorText(T("about.shortcuts"));
    const auto shortcut = [&](const char* keys, const char* key) {
        const float column = std::max(150.0f, ImGui::CalcTextSize(keys).x + 28.0f);
        ImGui::TextUnformatted(keys);
        ImGui::SameLine(column);
        ImGui::TextWrapped("%s", T(key));
    };
    shortcut("F2", "about.shortcut.rewind");
    shortcut("F3", "about.shortcut.fast");
    shortcut("F5 / F6", "about.shortcut.save");
    shortcut("F9 / F10", "about.shortcut.load");
    shortcut("Esc / Guide", "about.shortcut.quit");
    ImGui::Spacing();

    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("about.tools"));
    ImGui::PopStyleColor();
    if (cfg_.ui_language == "pt-BR" || cfg_.game_language == "pt-BR") {
        ImGui::PushStyleColor(ImGuiCol_Text, gold);
        ImGui::TextWrapped("%s", T("language.ai_notice"));
        if (cfg_.game_language == "pt-BR") {
            const std::string status_line = pt_status_text();
            if (!status_line.empty()) ImGui::TextWrapped("%s", status_line.c_str());
        }
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    if (ImGui::Button(T("about.github"), ImVec2(-1.0f, 32.0f))) {
        SDL_OpenURL("https://github.com/akaboshi2234/wachenroeder-recomp");
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ash);
    ImGui::TextWrapped("%s", T("about.github_hint"));
    ImGui::PopStyleColor();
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
    if (page_ != last_page_) {
        ImGui::SetScrollY(0.0f);
        pending_focus_ = true;
    }
    const ImVec4 gold(0.94f, 0.78f, 0.53f, 1.0f);
    if (home && split <= 0.0f) {
        ImGui::PushFont(display_font_ != nullptr ? display_font_ : ImGui::GetFont(), dim.x < 600.0f ? 30.0f : 40.0f);
        ImGui::TextColored(gold, "%s", T("brand.title"));
        ImGui::PopFont();
        ImGui::TextDisabled("%s", T("brand.subtitle"));
        ImGui::Separator();
    }
    if (page_ != Page::Home) {
        if (pending_focus_) {
            ImGui::SetKeyboardFocusHere();
            pending_focus_ = false;
        }
        if (ImGui::Button(T("back"), ImVec2(96.0f, 32.0f))) set_page(Page::Home);
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(gold, "%s", T(page_title_key(page_)));
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }
    switch (page_) {
        case Page::Home: draw_home(); break;
        case Page::Prepare: draw_prepare(); break;
        case Page::Settings: draw_settings(); break;
        case Page::Controls: draw_controls(); break;
        case Page::Language: draw_language(); break;
        case Page::Saves: draw_saves(); break;
        case Page::Music: draw_music(); break;
        case Page::About: draw_about(); break;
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
    if (screenshot_mode_) return false;
    std::vector<std::string> args = {exe_path(), "--play", "--data", options_.data_dir, "--language", cfg_.game_language};
    if (cfg_.game_audio_mute || cfg_.game_audio_volume > 0) {
        args.push_back("--audio-volume");
        args.push_back(std::to_string(cfg_.game_audio_mute ? 0 : cfg_.game_audio_volume));
    }
    if (continue_save && !previews_.empty()) {
        args.push_back("--load-slot");
        args.push_back(std::to_string(resume_ ? resume_ : previews_.front().slot));
    }
    if (cfg_.fullscreen) args.push_back("--fullscreen");
    std::vector<const char*> cargs;
    cargs.reserve(args.size() + 1);
    for (const std::string& arg : args) cargs.push_back(arg.c_str());
    cargs.push_back(nullptr);
    // Stop launcher music and release the audio device before the game starts
    // so the two never overlap.
    stop_music_for_game();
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
    if (exit_code) error_ = T("notice.game_failed");
    else notice_ = T("notice.game_closed");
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
        if (audio_) {
            audio_->pump();
            poll_music_end();
        }
        if (screenshot_mode_ && script_done_ && !capture_issued_) ++settle_frames_;
        bool captured = false;
        draw_frame(captured);
        if (resume_) { launch_game(true); resume_ = 0; }
        if (refresh_slots_) { refresh_state(); refresh_slots_ = false; }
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
