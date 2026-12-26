#pragma once
// The console's buttons on the keyboard and the controller, as the player has them («Botones» in Settings'
// page of the port): the key_* and pad_* lines of settings.ini, which the programs read too. For what the
// window itself looks at (HOME, screenshots, Rosalina's combination).
#include <SDL3/SDL.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

namespace controls {

enum Id : int { A, B, X, Y, L, R, ZL, ZR, START, SELECT, UP, DOWN, LEFT, RIGHT, COUNT };
constexpr const char *NAMES[COUNT] = {"a", "b", "x", "y", "l", "r", "zl", "zr", "start", "select", "up", "down", "left", "right"};
constexpr int LEFT_TRIGGER = 100, RIGHT_TRIGGER = 101; // as frontend/settings.h
struct Map {
    int key[COUNT] = {SDL_SCANCODE_K, SDL_SCANCODE_J, SDL_SCANCODE_I, SDL_SCANCODE_U, SDL_SCANCODE_Q, SDL_SCANCODE_E, SDL_SCANCODE_1, SDL_SCANCODE_3,
                      SDL_SCANCODE_RETURN, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT};
    int pad[COUNT] = {SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
                      SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, LEFT_TRIGGER, RIGHT_TRIGGER, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK,
                      SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT};
};
inline const Map first; // as they are at first
inline Map now;

inline std::string pad_id(int code) {
    if (code == LEFT_TRIGGER) return "lefttrigger";
    if (code == RIGHT_TRIGGER) return "righttrigger";
    const char *s = code >= 0 ? SDL_GetGamepadStringForButton(SDL_GamepadButton(code)) : nullptr;
    return s ? s : "";
}

inline void load(const std::filesystem::path &file, bool over = false) { // over: one game's own lines, after the general ones
    if (!over) now = first;
    std::ifstream f(file);
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        for (int i = 0; i < COUNT; i++) {
            const std::string key = std::string("key_") + NAMES[i] + "=", pad = std::string("pad_") + NAMES[i] + "=";
            if (line.rfind(key, 0) == 0) now.key[i] = SDL_GetScancodeFromName(line.substr(key.size()).c_str());
            if (line.rfind(pad, 0) == 0) {
                const std::string v = line.substr(pad.size());
                now.pad[i] = v == "lefttrigger" ? LEFT_TRIGGER : v == "righttrigger" ? RIGHT_TRIGGER : v.empty() ? -1 : int(SDL_GetGamepadButtonFromString(v.c_str()));
            }
        }
    }
}

// the phone's buttons and InputRedirection's already are the console's
inline int code_of(SDL_JoystickID pad, Id id) { return (SDL_IsJoystickVirtual(pad) ? first : now).pad[id]; }

inline bool held(SDL_Gamepad *g, Id id) {
    const int code = code_of(SDL_GetGamepadID(g), id);
    if (code == LEFT_TRIGGER || code == RIGHT_TRIGGER) return SDL_GetGamepadAxis(g, code == LEFT_TRIGGER ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 12000;
    return code >= 0 && SDL_GetGamepadButton(g, SDL_GamepadButton(code));
}
inline bool held(Id id) { return now.key[id] > 0 && SDL_GetKeyboardState(nullptr)[now.key[id]]; } // on the keyboard

inline bool pressed(const SDL_Event &e, Id id) { // just now, on either
    if (e.type == SDL_EVENT_KEY_DOWN) return !e.key.repeat && e.key.scancode != SDL_SCANCODE_UNKNOWN && e.key.scancode == now.key[id];
    return e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.button == code_of(e.gbutton.which, id);
}

} // namespace controls
