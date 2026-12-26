#pragma once
// The console's pedometer (ptm GetTotalStepCount, GetStepHistory), on a PC. A step is
//   - half a second or so of walking in the program in front: the stick, the D-pad or their keys held
//     (as fast as the stick is pushed: 1 to 2.2 a second), or
//   - a shake of the controller, or of the phone that is the touchscreen, as of the console: its
//     accelerometer, at most four a second.
// What steps are worth isn't here: the HOME Menu makes Play Coins of them by its own rules (100 steps a
// coin, 10 coins a day, 300 in all), and the Activity Log keeps them.
//
// <data>/steps.bin: "STP1", the total (u32), then the hours with steps, oldest first: the hour since
// 2000-01-01 (local time, u32) and its steps (u32). The host counts (steps::Walker), every module's ptm
// reads; steps not written yet are in the SDL property home.steps_pending, which they share.
#include "console_clock.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace steps {

inline constexpr const char *PENDING = "home.steps_pending";
constexpr size_t MOST_HOURS = 24 * 60;
constexpr uint32_t MOST_AN_HOUR = 0xFFFF; // the history's numbers are u16

struct Log {
    uint32_t total = 0;
    std::vector<std::pair<uint32_t, uint32_t>> hours;
};

inline uint32_t hour_now() {
    const int64_t ms = console_clock::local_ms() - 946684800000ll;
    return ms > 0 ? uint32_t(ms / 3600000) : 0;
}

inline Log load(const std::filesystem::path &data) {
    Log log;
    std::ifstream f(data / "steps.bin", std::ios::binary);
    char magic[4] = {};
    if (!f.read(magic, 4) || std::memcmp(magic, "STP1", 4) || !f.read(reinterpret_cast<char *>(&log.total), 4)) return {};
    for (uint32_t e[2]; f.read(reinterpret_cast<char *>(e), 8);) log.hours.push_back({e[0], e[1]});
    return log;
}

// writes the steps taken since the last time; what there is, for a reader
inline Log settle(const std::filesystem::path &data) {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    SDL_LockProperties(g);
    Log log = load(data);
    if (const uint32_t n = uint32_t(SDL_GetNumberProperty(g, PENDING, 0))) {
        SDL_SetNumberProperty(g, PENDING, 0);
        const uint32_t hour = hour_now();
        log.total += n;
        auto at = std::find_if(log.hours.begin(), log.hours.end(), [&](const auto &h) { return h.first == hour; });
        if (at == log.hours.end()) log.hours.push_back({hour, 0}), at = log.hours.end() - 1;
        at->second = std::min(at->second + n, MOST_AN_HOUR);
        if (log.hours.size() > MOST_HOURS) log.hours.erase(log.hours.begin(), log.hours.end() - MOST_HOURS);
        const auto file = data / "steps.bin", temporary = data / "steps.bin.new";
        {
            std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
            f.write("STP1", 4).write(reinterpret_cast<const char *>(&log.total), 4);
            for (const auto &h : log.hours) f.write(reinterpret_cast<const char *>(&h.first), 4).write(reinterpret_cast<const char *>(&h.second), 4);
        }
        std::error_code ec;
        std::filesystem::rename(temporary, file, ec);
    }
    SDL_UnlockProperties(g);
    return log;
}

inline void add(const std::filesystem::path &data, uint32_t n) {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    SDL_LockProperties(g);
    const Sint64 pending = SDL_GetNumberProperty(g, PENDING, 0) + n;
    SDL_SetNumberProperty(g, PENDING, pending);
    SDL_UnlockProperties(g);
    if (pending >= 20) settle(data);
}

// The host's: looks at the controllers and the keyboard some times a second
class Walker {
    std::vector<SDL_Scancode> keys; // of the stick and the D-pad, as the player has them
    uint64_t last = 0, held_since = 0, last_shake = 0;
    double walked = 0;
    bool armed = true, always = false;

    void read_keys(const std::filesystem::path &data) {
        keys.clear();
        std::ifstream f(data / "settings.ini");
        for (std::string line; std::getline(f, line);)
            for (const char *way : {"up=", "down=", "left=", "right="})
                for (const char *of : {"key_", "key_circle_"})
                    if (const std::string k = std::string(of) + way; line.rfind(k, 0) == 0) {
                        std::string name = line.substr(k.size());
                        while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
                        if (const SDL_Scancode c = SDL_GetScancodeFromName(name.c_str())) keys.push_back(c);
                    }
        if (keys.empty())
            keys = {SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_D};
    }

    // how hard the player pushes, 0-1
    double push(const std::vector<SDL_Gamepad *> &pads, bool focused) const {
        if (always) return 1;
        double most = 0;
        for (SDL_Gamepad *p : pads) {
            const double x = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTX) / 32767.0, y = SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_LEFTY) / 32767.0;
            if (const double d = std::sqrt(x * x + y * y); d > 0.3) most = std::max(most, std::min(d, 1.0));
            for (const SDL_GamepadButton b : {SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT})
                if (SDL_GetGamepadButton(p, b)) most = 1;
        }
        const bool *down = SDL_GetKeyboardState(nullptr);
        if (focused)
            for (const SDL_Scancode k : keys)
                if (down[k]) most = 1;
        return most;
    }

    // `g`: the acceleration's size; a step is one swing past gravity and back
    bool shaken(double g, uint64_t now) {
        const double away = std::fabs(g - 1);
        if (away < 0.12) armed = true;
        if (!armed || away < 0.35 || now - last_shake < 250) return false;
        armed = false, last_shake = now;
        return true;
    }

public:
    void start(const std::filesystem::path &data) {
        read_keys(data);
        always = std::getenv("HOME_WALK") != nullptr; // tests: walks all the time
    }

    // `playing`: a program is in front and runs. `phone`: the phone's acceleration in m/s2, or null
    void update(const std::filesystem::path &data, const std::vector<SDL_Gamepad *> &pads, bool playing, bool focused, const float *phone) {
        const uint64_t now = SDL_GetTicks();
        if (now - last < 15) return;
        const double seconds = std::min<uint64_t>(now - last, 100) / 1000.0;
        last = now;
        uint32_t n = 0;
        const double pushed = playing ? push(pads, focused) : 0;
        if (!pushed) held_since = 0;
        else if (!held_since) held_since = now;
        if (pushed && now - held_since > 300) walked += seconds * (0.7 + 1.5 * pushed); // not a tap in a menu
        if (walked >= 1) walked -= 1, n++;

        constexpr double GRAVITY = 9.80665;
        double force = 0; // of what is shaken most
        float a[3];
        for (SDL_Gamepad *p : pads) // read only if a program has them on already (motion.cpp)
            if (SDL_GamepadSensorEnabled(p, SDL_SENSOR_ACCEL) && SDL_GetGamepadSensorData(p, SDL_SENSOR_ACCEL, a, 3))
                if (const double f = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) / GRAVITY; f > 0.01 && std::fabs(f - 1) >= std::fabs(force - 1) * (force > 0)) force = f;
        if (!force && phone) force = std::sqrt(phone[0] * phone[0] + phone[1] * phone[1] + phone[2] * phone[2]) / GRAVITY;
        if (force > 0.01 && shaken(force, now) && !n && !pushed) n++; // walking already counts
        if (n) add(data, n);
    }
};

} // namespace steps
