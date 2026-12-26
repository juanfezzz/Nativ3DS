#pragma once
// What runs this runtime: its own executable, or (when the runtime is a module, src/module_api.h)
// the program that loaded it. The runtime never ends the process by itself: it says so here.
#include <filesystem>

struct SDL_Window;
struct SDL_Renderer;
struct SDL_GPUDevice;

namespace host {

struct Config {
    std::filesystem::path font; // the console's shared font; empty: shared-font.bcfnt next to the program
    // a module draws in its host's window
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    SDL_GPUDevice *device = nullptr;
};
Config &config();

// Told on whichever thread it happens. With `exited` set this is a module.
struct Notices {
    void (*exited)(int code) = nullptr;
    void (*failed)(const char *message) = nullptr;
    void (*fault)(const void *exception_record) = nullptr; // describes a crash in this runtime's terms
};
Notices &notices();

// Unwinds a thread of a module that ends; caught where the runtime starts its threads.
struct Ended {};

// the game has ended: an executable ends with it, a module tells its host and leaves this thread
[[noreturn]] void end(int code);
// the same after an error, already logged
[[noreturn]] void fail(const char *message);

// an executable's crash handler: passes crashes on to notices().fault
void watch_faults();

} // namespace host
