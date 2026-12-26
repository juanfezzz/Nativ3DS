// The log and the folder of user data of the older consoles' modules. SPDX-License-Identifier: GPL-3.0-or-later
#include "ds_module.h"

#include <SDL3/SDL.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

namespace ds {

void log(const char *format, ...) {
    char text[768];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    std::fprintf(stderr, "%s\n", text);
    std::fflush(stderr);
}

std::filesystem::path data_directory() {
    const char *data = std::getenv("HOME_DATA_DIR");
    if (data && *data) return data;
    const char *base = SDL_GetBasePath();
    return std::filesystem::u8path(base ? base : ".") / "userdata" / "home-menu";
}

} // namespace ds
