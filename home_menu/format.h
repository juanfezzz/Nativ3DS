#pragma once
// System Settings > Format System Memory. As on the console it ends in a restart: the program only leaves a
// mark (<data>/format.pending), and the host does it when it starts again, before anything has a file open.
// Nothing is destroyed: what the console would erase moves to <dist>/formatted/<date>/, which the player can
// delete or bring back. What stays: the SD card's own folders (photos, roms, homebrew, luma), this
// console's identity and friend code, the phone, and this program's settings.
// A test (HOME_DATA_DIR) only ever touches its own folders.

#include "native_build.h"

#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace format {
namespace fs = std::filesystem;
inline fs::path mark(const fs::path &data) { return data / "format.pending"; }
inline void ask(const fs::path &data) { std::ofstream(mark(data)) << "format\n"; }
inline bool asked(const fs::path &data) {
    std::error_code ec;
    return fs::exists(mark(data), ec);
}

// moves everything; the names of what couldn't be moved come back in `left`
inline fs::path run(const fs::path &data, const fs::path &sd, std::string &left) {
    std::error_code ec;
    const bool test = std::getenv("HOME_DATA_DIR") != nullptr;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[40];
    std::snprintf(name, sizeof name, "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const fs::path away = (test ? data : native_build::dist()) / "formatted" / name;
    auto move = [&](const fs::path &from, const fs::path &to) {
        std::error_code e;
        if (!fs::exists(from, e)) return;
        fs::create_directories((away / to).parent_path(), e);
        fs::rename(from, away / to, e);
        if (e) left += (left.empty() ? "" : ", ") + native_build::utf8(from.filename());
    };
    for (const char *what : {"sysdata", "extdata", "games", "boss", "news", "cec", "ds", "cfg_blocks.bin", "network_settings.bin",
                             "play_history.bin", "steps.bin", "clock.txt"})
        move(data / what, fs::path("home-menu") / what);
    move(data / "act" / "account.bin", fs::path("home-menu") / "act" / "account.bin");
    move(data / "friends" / "my_card.bin", fs::path("home-menu") / "friends" / "my_card.bin");
    move(sd / "Nintendo 3DS", fs::path("sdmc") / "Nintendo 3DS");
    if (!test || native_build::own_nand()) move(native_build::nand() / "title", fs::path("nand") / "title");
    fs::remove(mark(data), ec);
    return away;
}
} // namespace format
