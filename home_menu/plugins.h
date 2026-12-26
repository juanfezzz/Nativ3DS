#pragma once
// Game plugins (.3gx), as Luma3DS's plugin loader: <sd>/luma/plugins/<title id>/*.3gx, or
// <sd>/luma/plugins/default.3gx. The plugin is ARM code that isn't known when the game is recompiled:
// it runs in the interpreter (interpreter.cpp), in the game's process, before the game's entry point.
#include "recomp.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

namespace plugins {

inline std::atomic<bool> game_stopped{false}; // the plugin has the game's threads standing still
extern bool loaded; // one runs in this program
// its code: the recompiled module's name (plugin_code.py), if this title has it, and if the plugin prepares its own code
extern std::string module_name;
extern bool native, prepares_itself;
extern std::filesystem::path file;
inline void (*ready)(const uint8_t *image, size_t size) = nullptr; // module.cpp: before it starts

// the game is told to close: with the plugin's menu open it stands still and can't, so the plugin is told that
// it ends (it saves its settings) and the host stops it soon after (SDL property luma.game_stopped)
void closing();
uint32_t image_end(); // of its code and data
// module.cpp, with the kernel ready: finds the title's plugin and leaves it in memory
void load(uint64_t title);
// kernel::run, on the main thread before the game: the plugin's entry point
void enter(Ctx *ctx);

// shared memory mapped at a second place, by the program at `pc`: where it really is from now on
uint32_t map_again(uint32_t at, uint32_t size, uint32_t now, uint32_t pc);

// The game's functions whose code the plugin changed: they are interpreted from then on, also where
// compiled code calls them directly. kernel::lookup asks
extern bool any_changed;
bool changed(uint32_t address);

// GSP shows this buffer (prepare_runtime.py: plugin_loader)
void shown(uint32_t screen, uint32_t address, uint32_t stride, uint32_t format);
extern void (*show_buffer)(uint32_t screen, uint32_t address); // GSP's: the plugin changes it itself
// what the plugin drew over the GPU's picture in that buffer, 240 high RGBA; nullptr: nothing. `address`
// becomes the buffer whose picture goes under it
const uint8_t *drawn_over(uint32_t screen, uint32_t &address);

// the kernel calls Luma3DS adds, and those a plugin uses in a special way (svc.cpp); false: not handled.
// The kernel's lock is held, and `unlock`/`relock` let it go around guest code
struct Lock {
    void (*unlock)(void *), (*relock)(void *);
    void *of;
};
// the console's registers (physical address with bit 31), which a plugin reads and writes directly
uint32_t io_read(uint32_t address);
void io_write(uint32_t address, uint32_t value);

bool svc(Ctx *c, uint32_t number, const Lock &lock, uint32_t &result);

} // namespace plugins
