#pragma once
// The console's clock: the PC's, plus what Luma's NTP option measured (SDL property home.time_offset) and
// what the player set in System Settings > Date & Time (home.user_time_offset, kept in <data>/clock.txt).
// The PC's own clock never changes. A time set within a minute of the PC's follows the PC again.

#include <SDL3/SDL.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace console_clock {
inline constexpr const char *USER = "home.user_time_offset";

inline int64_t offset_ms() {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    return SDL_GetNumberProperty(g, "home.time_offset", 0) + SDL_GetNumberProperty(g, USER, 0);
}
inline std::chrono::system_clock::time_point now() { return std::chrono::system_clock::now() + std::chrono::milliseconds(offset_ms()); }
inline std::time_t seconds() { return std::chrono::system_clock::to_time_t(now()); }

// the local wall clock in ms since 1970, as if it were UTC: how the console keeps it
inline int64_t local_ms() {
    const auto at = now();
    const std::time_t t = std::chrono::system_clock::to_time_t(at);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    utc.tm_isdst = -1;
    const int64_t zone = int64_t(t) - int64_t(std::mktime(&utc));
    return std::chrono::duration_cast<std::chrono::milliseconds>(at.time_since_epoch()).count() + zone * 1000;
}

inline void load(const std::filesystem::path &data) { // the host, when it starts
    int64_t ms = 0;
    std::ifstream(data / "clock.txt") >> ms;
    SDL_SetNumberProperty(SDL_GetGlobalProperties(), USER, ms);
}
inline void set_offset(const std::filesystem::path &data, int64_t ms) {
    if (std::llabs(ms) < 60000) ms = 0;
    SDL_SetNumberProperty(SDL_GetGlobalProperties(), USER, ms);
    std::error_code ec;
    if (ms) std::ofstream(data / "clock.txt", std::ios::trunc) << ms << '\n';
    else std::filesystem::remove(data / "clock.txt", ec);
}
// the wall clock now reads `ms` (as local_ms)
inline void set_local(const std::filesystem::path &data, int64_t ms) {
    set_offset(data, SDL_GetNumberProperty(SDL_GetGlobalProperties(), USER, 0) + ms - local_ms());
}

// "Format System Memory" was carried out: the restart that ends it does the erasing (format.h, host_main.cpp).
// Every way a program can restart the console asks here
inline bool restart_after_format() {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    return SDL_GetBooleanProperty(g, "home.format", false) && SDL_SetBooleanProperty(g, "home.restart_format", true);
}
// an application restarts the console (System Settings, after the update): it ends and the HOME Menu starts afresh
inline bool restart() {
    if (restart_after_format()) return true;
    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.restart", true);
    return false;
}
} // namespace console_clock
