#pragma once
// What the options of the Rosalina menu (rosalina.h) do on a PC: the screen filters, the volume, the
// input that comes from the network (InputRedirection), the time servers, and the settings' file.
#include <SDL3/SDL.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace rosalina {

// the console's buttons, as in its HID registers
enum Button : uint32_t { A = 1, B = 2, SELECT = 4, START = 8, RIGHT = 16, LEFT = 32, UP = 64, DOWN = 128, R = 256, L = 512, X = 1024, Y = 2048 };

struct Filter {
    int cct = 6500; // colour temperature
    float gamma[3] = {1, 1, 1}, contrast[3] = {1, 1, 1};
    bool invert = false, enhance = false;
    bool changes() const;
};

struct Settings {
    Filter screen[2]; // upper, lower
    int volume = -1, led = -1;  // percent; -1: no override
    int wifi = 0;               // 0 as the PC, 1 off, 2 forced on
    int audio = 0;              // 0 Windows' default, 1 headphones, 2 speakers
    int depth = 100;            // the 3D slider while 3D is on, percent
    bool power_button = true, fahrenheit = false, plugins = false, overlay = false, l2 = false, fast = false, split = false, sync = true;
    uint32_t combo = L | DOWN | SELECT;
    uint64_t hb_title = 0;      // 0: the Homebrew Launcher
    int64_t time_offset = 0;    // ms added to the PC's clock
    void load(const std::filesystem::path &sd);
    bool save(const std::filesystem::path &sd) const;
};
extern Settings settings;

// makes the settings hold: volume, LED, process, and the properties the programs read
void apply();

// The filters over the picture the window is about to show. begin() sends what is drawn to a texture if
// there is something to change; end() draws it in the window with the filters.
void filter_begin(SDL_Renderer *renderer);
void filter_end(SDL_Renderer *renderer, bool whole_window_is_upper);
void filter_draw(SDL_Renderer *renderer, SDL_Texture *picture, bool whole_window_is_upper); // a picture already there

// InputRedirection: UDP 4950, as Luma3DS's (its clients work: buttons, circle pad, C-stick, touch, HOME)
bool input_start(std::string &why);
void input_stop();
bool input_on();
enum class InputPress { None, Home, Power };
InputPress input_update(); // main thread, each turn

bool ntp_offset(int64_t &ms, std::string &why); // pool.ntp.org; waits up to 3 s
int gpu_temperature();                          // Celsius; -1: unknown
std::string local_address();                    // "" without a network

} // namespace rosalina
