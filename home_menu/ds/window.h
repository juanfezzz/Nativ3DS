#pragma once
// What the modules of the older consoles share (ds_module.cpp, gba_module.cpp): the HOME Menu's settings and
// controls, the controllers, the automatic control, sound and textures. For one source file of each module.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "ds_module.h"

#include "module_api.h"
#include "split_view.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace ds {
namespace {
ModuleHost host;
std::vector<SDL_Gamepad *> pads;
bool split = true, fullscreen = false, mute_in_background = false;
int volume = 100;

SDL_PropertiesID shared() { return SDL_GetGlobalProperties(); }

std::vector<uint8_t> whole(const std::filesystem::path &path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::vector<uint8_t> data(size_t(f.tellg()));
    f.seekg(0);
    f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()));
    return data;
}

std::string text_of(const std::filesystem::path &p) { return reinterpret_cast<const char *>(p.u8string().c_str()); }

// ---- the controls: the HOME Menu's own, from settings.ini ----

struct Control {
    const char *id;
    int ds; // the DS key's bit; -1..-4: the circle pad, up down left right
    int key, pad;
};
constexpr int TRIGGER = 1000; // a trigger as a button: 1000 left, 1001 right
Control controls[] = {
    {"a", 0, SDL_SCANCODE_K, SDL_GAMEPAD_BUTTON_EAST},
    {"b", 1, SDL_SCANCODE_J, SDL_GAMEPAD_BUTTON_SOUTH},
    {"select", 2, SDL_SCANCODE_BACKSPACE, SDL_GAMEPAD_BUTTON_BACK},
    {"start", 3, SDL_SCANCODE_RETURN, SDL_GAMEPAD_BUTTON_START},
    {"right", 4, SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"left", 5, SDL_SCANCODE_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"up", 6, SDL_SCANCODE_UP, SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"down", 7, SDL_SCANCODE_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"r", 8, SDL_SCANCODE_E, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"l", 9, SDL_SCANCODE_Q, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"x", 10, SDL_SCANCODE_I, SDL_GAMEPAD_BUTTON_NORTH},
    {"y", 11, SDL_SCANCODE_U, SDL_GAMEPAD_BUTTON_WEST},
    // a 3DS in DS mode: the circle pad is the directional buttons
    {"circle_right", 4, SDL_SCANCODE_D, -1},
    {"circle_left", 5, SDL_SCANCODE_A, -1},
    {"circle_up", 6, SDL_SCANCODE_W, -1},
    {"circle_down", 7, SDL_SCANCODE_S, -1},
};

const auto first_controls = std::to_array(controls); // before settings.ini

std::filesystem::path sd_root() { // as in home_menu/luma.cpp
    const char *data = std::getenv("HOME_DATA_DIR");
    return data && *data ? data_directory() / "sdmc" : data_directory().parent_path().parent_path() / "sdmc";
}
std::filesystem::path settings_file() { return data_directory() / "settings.ini"; }

void read_settings() {
    std::copy(first_controls.begin(), first_controls.end(), controls);
    std::string all; // the game's own come after the general ones
    for (const auto &file : {settings_file(), std::filesystem::u8path(SDL_GetStringProperty(shared(), "home.game_settings", ""))}) {
        const auto bytes = file.empty() ? std::vector<uint8_t>() : whole(file);
        all.append(bytes.begin(), bytes.end()), all += '\n';
    }
    std::istringstream f(all);
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "split_view") split = v == "1";
        else if (k == "fullscreen") fullscreen = v == "1";
        else if (k == "volume") volume = std::clamp(std::atoi(v.c_str()), 0, 100);
        else if (k == "mute_in_background") mute_in_background = v == "1";
        for (Control &c : controls) {
            if (k == std::string("key_") + c.id) c.key = SDL_GetScancodeFromName(v.c_str());
            if (k == std::string("pad_") + c.id)
                c.pad = v.empty() ? -1 : v == "lefttrigger" ? TRIGGER : v == "righttrigger" ? TRIGGER + 1 : int(SDL_GetGamepadButtonFromString(v.c_str()));
        }
    }
}

// one line of settings.ini changes, the others stay
void write_setting(const std::string &key, bool on) {
    std::vector<std::string> lines;
    const std::string mine = key + "=" + (on ? "1" : "0");
    bool found = false;
    {
        std::ifstream in(settings_file());
        for (std::string line; std::getline(in, line);) {
            if (line.rfind(key + "=", 0) == 0) line = mine, found = true;
            lines.push_back(line);
        }
    }
    if (!found) lines.push_back(mine);
    std::ofstream out(settings_file(), std::ios::trunc);
    for (const auto &line : lines) out << line << "\n";
}

uint32_t pressed_now() { // bits set: held
    uint32_t held = 0;
    const bool *k = SDL_GetKeyboardState(nullptr);
    for (const Control &c : controls)
        if (c.key > 0 && c.key < SDL_SCANCODE_COUNT && k[c.key]) held |= 1u << c.ds;
    for (SDL_Gamepad *g : pads) {
        for (const Control &c : controls) {
            const int pad = SDL_IsJoystickVirtual(SDL_GetGamepadID(g)) ? first_controls[&c - controls].pad : c.pad; // the phone's are the console's
            if (pad < 0) continue;
            if (pad >= TRIGGER ? SDL_GetGamepadAxis(g, pad == TRIGGER ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 12000
                                 : SDL_GetGamepadButton(g, SDL_GamepadButton(pad)))
                held |= 1u << c.ds;
        }
        const int x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
        // eight directions: a stick pushed along an axis isn't also a little of the other
        const int64_t zone = 2 * home::stick_zone();
        if (x * x + int64_t(y) * y > zone * zone) {
            if (std::abs(x) * 5 > std::abs(y) * 2) held |= x > 0 ? 1u << 4 : 1u << 5;
            if (std::abs(y) * 5 > std::abs(x) * 2) held |= y > 0 ? 1u << 7 : 1u << 6;
        }
    }
    return held;
}

// ---- automatic control (HOME_CONTROL=<dir>), the same commands as every module's, counted in the game's frames ----

struct Script {
    std::filesystem::path dir;
    std::vector<std::string> lines;
    size_t next = 0, read = 0;
    int64_t until = -1;
    uint32_t held = 0, touch = 0;
    explicit operator bool() const { return !dir.empty(); }

    void begin() {
        const char *e = std::getenv("HOME_CONTROL");
        dir = e ? e : "";
        lines.clear(), read = 0, until = -1, held = touch = 0;
        next = size_t(SDL_GetNumberProperty(shared(), "home.control", 0));
    }
    static uint32_t buttons(const std::string &spec) {
        static const std::map<std::string, int> bit = {{"a", 0}, {"b", 1}, {"select", 2}, {"start", 3}, {"right", 4}, {"left", 5}, {"up", 6},
            {"down", 7}, {"r", 8}, {"l", 9}, {"x", 10}, {"y", 11}, {"cright", 4}, {"cleft", 5}, {"cup", 6}, {"cdown", 7}};
        uint32_t b = 0;
        for (size_t at = 0; at <= spec.size();) {
            const size_t end = std::min(spec.find('+', at), spec.size());
            if (auto it = bit.find(spec.substr(at, end - at)); it != bit.end()) b |= 1u << it->second;
            at = end + 1;
        }
        return b;
    }
    void tick(int64_t frame, SDL_Renderer *renderer) {
        if (std::ifstream f{dir / "cmd", std::ios::binary}) {
            f.seekg(std::streamoff(read));
            for (std::string line; std::getline(f, line);) {
                if (f.eof()) break; // not whole yet
                read += line.size() + 1;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                lines.push_back(line);
            }
        }
        if (const auto done = size_t(SDL_GetNumberProperty(shared(), "home.control", 0)); done > next) // another module went on
            next = done, until = -1;
        while (true) {
            if (until >= 0 && frame < until) return;
            until = -1, held = touch = 0;
            SDL_SetNumberProperty(shared(), "home.control", Sint64(next));
            if (next >= lines.size()) return;
            const std::string line = lines[next++];
            char arg[64] = {};
            int a = 0, b = 0, c = 0;
            if (std::sscanf(line.c_str(), "hold %63s %d", arg, &a) == 2) held = buttons(arg), until = frame + a;
            else if (std::sscanf(line.c_str(), "tap %d %d %d", &a, &b, &c) == 3) // 320x240, as everywhere
                touch = 1u << 31 | uint32_t(a) | uint32_t(b) << 16, until = frame + c;
            else if (std::sscanf(line.c_str(), "wait %d", &a) == 1) until = frame + a;
            else if (std::sscanf(line.c_str(), "log %63[^\n]", arg) == 1) log("control: %s", arg);
            else if (std::sscanf(line.c_str(), "shot %63s", arg) == 1) {
                if (SDL_Surface *s = SDL_RenderReadPixels(renderer, nullptr)) {
                    SDL_SavePNG(s, (dir / (std::string(arg) + ".png")).string().c_str());
                    SDL_DestroySurface(s);
                }
            } else if (std::sscanf(line.c_str(), "key %63s", arg) == 1) {
                SDL_Event e{};
                e.type = SDL_EVENT_KEY_DOWN;
                e.key.scancode = SDL_GetScancodeFromName(arg);
                e.key.down = true;
                SDL_PushEvent(&e);
            }
        }
    }
} script;

SDL_Texture *make_texture(int w, int h, bool target) {
    SDL_Texture *t = SDL_CreateTexture(host.renderer, target ? SDL_PIXELFORMAT_RGBA32 : SDL_PIXELFORMAT_XRGB8888,
                                       target ? SDL_TEXTUREACCESS_TARGET : SDL_TEXTUREACCESS_STREAMING, w, h);
    if (t) SDL_SetTextureScaleMode(t, target ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST), SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    return t;
}

SDL_AudioStream *open_sound(int rate) { // 16-bit stereo
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, rate};
    const auto device = SDL_AudioDeviceID(SDL_GetNumberProperty(shared(), "home.audio_device", 0));
    SDL_AudioStream *s = SDL_OpenAudioDeviceStream(device ? device : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (s) SDL_SetAudioStreamGain(s, float(volume) / 100), SDL_ResumeAudioStreamDevice(s);
    return s;
}

// ---- vibration: what the game asks for (any thread), and what the controllers do (the window's) ----

std::atomic<uint64_t> shaking_until{0};
void shake_for(uint32_t ms) { shaking_until = SDL_GetTicks() + ms; }
void update_shaking() {
    static uint64_t told = 0;
    const uint64_t now = SDL_GetTicks();
    if (now >= shaking_until || now - told < 30 || !SDL_GetBooleanProperty(shared(), "home.vibration", false)) return;
    told = now;
    for (SDL_Gamepad *g : pads)
        if (!SDL_IsJoystickVirtual(SDL_GetGamepadID(g))) SDL_RumbleGamepad(g, 0xA000, 0x7000, 60);
}

void open_pads() {
    int count = 0;
    if (SDL_JoystickID *ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; i++)
            if (SDL_Gamepad *g = SDL_OpenGamepad(ids[i])) pads.push_back(g);
        SDL_free(ids);
    }
}
void close_pads() {
    for (SDL_Gamepad *g : pads) SDL_CloseGamepad(g);
    pads.clear();
}

void window_event(const SDL_Event *e, std::initializer_list<SDL_AudioStream *> sounds) {
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (std::none_of(pads.begin(), pads.end(), [&](SDL_Gamepad *g) { return SDL_GetGamepadID(g) == e->gdevice.which; }))
            if (SDL_Gamepad *g = SDL_OpenGamepad(e->gdevice.which)) pads.push_back(g);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        std::erase_if(pads, [&](SDL_Gamepad *g) { return SDL_GetGamepadID(g) == e->gdevice.which && (SDL_CloseGamepad(g), true); });
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (mute_in_background)
            for (SDL_AudioStream *a : sounds)
                if (a) SDL_SetAudioStreamGain(a, 0);
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        for (SDL_AudioStream *a : sounds)
            if (a) SDL_SetAudioStreamGain(a, float(volume) / 100);
        break;
    case SDL_EVENT_KEY_DOWN:
        if (e->key.repeat) break;
        if (e->key.scancode == SDL_SCANCODE_F11) {
            fullscreen = !(SDL_GetWindowFlags(host.window) & SDL_WINDOW_FULLSCREEN);
            SDL_SetWindowFullscreen(host.window, fullscreen);
            write_setting("fullscreen", fullscreen);
        }
        break;
    default: break;
    }
}
} // namespace
} // namespace ds
