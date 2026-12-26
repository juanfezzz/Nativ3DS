// Nativ3DS.exe: the window, its GPU device and the sound device, for modules (src/module_api.h)
// that run in it: the HOME Menu, and the applets it starts, one at a time; when one ends, it is
// unloaded and the next one loaded in the same window, which keeps the last picture until there is a
// new one. And the application the menu starts, which takes the window while the menu stands still;
// the HOME button stops it and wakes the menu over its last picture, from where it resumes or closes.
// And a library applet (the software keyboard, the error display), which any of them may start: it
// runs over its caller, which stands still until it ends and then gets what it returned.
#include "module_api.h"
#include "ds_titles.h"
#include "hbldr.h"
#include "native_build.h"
#include "console_clock.h"
#include "format.h"
#include "play_history.h"
#include "steps.h"
#include "lcd_readback.h"
#include "screen_capture.h"
#include "app_id.h"
#include "log_file.h"
#include "screenshot.h"
#include "room_server.h"
#include "split_view.h"
#include "title_identity.h"
#include "discord_presence.h"
#include "launch_splash.h"
#include "amiibo_picker.h"
#include "phone_screen.h"
#include "phone_panel.h"
#include "rosalina.h"
#include "luma_config.h"
#include "port_settings.h"
#include "preparing_popup.h"

#define SDL_TRACK_IMPLEMENTATION // its names here, not its wrappers: the host tracks nothing
#include "gpu_pool.h"
#include <SDL3/SDL.h>
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
constexpr uint64_t CLOSE_MS = 4000; // for the menu to save and end
constexpr uint64_t POWER_MS = 1000; // of them, for its power-off screen, which saves
constexpr uint64_t WAKEUP_MS = 8000; // the menu wakes the application up long before (WakeupApplication)
// but not the first-time setup, which it opens by itself at boot, with no logo to fade out
constexpr uint64_t DS_START_MS = 700; // the menu fades out in 0.4 s
uint64_t wakeup_ms() {
    return SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.first_setup", false) ? 200 : WAKEUP_MS;
}
// an installed title is told to close (APT notification 11) and closes itself, saving what it keeps
// (the Mii Maker writes its banner then): it has longer
const uint64_t TITLE_CLOSE_MS = [] { const char *t = std::getenv("HOME_CLOSE_MS"); return t ? std::strtoull(t, nullptr, 10) : 10000ull; }(); // Mario Kart 7 takes 3.05 s: the console waits too

void log(const char *format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

// ends the process at once: a module's threads may be anywhere, and unloading it would run its
// destructors under them
bool rebooting = false; // Rosalina's "reboot": it opens again once this process has gone
[[noreturn]] void leave(int code) {
    if (rebooting) {
        wchar_t self[MAX_PATH * 4];
        GetModuleFileNameW(nullptr, self, MAX_PATH * 4);
        std::wstring command = L"\"" + std::wstring(self) + L"\" --after=" + std::to_wstring(GetCurrentProcessId());
        STARTUPINFOW start{};
        start.cb = sizeof start;
        PROCESS_INFORMATION made{};
        if (CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &made)) CloseHandle(made.hThread), CloseHandle(made.hProcess);
    }
    log_file::drain();
    TerminateProcess(GetCurrentProcess(), UINT(code));
    std::_Exit(code);
}

SDL_Window *window = nullptr;
SDL_Renderer *renderer = nullptr;
SDL_GPUDevice *device = nullptr;

[[noreturn]] void fail(const char *message) { // any thread
    log("fatal: %s", message);
    if (!std::getenv("HOME_NO_DIALOG")) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Nativ3DS", message, window);
    leave(1);
}

std::string utf8(const std::filesystem::path &p) {
    const auto s = p.u8string();
    return {s.begin(), s.end()};
}

std::filesystem::path program_directory() {
    const char *base = SDL_GetBasePath();
    return std::filesystem::u8path(base ? base : ".");
}

// ---- modules ----

// The programs that run in this window, by the applet id APT starts them with (an application: by
// its title). One whose files are not here isn't available.
struct Program {
    uint32_t app;
    const char *module, *image;
    uint64_t title = 0;
};
constexpr uint32_t APP_HOME_MENU = 0x101, APP_MANUAL = 0x115, APP_AMIIBO_SETTINGS = 0x119, APP_APPLICATION = 0x300;
constexpr Program PROGRAMS[] = {
    {APP_HOME_MENU, "HomeMenuCore.dll", "home-menu.cxi"},
    {APP_MANUAL, "ManualApplet.dll", "manual-applet.cxi"},
    // the HOME Menu's top-bar applets, recompiled from the user's dumps (home_menu/build.ps1)
    {0x113, "applets/0004003000009302.dll", "applets/0004003000009302.cxi"}, // Game Notes
    {0x112, "applets/0004003000009602.dll", "applets/0004003000009602.cxi"}, // Friend List
    {0x116, "applets/0004003000009702.dll", "applets/0004003000009702.cxi"}, // Notifications
    {0x117, "applets/000400300000bd02.dll", "applets/000400300000bd02.cxi"}, // Miiverse
    {0x110, "applets/0004003000009002.dll", "applets/0004003000009002.cxi"}, // camera (L+R in the HOME Menu)
    {0x114, "applets/0004003000009402.dll", "applets/0004003000009402.cxi"}, // Internet Browser
    // library applets, over the program that starts them
    {0x401, "applets/000400300000c802.dll", "applets/000400300000c802.cxi"}, // software keyboard
    {0x406, "applets/000400300000c502.dll", "applets/000400300000c502.cxi"}, // error display (ErrEula)
    {0x402, "applets/000400300000c902.dll", "applets/000400300000c902.cxi"}, // Mii selector (appletEd)
    {0x404, "applets/000400300000cb02.dll", "applets/000400300000cb02.cxi"}, // photo selector (PNOTE_AP)
    {0x405, "applets/000400300000cc02.dll", "applets/000400300000cc02.cxi"}, // sound selector (SNOTE_AP)
    {0x407, "applets/000400300000ce02.dll", "applets/000400300000ce02.cxi"}, // eShop in a game (mint)
    {0x408, "applets/000400300000cd02.dll", "applets/000400300000cd02.cxi"}, // Circle Pad Pro calibration
    {0x409, "applets/000400300000f602.dll", "applets/000400300000f602.cxi"}, // Game Notes in a game (memolib)
    // system applets that programs start
    {0x118, "applets/0004003000008b02.dll", "applets/0004003000008b02.cxi"}, // Miiverse posting (solv3)
    {0x119, "applets/0004003000009e02.dll", "applets/0004003000009e02.cxi"}, // amiibo settings (Cabinet)
};

// A loaded module. Three can be: the system's (the HOME Menu or one of its applets), an application,
// which runs while the system's stands still, and a library applet over either of them.
struct Module {
    const Program *program = nullptr;
    HMODULE library = nullptr;
    const ModuleApi *api = nullptr;
    ModuleHost host{};
    std::string image, font;
    std::vector<uint8_t> parameter;
};
Module system_module, application_module, library_module;
Module *active = nullptr; // drawn and given the input
bool suspended = false;   // the application stands still under the menu (HOME)

std::filesystem::path menu_image; // from the command line
std::atomic<const ModuleApi *> running{nullptr}; // the active one's
std::atomic<bool> system_ended{false}, application_ended{false}, library_ended{false};
std::atomic<bool> jump_pending{false}; // a DoApplicationJump the window thread hasn't taken yet
std::atomic<int> exit_code{0};

std::mutex request_lock;
uint32_t next_app = 0; // asked for by the module that runs
uint64_t next_app_at = 0; // when
uint64_t applet_home_at = 0; // HOME was pressed in a system applet
uint64_t library_home_at = 0; // HOME was pressed in a library applet
const uint64_t APPLET_HOME_MS = std::getenv("HOME_APPLET_MS") ? std::strtoull(std::getenv("HOME_APPLET_MS"), nullptr, 10) : 4000;
constexpr uint64_t STAYING_MENU_MS = 500; // the menu should have ended by then (an old 3DS's: at once)
std::vector<uint8_t> next_parameter;
uint64_t requested_title = 0;
std::string requested_program;
std::vector<ApplicationRequest> application_requests; // the menu's, for its application

// A library applet's start or end, with its own copy of the bytes (LibraryApplet points into them)
struct LibraryCall {
    LibraryApplet info{};
    std::vector<uint8_t> parameter, block, capture_info, top, bottom;
    Module *caller = nullptr;

    void take(const LibraryApplet &from) {
        info = from;
        parameter.assign(from.parameter, from.parameter + from.parameter_size);
        block.clear(), capture_info.clear();
        if (from.block) block.assign(from.block, from.block + from.block_size);
        if (from.capture_info) capture_info.assign(from.capture_info, from.capture_info + from.capture_info_size);
        point();
    }
    void point() {
        info.parameter = parameter.data(), info.parameter_size = parameter.size();
        info.block = block.empty() ? nullptr : block.data(), info.block_size = block.size();
        info.capture_info = capture_info.empty() ? nullptr : capture_info.data();
        info.capture_info_size = capture_info.size();
        info.capture_top = top.empty() ? nullptr : top.data();
        info.capture_bottom = bottom.empty() ? nullptr : bottom.data();
    }
};
bool library_asked = false;    // a start, in library_start
LibraryCall library_start;     // the running one's start (library_module.host.library points to it)
bool library_returned = false; // its end, in library_return
LibraryCall library_return;
std::vector<LibraryCall> library_messages; // APT messages between the applet and its caller, to pass on
// the caller of a library applet goes on under it, as on a console (its music is heard); it only waits for the answer

const Program *find_program(uint32_t app) {
    for (const Program &p : PROGRAMS)
        if (p.app == app) return &p;
    return nullptr;
}

std::filesystem::path image_of(const Program &p) {
    if (p.app == APP_HOME_MENU && !menu_image.empty()) return menu_image;
    const auto next_to_program = program_directory() / std::filesystem::u8path(p.image); // (an absolute path stays as it is)
    std::error_code ec;
    if (std::filesystem::is_regular_file(next_to_program, ec)) return next_to_program;
    return program_directory() / ".." / "extracted" / p.image;
}

bool available(const Program &p) {
    std::error_code ec;
    return std::filesystem::is_regular_file(program_directory() / p.module, ec) &&
           std::filesystem::is_regular_file(image_of(p), ec);
}

// a program asks for a library applet (any of its threads): it runs if it is here
bool ask_library(Module &caller, const LibraryApplet &start) {
    const Program *p = find_program(start.app);
    if (!p || !available(*p)) {
        log("host: library applet %#x isn't available", start.app);
        return false;
    }
    std::lock_guard lk(request_lock);
    if (library_asked || library_module.api) return false; // one at a time
    library_start.take(start);
    library_start.caller = &caller;
    library_asked = true;
    return true;
}



bool load(Module &m, const Program &p, const std::vector<uint8_t> &given) {
    const uint64_t since = SDL_GetTicks();
    m.program = &p;
    m.parameter = given;
    m.image = utf8(image_of(p));
    const auto own_font = program_directory() / "home-menu-font.bcfnt"; // the console's, if it was dumped
    std::error_code ec;
    m.font = std::filesystem::is_regular_file(own_font, ec) ? utf8(own_font) : "";
    m.host = {MODULE_VERSION, window, renderer, device, m.image.c_str(), m.font.c_str(), m.parameter.data(),
              m.parameter.size(),
              [](uint64_t title, const char *program) {
                  std::lock_guard lk(request_lock);
                  requested_title = title, requested_program = program;
                  // DoApplicationJump: the application's end that follows isn't a plain close
                  if (std::strncmp(program, "jump:", 5) == 0) jump_pending = true;
              },
              [](uint32_t app, const uint8_t *data, size_t size) {
                  std::lock_guard lk(request_lock);
                  next_app = app, next_app_at = SDL_GetTicks();
                  next_parameter.assign(data, data + size);
              },
              &m == &application_module ? +[](int code) {
                  log("host: the application has ended (%d)", code);
                  application_ended = true;
              } : &m == &library_module ? +[](int code) {
                  log("host: the library applet has ended (%d)", code);
                  library_ended = true;
              } : +[](int code) {
                  exit_code = code;
                  system_ended = true;
              },
              [](const char *message) { fail(message); },
              [](ApplicationRequest what) {
                  std::lock_guard lk(request_lock);
                  application_requests.push_back(what);
              },
              &m == &system_module && suspended && application_module.program ? application_module.program->title : 0,
              &m == &application_module ? +[](const LibraryApplet *s) { return ask_library(application_module, *s); }
                                        : +[](const LibraryApplet *s) { return ask_library(system_module, *s); },
              [](const LibraryApplet *r) {
                  std::lock_guard lk(request_lock);
                  library_return.take(*r);
                  library_returned = true;
              },
              &m == &library_module ? &library_start.info : nullptr,
              [](const LibraryApplet *message) {
                  std::lock_guard lk(request_lock);
                  library_messages.emplace_back().take(*message);
              }};
    m.library = LoadLibraryW((program_directory() / p.module).c_str());
    const auto entry = m.library ? reinterpret_cast<ModuleEntry>(
                                       reinterpret_cast<void *>(GetProcAddress(m.library, MODULE_ENTRY)))
                                 : nullptr;
    m.api = entry ? entry() : nullptr;
    // version 3 (the installed titles built before the library messages) still loads: it is told its
    // own version, and its ModuleApi ends before library_message
    if (!m.api || (m.api->version != MODULE_VERSION && m.api->version != 3)) {
        log("host: cannot load %s (error %lu)", p.module, GetLastError());
        if (m.library) FreeLibrary(m.library);
        m = {};
        return false;
    }
    m.host.version = m.api->version;
    (&m == &application_module ? application_ended : &m == &library_module ? library_ended : system_ended) = false;
    active = &m;
    running = m.api;
    const bool started = m.api->start(&m.host);
    log("host: %s started in %llu ms", p.module, (unsigned long long)(SDL_GetTicks() - since));
    return started;
}

size_t private_mb() {
    PROCESS_MEMORY_COUNTERS_EX m{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&m), sizeof m);
    return m.PrivateUsage >> 20;
}

void unload(Module &m) {
    if (!m.api) return;
    const uint64_t since = SDL_GetTicks();
    const size_t before = private_mb();
    const std::filesystem::path module = program_directory() / m.program->module;
    if (running == m.api) running = nullptr;
    m.api->stop();
    home::trim_kept();
    const size_t stopped = private_mb();
    FreeLibrary(m.library);
    m.library = nullptr, m.api = nullptr;
    log("host: %s unloaded in %llu ms (private memory %zu MB, %zu after stopping, %zu unloaded%s)",
        m.program->module, (unsigned long long)(SDL_GetTicks() - since), before, stopped, private_mb(),
        GetModuleHandleW(module.c_str()) ? "; STILL LOADED" : "");
    // an installed title that learned something as it ran (module.cpp): built again meanwhile, for the next time
    const uint64_t title = m.program->title;
    if (std::strncmp(m.program->module, "titles/", 7) == 0 && native_build::can_improve(title)) {
        std::string why;
        native_build::start(title, why);
        log("host: %016llx learned code as it ran: %s", (unsigned long long)title, why.c_str());
    }
}

// ---- the picture between two modules ----

SDL_Texture *held = nullptr;
bool splash = false; // what is held is the launcher's picture (--splash): it stays until the game has one of its own

// HOME_SWITCH_SHOTS=<prefix>:<every>:<count>: what the window shows after each change of module
// (<prefix><switch>-<n>.bmp), to look at the transitions
int switch_count = 0, switch_frame = -1;
void switch_shot() {
    static const char *spec = std::getenv("HOME_SWITCH_SHOTS");
    if (!spec || switch_frame < 0) return;
    std::string text = spec;
    const size_t b = text.rfind(':'), a = text.rfind(':', b - 1);
    if (a == std::string::npos) return;
    const int every = std::max(1, std::atoi(text.c_str() + a + 1)), count = std::atoi(text.c_str() + b + 1);
    const int n = switch_frame++;
    if (n / every >= count) return void(switch_frame = -1);
    if (n % every) return;
    if (SDL_Surface *shot = SDL_RenderReadPixels(renderer, nullptr)) {
        SDL_SaveBMP(shot, (text.substr(0, a) + std::to_string(switch_count) + "-" + std::to_string(n / every) + ".bmp").c_str());
        SDL_DestroySurface(shot);
    }
}
uint64_t held_since = 0, reveal_at = 0;

// The screens' brightness that the HOME Menu set (cfg block 0x00050001: `home.brightness`, 1 is
// the brightest; the power-saving mode, `home.power_saving`, a little dimmer): black over the picture
void dim_window() {
    const SDL_PropertiesID props = SDL_GetGlobalProperties();
    float f = SDL_GetFloatProperty(props, "home.brightness", 1.0f);
    if (SDL_GetBooleanProperty(props, "home.power_saving", false)) f *= 0.9f;
    if (SDL_GetBooleanProperty(props, "home.backlight_off", false)) f = 0.0f; // gsp::Lcd PowerOffBacklight
    if (f >= 0.999f) return;
    // the whole window, whatever viewport, clip, scale or logical size the module left set
    SDL_BlendMode mode = SDL_BLENDMODE_NONE;
    SDL_GetRenderDrawBlendMode(renderer, &mode);
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation lp = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &lp);
    float sx = 1, sy = 1;
    SDL_GetRenderScale(renderer, &sx, &sy);
    SDL_Rect viewport{}, clip{};
    const bool has_viewport = SDL_RenderViewportSet(renderer), has_clip = SDL_RenderClipEnabled(renderer);
    SDL_GetRenderViewport(renderer, &viewport);
    SDL_GetRenderClipRect(renderer, &clip);
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderScale(renderer, 1, 1);
    SDL_SetRenderViewport(renderer, nullptr);
    SDL_SetRenderClipRect(renderer, nullptr);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColorFloat(renderer, 0, 0, 0, std::clamp(1.0f - f, 0.0f, 1.0f));
    SDL_RenderFillRect(renderer, nullptr);
    SDL_SetRenderDrawBlendMode(renderer, mode);
    SDL_SetRenderLogicalPresentation(renderer, lw, lh, lp);
    SDL_SetRenderScale(renderer, sx, sy);
    SDL_SetRenderViewport(renderer, has_viewport ? &viewport : nullptr);
    SDL_SetRenderClipRect(renderer, has_clip ? &clip : nullptr);
}

void hold_picture(bool wait = false) { // wait: a module may draw only its next picture, a moment later
    int w = 0, h = 0, lw = 0, lh = 0;
    float sx = 1, sy = 1;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &mode), SDL_GetRenderScale(renderer, &sx, &sy);
    SDL_GetRenderOutputSize(renderer, &w, &h);
    SDL_Texture *t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
    if (!t) return;
    SDL_SetRenderTarget(renderer, t);
    if (wait) SDL_SetRenderLogicalPresentation(renderer, lw, lh, mode), SDL_SetRenderScale(renderer, sx, sy); // as the module set them for the window
    // its last one again: drawn even with nothing new (only_new_frames in prepare_runtime.py)
    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.redraw", true);
    bool drawn = active->api->frame();
    for (int i = 0; wait && !drawn && i < 60; i++) SDL_Delay(1), drawn = active->api->frame();
    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.redraw", false);
    SDL_SetRenderTarget(renderer, nullptr);
    if (!drawn) log("host: the last picture of the module could not be kept");
    if (!drawn) {
        SDL_DestroyTexture(t);
        return;
    }
    if (held) SDL_DestroyTexture(held);
    held = t, splash = false;
    switch_count++, switch_frame = 0;
    held_since = SDL_GetTicks();
    reveal_at = 0;
}



// the launcher's picture, as large as the window
bool open_splash(const std::filesystem::path &file) {
    SDL_Surface *s = SDL_LoadBMP(utf8(file).c_str());
    SDL_Texture *t = s ? SDL_CreateTextureFromSurface(renderer, s) : nullptr;
    SDL_DestroySurface(s);
    if (!t) return log("host: no picture from the launcher: %s", SDL_GetError()), false;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE), SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    held = t, held_since = SDL_GetTicks(), reveal_at = 0, switch_frame = 0;
    return true;
}
void show_held() {
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    if (held) SDL_RenderTexture(renderer, held, nullptr, nullptr);
    if (int w, h; splash && SDL_GetCurrentRenderOutputSize(renderer, &w, &h)) launch_splash::light(renderer, float(w), float(h), 1);
    SDL_RenderPresent(renderer);
}

// The next module starts black (it loads, and the LCDs are off until it draws): the last picture of
// the one before stays until the new one shows something, then fades into it, as the console goes
// from an applet back to the HOME Menu without a black screen in between
constexpr uint64_t REVEAL_MS = 250, BLACK_LIMIT_MS = 5000, SPLASH_REVEAL_MS = 600, SPLASH_LIMIT_MS = 15000;
SDL_Texture *incoming = nullptr; // the new module's picture, while the held one is still in front

bool mostly_black(SDL_Texture *t) {
    SDL_SetRenderTarget(renderer, t);
    SDL_Surface *s = SDL_RenderReadPixels(renderer, nullptr);
    SDL_SetRenderTarget(renderer, nullptr);
    if (!s) return false;
    uint64_t sum = 0, n = 0;
    SDL_Surface *rgba = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(s);
    if (!rgba) return false;
    for (int y = 0; y < rgba->h; y += 8) {
        const uint8_t *row = static_cast<const uint8_t *>(rgba->pixels) + size_t(y) * rgba->pitch;
        for (int x = 0; x < rgba->w; x += 8, n++) sum += row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2];
    }
    SDL_DestroySurface(rgba);
    return n && sum / (n * 3) < 40;
}

// a frame of the new module behind the held picture; true once the held one is gone
// HOME_PERF_LOG=1: every second, how often the window was presented and what the running module's
// frame() and the present cost on the CPU (the guest's own rate: HOME_FPS)
bool steady_menu();
struct PerfLog {
    const bool on = std::getenv("HOME_PERF_LOG") != nullptr;
    uint64_t slow = 0; // lines written about it
    uint64_t since = 0, frames = 0, drawn = 0, presents = 0, frame_ns = 0, present_ns = 0, worst_ns = 0;
    void frame(uint64_t ns, bool was_drawn) {
        frames++, drawn += was_drawn, frame_ns += ns, worst_ns = std::max(worst_ns, ns);
    }
    void present(uint64_t ns) { presents++, present_ns += ns; }
    void tick() {
        const uint64_t now = SDL_GetTicksNS();
        if (!since) since = now;
        if (now - since < 1000000000ull) return;
        const double s = double(now - since) / 1e9;
        // the HOME Menu always moves at 60: a slow second is written down (log.txt) even without HOME_PERF_LOG
        const int pictures = int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.game_fps", 0));
        const bool slow_menu = steady_menu() && s < 1.5 && pictures > 5 && pictures < 52 && slow < 100;
        slow += slow_menu;
        if (on || slow_menu) log("%sperf: %.1f loops/s, %.1f drawn/s, %.1f presents/s; frame() %.2f ms avg %.2f ms worst; present %.2f ms avg; the program shows %d new pictures/s",
            slow_menu ? "the menu is slow: " : "", frames / s, drawn / s, presents / s, frames ? frame_ns / 1e6 / double(frames) : 0.0, worst_ns / 1e6,
            presents ? present_ns / 1e6 / double(presents) : 0.0,
            pictures);
        since = now, frames = drawn = presents = frame_ns = present_ns = worst_ns = 0;
    }
} perf;

// the running module's frame, measured for HOME_PERF_LOG
bool timed_frame() {
    const uint64_t t0 = SDL_GetTicksNS();
    const bool drawn = running.load()->frame();
    perf.frame(SDL_GetTicksNS() - t0, drawn);
    return drawn;
}

bool reveal_frame() {
    int w = 0, h = 0;
    SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
    if (incoming && (incoming->w != w || incoming->h != h)) SDL_DestroyTexture(incoming), incoming = nullptr;
    if (!incoming) incoming = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
    if (!incoming) return true;
    SDL_SetRenderTarget(renderer, incoming);
    const bool drawn = running.load()->frame();
    SDL_SetRenderTarget(renderer, nullptr);
    const uint64_t now = SDL_GetTicks();
    static uint64_t looked = 0;
    if (drawn && !reveal_at && (!splash || now - looked >= 80)) {
        looked = now;
        if (now - held_since >= (splash ? SPLASH_LIMIT_MS : BLACK_LIMIT_MS) || !mostly_black(incoming)) reveal_at = now;
    }
    float shown = reveal_at ? std::min(1.0f, float(now - reveal_at) / float(splash ? SPLASH_REVEAL_MS : REVEAL_MS)) : 0.0f;
    if (splash) shown = shown * shown * (3 - 2 * shown);
    rosalina::filter_begin(renderer);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    if (reveal_at) SDL_RenderTexture(renderer, incoming, nullptr, nullptr);
    SDL_SetTextureAlphaModFloat(held, 1.0f - shown);
    SDL_SetTextureBlendMode(held, SDL_BLENDMODE_BLEND);
    SDL_RenderTexture(renderer, held, nullptr, nullptr);
    if (splash) launch_splash::light(renderer, float(w), float(h), 1.0f - shown);
    rosalina::filter_end(renderer, false);
    dim_window();
    switch_shot();
    SDL_RenderPresent(renderer);
    if (shown < 1.0f) return false;
    SDL_DestroyTexture(held), held = nullptr;
    reveal_at = 0, splash = false;
    return true;
}

// What a module may leave changed in the window's renderer, as each module had it
struct RendererState {
    int w = 0, h = 0, vsync = 1;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    float scale_x = 1, scale_y = 1;
    bool viewport_set = false, clip_set = false;
    SDL_Rect viewport{}, clip{};

    void save() {
        SDL_SetRenderTarget(renderer, nullptr);
        SDL_GetRenderLogicalPresentation(renderer, &w, &h, &mode);
        SDL_GetRenderVSync(renderer, &vsync);
        SDL_GetRenderScale(renderer, &scale_x, &scale_y);
        viewport_set = SDL_RenderViewportSet(renderer);
        if (viewport_set) SDL_GetRenderViewport(renderer, &viewport);
        clip_set = SDL_RenderClipEnabled(renderer);
        if (clip_set) SDL_GetRenderClipRect(renderer, &clip);
    }
    void restore() const {
        SDL_SetRenderTarget(renderer, nullptr);
        SDL_SetRenderLogicalPresentation(renderer, w, h, mode);
        SDL_SetRenderViewport(renderer, viewport_set ? &viewport : nullptr);
        SDL_SetRenderClipRect(renderer, clip_set ? &clip : nullptr);
        SDL_SetRenderScale(renderer, scale_x, scale_y);
        int now = vsync;
        if (SDL_GetRenderVSync(renderer, &now) && now != vsync) SDL_SetRenderVSync(renderer, vsync);
    }
};
RendererState menu_renderer;

// ---- a title: its module in this window ----

uint64_t started_at = 0; // StartApplication
bool woken = false;      // WakeupApplication: the menu's logo has faded out
const Program *title_module = nullptr; // to start once the menu wakes it up
RendererState game_renderer;           // the application's, while it is suspended
bool suspending = false;               // the HOME button: at the application's next picture
// HOME reaches an installed title first, which goes to the menu by itself (JumpToHomeMenu): this is
// when it was told. After HOME_ANSWER_MS, one that read it and stays doesn't allow HOME now (it shows the
// crossed-out house: Settings, a game that is saving) and goes on; one that never read it is stopped
uint64_t home_asked_at = 0;
constexpr uint64_t HOME_ANSWER_MS = 1000;
uint64_t closing_application_at = 0;   // ordered to close
SDL_Texture *unseen = nullptr;         // what the closing application draws under the menu

void menu_back() {
    system_module.api->pause(false);
    system_module.api->notify(ModuleNotice::ApplicationClosed);
}

// the play history (play_history.h): what has been played, for the Friend List's favorite title
uint64_t playing = 0;
std::filesystem::path data_directory() {
    const char *data = std::getenv("HOME_DATA_DIR");
    return data && *data ? std::filesystem::path(data) : program_directory() / "userdata" / "home-menu";
}
void history(uint64_t title, uint32_t event) {
    if (!title) return;
    play_history::add(data_directory(), hbldr::is_3dsx(title) ? hbldr::LAUNCHER : title, event);
    playing = event == play_history::STARTED ? title : 0;
}

void program_closed() {
    history(playing, play_history::ENDED);
    menu_back();
}

void show_program(const struct Program *app, bool suspended = false);

// A DS game: the console restarts to run one, and starts the HOME Menu again when it ends. The menu that
// opened it only waits for that: it has faded to black and answers nothing else, so it is loaded again. A DS
// game is never suspended: HOME asks, in the game's own module, whether to close it (ds/home_dialog.h)
// --launch <title>: it is opened without the menu being seen, and closing it closes everything. The menu is there, standing
// still since it began; HOME starts it again over the title, as after the manual. 0: not so, or no longer
uint64_t direct_title = 0, manual_title = 0;
bool menu_awaits_restart = false;
// (a Game Boy Advance game is the same: AGB_FIRM)
bool on_old_hardware(const Program &p) { return ds_titles::is_ds(p.title) || std::strcmp(p.module, "titles/GBAGame.dll") == 0; }
bool ds_game_in_front() { return active == &application_module && application_module.program && on_old_hardware(*application_module.program); }
void next_module();

// the application's module has ended, or is made to: the HOME Menu comes back where it stood
bool menu_saved = false; // menu_renderer has the menu's state already (await_title)
void close_application() {
    log("host: closing %s", application_module.program ? application_module.program->module : "the application");
    history(playing, play_history::ENDED);
    unload(application_module);
    if (direct_title) {
        log("host: the title opened by itself has closed");
        leave(0);
    }
    if (unseen) SDL_DestroyTexture(unseen), unseen = nullptr;
    suspended = suspending = false;
    menu_saved = false;
    home_asked_at = 0;
    closing_application_at = 0;
    application_ended = false;
    menu_renderer.restore();
    show_program(nullptr);
    active = &system_module;
    running = system_module.api;
    if (std::exchange(menu_awaits_restart, false)) {
        std::unique_lock lk(request_lock);
        next_app = 0;
        lk.unlock();
        return next_module();
    }
    menu_back();
}

// the window's title while an application has it
// ---- what the window and Discord show: "Nativ3DS" and its logo, or the application's name and icon ----

// a key of userdata/settings.ini (the one the modules share), or ""
std::filesystem::path user_settings_file() { // with HOME_DATA_DIR (tests) what is changed goes to a file of its own
    const auto own = data_directory() / "user-settings.ini", file = program_directory() / "userdata" / "settings.ini";
    const char *data = std::getenv("HOME_DATA_DIR");
    std::error_code ec;
    if (!data || !*data) return file;
    if (!std::filesystem::exists(own, ec)) std::filesystem::copy_file(file, own, ec);
    return own;
}
std::string user_setting(const char *key) {
    std::ifstream f(user_settings_file());
    const std::string prefix = std::string(key) + "=";
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind(prefix, 0) == 0) return line.substr(prefix.size());
    }
    return "";
}

const title_identity::Identity &identity_of(const Program &p) {
    static std::vector<std::unique_ptr<std::pair<const Program *, title_identity::Identity>>> known;
    for (const auto &k : known)
        if (k->first == &p) return k->second;
    const std::string language = user_setting("language");
    known.push_back(std::make_unique<std::pair<const Program *, title_identity::Identity>>(
        &p, (ds_titles::is_ds(p.title) ? title_identity::of_nds : title_identity::of_ncch)(image_of(p), language.empty() ? 5 : std::atoi(language.c_str()))));
    auto &id = known.back()->second;
    return id;
}

const char *application_title(const Program *p) {
    if (!p) return "Nativ3DS";
    const auto &id = identity_of(*p);
    return id.name.empty() ? "Nativ3DS" : id.name.c_str();
}

// the logo in the program's resources (Nativ3DS.rc), at the sizes Windows asks for
void show_logo() {
    app_id::icon(HWND(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)));
}

// Nativ3DS' own Discord application, for everybody (the number is public: it is how Discord names one). With
// discord_client_id= in userdata/settings.ini, the user's own one, whose pictures are theirs
constexpr const char *DISCORD_APPLICATION = "1579937398182121667";
// the pictures it has, by name: the lines "= <name>" of discord-icons.txt (installer/make_kit.py asks Discord)
bool discord_has(const std::string &name) {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> n;
        std::ifstream f(program_directory() / "discord-icons.txt");
        for (std::string line; std::getline(f, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.starts_with("= ")) n.push_back(line.substr(2));
        }
        return n;
    }();
    return std::find(names.begin(), names.end(), name) != names.end();
}
bool own_discord() {
    static const bool own = !user_setting("discord_client_id").empty();
    return own;
}
std::string discord_application() { return own_discord() ? user_setting("discord_client_id") : DISCORD_APPLICATION; }

// the logo's name among the application's pictures (Art Assets): discord_logo=
std::string discord_logo() {
    static const std::string name = [] {
        std::string n = user_setting("discord_logo");
        return !n.empty() ? n : std::string(discord_presence::LOGO);
    }();
    return name;
}

// The picture Discord shows for a title: its icon on VGMuseum's page of 3DS icons, found by its print
// if there is a discord-icons.txt here (8x8 cells of mean RGB of each, no picture). Those
// that match differ by under 2 in a cell on average, the next by over 20: up to 8 counts. One that
// isn't on that page (the console's own programs, homebrew, other editions) goes by its title id: a
// picture to upload once to the Discord application, which is written here the first time, from its
// icon, as discord-icons/<title id>.png (528x528: Discord asks for 512 or more)
std::string discord_image(const title_identity::Identity &id, uint64_t title) {
    if (id.rgba.empty()) return discord_logo();
    char own[17];
    std::snprintf(own, sizeof own, "%016llx", (unsigned long long)title);
    // discord_icons=https://.../{id}.png: pictures on the user's own page, by title id
    if (std::string url = user_setting("discord_icons"); url.starts_with("https://") && url.find("{id}") != std::string::npos)
        return url.replace(url.find("{id}"), 4, own);
    auto by_id = [&] {
        if (!own_discord()) return discord_has(own) ? std::string(own) : discord_logo();
        const auto folder = program_directory() / "discord-icons";
        const auto file = folder / (std::string(own) + ".png");
        std::error_code ec;
        if (!std::filesystem::exists(file, ec)) {
            std::filesystem::create_directories(folder, ec);
            constexpr int SCALE = 11;
            if (SDL_Surface *big = SDL_CreateSurface(48 * SCALE, 48 * SCALE, SDL_PIXELFORMAT_RGBA32)) {
                auto *px = static_cast<uint8_t *>(big->pixels);
                for (int y = 0; y < 48 * SCALE; ++y)
                    for (int x = 0; x < 48 * SCALE; ++x)
                        std::memcpy(px + y * big->pitch + x * 4, &id.rgba[((y / SCALE) * 48 + x / SCALE) * 4], 4);
                if (SDL_SavePNG(big, utf8(file).c_str()))
                    log("host: %s's icon for Discord is in %s: upload it to the Discord application as %s",
                        id.name.c_str(), utf8(file).c_str(), own);
                SDL_DestroySurface(big);
            }
        }
        return std::string(own);
    };
    static std::vector<std::pair<int, std::array<uint8_t, 192>>> prints;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        std::ifstream f(program_directory() / "discord-icons.txt");
        for (std::string line; std::getline(f, line);) {
            const size_t space = line.find(' ');
            if (line[0] == '=' || space == std::string::npos || line.size() < space + 1 + 384) continue;
            std::array<uint8_t, 192> p{};
            for (size_t i = 0; i < 192; ++i) p[i] = uint8_t(std::stoi(line.substr(space + 1 + 2 * i, 2), nullptr, 16));
            prints.emplace_back(std::atoi(line.c_str()), p);
        }
    }
    std::array<uint8_t, 192> mine{};
    for (int cy = 0; cy < 8; ++cy)
        for (int cx = 0; cx < 8; ++cx)
            for (int c = 0; c < 3; ++c) {
                int sum = 0;
                for (int y = cy * 6; y < cy * 6 + 6; ++y)
                    for (int x = cx * 6; x < cx * 6 + 6; ++x) sum += id.rgba[(y * 48 + x) * 4 + c];
                mine[(cy * 8 + cx) * 3 + c] = uint8_t(sum / 36);
            }
    int best = -1, best_distance = 8 * 192 + 1;
    for (const auto &[number, p] : prints) {
        int distance = 0;
        for (size_t i = 0; i < 192 && distance < best_distance; ++i) distance += std::abs(int(p[i]) - int(mine[i]));
        if (distance < best_distance) best_distance = distance, best = number;
    }
    if (best < 0) return by_id();
    return "https://www.vgmuseum.com/features/icons/3dsicons/3dsicons-" + std::to_string(best) + ".png";
}

int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void use_settings_of(uint64_t title);

// the application on top (nullptr: the HOME Menu has the window); suspended = it waits in the menu
void show_program(const Program *app, bool suspended) {
    use_settings_of(app && !suspended ? app->title : 0);
    static const Program *started_for = nullptr;
    static int64_t menu_since = unix_now(), app_since = 0;
    if (app != started_for) started_for = app, app_since = unix_now();
    discord_presence::Activity a;
    if (app && !suspended) {
        const auto &id = identity_of(*app);
        SDL_SetWindowTitle(window, application_title(app));
        bool shown = false;
        if (!id.rgba.empty())
            if (SDL_Surface *icon = SDL_CreateSurfaceFrom(48, 48, SDL_PIXELFORMAT_RGBA32,
                                                          const_cast<uint8_t *>(id.rgba.data()), 48 * 4)) {
                shown = SDL_SetWindowIcon(window, icon);
                SDL_DestroySurface(icon);
            }
        if (!shown) show_logo();
        a.details = application_title(app), a.state = "Jugando", a.started = app_since;
        a.large_image = discord_image(id, app->title), a.large_text = application_title(app);
        log("host: Discord's picture for it: %s", a.large_image.c_str());
    } else {
        SDL_SetWindowTitle(window, "Nativ3DS");
        show_logo();
        a.large_image = discord_logo();
        if (app) a.details = application_title(app), a.state = "En el menú HOME", a.started = app_since;
        else a.details = "Menú HOME", a.started = menu_since;
    }
    log("host: the window is %s (%s)", app && !suspended ? application_title(app) : "Nativ3DS",
        app && !suspended && !identity_of(*app).rgba.empty() ? "its icon" : "the logo");
    discord_presence::set(a);
}

std::filesystem::path sd_directory() { // as the modules have it
    const char *data = std::getenv("HOME_DATA_DIR");
    return data && *data ? std::filesystem::path(data) / "sdmc" : program_directory() / "sdmc";
}

// the Homebrew Launcher's title runs the .3dsx that comes next, as with Luma3DS (hbldr.h)
uint64_t homebrew(uint64_t title) {
    if (title != hbldr::LAUNCHER && (!rosalina::settings.hb_title || title != rosalina::settings.hb_title)) return title; // or the one Rosalina switched it to
    const char *data = std::getenv("HOME_DATA_DIR");
    std::string what, why;
    const uint64_t id = hbldr::next(data && *data ? std::filesystem::path(data) / "sdmc" : program_directory() / "sdmc",
                                    native_build::nand() / "title", what, why);
    if (id) log("host: the Homebrew Launcher's title runs %s (%016llx)", what.c_str(), (unsigned long long)id);
    else log("host: %s can't run: %s", what.c_str(), why.c_str());
    return id ? id : title;
}

const Program *module_for(uint64_t title) {
    if (!application_module.api) native_build::take_new(title);
    for (const Program &p : PROGRAMS)
        if (p.title && p.title == title && available(p)) return &p;
    // an installed title, recompiled (home_menu/install_title.ps1): titles/<id>.dll and its NCCH, in
    // nand/title/<id> (from a .cia) or, for the console's built-in applications (00040010),
    // system-apps/<id> (install_title.ps1 -SystemApp)
    static std::vector<std::unique_ptr<std::pair<std::string, std::string>>> paths;
    static std::vector<std::unique_ptr<Program>> installed;
    if (ds_titles::of_the_console(title)) { // the console's own DS programs, on melonDS's DSi (home_menu/ds/dsi_mode.h)
        paths.push_back(std::make_unique<std::pair<std::string, std::string>>("titles/DSGame.dll", "system-apps/" + native_build::hex(title) + "/content.dsi"));
        installed.push_back(std::make_unique<Program>(Program{APP_APPLICATION, paths.back()->first.c_str(), paths.back()->second.c_str(), title}));
        return available(*installed.back()) ? installed.back().get() : nullptr;
    }
    if (ds_titles::is_ds(title)) { // a DS game on the SD card: melonDS's module (home_menu/ds)
        for (const ds_titles::Game &g : ds_titles::scan(sd_directory())) {
            if (g.id != title) continue;
            paths.push_back(std::make_unique<std::pair<std::string, std::string>>("titles/DSGame.dll", utf8(g.file)));
            installed.push_back(std::make_unique<Program>(Program{APP_APPLICATION, paths.back()->first.c_str(), paths.back()->second.c_str(), title}));
            return available(*installed.back()) ? installed.back().get() : nullptr;
        }
        return nullptr;
    }
    // a game from nand/title whose module is out of date (a new update, entry points learned at run
    // time: native_build.h) isn't run; it is being rebuilt
    const bool current = native_build::built_in(title) ? native_build::same_update(title) : native_build::has_program(title);
    for (const auto &p : installed)
        if (p->title == title) return current && available(*p) ? p.get() : nullptr;
    char id[17];
    std::snprintf(id, sizeof id, "%016llx", (unsigned long long)title);
    const bool built_in = uint32_t(title >> 32) == 0x00040010;
    paths.push_back(std::make_unique<std::pair<std::string, std::string>>(
        native_build::is_gba(title) ? std::string("titles/GBAGame.dll") : std::string("titles/") + id + ".dll",
        (built_in ? std::string("system-apps/") : native_build::utf8(native_build::nand() / "title") + "/") + id + "/content.cxi"));
    installed.push_back(std::make_unique<Program>(
        Program{APP_APPLICATION, paths.back()->first.c_str(), paths.back()->second.c_str(), title}));
    return current && available(*installed.back()) ? installed.back().get() : nullptr;
}

// The HOME button: Home, a gamepad's guide button, or on the keyboard Select and Start together (as
// the default ones: Backspace and Enter)
// Every controller stays open here as long as it is connected. Each module opens and closes them for
// itself, and with nobody else holding one, going from the menu to an applet closed the device and opened
// it again: a Switch Pro Controller has to be set up each time, which doesn't always work at once
std::map<SDL_JoystickID, SDL_Gamepad *> kept;
void keep_gamepad(const SDL_Event &e) {
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
        SDL_Gamepad *&g = kept[e.gdevice.which];
        if (!g && (g = SDL_OpenGamepad(e.gdevice.which))) log("host: controller: %s", SDL_GetGamepadName(g));
    } else if (const auto it = kept.find(e.gdevice.which); it != kept.end()) {
        if (it->second) SDL_CloseGamepad(it->second);
        kept.erase(it);
        log("host: a controller was disconnected");
    }
}

extern rosalina::Menu luma_menu;
// the pedometer (steps.h): walking in the program in front, and shaking the controller or the phone
void count_steps() {
    static steps::Walker walker = [] {
        steps::Walker w;
        w.start(data_directory());
        return w;
    }();
    std::vector<SDL_Gamepad *> pads;
    for (const auto &[id, g] : kept)
        if (g) pads.push_back(g);
    const auto *m = static_cast<const phone::Motion *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), "home.phone_motion", nullptr));
    float phone[3];
    const bool there = m && m->at_ms && SDL_GetTicks() - m->at_ms < 500;
    for (int i = 0; there && i < 3; i++) phone[i] = m->value[i];
    walker.update(data_directory(), pads, active == &application_module && application_module.api && !luma_menu.open && !library_module.api,
                  SDL_GetKeyboardFocus() != nullptr, there ? phone : nullptr);
}

bool home_button(const SDL_Event &e) {
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
        if (e.key.scancode == SDL_SCANCODE_HOME) return true;
        if (SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.port.pressing", false)) return false; // a button is being chosen
        return (controls::pressed(e, controls::START) && controls::held(controls::SELECT)) || (controls::pressed(e, controls::SELECT) && controls::held(controls::START));
    }
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        return e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE; // not Select and Start: games use them
    }
    return false;
}

// Y in the HOME Menu over a suspended program: its screens go to the SD as a picture (screenshot.h). With Up
// held only the upper screen, with Down only the lower one
bool screenshot_button(const SDL_Event &e, screenshot::Screens &which) {
    bool up = false, down = false;
    if (!controls::pressed(e, controls::Y)) return false;
    if (e.type == SDL_EVENT_KEY_DOWN) up = controls::held(controls::UP), down = controls::held(controls::DOWN);
    else if (SDL_Gamepad *g = SDL_GetGamepadFromID(e.gbutton.which)) up = controls::held(g, controls::UP), down = controls::held(g, controls::DOWN);
    which = up ? screenshot::Screens::Upper : down ? screenshot::Screens::Lower : screenshot::Screens::Both;
    return true;
}

// Each screen's capture comes from the game's own emulated LCD, which it publishes (properties
// home.top_screen and home.bottom_screen: the installed titles' frontend),
// never from what the window shows: there the screens can sit side by side, and the middle of the
// window mixes both. The upper one goes to the menu's upper screen, the touchscreen to its lower one
// (it shows it while it opens over the game and shrinks it into the grid, as the console does).
// The game's texture can be larger than the LCD (its internal scale) or wider:
// its middle at the screen's proportions, scaled down to it
bool capture_texture(SDL_Texture *screen, std::vector<uint8_t> &out, int width) {
    return home::capture_texture(renderer, screen, out, width);
}

bool capture_screen(const char *property, std::vector<uint8_t> &out, int width) {
    return capture_texture(
        static_cast<SDL_Texture *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), property, nullptr)), out, width);
}

// Without the game's upper LCD: the middle of the picture just drawn (not presented yet)
void capture_window(std::vector<uint8_t> &out, int width) {
    SDL_Surface *shot = SDL_RenderReadPixels(renderer, nullptr);
    SDL_Surface *rgba = shot ? SDL_ConvertSurface(shot, SDL_PIXELFORMAT_RGBA32) : nullptr;
    if (shot) SDL_DestroySurface(shot);
    if (!rgba || rgba->w <= 0 || rgba->h <= 0) {
        log("host: no picture of the application (%s)", SDL_GetError());
        if (rgba) SDL_DestroySurface(rgba);
        return;
    }
    SDL_Rect from{0, 0, rgba->w, rgba->h};
    if (rgba->w * CAPTURE_HEIGHT > rgba->h * width) from.w = rgba->h * width / CAPTURE_HEIGHT;
    else from.h = rgba->w * CAPTURE_HEIGHT / width;
    from.x = (rgba->w - from.w) / 2, from.y = (rgba->h - from.h) / 2;
    if (SDL_Surface *to = SDL_CreateSurfaceFrom(width, CAPTURE_HEIGHT, SDL_PIXELFORMAT_RGBA32, out.data(), width * 4)) {
        SDL_BlitSurfaceScaled(rgba, &from, to, nullptr, SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(to);
    }
    SDL_DestroySurface(rgba);
}

// The HOME Menu's screens as they were at the last press, for the pictures of the port's pages of Settings
// (settings_pictures.h). At most every 10 s: they are read from the GPU
void keep_menu_screens() {
    static std::vector<uint8_t> top, bottom;
    static uint64_t kept = 0;
    if (active != &system_module || !system_module.program || system_module.program->app != APP_HOME_MENU || held) return;
    if (kept && SDL_GetTicks() - kept < 10000) return;
    std::vector<uint8_t> t, b;
    if (!capture_screen("home.top_screen", t, CAPTURE_TOP_WIDTH) || !capture_screen("home.bottom_screen", b, CAPTURE_BOTTOM_WIDTH)) return;
    const auto dark = [](const std::vector<uint8_t> &v) {
        uint64_t sum = 0;
        for (size_t i = 0; i < v.size(); i += 64) sum += v[i] + v[i + 1] + v[i + 2];
        return sum / (v.size() / 64) < 3 * 40;
    };
    if (dark(t) && dark(b)) return; // between two programs
    kept = SDL_GetTicks();
    top = std::move(t), bottom = std::move(b);
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    SDL_SetPointerProperty(g, "home.menu_top", top.data()), SDL_SetPointerProperty(g, "home.menu_bottom", bottom.data());
}

std::vector<uint8_t> capture_top, capture_bottom;

// a module's CPU reads an LCD buffer that only the GPU drew (home_menu/lcd_readback.cpp): its screen
// as shown now, from the module's published LCD texture
void serve_lcd_request() {
    auto *request = static_cast<LcdRequest *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), "home.lcd_request", nullptr));
    if (!request || InterlockedCompareExchange(&request->state, 0, 0) != LcdRequest::ASKED) return;
    std::vector<uint8_t> rgba(size_t(request->width) * CAPTURE_HEIGHT * 4, 0);
    const bool done = capture_screen(request->screen ? "home.bottom_screen" : "home.top_screen", rgba, request->width);
    if (done && request->rgba) std::memcpy(request->rgba, rgba.data(), rgba.size());
    InterlockedExchange(&request->state, done ? long(LcdRequest::DONE) : long(LcdRequest::FAILED));
}

void capture_picture() {
    capture_top.assign(size_t(CAPTURE_TOP_WIDTH) * CAPTURE_HEIGHT * 4, 0);
    capture_bottom.assign(size_t(CAPTURE_BOTTOM_WIDTH) * CAPTURE_HEIGHT * 4, 0);
    const bool top = capture_screen("home.top_screen", capture_top, CAPTURE_TOP_WIDTH);
    if (!top) capture_window(capture_top, CAPTURE_TOP_WIDTH);
    const bool bottom = capture_screen("home.bottom_screen", capture_bottom, CAPTURE_BOTTOM_WIDTH);
    if (!bottom) // the opaque background of the menu's theme, never the upper picture
        for (size_t i = 0; i < capture_bottom.size(); i += 4)
            capture_bottom[i] = 223, capture_bottom[i + 1] = 219, capture_bottom[i + 2] = 215, capture_bottom[i + 3] = 255;
    log("host: the application's screens for the menu: upper %s, lower %s", top ? "from its LCD" : "from the window",
        bottom ? "from its LCD" : "the theme's grey");
}

// An installed title goes to the menu by itself, some frames after HOME: Nintendo 3DS Sound has often
// cleared its screens by then, and the menu's animation began black. What HOME was pressed on, for those
std::vector<uint8_t> home_top, home_bottom;
void keep_home_picture() {
    capture_picture();
    home_top = capture_top, home_bottom = capture_bottom;
}
bool black_picture(const std::vector<uint8_t> &rgba) {
    size_t lit = 0;
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) lit += rgba[i] > 8 || rgba[i + 1] > 8 || rgba[i + 2] > 8;
    return lit * 200 < rgba.size() / 4; // under half a hundredth of it
}
void capture_leaving() {
    capture_picture();
    if (black_picture(capture_top) && !home_top.empty() && !black_picture(home_top))
        capture_top = home_top, log("host: the upper screen was already black: the one HOME was pressed on");
    if (black_picture(capture_bottom) && !home_bottom.empty() && !black_picture(home_bottom))
        capture_bottom = home_bottom, log("host: the lower screen was already black: the one HOME was pressed on");
    home_top.clear(), home_bottom.clear();
}

// Y over the suspended program: its screens as they were when it stopped, to the SD card (where the
// runtime has it: <data>/sdmc with HOME_DATA_DIR, otherwise next to the program), and a short flash
uint64_t flash_at = 0;
screenshot::Screens shot_screens = screenshot::Screens::Both;
void save_screenshot(screenshot::Screens which, const std::vector<uint8_t> &top, const std::vector<uint8_t> &bottom) {
    const char *data = std::getenv("HOME_DATA_DIR");
    const std::filesystem::path sd = data && *data ? std::filesystem::path(data) / "sdmc" : program_directory() / "sdmc";
    const std::filesystem::path file = screenshot::save(sd, top, bottom, which);
    if (file.empty()) {
        log("host: the screenshot could not be written");
        return;
    }
    log("host: screenshot %s", file.filename().string().c_str());
    if (application_module.program) // for the launcher: which game it is of
        std::ofstream(data_directory() / "screenshots.txt", std::ios::app) << file.filename().string() << "|" << native_build::hex(application_module.program->title) << "\n";
    flash_at = SDL_GetTicks();
}

// F12: the same of whatever is in the window now, without going to the HOME Menu
void screenshot_now() {
    std::vector<uint8_t> top(size_t(CAPTURE_TOP_WIDTH) * CAPTURE_HEIGHT * 4, 0), bottom(size_t(CAPTURE_BOTTOM_WIDTH) * CAPTURE_HEIGHT * 4, 0);
    const bool upper = capture_screen("home.top_screen", top, CAPTURE_TOP_WIDTH), lower = capture_screen("home.bottom_screen", bottom, CAPTURE_BOTTOM_WIDTH);
    if (!upper && !lower) return log("host: no screenshot: the program shows no screens");
    save_screenshot(controls::held(controls::UP) ? screenshot::Screens::Upper : controls::held(controls::DOWN) ? screenshot::Screens::Lower : screenshot::Screens::Both, top, bottom);
}

// White over the window, fading in 200 ms after a screenshot
void flash_window() {
    if (!flash_at) return;
    const uint64_t t = SDL_GetTicks() - flash_at;
    if (t >= 200) {
        flash_at = 0;
        return;
    }
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation lp = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &lp);
    float sx = 1, sy = 1;
    SDL_GetRenderScale(renderer, &sx, &sy);
    SDL_Rect viewport{}, clip{};
    const bool has_viewport = SDL_RenderViewportSet(renderer), has_clip = SDL_RenderClipEnabled(renderer);
    SDL_GetRenderViewport(renderer, &viewport);
    SDL_GetRenderClipRect(renderer, &clip);
    SDL_BlendMode mode = SDL_BLENDMODE_NONE;
    SDL_GetRenderDrawBlendMode(renderer, &mode);
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderScale(renderer, 1, 1);
    SDL_SetRenderViewport(renderer, nullptr);
    SDL_SetRenderClipRect(renderer, nullptr);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColorFloat(renderer, 1, 1, 1, 0.6f * (1.0f - float(t) / 200.0f));
    SDL_RenderFillRect(renderer, nullptr);
    SDL_SetRenderDrawBlendMode(renderer, mode);
    SDL_SetRenderLogicalPresentation(renderer, lw, lh, lp);
    SDL_SetRenderScale(renderer, sx, sy);
    SDL_SetRenderViewport(renderer, has_viewport ? &viewport : nullptr);
    SDL_SetRenderClipRect(renderer, has_clip ? &clip : nullptr);
}

// When the menu woke up over the application: HOME does nothing while it opens, as on the console
// (a notification in the middle of its animation left it stopped)
uint64_t suspended_at = 0;
constexpr uint64_t HOME_OPENING_MS = 1500;

// HOME: the application stands still, with its sound; the menu wakes up over its picture
// the HOME Menu has been in front, with nothing over it, for a while (coming back it catches up)
bool steady_menu() {
    return active == &system_module && system_module.program && system_module.program->app == APP_HOME_MENU && !held &&
           !library_module.api && SDL_GetTicks() - suspended_at > 4000 && SDL_GetTicks() - held_since > 6000;
}

void suspend_application() {
    suspending = false;
    home_asked_at = 0;
    suspended_at = SDL_GetTicks();
    log("host: HOME: the application stands still, the menu wakes up over it");
    const bool unseen_menu = std::exchange(direct_title, 0) != 0;
    if (unseen_menu) hold_picture();
    application_module.api->pause(true);
    game_renderer.save();
    menu_renderer.restore();
    show_program(application_module.program, true);
    suspended = true;
    active = &system_module;
    if (unseen_menu) { // it begins now, and is told what stands still under it
        unload(system_module);
        // as if it came back from the manual: starting from nobody, it takes the title for a card's that has been pulled out
        SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.started_by", 0x115);
        if (!load(system_module, *find_program(APP_HOME_MENU), {})) fail("The HOME Menu could not be started.");
        system_module.api->capture(capture_top.data(), capture_bottom.data());
        return;
    }
    running = system_module.api;
    system_module.api->capture(capture_top.data(), capture_bottom.data());
    system_module.api->pause(false);
    system_module.api->notify(ModuleNotice::ApplicationSuspended);
}

// JumpToApplication: the application has the window, its input and its sound again, where it stood
void resume_application() {
    if (!suspended || closing_application_at || !application_module.api) return;
    log("host: back to the application");
    system_module.api->pause(true);
    menu_renderer.save();
    game_renderer.restore();
    show_program(application_module.program);
    suspended = false;
    active = &application_module;
    running = application_module.api;
    application_module.api->pause(false);
    application_module.api->notify(ModuleNotice::ApplicationResumed); // what it waits for, if it went by itself
}

// OrderToCloseApplication: it ends by itself, or after a while it is stopped
void order_application_to_close() {
    if (closing_application_at || !application_module.api) return;
    log("host: the application is ordered to close");
    closing_application_at = SDL_GetTicks();
    application_module.api->notify(ModuleNotice::OrderToClose);
}

void update_closing_application() {
    if (!closing_application_at) return;
    if (application_ended) {
        log("host: the application has closed by itself in %llu ms",
            (unsigned long long)(SDL_GetTicks() - closing_application_at));
        return close_application();
    }
    if (SDL_GetTicks() - closing_application_at >= TITLE_CLOSE_MS ||
        SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "luma.game_stopped", false)) {
        log("host: the application hasn't closed by itself: it is stopped. Its threads:");
        application_module.api->dump();
        return close_application();
    }
    if (active == &application_module) return; // it draws as usual
    // under the menu, its frames go on unseen: it may wait for them to close
    int w = 0, h = 0;
    SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
    if (!unseen) unseen = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
    menu_renderer.save();
    game_renderer.restore();
    SDL_SetRenderTarget(renderer, unseen);
    application_module.api->frame();
    menu_renderer.restore();
}

// ---- an application that starts another (APT DoApplicationJump: Download Play, to its child) ----

uint64_t jump_title = 0;    // asked for: the application in the window goes, this one takes its place
uint64_t jump_asked_at = 0; // when; if the application doesn't end by itself it is stopped
bool jump_waiting = false;  // the target's module is being built (native_build.h): a notice meanwhile
uint64_t jump_waiting_title = 0; // what is awaited
uint64_t jump_waiting_since = 0;
uint64_t jump_failed_at = 0; // its build failed: the notice says so for a while
constexpr uint64_t FAILED_NOTICE_MS = 30000;
bool jump_build_started = false; // the build was asked for once (a failed one isn't retried)
constexpr uint64_t JUMP_END_MS = 2000;
std::vector<uint8_t> jump_parameter; // the target's start parameter (the host's network, from download play)
bool jumped = false;                 // the next application to load starts with jump_parameter

// the window while the target is built: the last picture, darker, and the notice over it (preparing_popup.h)
preparing::Popup popup;
void fail_notice(std::string why = "") { // the notice says that it couldn't be
    jump_failed_at = SDL_GetTicks();
    popup.fail(std::move(why));
}
void fail_ds_notice() {
    fail_notice("No se ha podido abrir este programa de Nintendo DS. Los de DSi necesitan los BIOS y la NAND de una DSi en una carpeta con \"bios\" en el nombre.");
}
void show_jump_notice() {
    popup.draw(renderer, held);
    dim_window();
    static uint64_t shown_since = 0; // HOME_SWITCH_SHOTS: the notice and its failure count as changes
    if (const uint64_t since = jump_failed_at ? jump_failed_at : jump_waiting_since; since != shown_since)
        shown_since = since, switch_count++, switch_frame = 0;
    switch_shot();
    SDL_RenderPresent(renderer);
}

// a title whose module is being built (or is about to be): the notice until it is there, and then it runs
bool awaited_from_menu = false; // "Open" in the HOME Menu (what title_dialog.cpp doesn't take: a .3dsx): it stands still meanwhile
void await_title(uint64_t title, bool build_started = false) {
    jump_waiting = true, jump_build_started = build_started;
    jump_waiting_title = title;
    jump_waiting_since = SDL_GetTicks();
    jump_failed_at = 0;
    awaited_from_menu = false;
    const std::string language = user_setting("language");
    std::error_code ec;
    popup.show(title, language.empty() ? 5 : std::atoi(language.c_str()),
               !std::filesystem::exists(program_directory() / "titles" / (native_build::hex(title) + ".dll"), ec));
}

// HOME during the notice: the menu comes back; the build goes on by itself
void stop_awaiting() {
    log("host: %016llx isn't awaited any more: back to the HOME Menu", (unsigned long long)jump_waiting_title);
    {
        std::lock_guard lk(request_lock);
        requested_title = 0, requested_program.clear();
    }
    jump_waiting = awaited_from_menu = false;
    popup.forget();
    close_application();
}

// the application in the window goes (it ended after DoApplicationJump, or is stopped); the target
// starts in its place as soon as its module exists. The HOME Menu stays still under both, as on the
// console (to it, the application slot is still taken)
void start_jump() {
    const uint64_t target = homebrew(jump_title);
    jump_title = 0, jump_asked_at = 0;
    log("host: the application gives its place to %016llx", (unsigned long long)target);
    hold_picture();
    history(playing, play_history::ENDED);
    unload(application_module);
    application_ended = false;
    menu_renderer.restore();
    active = &system_module; // still paused: nothing of it is drawn while the target is awaited
    running = system_module.api;
    await_title(target);
    if (ds_titles::is_ds(target) && !module_for(target)) fail_ds_notice(); // nothing to prepare
    std::lock_guard lk(request_lock);
    requested_title = target, requested_program = "jump-start:";
}

// true while the target is awaited (the caller draws nothing else)
bool update_jump() {
    if (jump_title && (application_ended || SDL_GetTicks() - jump_asked_at >= JUMP_END_MS)) {
        if (!application_ended) log("host: the application hasn't ended after DoApplicationJump: it is stopped");
        start_jump();
    }
    if (!jump_waiting) return false;
    if (jump_failed_at && SDL_GetTicks() - jump_failed_at >= FAILED_NOTICE_MS) {
        stop_awaiting();
        return false;
    }
    if (popup.leaving() && popup.gone() && !popup.done()) {
        stop_awaiting();
        return false;
    }
    show_jump_notice();
    SDL_Delay(8);
    return true;
}

void update_program() {
    std::string program;
    uint64_t title;
    std::vector<ApplicationRequest> requests;
    {
        std::lock_guard lk(request_lock);
        title = requested_title;
        requested_title = 0;
        program.swap(requested_program);
        requests.swap(application_requests);
    }
    if (title && program.rfind("jump:", 0) == 0) { // DoApplicationJump: done when the application has ended
        jump_parameter.clear(); // what the target gets as its start parameter (hex after "jump:")
        for (size_t i = 5; i + 1 < program.size(); i += 2) jump_parameter.push_back(uint8_t(std::stoul(program.substr(i, 2), nullptr, 16)));
        log("host: the application asks to start %016llx in its place (%zu bytes for it)", (unsigned long long)title, jump_parameter.size());
        jump_title = title, jump_asked_at = SDL_GetTicks();
        jump_pending = false;
        title = 0;
    }
    if (title && program == "jump-start:") { // start_jump: the target, once its module exists
        program.clear();
        if (const Program *p = module_for(title); p && !ds_titles::is_ds(title) && !popup.ready()) {
            std::lock_guard lk(request_lock); // the full bar is seen for a moment
            if (!requested_title) requested_title = title, requested_program = "jump-start:";
        } else if (p && awaited_from_menu) { // the menu goes on where it stood: its logo, and then the program
            jump_waiting = awaited_from_menu = false;
            popup.forget();
            held_since = SDL_GetTicks();
            log("host: %016llx is ready after %llu s", (unsigned long long)title, (unsigned long long)(SDL_GetTicks() - jump_waiting_since) / 1000);
            menu_renderer.restore();
            menu_saved = false;
            system_module.api->pause(false);
            started_at = SDL_GetTicks();
            woken = false;
            title_module = p;
            history(title, play_history::STARTED);
        } else if (p) {
            jump_waiting = false;
            popup.forget();
            started_at = SDL_GetTicks();
            woken = true; // no menu logo in between
            title_module = p;
            jumped = true;
            log("host: %08x%08x runs in this window (%s), after a jump", uint32_t(title >> 32), uint32_t(title), p->module);
            history(title, play_history::STARTED);
        } else if (ds_titles::is_ds(title)) {
            // one of the console's own DS programs (00048005) that isn't in system-apps, or no DSGame.dll
            log("host: the DS program %016llx isn't here: a notice says so", (unsigned long long)title);
            fail_ds_notice();
        } else if (std::string why; native_build::building(title) ||
                   (!jump_build_started && (jump_build_started = true, native_build::start(title, why)))) {
            std::lock_guard lk(request_lock); // asked again until it is built
            if (!requested_title) requested_title = title, requested_program = "jump-start:";
        } else {
            if (why.empty()) why = "its build failed: nand/import/" + native_build::hex(title) + ".build.log";
            log("host: %016llx can't be built (%s)", (unsigned long long)title, why.c_str());
            fail_notice(); // the notice says so; HOME, its button or some seconds, and the menu comes back
        }
        title = 0;
    }
    if (title && application_module.api) { // one at a time: the one that stood still goes
        log("host: a title starts while another stands still: that one is closed");
        history(playing, play_history::ENDED);
        unload(application_module);
        suspended = false;
    }
    if (title) {
        title = homebrew(title);
        started_at = SDL_GetTicks();
        SDL_SetStringProperty(SDL_GetGlobalProperties(), "home.deliver_arg", ""); // from the menu: nobody tells it anything
        woken = direct_title != 0; // no menu logo to wait for
        if ((title_module = module_for(title))) {
            log("host: %08x%08x runs in this window (%s)", uint32_t(title >> 32), uint32_t(title), title_module->module);
            history(title, play_history::STARTED);
        } else {
            // an installed title not built yet: it is, in the background (native_build.h), and it opens as
            // soon as it is ready
            std::string why;
            if (native_build::start(title, why)) {
                log("host: %016llx has no native program yet, %s: it is awaited", (unsigned long long)title, why.c_str());
                // at once, over the menu as it is: it plays its farewell when the program is ready
                hold_picture();
                system_module.api->pause(true);
                menu_renderer.save();
                menu_saved = true;
                await_title(title, true);
                awaited_from_menu = !direct_title;
                std::lock_guard lk(request_lock);
                if (!requested_title) requested_title = title, requested_program = "jump-start:";
                return;
            }
            log("host: %08x%08x has no native program yet (titles/%016llx.dll), %s: back to the menu",
                uint32_t(title >> 32), uint32_t(title), (unsigned long long)title, why.c_str());
            if (std::exchange(direct_title, 0)) system_module.api->pause(false);
            else program_closed(); // back to the menu, as if it had closed at once
        }
    }
    for (const ApplicationRequest r : requests) {
        switch (r) {
        case ApplicationRequest::Wakeup:
            log("host: the menu wakes the application up, %llu ms after starting it",
                (unsigned long long)(SDL_GetTicks() - started_at));
            woken = true;
            break;
        case ApplicationRequest::Resume: resume_application(); break;
        case ApplicationRequest::Close: order_application_to_close(); break;
        case ApplicationRequest::JumpHome: // the title is ready for the menu: it may draw no more pictures
            if (active == &application_module && !suspended && !closing_application_at) {
                log("host: the application goes to the HOME Menu by itself, %llu ms after HOME",
                    (unsigned long long)(home_asked_at ? SDL_GetTicks() - home_asked_at : 0));
                capture_leaving();
                suspend_application();
            }
            break;
        }
    }
    // for a DS game the menu wakes nobody up: a console restarts as a DS (TWL_FIRM) once it has gone black
    if (title_module && !woken && ds_titles::is_ds(title_module->title) && SDL_GetTicks() - started_at >= DS_START_MS) woken = true;
    if (title_module && !woken && SDL_GetTicks() - started_at >= wakeup_ms()) {
        log("host: the menu hasn't woken the application up in %llu ms: it starts anyway", (unsigned long long)wakeup_ms());
        woken = true;
    }
    // the menu's logo has faded out: it stands still, and the title takes the window
    if (title_module && woken) {
        const Program &p = *title_module;
        title_module = nullptr;
        system_module.api->pause(true);
        if (!menu_saved) menu_renderer.save(); // the notice before it (await_title) has changed the renderer since
        menu_saved = false;
        show_program(&p);
        std::vector<uint8_t> given;
        if (jumped) given.swap(jump_parameter), jumped = false;
        if (!load(application_module, p, given)) {
            log("host: %s could not be started", p.module);
            if (ds_titles::is_ds(p.title)) { // a DSi's program without a DSi's files, or no DS game: a notice says so
                unload(application_module);
                application_ended = false;
                menu_renderer.restore();
                active = &system_module;
                running = system_module.api;
                await_title(p.title);
                fail_ds_notice();
            } else close_application();
        } else menu_awaits_restart = ds_titles::is_ds(p.title);
        return;
    }
}

// ---- a library applet over its caller ----

RendererState library_caller_renderer; // the caller's, while the applet has the window

// the applet takes the window and its input, over the caller's picture
void start_library() {
    Module *caller;
    {
        std::lock_guard lk(request_lock);
        if (!library_asked) return;
        library_asked = false;
        caller = library_start.caller;
    }
    const Program *p = find_program(library_start.info.app);
    log("host: library applet %#x over %s", library_start.info.app, caller->program->module);
    hold_picture(); // the caller's last picture, until the applet shows something
    // the caller's screens, each on its own, for the applet to draw over: the LCDs it publishes (the
    // installed titles and the system applets do), or else the middle of its picture
    library_start.top.assign(size_t(CAPTURE_TOP_WIDTH) * CAPTURE_HEIGHT * 4, 0);
    library_start.bottom.assign(size_t(CAPTURE_BOTTOM_WIDTH) * CAPTURE_HEIGHT * 4, 0);
    if (!capture_screen("home.top_screen", library_start.top, CAPTURE_TOP_WIDTH))
        capture_texture(held, library_start.top, CAPTURE_TOP_WIDTH);
    if (!capture_screen("home.bottom_screen", library_start.bottom, CAPTURE_BOTTOM_WIDTH))
        capture_texture(held, library_start.bottom, CAPTURE_BOTTOM_WIDTH);
    library_start.point();
    library_caller_renderer.save();
    if (!load(library_module, *p, library_start.parameter)) {
        log("host: %s could not be started", p->module);
        unload(library_module);
        library_ended = true; // the caller has its parameter back
    }
}

// the applet has ended: the caller goes on where it stood, with what the applet returned
void end_library() {
    Module *caller = library_start.caller;
    LibraryCall result;
    {
        std::lock_guard lk(request_lock);
        if (library_returned) result = library_return;
        library_returned = false;
    }
    if (result.parameter.empty() && result.block.empty()) { // ended without a word: as it was given
        result = library_start;
        log("host: the library applet returned nothing");
    }
    result.point();
    if (library_module.api) {
        hold_picture();
        unload(library_module);
    }
    library_ended = false;
    library_module = {};
    {
        std::lock_guard lk(request_lock);
        library_messages.clear();
    }
    library_start.caller = nullptr;
    library_caller_renderer.restore();
    active = caller;
    running = caller->api;
    if (caller->api->library_result) caller->api->library_result(&result.info);
    log("host: back to %s", caller->program->module);
}

// the applet's messages and its caller's answers (the software keyboard's text check)
void pass_library_messages() {
    std::vector<LibraryCall> messages;
    {
        std::lock_guard lk(request_lock);
        messages.swap(library_messages);
    }
    Module *caller = library_start.caller;
    for (LibraryCall &m : messages) {
        m.point();
        if (!caller || !library_module.api) continue;
        if (m.info.app == library_start.info.app) { // from the applet
            log("host: message from the library applet to %s", caller->program->module);
            if (caller->api->version < 4 || !caller->api->library_message) continue;
            caller->api->library_message(&m.info);
        } else { // the caller's answer
            log("host: message from %s to the library applet", caller->program->module);
            if (library_module.api->version >= 4 && library_module.api->library_message)
                library_module.api->library_message(&m.info);
        }
    }
}

// HOME_TEST_LIBRARY=<applet id in hex>[:<parameter size in hex>][@<seconds>]: that library applet is
// started over the HOME Menu once, as a program would, with a parameter of zeros (tests: does it start,
// draw and close)
void test_library() {
    static bool done = false;
    static const uint64_t started = SDL_GetTicks();
    const char *spec = std::getenv("HOME_TEST_LIBRARY");
    if (done || !spec || !*spec || !system_module.api || library_module.api || application_module.api) return;
    unsigned app = 0, size = 0x1000, after = 15;
    std::sscanf(spec, "%x", &app);
    if (const char *c = std::strchr(spec, ':')) std::sscanf(c + 1, "%x", &size);
    if (const char *c = std::strchr(spec, '@')) std::sscanf(c + 1, "%u", &after);
    if (SDL_GetTicks() - started < after * 1000ull) return;
    done = true;
    static std::vector<uint8_t> zeros;
    zeros.assign(size, 0);
    if (app == 0x402 && size >= 0x104) std::fill(zeros.begin() + 0x94, zeros.begin() + 0xFE, uint8_t(1)), zeros[0x90] = 9; // the Mii selector: any of them, and it starts at the tenth
    LibraryApplet start{};
    start.app = app, start.caller = APP_HOME_MENU;
    start.parameter = zeros.data(), start.parameter_size = zeros.size();
    log("host: test: library applet %#x over the HOME Menu (%u bytes of zeros)", app, size);
    if (!ask_library(system_module, start)) log("host: test: it could not be asked for");
}

// HOME_OPEN=<title id>[@seconds]: opens a title by itself, without the grid (tests)
void test_open() {
    static bool done = false;
    static const uint64_t started = SDL_GetTicks();
    static const char *spec = std::getenv("HOME_OPEN");
    if (done || !spec || !*spec || !system_module.api || application_module.api) return;
    const char *at = std::strchr(spec, '@');
    if (SDL_GetTicks() - started < (at ? std::strtoull(at + 1, nullptr, 10) : 4) * 1000) return;
    done = true;
    log("host: test: HOME_OPEN %s", spec);
    std::lock_guard lk(request_lock);
    requested_title = std::strtoull(spec, nullptr, 16), requested_program.clear();
    application_requests.push_back(ApplicationRequest::Wakeup);
}

// What a library applet closed with HOME gives back: the keyboard says so in its result (libctru:
// SWKBD_HOMEPRESSED), or the program would take the text for accepted; the Mii selector, that none
// was chosen; the others, their parameter
void home_pressed_in_library(LibraryCall &call) {
    const int32_t home_pressed = 10;
    const uint32_t cancelled = 1;
    std::vector<uint8_t> &p = call.parameter;
    if (call.info.app == 0x401 && p.size() >= 0x13C) std::memcpy(p.data() + 0x138, &home_pressed, 4);
    if (call.info.app == 0x402 && p.size() >= 4) std::memcpy(p.data(), &cancelled, 4); // no Mii chosen
}

void update_library() {
    test_open();
    if (!library_module.api) start_library();
    pass_library_messages();
    if (library_ended && library_start.caller) end_library();
}

// ---- closing the window ----

uint64_t closing_at = 0;
bool ordered = false;

// The menu is told to end, so that it saves first; its window hides meanwhile. A second time, or if
// it takes too long: ends at once.
void close_window() {
    if (library_module.api) { // the applet goes first, and the caller has its parameter back
        library_ended = true;
        return end_library();
    }
    // the game closes at once
    // and the menu comes back
    if (active == &application_module) return close_application();
    if (closing_at) leave(0);
    closing_at = SDL_GetTicks();
    SDL_HideWindow(window);
    // the power button first: that is when the menu saves everything. Ordered to close, it skips its
    // own save data and only writes the icons' layout
    running.load()->notify(ModuleNotice::PowerButton);
}

void update_closing() {
    if (!closing_at) return;
    const uint64_t since = SDL_GetTicks() - closing_at;
    if (!ordered && since >= POWER_MS) {
        ordered = true;
        running.load()->notify(ModuleNotice::OrderToClose);
    }
    if (since >= CLOSE_MS) {
        log("host: the menu hasn't ended by itself");
        leave(0);
    }
}

// ---- the window ----

struct WindowSettings { // of the modules' settings, what the window needs
    bool gpu_renderer = true, prefer_integrated_gpu = false;
};

std::filesystem::path settings_file() {
    const char *data = std::getenv("HOME_DATA_DIR");
    const auto directory =
        data && *data ? std::filesystem::path(data) : program_directory() / "userdata" / "home-menu";
    return directory / "settings.ini";
}

// one line of a settings file changes, the others stay
void write_line(const std::filesystem::path &file, const std::string &key, const std::string &value) {
    std::vector<std::string> lines;
    bool found = false;
    {
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);) {
            if (line.rfind(key + "=", 0) == 0) line = key + "=" + value, found = true;
            lines.push_back(line);
        }
    }
    if (!found) lines.push_back(key + "=" + value);
    std::ofstream out(file, std::ios::trunc);
    for (const auto &line : lines) out << line << "\n";
}

// ---- what the player can choose for every program or for one game («Por juego» in the port's page of Settings) ----
// The general ones are lines of settings.ini; a game's own are the same lines in per-game/<id>.ini, which only has those that
// were changed for it. The programs read what is in force from the properties, and the buttons from both files.

using port_settings::Choice;
std::vector<Choice> &choices = port_settings::choices;
const std::vector<std::string> &MOTIONS = port_settings::MOTIONS;
uint64_t in_force = 0; // whose settings these are: the program's in front, 0: the general ones

std::filesystem::path game_settings(uint64_t title) { return settings_file().parent_path() / "per-game" / (native_build::hex(title) + ".ini"); }
bool has_own(uint64_t title) {
    std::error_code ec;
    return title && std::filesystem::exists(game_settings(title), ec);
}
std::string line_of(const std::filesystem::path &file, const std::string &key) {
    std::ifstream f(file);
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind(key + "=", 0) == 0) return line.substr(key.size() + 1);
    }
    return "";
}
int chosen(const Choice &c, uint64_t title) { // which one, for a game (0: for all)
    std::string value = has_own(title) ? line_of(game_settings(title), c.line) : "";
    if (value.empty()) value = line_of(settings_file(), c.line);
    const auto at = std::find(c.values.begin(), c.values.end(), value.empty() ? c.values[size_t(c.first)] : std::atoi(value.c_str()));
    return at == c.values.end() ? c.first : int(at - c.values.begin());
}
int chosen_motion(uint64_t title) {
    std::string value = has_own(title) ? line_of(game_settings(title), "motion") : "";
    if (value.empty()) value = user_setting("motion");
    const auto at = std::find(MOTIONS.begin(), MOTIONS.end(), value);
    return at == MOTIONS.end() ? 0 : int(at - MOTIONS.begin());
}
void apply_choices() {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    for (const Choice &c : choices) SDL_SetNumberProperty(g, c.property, c.values[size_t(chosen(c, in_force))]);
    if (has_own(in_force) || SDL_HasProperty(g, "home.motion")) SDL_SetStringProperty(g, "home.motion", MOTIONS[size_t(chosen_motion(in_force))].c_str());
}
void read_controls() {
    controls::load(settings_file());
    if (has_own(in_force)) controls::load(game_settings(in_force), true);
    const SDL_PropertiesID g = SDL_GetGlobalProperties(); // each program reads them again
    SDL_SetStringProperty(g, "home.game_settings", has_own(in_force) ? utf8(game_settings(in_force)).c_str() : "");
    SDL_SetNumberProperty(g, "home.controls", SDL_GetNumberProperty(g, "home.controls", 0) + 1);
}
void use_settings_of(uint64_t title) {
    if (title == in_force) return;
    const bool other = has_own(title) || has_own(in_force);
    in_force = title;
    if (!other) return;
    if (has_own(title)) log("host: %016llx has settings of its own", (unsigned long long)title);
    apply_choices();
    read_controls();
}
void write_choice(const std::string &key, int which, uint64_t title) {
    const auto c = std::find_if(choices.begin(), choices.end(), [&](const Choice &one) { return key == one.key; });
    if (c == choices.end() || which < 0 || which >= int(c->values.size())) return;
    std::error_code ec;
    if (title) std::filesystem::create_directories(game_settings(title).parent_path(), ec);
    write_line(title ? game_settings(title) : settings_file(), c->line, std::to_string(c->values[size_t(which)]));
    log("host: %s: %d%s", c->line, c->values[size_t(which)], title ? " for one game" : "");
    apply_choices();
}
// a key of the window's changes one: the game's in front, if it has any of its own
int choice_now(const char *key) {
    for (const Choice &c : choices)
        if (!std::strcmp(c.key, key)) return chosen(c, in_force);
    return 0;
}
void choose_now(const char *key, int which) { write_choice(key, which, has_own(in_force) ? in_force : 0); }

WindowSettings read_settings() {
    WindowSettings s;
    std::ifstream f(settings_file());
    for (std::string line; std::getline(f, line);) {
        if (line.rfind("gpu_renderer=", 0) == 0) s.gpu_renderer = line[13] == '1';
        if (line.rfind("prefer_integrated_gpu=", 0) == 0) s.prefer_integrated_gpu = line[22] == '1';
        if (line.rfind("show_fps=", 0) == 0) SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.show_fps", line[9] == '1');
        if (line.rfind("microphone=", 0) == 0) SDL_SetStringProperty(SDL_GetGlobalProperties(), "home.microphone", line.c_str() + 11); // pc_microphone.h
        if (line.rfind("camera=", 0) == 0) SDL_SetStringProperty(SDL_GetGlobalProperties(), "home.camera", line.c_str() + 7);
        if (line.rfind("split_view=", 0) == 0) choices[0].first = line[11] == '0' ? home::SplitView::STACKED : home::SplitView::SIDE_BY_SIDE; // from before there were more
    }
    apply_choices();
    read_controls();
    return s;
}

// F6, or a program that starts looking for an amiibo (nfc.cpp sets home.nfc_scanning): the amiibo
// picker (amiibo_picker.h). What is chosen goes to the modules through home.amiibo (the file, empty:
// none) and home.amiibo_serial (one more each time)
void open_amiibo_picker() {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    HWND owner = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    const std::string current = SDL_GetStringProperty(g, "home.amiibo", "");
    const auto choice = amiibo_picker::pick(owner, current, program_directory() / "amiibo-list.txt");
    if (choice.kind == amiibo_picker::Choice::Cancel) return;
    const std::string path = choice.kind == amiibo_picker::Choice::Place ? choice.path : std::string();
    SDL_SetStringProperty(g, "home.amiibo", path.c_str());
    SDL_SetNumberProperty(g, "home.amiibo_serial", SDL_GetNumberProperty(g, "home.amiibo_serial", 0) + 1);
    if (!choice.note.empty()) log("host: amiibo: %s", choice.note.c_str());
    log("host: amiibo %s", path.empty() ? "taken off the reader" : ("on the reader: " + amiibo::utf8(std::filesystem::u8path(path).filename())).c_str());
}

// F3: the 3D picture of the top screen, off -> red/cyan anaglyph -> side by side
void cycle_stereo() { choose_now("stereo", (choice_now("stereo") + 1) % 3); }

// F5: the program's own pictures per second in the corner (home.game_fps, guest_sync.py: picture_rate),
// kept in settings.ini as show_fps
bool show_fps = false;
void toggle_fps() {
    show_fps = !show_fps;
    write_line(settings_file(), "show_fps", show_fps ? "1" : "0");
    log("host: the game's speed %s", show_fps ? "is shown" : "is hidden");
}

// ---- turning the console with the mouse (motion.cpp): its right button held over a program ----

std::atomic<float> mouse_turn[2]; // how far it has moved in all, pixels: home.mouse_turn
bool mouse_turning = false;

void turn_with_mouse(bool on) {
    if (on == mouse_turning) return;
    mouse_turning = on;
    SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.mouse_turn", mouse_turn);
    SDL_SetWindowRelativeMouseMode(window, on); // no pointer, and no edge of the screen to stop at
}
// the way the console is held now is upright and straight ahead
void center_motion() {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    SDL_SetNumberProperty(g, "home.motion_center", SDL_GetNumberProperty(g, "home.motion_center", 0) + 1);
    log("host: the motion sensors are centered");
}

// ---- Rosalina, Luma3DS's menu (rosalina.h): L + Down + Select, or F8 ----

rosalina::Menu luma_menu;
SDL_Texture *luma_picture = nullptr; // what was in the window
RendererState luma_renderer;
const ModuleApi *luma_under = nullptr; // stands still under it
bool powering_off = false;

bool debug_next = false; // Rosalina: the next application's threads go to the log
std::vector<Module *> luma_modules() {
    std::vector<Module *> v;
    for (Module *m : {&system_module, &application_module, &library_module})
        if (m->api && m->program) v.push_back(m);
    return v;
}

void open_luma_menu() {
    if (held || closing_at || jump_waiting || closing_application_at || home_asked_at || suspending || library_module.api) return;
    luma_renderer.save();
    hold_picture(true);
    luma_picture = std::exchange(held, nullptr);
    luma_under = running.load();
    luma_under->pause(true);
    if (library_module.api && library_start.caller) library_start.caller->api->pause(true); // it runs under its applet
    rosalina::Host h;
    const char *data = std::getenv("HOME_DATA_DIR");
    h.sd = data && *data ? std::filesystem::path(data) / "sdmc" : program_directory() / "sdmc";
    if (active == &application_module && application_module.program) h.title = application_module.program->title, h.name = application_title(application_module.program);
    h.capture = [](const char *property, std::vector<uint8_t> &out, int width) { return capture_screen(property, out, width); };
    h.data = data_directory();
    h.power_off = [] { powering_off = true; };
    h.reboot = [] { powering_off = rebooting = true; };
    h.home = [] {
        if (active != &application_module) return;
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_SCANCODE_HOME, e.key.down = true;
        SDL_PushEvent(&e);
        e.type = SDL_EVENT_KEY_UP, e.key.down = false;
        SDL_PushEvent(&e);
    };
    h.stereo = [] { cycle_stereo(); };
    h.brightness = [] { // the levels of the HOME Menu's own setting (publish_backlight); it sets it again when it opens
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        const float now = SDL_GetFloatProperty(g, "home.brightness", 1.0f) + 0.0875f;
        SDL_SetFloatProperty(g, "home.brightness", now > 1.01f ? 0.65f : now);
    };
    h.processes = [] {
        std::vector<rosalina::Host::Process> v;
        for (Module *m : luma_modules())
            v.push_back({m->program->title ? application_title(m->program) : m->program->app == APP_HOME_MENU ? "HOME Menu" : m->program->module,
                         m->program->title ? m->program->title : m->program->app == APP_HOME_MENU ? 0x0004003000008F02ULL : 0, m == active});
        return v;
    };
    h.report = [](size_t i) {
        const auto all = luma_modules();
        if (i < all.size()) all[i]->api->dump();
    };
    h.debug_next = [] { debug_next = true; };
    luma_menu.start(std::move(h));
    log("host: Rosalina opens");
}

// "Enable debugger": pictures per second, memory and the GPU's temperature, over everything
void luma_overlay() {
    static uint64_t since = 0;
    static int memory = 0, degrees = -1;
    if (const uint64_t now = SDL_GetTicks(); now - since >= 1000) {
        since = now;
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        SDL_SetNumberProperty(g, "home.fps", SDL_GetNumberProperty(g, "home.game_fps", 0));
        if (rosalina::settings.overlay) degrees = rosalina::gpu_temperature();
        memory = int(private_mb());
        SDL_SetNumberProperty(g, "home.memory_mb", memory);
        static uint64_t opened = 0; // force-debug the next application
        static const Program *seen = nullptr;
        const Program *app = application_module.api ? application_module.program : nullptr;
        if (app != seen) seen = app, opened = app ? now : 0;
        if (debug_next && opened && now - opened > 3000) debug_next = false, log("host: Rosalina: the application's threads:"), application_module.api->dump();
    }
    const bool speed = show_fps && active == &application_module;
    if (!rosalina::settings.overlay && !speed) return;
    RendererState state;
    state.save();
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderViewport(renderer, nullptr), SDL_SetRenderClipRect(renderer, nullptr);
    SDL_SetRenderScale(renderer, 2, 2);
    char t[80];
    const int f = rosalina::settings.fahrenheit ? degrees * 9 / 5 + 32 : degrees;
    const int game = int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.game_fps", 0));
    if (!rosalina::settings.overlay) std::snprintf(t, sizeof t, "%d FPS", game);
    else std::snprintf(t, sizeof t, degrees >= 0 ? "%d fps  %d MB  GPU %d%c" : "%d fps  %d MB", game, memory, f, rosalina::settings.fahrenheit ? 'F' : 'C');
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    const SDL_FRect box{0, 0, 8 * float(std::strlen(t)) + 8, 14};
    SDL_RenderFillRect(renderer, &box);
    SDL_SetRenderDrawColor(renderer, 0, 255, 0, 255);
    SDL_RenderDebugText(renderer, 4, 3, t);
    state.restore();
}

void test_shot();
// true while it has the window
bool update_luma_menu() {
    if (!luma_under) return false;
    if (luma_menu.open) {
        SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
        SDL_SetRenderScale(renderer, 1, 1);
        SDL_SetRenderViewport(renderer, nullptr);
        SDL_SetRenderClipRect(renderer, nullptr);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        if (luma_picture) rosalina::filter_draw(renderer, luma_picture, false);
        luma_menu.update();
        int w = 0, h = 0;
        SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
        luma_menu.draw(renderer, w, h);
        dim_window();
        test_shot();
        SDL_RenderPresent(renderer);
        SDL_Delay(10);
        return true;
    }
    rosalina::apply();
    log("host: Rosalina closes");
    if (luma_picture) SDL_DestroyTexture(luma_picture), luma_picture = nullptr;
    luma_renderer.restore();
    std::exchange(luma_under, nullptr)->pause(false);
    if (library_module.api && library_start.caller) library_start.caller->api->pause(false);
    return false;
}

// HOME_KEYS="12:F8,13:Down,14:Return,15:shot": keys pressed that many seconds after the start, for tests of
// what the modules' own control (HOME_CONTROL) can't reach; "shot" writes the window to <HOME_CONTROL>/keyN.bmp
int shots_asked = 0;
void test_keys() {
    static const std::vector<std::pair<double, std::string>> keys = [] {
        std::vector<std::pair<double, std::string>> v;
        std::string all = std::getenv("HOME_KEYS") ? std::getenv("HOME_KEYS") : "";
        for (size_t a = 0; a < all.size();) {
            const size_t e = std::min(all.find(',', a), all.size()), c = all.find(':', a);
            if (c < e) v.emplace_back(std::atof(all.c_str() + a), all.substr(c + 1, e - c - 1));
            a = e + 1;
        }
        return v;
    }();
    static size_t next = 0;
    while (next < keys.size() && double(SDL_GetTicks()) / 1000 >= keys[next].first) {
        const std::string &name = keys[next++].second;
        if (name == "shot") {
            shots_asked++;
            continue;
        }
        SDL_Event e{};
        float x = 0, y = 0;
        char what[8] = "";
        if (std::sscanf(name.c_str(), "%7[a-z]@%f@%f", what, &x, &y) >= 2) { // the mouse, over the window's own pages: down, move or up@<x>@<y>, in parts of the window; wheel@<n>
            int w = 0, h = 0;
            SDL_GetWindowSize(window, &w, &h);
            const std::string kind = what;
            if (kind == "wheel") e.type = SDL_EVENT_MOUSE_WHEEL, e.wheel.y = x;
            else if (kind == "move") e.type = SDL_EVENT_MOUSE_MOTION, e.motion.x = x * float(w), e.motion.y = y * float(h);
            else e.type = kind == "down" ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, e.button.button = SDL_BUTTON_LEFT, e.button.x = x * float(w), e.button.y = y * float(h);
            SDL_PushEvent(&e);
            continue;
        }
        e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_GetScancodeFromName(name.c_str()), e.key.down = true;
        SDL_PushEvent(&e);
        e.type = SDL_EVENT_KEY_UP, e.key.down = false;
        SDL_PushEvent(&e);
    }
}
void test_shot() {
    static int taken = 0;
    const char *folder = std::getenv("HOME_KEYS_DIR") ? std::getenv("HOME_KEYS_DIR") : std::getenv("HOME_CONTROL");
    if (taken >= shots_asked || !folder) return;
    RendererState state; // the whole window: a module may leave a logical size, and only that part was read
    state.save();
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderViewport(renderer, nullptr);
    if (SDL_Surface *s = SDL_RenderReadPixels(renderer, nullptr)) {
        SDL_SaveBMP(s, (std::string(folder) + "/key" + std::to_string(++taken) + ".bmp").c_str());
        SDL_DestroySurface(s);
    }
    state.restore();
}

// Luma3DS's configuration, if Select is held as the program opens (HOME_LUMA_CONFIG=1: always), and its splash
void luma_boot(const std::filesystem::path &sd) {
    const auto present = [&sd](const std::function<void(int, int)> &picture) {
        const int brightness = std::clamp(luma_config::read(sd, "brightness_level", 1), 1, 4);
        int w = 0, h = 0;
        SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        picture(w, h);
        static constexpr uint8_t DARK[] = {0, 45, 90, 135}; // brightness 4, 3, 2, 1 (1 to 4 in the file)
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, DARK[brightness - 1]);
        SDL_RenderFillRect(renderer, nullptr);
        test_shot();
        SDL_RenderPresent(renderer);
        SDL_Delay(10);
    };
    const auto close = [] { leave(0); };
    bool asked = std::getenv("HOME_LUMA_CONFIG") != nullptr;
    SDL_Event e;
    for (const uint64_t until = SDL_GetTicks() + 250; !asked && SDL_GetTicks() < until; SDL_Delay(10)) {
        while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_GAMEPAD_ADDED, SDL_EVENT_GAMEPAD_REMOVED) > 0) keep_gamepad(e);
        SDL_PumpEvents(); // what else comes stays in the queue, for the menu
        asked = (rosalina::Menu::held() & rosalina::SELECT) != 0;
    }
    if (asked) {
        log("host: Luma3DS's configuration opens");
        luma_config::Screen screen(sd);
        while (!screen.done) {
            test_keys();
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT) close();
                if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED) keep_gamepad(e);
                screen.event(e);
            }
            present([&](int w, int h) { screen.draw(renderer, w, h); });
        }
        log("host: Luma3DS's configuration is saved");
    }
    if (!luma_config::read(sd, "splash_position", 0)) return;
    SDL_Texture *top = luma_config::splash(renderer, sd / "luma" / "splash.bin", 400), *bottom = luma_config::splash(renderer, sd / "luma" / "splashbottom.bin", 320);
    const uint64_t until = SDL_GetTicks() + uint64_t(std::clamp(luma_config::read(sd, "splash_duration_ms", 3000), 0, 10000));
    while ((top || bottom) && SDL_GetTicks() < until) {
        while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_QUIT, SDL_EVENT_QUIT) > 0) close();
        SDL_PumpEvents();
        present([&](int w, int h) {
            const float s = std::min(float(w) / 720, float(h) / 240), y = (float(h) - 240 * s) / 2, x = (float(w) - 720 * s) / 2;
            const SDL_FRect a{x, y, 400 * s, 240 * s}, b{x + 400 * s, y, 320 * s, 240 * s};
            if (top) SDL_RenderTexture(renderer, top, nullptr, &a);
            if (bottom) SDL_RenderTexture(renderer, bottom, nullptr, &b);
        });
    }
    if (top) SDL_DestroyTexture(top);
    if (bottom) SDL_DestroyTexture(bottom);
}

// ---- F2: an Android phone as the touchscreen (phone_screen.h) ----

bool phone_panel_open = false;
uint64_t phone_toast_until = 0;
std::string phone_toast;

std::filesystem::path phone_file() { return settings_file().parent_path() / "phone.ini"; } // enabled=1

bool turn_phone_on(bool on) {
    if (on ? !phone::start(settings_file().parent_path(), program_directory(), [](const char *line) { log("%s", line); }) : false) return false;
    if (!on) phone::stop();
    std::ofstream(phone_file(), std::ios::trunc) << "enabled=" << (on ? 1 : 0) << "\n";
    return true;
}

void open_phone_at_start() {
    std::ifstream f(phone_file());
    std::string line;
    if (std::getline(f, line) && line.rfind("enabled=1", 0) == 0) turn_phone_on(true);
}

// the panel's keys; true if the key was for it
bool phone_key(const SDL_Event &e) {
    if (e.type != SDL_EVENT_KEY_DOWN || e.key.repeat) return false;
    if (e.key.scancode == SDL_SCANCODE_F2) {
        phone_panel_open = !phone_panel_open;
        if (phone_panel_open && !phone::status().on && !turn_phone_on(true)) {
            phone_panel_open = false;
            phone_toast = "El puerto del teléfono está ocupado: ¿hay otra ventana abierta?", phone_toast_until = SDL_GetTicks() + 5000;
        }
        return true;
    }
    if (!phone_panel_open) return false;
    if (e.key.scancode == SDL_SCANCODE_DELETE) {
        turn_phone_on(false);
        phone_panel_open = false;
        phone_toast = "Teléfono desactivado", phone_toast_until = SDL_GetTicks() + 2500;
        return true;
    }
    if (e.key.scancode == SDL_SCANCODE_I) {
        const auto s = phone::status();
        if (s.has_apk && (s.cable == phone::Usb::NoApp || s.cable == phone::Usb::Ready || s.cable == phone::Usb::InstallFailed)) phone::install_app();
        return true;
    }
    return false;
}

// ---- the port's options, which are in the console's Settings (settings_port.cpp) ----

struct PortOption {
    const char *key;
    std::function<int()> get;
    std::function<void(int)> set;
};

uint64_t settings_target = 0;        // the game whose settings are changed there; 0: the general ones
std::vector<uint64_t> recent_games;  // those it can be: all of them, by their names
std::vector<std::string> microphones, cameras; // the PC's
std::vector<uint8_t> recent_icons;   // 48x48 RGBA, each

void say_who_has_own() { // '1' for each game that has settings of its own
    std::string all;
    for (const uint64_t title : recent_games) all += has_own(title) ? '1' : '0';
    SDL_SetStringProperty(SDL_GetGlobalProperties(), "home.port.own", all.c_str());
}

// Settings begins: what can be chosen on its pages stays as it is now until it ends
void list_for_settings() {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    const auto tell = [&](const char *key, const std::vector<std::string> &names) {
        std::string all;
        for (std::string n : names) {
            std::replace_if(n.begin(), n.end(), [](char c) { return uint8_t(c) < ' '; }, ' ');
            all += n + "\n";
        }
        SDL_SetStringProperty(g, (std::string("home.port.names.") + key).c_str(), all.c_str());
    };
    constexpr size_t LAST = 12, DEVICES = 4; // as many as a page has
    settings_target = 0;
    recent_games.clear(), recent_icons.clear(), microphones.clear(), cameras.clear();
    const uint64_t began = SDL_GetTicks();
    std::vector<uint64_t> titles;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(native_build::nand() / "title", ec)) {
        const std::string id = entry.path().filename().string();
        const uint64_t title = std::strtoull(id.c_str(), nullptr, 16);
        if (id.size() == 16 && uint32_t(title >> 32) == 0x00040000 && title != hbldr::LAUNCHER) titles.push_back(title);
    }
    for (const auto &game : ds_titles::scan(sd_directory())) titles.push_back(game.id);
    std::vector<std::pair<std::string, const Program *>> found;
    for (const uint64_t title : titles)
        if (const Program *p = module_for(title))
            if (const auto &id = identity_of(*p); !id.name.empty()) found.push_back({id.name, p});
    const auto plain = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(c < 0x80 ? std::tolower(c) : c); });
        return s;
    };
    std::sort(found.begin(), found.end(), [&](const auto &a, const auto &b) { return std::pair{plain(a.first), a.second->title} < std::pair{plain(b.first), b.second->title}; });
    std::vector<std::string> names;
    for (const auto &[name, p] : found) {
        recent_games.push_back(p->title), names.push_back(name);
        recent_icons.resize(names.size() * 48 * 48 * 4, 255);
        if (const auto &rgba = identity_of(*p).rgba; rgba.size() == 48 * 48 * 4) std::copy(rgba.begin(), rgba.end(), recent_icons.end() - 48 * 48 * 4);
    }
    tell("game", names);
    std::vector<size_t> last; // played
    const auto played = play_history::load(data_directory());
    for (size_t at = played.size(); at >= play_history::ENTRY && last.size() < LAST; at -= play_history::ENTRY) {
        uint64_t title;
        std::memcpy(&title, &played[at - play_history::ENTRY], 8);
        const size_t which = size_t(std::find(recent_games.begin(), recent_games.end(), title) - recent_games.begin()) + 1;
        if (which <= recent_games.size() && std::find(last.begin(), last.end(), which) == last.end()) last.push_back(which);
    }
    std::string recent;
    for (const size_t which : last) recent += std::to_string(which) + " ";
    SDL_SetStringProperty(g, "home.port.recent", recent.c_str());
    say_who_has_own();
    log("host: %zu games for Settings, in %llu ms", names.size(), (unsigned long long)(SDL_GetTicks() - began));
    SDL_SetPointerProperty(g, "home.port.icons", recent_icons.empty() ? nullptr : recent_icons.data());
    int count = 0;
    if (SDL_AudioDeviceID *ids = SDL_GetAudioRecordingDevices(&count)) {
        for (int i = 0; i < count && microphones.size() < DEVICES; i++)
            if (const char *n = SDL_GetAudioDeviceName(ids[i])) microphones.push_back(n);
        SDL_free(ids);
    }
    if (SDL_CameraID *ids = SDL_GetCameras(&count)) {
        for (int i = 0; i < count && cameras.size() < DEVICES; i++)
            if (const char *n = SDL_GetCameraName(ids[i])) cameras.push_back(n);
        SDL_free(ids);
    }
    tell("mic", microphones), tell("camera", cameras);
}

// a device of the PC: 0 whichever, 1 none, then those of the list
int device_chosen(const char *property, const std::vector<std::string> &all) {
    const std::string now = SDL_GetStringProperty(SDL_GetGlobalProperties(), property, "");
    const auto at = std::find(all.begin(), all.end(), now);
    return now == "off" ? 1 : at == all.end() ? 0 : 2 + int(at - all.begin());
}
void choose_device(const char *line, const char *property, const std::vector<std::string> &all, int i) {
    const std::string name = i == 1 ? "off" : i >= 2 && size_t(i - 2) < all.size() ? all[size_t(i - 2)] : "";
    SDL_SetStringProperty(SDL_GetGlobalProperties(), property, name.c_str());
    write_line(settings_file(), line, name);
}

const std::vector<PortOption> &port_options() {
    static const SDL_PropertiesID g = SDL_GetGlobalProperties();
    static const std::vector<std::string> models{"3ds", "3dsxl", "2ds", "new3ds", "new3dsxl", "new2dsxl"};
    const auto place = [](const std::vector<std::string> &all, const std::string &one) {
        const auto i = std::find(all.begin(), all.end(), one);
        return i == all.end() ? 0 : int(i - all.begin());
    };
    static const std::vector<PortOption> all{
        {"game", [] {
             const auto at = std::find(recent_games.begin(), recent_games.end(), settings_target);
             return at == recent_games.end() ? 0 : 1 + int(at - recent_games.begin());
         }, [](int i) { settings_target = i > 0 && size_t(i) <= recent_games.size() ? recent_games[size_t(i - 1)] : 0; }},
        {"forget", {}, [](int i) { // the general ones again, for that game or for all
             std::error_code ec;
             if (i == 1) std::filesystem::remove_all(settings_target ? game_settings(settings_target) : settings_file().parent_path() / "per-game", ec);
         }},
        {"mic", [] { return device_chosen("home.microphone", microphones); }, [](int i) { choose_device("microphone", "home.microphone", microphones, i); }},
        {"camera", [] { return device_chosen("home.camera", cameras); }, [](int i) { choose_device("camera", "home.camera", cameras, i); }},
        {"full", [] { return int((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0); }, [](int) {
             SDL_Event e{}; // each program keeps this one itself
             e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_SCANCODE_F11, e.key.down = true;
             running.load()->event(&e);
         }},
        {"fps", [] { return int(show_fps); }, [](int i) { if (bool(i) != show_fps) toggle_fps(); }},
        {"motion", [] { return chosen_motion(settings_target); }, [](int i) {
             std::error_code ec;
             if (settings_target) std::filesystem::create_directories(game_settings(settings_target).parent_path(), ec);
             write_line(settings_target ? game_settings(settings_target) : user_settings_file(), "motion", MOTIONS.at(size_t(i)));
             SDL_SetStringProperty(g, "home.motion", MOTIONS[size_t(chosen_motion(in_force))].c_str());
         }},
        {"model", [place] { return place(models, user_setting("system_model")); }, [](int i) { write_line(user_settings_file(), "system_model", models.at(size_t(i))); }},
        {"phone", [] { return int(phone::status().on); }, [](int i) {
             if (!turn_phone_on(i)) phone_toast = "El puerto del teléfono está ocupado: ¿hay otra ventana abierta?", phone_toast_until = SDL_GetTicks() + 5000;
             else phone_panel_open = i; // what is left to do
         }},
        {"discord", [] { return int(user_setting("discord") != "0"); }, [](int i) {
             write_line(user_settings_file(), "discord", i ? "1" : "0");
             if (i) discord_presence::start(discord_application(), [](const char *line) { log("%s", line); });
             discord_presence::show(i);
         }},
        {"volume", [] { return rosalina::settings.volume < 0 ? 0 : 4 - (rosalina::settings.volume + 12) / 25; }, [](int i) { // the same as Rosalina's
             const char *data = std::getenv("HOME_DATA_DIR");
             if (data && !*data) data = nullptr;
             rosalina::settings.volume = 100 - 25 * i;
             rosalina::apply();
             rosalina::settings.save(data ? std::filesystem::path(data) / "sdmc" : program_directory() / "sdmc");
         }},
        {"reboot", {}, [](int) { powering_off = rebooting = true; }},
        {"rosalina", {}, [](int) {
             SDL_Event e{};
             e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_SCANCODE_F8, e.key.down = true;
             SDL_PushEvent(&e);
         }},
    };
    return all;
}

// the console's buttons, as settings_port.cpp gives them: "a,<key>,<button of the controller>;b,…"
void set_buttons(const std::string &all) {
    std::map<std::string, std::string> lines;
    std::istringstream in(all);
    for (std::string one; std::getline(in, one, ';');) {
        char id[24] = {};
        int key = 0, pad = -1;
        if (std::sscanf(one.c_str(), "%23[a-z_],%d,%d", id, &key, &pad) != 3) continue;
        lines[std::string("key_") + id] = key ? SDL_GetScancodeName(SDL_Scancode(key)) : "";
        lines[std::string("pad_") + id] = controls::pad_id(pad);
    }
    std::vector<std::filesystem::path> files{settings_file(), user_settings_file()};
    if (settings_target) {
        files = {game_settings(settings_target)};
        std::error_code ec;
        std::filesystem::create_directories(files[0].parent_path(), ec);
    }
    for (const auto &file : files)
        for (const auto &[key, value] : lines) write_line(file, key, value);
    read_controls();
}

// once in each turn of the window's loop, while Settings is open
void update_port_options() {
    static bool there = false;
    if (!application_module.program || application_module.program->title != 0x0004001000021000ULL) {
        there = false;
        return;
    }
    if (!std::exchange(there, true)) list_for_settings();
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    static uint64_t told = 0;
    const std::string asked = SDL_GetStringProperty(g, "home.port_set", "");
    if (!asked.empty()) {
        SDL_ClearProperty(g, "home.port_set");
        log("host: the port's options: %s", asked.c_str());
        if (asked.rfind("buttons=", 0) == 0) set_buttons(asked.substr(8));
        for (const PortOption &o : port_options())
            if (asked.rfind(std::string(o.key) + "=", 0) == 0) o.set(std::atoi(asked.c_str() + std::strlen(o.key) + 1));
        for (const Choice &c : choices)
            if (asked.rfind(std::string(c.key) + "=", 0) == 0) write_choice(c.key, std::atoi(asked.c_str() + std::strlen(c.key) + 1), settings_target);
        say_who_has_own();
        if (asked == "shake=1") // how it feels
            for (const auto &[id, pad] : kept)
                if (pad) SDL_RumbleGamepad(pad, 0xA000, 0x7000, 250);
    } else if (told && SDL_GetTicks() - told < 500) return;
    told = SDL_GetTicks();
    for (const PortOption &o : port_options())
        if (o.get) SDL_SetNumberProperty(g, (std::string("home.port.") + o.key).c_str(), o.get());
    for (const Choice &c : choices) SDL_SetNumberProperty(g, (std::string("home.port.") + c.key).c_str(), chosen(c, settings_target));
    SDL_SetStringProperty(g, "home.port.file", has_own(settings_target) ? utf8(game_settings(settings_target)).c_str() : "");
}

// over the module's picture
void draw_phone_panel() {
    static bool was_connected = false;
    static std::string was_asking;
    const phone::Status s = phone::status();
    if (s.connected != was_connected) {
        was_connected = s.connected;
        phone_toast = s.connected ? s.name + " es la pantalla táctil (" + (s.usb ? "USB" : "WiFi") + ")" : "Teléfono desconectado";
        phone_toast_until = s.on ? SDL_GetTicks() + 3500 : 0;
        if (s.connected) phone_panel_open = false;
    }
    if (s.asking != was_asking) { // a new phone: its code
        was_asking = s.asking;
        if (!s.asking.empty()) phone_panel_open = true;
    }
    const bool toast = !phone_panel_open && SDL_GetTicks() < phone_toast_until;
    if (!phone_panel_open && !toast) return;
    using phone_panel::Line;
    constexpr uint32_t GREY = 0x9FB0BC, BLUE = 0x5CC8F5, GREEN = 0x7FE0A0, YELLOW = 0xFFD75E;
    std::vector<Line> lines;
    if (toast) lines = {{phone_toast, 18}};
    else {
        lines.push_back({"El teléfono como pantalla táctil", 26, 0xFFFFFF, true});
        if (s.connected) {
            lines.push_back({s.name + " · " + (s.usb ? "USB" : "WiFi"), 20, GREEN});
            lines.push_back({std::to_string(s.fps) + " imágenes por segundo · " + std::to_string(s.round_trip_ms) + " ms", 16, GREY});
        } else if (!s.asking.empty()) {
            lines.push_back({"Escribe este código en " + s.asking, 18});
            lines.push_back({s.code.substr(0, 3) + " " + s.code.substr(3), 54, YELLOW, true});
        } else {
            lines.push_back({"Abre la app «Pantalla táctil» en el teléfono", 18});
            lines.push_back({"Por WiFi, en la misma red: encuentra sola este PC (" + s.address + ")", 16, GREY});
        }
        const char *cable = nullptr;
        switch (s.cable) {
        case phone::Usb::None: cable = s.has_adb ? "Por USB: conecta el cable y activa la «Depuración USB» del teléfono" : "Por USB: falta adb.exe en la carpeta adb"; break;
        case phone::Usb::Unauthorized: cable = "USB: acepta «Permitir depuración USB» en el teléfono"; break;
        case phone::Usb::NoApp: cable = s.has_apk ? "USB: teléfono conectado. Pulsa I para instalarle la app" : "USB: teléfono conectado, sin la app"; break;
        case phone::Usb::Installing: cable = "USB: instalando la app..."; break;
        case phone::Usb::InstallFailed: cable = "USB: no se pudo instalar (mira el teléfono: puede pedir permiso). I: otra vez"; break;
        case phone::Usb::Ready: cable = "USB: listo, abre la app"; break;
        }
        if (cable && !s.connected) lines.push_back({cable, 16, BLUE});
        lines.push_back({"F2: cerrar este aviso   ·   Supr: desactivar", 14, GREY});
    }
    int lw = 0, lh = 0, w = 0, h = 0;
    SDL_RendererLogicalPresentation lp = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &lp);
    float sx = 1, sy = 1;
    SDL_GetRenderScale(renderer, &sx, &sy);
    SDL_Rect viewport{}, clip{};
    const bool has_viewport = SDL_RenderViewportSet(renderer), has_clip = SDL_RenderClipEnabled(renderer);
    SDL_GetRenderViewport(renderer, &viewport);
    SDL_GetRenderClipRect(renderer, &clip);
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderScale(renderer, 1, 1);
    SDL_SetRenderViewport(renderer, nullptr);
    SDL_SetRenderClipRect(renderer, nullptr);
    SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
    if (SDL_Texture *t = phone_panel::draw(renderer, lines, std::max(0.7f, float(h) / 600.0f))) {
        const float k = std::min(1.0f, float(w) * 0.96f / float(t->w));
        const SDL_FRect at{(float(w) - float(t->w) * k) / 2, toast ? float(h) - float(t->h) * k - float(h) * 0.04f : (float(h) - float(t->h) * k) / 2,
                           float(t->w) * k, float(t->h) * k};
        SDL_RenderTexture(renderer, t, nullptr, &at);
    }
    SDL_SetRenderLogicalPresentation(renderer, lw, lh, lp);
    SDL_SetRenderScale(renderer, sx, sy);
    SDL_SetRenderViewport(renderer, has_viewport ? &viewport : nullptr);
    SDL_SetRenderClipRect(renderer, has_clip ? &clip : nullptr);
}

// the lower screen the module has just drawn, to the phone
void send_to_phone() {
    auto *screen = static_cast<SDL_Texture *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), "home.bottom_screen", nullptr));
    if (!screen) return;
    if (device) return phone::capture(device, screen);
    if (!phone::wants_pixels()) return;
    static std::vector<uint8_t> rgba(320 * CAPTURE_HEIGHT * 4);
    if (capture_texture(screen, rgba, 320)) phone::submit(rgba.data(), 320, CAPTURE_HEIGHT);
}

void open_window(bool whole_screen, const std::filesystem::path &picture) {
    // SDL's internal checks go to the log instead of stopping everything with a dialog: the renderer
    // trips one for a frame whenever the window is resized under it
    SDL_SetAssertionHandler(
        [](const SDL_AssertData *d, void *) {
            log("SDL assertion: %s (%s:%d, %s)", d->condition, d->filename, d->linenum, d->function);
            return SDL_ASSERTION_ALWAYS_IGNORE;
        },
        nullptr);
    SDL_SetAppMetadata("Nativ3DS", nullptr, "local.home-menu.native");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO)) fail(SDL_GetError());
    // the camera (cam: home_menu/camera.cpp) and the motion sensors (motion.cpp), here on the main thread:
    // SDL notices a camera plugged in or out while it pumps events. Started from a game's thread, plugging
    // one in mid-game closed the window
    if (!SDL_InitSubSystem(SDL_INIT_CAMERA)) log("host: no camera support: %s", SDL_GetError());
    if (!SDL_InitSubSystem(SDL_INIT_SENSOR)) log("host: no motion sensor support: %s", SDL_GetError());
    // start at about 85% of the desktop, 16:9
    int width = 1280;
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable))
        width = std::max(640, int(std::min(float(usable.w), float(usable.h) * 16 / 9) * 0.85f));
    window = SDL_CreateWindow("Nativ3DS", width, width * 9 / 16, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (std::getenv("HOME_HIDDEN") || !picture.empty() ? SDL_WINDOW_HIDDEN : 0) | (whole_screen && !picture.empty() ? SDL_WINDOW_FULLSCREEN : 0)); // hidden: the launcher has the console draw the Mii
    if (!window) fail(SDL_GetError());
    show_logo();
    // Discord: discord_client_id= in userdata/settings.ini (discord=0 turns it off)
    if (user_setting("discord") != "0")
        discord_presence::start(discord_application(), [](const char *line) { log("%s", line); });
    show_program(nullptr);
    const WindowSettings s = read_settings();
    if (s.gpu_renderer) {
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
        SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, s.prefer_integrated_gpu);
        device = SDL_CreateGPUDeviceWithProperties(props);
        SDL_DestroyProperties(props);
        if (device) { // which GPU and driver: the first thing to check when it runs slowly
            SDL_PropertiesID p = SDL_GetGPUDeviceProperties(device);
            log("gpu: %s (%s %s)", SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_NAME_STRING, "unknown GPU"),
                SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, ""),
                SDL_GetStringProperty(p, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, ""));
        }
        if (device && !(renderer = SDL_CreateGPURenderer(device, window))) {
            SDL_DestroyGPUDevice(device);
            device = nullptr;
        }
        if (!device) log("no GPU device for the GPU renderer (%s); drawing on the CPU", SDL_GetError());
    }
    if (!renderer && !(renderer = SDL_CreateRenderer(window, nullptr))) fail(SDL_GetError());
    SDL_SetRenderVSync(renderer, 1);
    if (!picture.empty()) { // over the launcher's window, with the same picture
        splash = open_splash(picture);
        launch_splash::no_animation(window);
        if (splash) show_held();
        if (!std::getenv("HOME_HIDDEN")) SDL_ShowWindow(window), SDL_RaiseWindow(window);
        for (int i = 0; splash && i < 3; i++) SDL_PumpEvents(), show_held();
        if (const HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, launch_splash::SHOWN)) SetEvent(e), CloseHandle(e);
    }
    if (device) home::open_pool(renderer, device);
}

// a crash: a minidump in <data>/crash/Nativ3DS-<date>-<time>.dmp (lldb -c opens it) and a line straight
// into <data>/crash/crashes.txt: the log goes through a pipe (log_file.h) whose last lines die with the
// process, so before this a crash left nothing behind
void write_crash_dump(EXCEPTION_POINTERS *e) {
    const std::filesystem::path folder = settings_file().parent_path() / "crash";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"Nativ3DS-%04u%02u%02u-%02u%02u%02u.dmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const std::filesystem::path dump = folder / name;
    HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
    using Write = BOOL(WINAPI *)(HANDLE, DWORD, HANDLE, int, void *, void *, void *);
    auto write = dbghelp ? reinterpret_cast<Write>(reinterpret_cast<void *>(GetProcAddress(dbghelp, "MiniDumpWriteDump"))) : nullptr;
    bool written = false;
    HANDLE file = CreateFileW(dump.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (write && file != INVALID_HANDLE_VALUE) {
#pragma pack(push, 4) // as dbghelp.h has it: with the pointer at 8 every dump failed
        struct { DWORD thread; EXCEPTION_POINTERS *pointers; BOOL client; } info{GetCurrentThreadId(), e, FALSE};
#pragma pack(pop)
        // MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules
        written = write(GetCurrentProcess(), GetCurrentProcessId(), file, 0x40 | 0x1000 | 0x20, &info, nullptr, nullptr);
    }
    const DWORD why = written ? 0 : GetLastError();
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    char module_name[MAX_PATH] = "?";
    HMODULE where = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<const char *>(e->ExceptionRecord->ExceptionAddress), &where))
        GetModuleFileNameA(where, module_name, MAX_PATH);
    if (FILE *f = _wfopen((folder / "crashes.txt").c_str(), L"a")) {
        std::fprintf(f, "%04u-%02u-%02u %02u:%02u:%02u exception %08lx at %p in %s (+%#llx), thread %lu, running %s; dump %s (%lu)\n",
                     t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, e->ExceptionRecord->ExceptionCode,
                     e->ExceptionRecord->ExceptionAddress, module_name,
                     (unsigned long long)(static_cast<const char *>(e->ExceptionRecord->ExceptionAddress) -
                                          reinterpret_cast<const char *>(where)),
                     GetCurrentThreadId(), running ? "a module" : "no module", written ? "written" : "not written", why);
        const CONTEXT *c = e->ContextRecord;
        std::fprintf(f, "    rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx r8 %llx r9 %llx r12 %llx r13 %llx r14 %llx r15 %llx\n",
                     c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp, c->R8, c->R9, c->R12, c->R13, c->R14, c->R15);
        std::fclose(f);
    }
}

LONG WINAPI report_exception(EXCEPTION_POINTERS *e) {
    const auto *r = e->ExceptionRecord;
    write_crash_dump(e);
    std::fprintf(stderr, "fatal: host exception %08lx at %p (program at %p)\n", r->ExceptionCode, r->ExceptionAddress,
                 (void *)GetModuleHandleW(nullptr));
    std::fflush(stderr);
    if (const ModuleApi *api = running) api->fault(r);
    SDL_Delay(300); // the log's pipe empties into log.txt before the process goes
    leave(1);
}

// an applet that the installer left for later: the notice until it is ready; its button, HOME or B, and the menu
// comes back while it is still being made
void await_applet(const Program &p) {
    const std::string module = p.module; // applets/<title id>.dll
    const size_t at = module.rfind('/') + 1;
    const uint64_t title = std::strtoull(module.substr(at).c_str(), nullptr, 16);
    std::string why;
    if (!title || !native_build::start(title, why)) return;
    log("host: %s isn't ready, %s: it is awaited", p.module, why.c_str());
    const std::string language = user_setting("language");
    popup.show(title, language.empty() ? 5 : std::atoi(language.c_str()), true);
    for (uint64_t failed_at = 0; !popup.gone();) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (popup.event(e, renderer) || home_button(e)) popup.leave();
            if (e.type == SDL_EVENT_QUIT) { // the menu closes it as always
                popup.forget();
                SDL_PushEvent(&e);
                return;
            }
        }
        if (native_build::building(title)) ;
        else if (available(p)) popup.ready();
        else if (!failed_at) {
            log("host: its build failed: nand/import/%016llx.build.log says why", (unsigned long long)title);
            failed_at = SDL_GetTicks(), popup.fail();
        }
        else if (SDL_GetTicks() - failed_at >= FAILED_NOTICE_MS) popup.leave();
        show_jump_notice();
        SDL_Delay(8);
    }
    popup.forget();
}

// the module that follows the one that ended
void next_module() {
    uint32_t app;
    std::vector<uint8_t> parameter;
    {
        std::lock_guard lk(request_lock);
        app = next_app, next_app = 0;
        parameter.swap(next_parameter);
        requested_title = 0;
    }
    hold_picture();
    // the screens it leaves, for a system applet that draws them behind its own (the amiibo settings)
    std::vector<uint8_t> top(size_t(CAPTURE_TOP_WIDTH) * CAPTURE_HEIGHT * 4), bottom(size_t(CAPTURE_BOTTOM_WIDTH) * CAPTURE_HEIGHT * 4);
    const bool pictured = app && capture_screen("home.top_screen", top, CAPTURE_TOP_WIDTH) &&
                          capture_screen("home.bottom_screen", bottom, CAPTURE_BOTTOM_WIDTH);
    // who started the next one: the menu's first parameter comes from the applet that closed, as on
    // the console (home_menu/apt.cpp), not from APT itself
    const uint32_t from = system_module.program ? system_module.program->app : 0;
    SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.started_by", from == APP_HOME_MENU ? 0 : from);
    unload(system_module);
    const Program *p = app ? find_program(app) : nullptr;
    if (p && !available(*p)) await_applet(*p);
    if (app && (!p || !available(*p))) {
        log("host: applet %#x isn't available; back to the menu", app);
        p = nullptr;
    }
    if (!(p && load(system_module, *p, parameter)) && !load(system_module, *find_program(APP_HOME_MENU), {}))
        fail("The HOME Menu could not be started again.");
    // the suspended application's picture: for the menu that starts again over it, and for the applets
    // that show it (the game notes, the browser...). The amiibo settings draw the menu behind theirs
    const bool over_menu = system_module.program->app == APP_AMIIBO_SETTINGS || !suspended || capture_top.empty();
    if (pictured && system_module.program->app != APP_HOME_MENU && over_menu) system_module.api->capture(top.data(), bottom.data());
    else if (suspended && !capture_top.empty())
        system_module.api->capture(capture_top.data(), capture_bottom.data());
}
} // namespace

// the local wireless room (room_server.h) the programs here, other windows and real consoles with
// the 3DS Link plugin join: room_server=0 in userdata/settings.ini (or HOME_ROOM_SERVER=0) leaves it
// closed; room_port=, room_name=, room_password=, room_slots=
void open_room() {
    room::ServerSettings settings;
    bool wanted = true;
    std::ifstream f(program_directory() / "userdata" / "settings.ini");
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "room_server") wanted = value != "0";
        else if (key == "room_port") settings.port = uint16_t(std::atoi(value.c_str()));
        else if (key == "room_name" && !value.empty()) settings.name = value;
        else if (key == "room_password") settings.password = value;
        else if (key == "room_slots") settings.slots = uint32_t(std::atoi(value.c_str()));
    }
    if (const char *env = std::getenv("HOME_ROOM_SERVER"); env && *env == '0') wanted = false;
    if (!wanted) return;
    room::server_start(settings, [](const char *line) { log("%s", line); });
}

int wmain(int argc, wchar_t **argv) {
    if (argc > 1 && std::wcsncmp(argv[1], L"--after=", 8) == 0) { // rebooted: the one before goes first
        if (const HANDLE before = OpenProcess(SYNCHRONIZE, FALSE, DWORD(std::wcstoul(argv[1] + 8, nullptr, 10)))) WaitForSingleObject(before, 10000), CloseHandle(before);
        argc = 1;
    }
    log_file::start(data_directory());
    if (format::asked(data_directory())) { // System Settings formatted the console and restarted it
        const char *data = std::getenv("HOME_DATA_DIR");
        std::string left;
        const auto away = format::run(data_directory(), data && *data ? std::filesystem::path(data) / "sdmc" : program_directory() / "sdmc", left);
        log("host: the console is formatted; what it held is in %s%s%s", utf8(away).c_str(), left.empty() ? "" : "; couldn't move ", left.c_str());
    }
    console_clock::load(data_directory());
    SetUnhandledExceptionFilter(report_exception);
    // Ctrl+C and the like would end the process through exit(), and so through the module's destructors
    SetConsoleCtrlHandler([](DWORD) -> BOOL { leave(0); }, TRUE);
    bool pending = false, only_home = false; // the setup: it was to be done; it only waits for HOME now
    bool whole_screen = false, only_setup = false; // --setup: it ends once the first-time setup is done (the launcher opens then)
    if (argc < 2 && !std::getenv("HOME_DATA_DIR")) { // opened by itself: the whole screen, unless the launcher's settings say a window
        std::ifstream in(data_directory() / "launcher.ini");
        std::string games_, menu_;
        for (std::string l; std::getline(in, l);) if (l.starts_with("play_full=")) games_ = l.substr(10, 1); else if (l.starts_with("menu_full=")) menu_ = l.substr(10, 1);
        whole_screen = (menu_.empty() ? games_ : menu_) != "0";
    }
    std::filesystem::path launch_picture;
    for (int i = 1; i < argc; i++) {
        if (!std::wcscmp(argv[i], L"--launch") && i + 1 < argc) direct_title = std::wcstoull(argv[++i], nullptr, 16);
        else if (!std::wcscmp(argv[i], L"--manual") && i + 1 < argc) manual_title = std::wcstoull(argv[++i], nullptr, 16);
        else if (!std::wcscmp(argv[i], L"--splash") && i + 1 < argc) launch_picture = argv[++i];
        else if (!std::wcscmp(argv[i], L"--fullscreen")) whole_screen = true;
        else if (!std::wcscmp(argv[i], L"--setup")) only_setup = true;
        else if (argv[i][0] != L'-') menu_image = argv[i];
    }
    {
        wchar_t id[17];
        std::swprintf(id, 17, L"%016llx", static_cast<unsigned long long>(direct_title));
        app_id::of_this(direct_title ? app_id::game(id) : app_id::MENU);
    }
    const Program &menu = *find_program(APP_HOME_MENU);
    if (std::error_code ec; !std::filesystem::is_regular_file(image_of(menu), ec))
        fail("home-menu.cxi not found next to the program");
    open_window(whole_screen, launch_picture);
    if (native_build::start_rest()) log("host: the programs left for later go on being prepared (kit/pending.txt)");
    {
        const char *data = std::getenv("HOME_DATA_DIR");
        const std::filesystem::path sd = data && *data ? std::filesystem::path(data) / "sdmc" : program_directory() / "sdmc";
        rosalina::settings.load(sd);
        rosalina::apply();
        luma_boot(sd);
    }
    show_fps = SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.show_fps", false);
    open_room();
    open_phone_at_start();
    // HOME_TEST_CRASH=<s>: crashes on purpose, to see that the dump is written
    if (const char *seconds = std::getenv("HOME_TEST_CRASH"))
        std::thread([wait = std::atoi(seconds)] {
            SDL_Delay(Uint32(wait) * 1000);
            *reinterpret_cast<volatile int *>(uintptr_t(0x10)) = 1;
        }).detach();
    // HOME_RUN_SECONDS: an unattended run; at its end, what each thread waits on, and then the window
    // closes as a user closes it (whatever is open over the menu first, then the power button: the menu
    // saves, so the next run goes on from there); 10 s later it ends anyway
    static std::atomic<bool> run_over{false};
    if (const char *seconds = std::getenv("HOME_RUN_SECONDS")) {
        std::thread([s = std::atoi(seconds)] {
            std::this_thread::sleep_for(std::chrono::seconds(s));
            log("run time over (%d s): closing the window", s);
            if (const ModuleApi *api = running) api->dump();
            run_over = true;
            std::this_thread::sleep_for(std::chrono::seconds(10));
            log("run time over: the window hasn't closed");
            leave(0);
        }).detach();
    }
    uint64_t next_close = 0;
    if (manual_title) { // only its manual: as the HOME Menu opens it (StartSystemApplet)
        std::vector<uint8_t> given{0x81, 0, 0, 0, 0xC0, 0xB4, 0x01, 0x08, 0, 0, 0, 0, 0, 0, 0, 0, uint8_t(manual_title >> 32 == 0x00040010 ? 0 : 1), 0, 0, 0, 0, 0, 0, 0};
        std::memcpy(&given[8], &manual_title, 8);
        log("host: only the manual of %016llx", (unsigned long long)manual_title);
        if (!load(system_module, *find_program(0x115), given)) fail("The manual could not be opened.");
    } else if (!load(system_module, menu, {})) fail("HomeMenuCore.dll could not be started.");
    if (whole_screen && launch_picture.empty()) SDL_SetWindowFullscreen(window, true);
    if (direct_title) {
        log("host: %016llx is opened by itself", (unsigned long long)direct_title);
        system_module.api->pause(true);
        menu_renderer.save(), menu_saved = true;
        std::lock_guard lk(request_lock);
        requested_title = direct_title, requested_program.clear();
    }
    bool picture = false; // the running module has shown something
    for (;;) {
        SDL_Event e;
        test_keys();
        count_steps();
        if (run_over) luma_menu.open = false;
        if (SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.restart_format", false)) { // nothing to save any more
            log("host: the console restarts to finish the format");
            format::ask(data_directory());
            rebooting = true;
            leave(0);
        }
        if (SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.restart", false)) {
            SDL_ClearProperty(SDL_GetGlobalProperties(), "home.restart");
            if (active == &application_module && application_module.api && !luma_under) {
                log("host: the application restarts the console");
                menu_awaits_restart = true;
                close_application();
            }
        }
        if (only_setup) { // the setup was to be done, it is, and the HOME Menu has been back for a moment
            static uint64_t back = 0;
            const bool now = SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.first_setup", false);
            pending |= now, only_home = pending && !now && active == &application_module;
            if (!pending || now || active != &system_module || application_module.api) back = 0;
            else if (!back) back = SDL_GetTicks();
            else if (SDL_GetTicks() - back > 2500 && !powering_off) log("host: the first-time setup is done, the launcher goes on"), powering_off = true;
        }
        if ((run_over || powering_off) && !luma_under && !closing_at && SDL_GetTicks() >= next_close) close_window(), next_close = SDL_GetTicks() + 1000;
        if (phone::update()) { // the phone's HOME button: the key
            SDL_Event home{};
            home.type = SDL_EVENT_KEY_DOWN, home.key.scancode = SDL_SCANCODE_HOME, home.key.down = true;
            SDL_PushEvent(&home);
            home.type = SDL_EVENT_KEY_UP, home.key.down = false;
            SDL_PushEvent(&home);
        }
        switch (rosalina::input_update()) { // InputRedirection's HOME and power buttons
        case rosalina::InputPress::Home:
            e = {};
            e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_SCANCODE_HOME, e.key.down = true;
            SDL_PushEvent(&e);
            e.type = SDL_EVENT_KEY_UP, e.key.down = false;
            SDL_PushEvent(&e);
            break;
        case rosalina::InputPress::Power: powering_off = true; break;
        default: break;
        }
        if (mouse_turning && (active != &application_module || luma_menu.open || library_module.api || !(SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_RMASK))) turn_with_mouse(false);
        while (SDL_PollEvent(&e)) {
            // «Press HOME»: on a PC, whatever is pressed is taken for it
            if (only_home && (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode != SDL_SCANCODE_F11 && !(e.key.mod & SDL_KMOD_ALT))))
                e = {}, e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_SCANCODE_HOME, e.key.down = true;
            if (e.type == SDL_EVENT_MOUSE_MOTION && mouse_turning) mouse_turn[0] += e.motion.xrel, mouse_turn[1] += e.motion.yrel;
            if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED) keep_gamepad(e);
            if (phone_key(e)) continue;
            if (e.type == SDL_EVENT_QUIT && !rosalina::settings.power_button && !run_over && !powering_off) { // Rosalina: Toggle Power Button
                log("host: the window's close button is turned off in Rosalina");
                continue;
            }
            if (luma_menu.open) { // over everything: the program under it stands still
                if (e.type == SDL_EVENT_QUIT) luma_menu.open = false, SDL_PushEvent(&e);
                else if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_KEY_UP || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
                    for (Module *m : {&system_module, &application_module, &library_module})
                        if (m->api) m->api->event(&e);
                } else luma_menu.event(e);
                if (!luma_menu.open) break;
                continue;
            }
            // in DS mode there is no Rosalina on a console: its buttons are the game's (F8 still opens it)
            if (rosalina::Menu::asked(e) && (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F8 || !ds_game_in_front())) {
                open_luma_menu();
                if (luma_menu.open) continue;
            }
            if (jump_waiting) { // the notice while a program is prepared
                const bool back = popup.event(e, renderer);
                if (e.type == SDL_EVENT_QUIT) stop_awaiting(); // the menu goes on first
                else if (back || home_button(e)) popup.leave();
                if (back || e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_FINGER_DOWN)
                    continue; // not for the menu under it
            }
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) keep_menu_screens();
            if (e.type == SDL_EVENT_QUIT) close_window();
            else if (library_module.api && home_button(e)) {
                // the keyboard, an error...: it closes first, then the program under it is told
                if (!library_home_at && !closing_at) {
                    log("host: HOME: the library applet closes first");
                    library_home_at = SDL_GetTicks();
                    library_ended = true;
                    home_pressed_in_library(library_start);
                }
            } else if (active == &system_module && !library_module.api && system_module.program && system_module.program->app != APP_HOME_MENU && home_button(e)) {
                if (!applet_home_at && !closing_at) { // a system applet: it saves and closes, and the menu comes back
                    log("host: HOME: the applet is asked to close");
                    applet_home_at = SDL_GetTicks();
                    system_module.api->notify(ModuleNotice::HomeButton);
                }
            } else if (application_module.api && !closing_application_at && !library_module.api && home_button(e)) {
                if (active != &application_module) {
                    if (suspended && SDL_GetTicks() - suspended_at >= HOME_OPENING_MS)
                        system_module.api->notify(ModuleNotice::HomeButton);
                } else if (ds_game_in_front()) {
                    application_module.api->notify(ModuleNotice::HomeButton); // it asks whether to close
                } else if (!home_asked_at) { // it gets ready for the menu first
                    home_asked_at = SDL_GetTicks();
                    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.home_read", false);
                    keep_home_picture();
                    application_module.api->notify(ModuleNotice::HomeButton);
                }
            } else if (suspended && active == &system_module && !library_module.api && screenshot_button(e, shot_screens)) {
                save_screenshot(shot_screens, capture_top, capture_bottom);
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F12 && !(e.key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT))) {
                if (!e.key.repeat) screenshot_now();
            } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F3) {
                cycle_stereo();
            } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F5) {
                toggle_fps();
            } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F7) {
                center_motion();
            } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT && active == &application_module && !ds_game_in_front() && !library_module.api) {
                turn_with_mouse(true);
            } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F9) {
                choose_now("layout", (choice_now("layout") + 1) % home::SplitView::LAYOUTS);
            } else if (((e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_TAB && !(e.key.mod & SDL_KMOD_ALT)) ||
                                         (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK))) {
                choose_now("swap", !choice_now("swap"));
            } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F6) {
                open_amiibo_picker();
            } else if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED) {
                // to every module, not only the one in front: a controller that comes back under another
                // id while the menu stands still (a Switch Pro Controller can, when its motion sensors
                // are turned on) left the menu with the old one, and nothing but HOME worked there.
                // A module that stands still queues it for when it goes on
                for (Module *m : {&system_module, &application_module, &library_module})
                    if (m->api) m->api->event(&e);
            } else running.load()->event(&e);
        }
        // the menu and its applets are used with the mouse: its pointer stays in sight (the game hides it
        // while it isn't moved, and leaves it hidden)
        if (active == &system_module && !SDL_CursorVisible()) SDL_ShowCursor();
        update_closing();
        { // a program starts looking for an amiibo, and there is none on the reader: the picker
            static bool was_scanning = false;
            const SDL_PropertiesID g = SDL_GetGlobalProperties();
            static const bool preset = [g] { // HOME_AMIIBO=<file>: on the reader from the start (tests)
                const char *p = std::getenv("HOME_AMIIBO");
                if (!p || !*p) return false;
                SDL_SetStringProperty(g, "home.amiibo", p);
                SDL_SetNumberProperty(g, "home.amiibo_serial", 1);
                return true;
            }();
            (void)preset;
            const bool scanning = SDL_GetBooleanProperty(g, "home.nfc_scanning", false);
            if (scanning && !was_scanning && !*SDL_GetStringProperty(g, "home.amiibo", "") && !std::getenv("HOME_CONTROL"))
                open_amiibo_picker();
            was_scanning = scanning;
        }
        native_build::playing(active == &application_module && application_module.api && !jump_waiting);
        if (update_luma_menu()) continue;
        update_port_options();
        static uint64_t hb_title = 0; // Rosalina's title for the homebrew: it isn't prepared as itself (title_dialog.cpp)
        if (hb_title != rosalina::settings.hb_title)
            hb_title = rosalina::settings.hb_title, SDL_SetStringProperty(SDL_GetGlobalProperties(), "home.hb_title", native_build::hex(hb_title).c_str());
        update_program();
        if (update_jump()) continue;
        test_library();
        update_library();
        update_closing_application();
        if (home_asked_at && SDL_GetTicks() - home_asked_at >= HOME_ANSWER_MS) {
            home_asked_at = 0;
            if (SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.home_read", false)) {
                log("host: the application doesn't allow HOME now");
            } else if (active == &application_module && !suspended) {
                log("host: the application didn't go to the HOME Menu in %llu ms: it is stopped. Its threads:", (unsigned long long)HOME_ANSWER_MS);
                application_module.api->dump();
                suspending = true;
            }
        }
        if (splash && held && active != &application_module && !manual_title && direct_title) {
            show_held(); // the menu under it isn't to be seen
        } else if (held && (splash || active != &application_module) && !suspending) {
            if (reveal_frame()) picture = true;
        } else if (rosalina::filter_begin(renderer); timed_frame()) {
            const bool suspend = suspending && active == &application_module;
            if (suspend) home_top.empty() ? capture_picture() : capture_leaving();
            send_to_phone();
            rosalina::filter_end(renderer, false);
            dim_window();
            luma_overlay();
            draw_phone_panel();
            flash_window();
            switch_shot();
            test_shot();
            const uint64_t p0 = SDL_GetTicksNS();
            SDL_RenderPresent(renderer); // paced by vsync
            perf.present(SDL_GetTicksNS() - p0);
            picture = true;
            if (held) SDL_DestroyTexture(held), held = nullptr;
            if (suspend) suspend_application();
        } else if (SDL_SetRenderTarget(renderer, nullptr); !picture) {
            show_held();
        } else {
            // nothing new from the module (only_new_frames in prepare_runtime.py): the next frame
            // comes at the guest's next VBlank, in up to 16.7 ms
            SDL_DelayNS(500000);
        }
        perf.tick();
    serve_lcd_request();
        if (application_ended && !closing_application_at && !jump_title && !jump_pending) {
            close_application(); // by itself
            continue;
        }
        // a New 3DS's menu stays when it starts a system applet (there is memory for both); an old
        // 3DS's ends right there, with nothing saved in between (StartSystemApplet, then svcExitProcess).
        // The host runs one system module at a time: the menu is stopped where the other one ends
        if (!system_ended && system_module.program && system_module.program->app == APP_HOME_MENU) {
            std::lock_guard lk(request_lock);
            if (next_app && next_app != APP_HOME_MENU && SDL_GetTicks() - next_app_at >= STAYING_MENU_MS) {
                log("host: the menu stays after starting applet %#x (a New 3DS's does): it is stopped", next_app);
                exit_code = 0;
                system_ended = true;
            }
        }
        if (library_home_at && !library_module.api && SDL_GetTicks() - library_home_at >= 200) {
            library_home_at = 0;
            SDL_Event home{};
            home.type = SDL_EVENT_KEY_DOWN, home.key.scancode = SDL_SCANCODE_HOME, home.key.down = true;
            SDL_PushEvent(&home);
            home.type = SDL_EVENT_KEY_UP, home.key.down = false;
            SDL_PushEvent(&home);
        }
        if (applet_home_at && !system_ended && !library_module.api && SDL_GetTicks() - applet_home_at >= APPLET_HOME_MS) {
            log("host: the applet didn't close in %llu ms: it is stopped", (unsigned long long)APPLET_HOME_MS);
            system_module.api->dump();
            std::lock_guard lk(request_lock);
            next_app = APP_HOME_MENU, exit_code = 0;
            system_ended = true;
        }
        if (!system_ended) continue;
        if (applet_home_at) log("host: the applet closed %llu ms after HOME", (unsigned long long)(SDL_GetTicks() - applet_home_at));
        applet_home_at = 0;
        log("host: the module ended (%d)", exit_code.load());
        bool applet;
        {
            std::lock_guard lk(request_lock);
            applet = next_app != 0;
        }
        if (closing_at || manual_title || (system_module.program->app == APP_HOME_MENU && !applet)) break;
        next_module();
        picture = false;
    }
    unload(system_module);
    leave(exit_code);
}
