#pragma once
// Turning an installed title into a native program without leaving the HOME Menu (Windows only):
// home_menu/install_title.ps1 <id> -SkipInstall runs by itself in the background (recompiled, built,
// copied as <dist>/titles/<id>.dll). Started when FBI finishes installing a .cia (cia_install.cpp) and
// when the menu opens a title that has no program yet (host_main.cpp). It needs the source tree around
// <dist> (dist/..: tools/, home_menu/, build/), as building does: without it nothing starts.
//   <dist>/nand/import/<id>.building   while it runs (removed at the end, success or not)
//   <dist>/nand/import/<id>.build.log  what it wrote

#include "agb.h"
#include "places.h"
#include "plugin_file.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace native_build {

inline std::filesystem::path dist() {
    const char *base = SDL_GetBasePath();
    // SDL ends it with a separator: without it, parent_path() is the source tree, not dist itself
    std::filesystem::path p = std::filesystem::u8path(base ? base : ".");
    if (!p.has_filename()) p = p.parent_path();
    return p;
}

// where the installed titles are: dist/nand, or HOME_NAND_DIR (the tests' own copy, which they may erase)
inline bool own_nand() {
    const char *dir = std::getenv("HOME_NAND_DIR");
    return dir && *dir;
}
inline std::filesystem::path nand() { return own_nand() ? std::filesystem::u8path(std::getenv("HOME_NAND_DIR")) : dist() / "nand"; }

inline std::string hex(uint64_t id) {
    char s[17];
    std::snprintf(s, sizeof s, "%016llx", static_cast<unsigned long long>(id));
    return s;
}

inline std::string utf8(const std::filesystem::path &p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

// the console's built-in applications (category 00040010) live in system-apps and are built from the
// user's extracted copy (tools/extract_system_apps.py); the rest, from nand/title
inline bool built_in(uint64_t id) { return uint32_t(id >> 32) == 0x00040010; }
inline bool is_applet(uint64_t id) { return uint32_t(id >> 32) == 0x00040030; } // applets/<id>.dll
inline std::filesystem::path title_folder(uint64_t id) {
    return built_in(id) || is_applet(id) ? dist() / "system-apps" / hex(id) : nand() / "title" / hex(id);
}

// where its update is (update.cxi, update.json): beside a game; a built-in application's, in nand/title
inline std::filesystem::path update_folder(uint64_t id) { return nand() / "title" / hex(id); }
// its module was built from its update's code, if it has one; a built-in application's update can also
// have gone (the console's format): then not from an update's
inline bool same_update(uint64_t id) {
    std::error_code ec;
    const bool there = std::filesystem::exists(update_folder(id) / "update.cxi", ec),
               used = std::filesystem::exists(title_folder(id) / "native-update", ec);
    return built_in(id) ? there == used : !there || used;
}

inline std::filesystem::path import_dir() { return nand() / "import"; }

// a DLL built while the title was running waits next to it (install_title.ps1): it takes its place
inline void take_new(uint64_t id) {
    std::error_code ec;
    const std::filesystem::path folder = dist() / "titles", fresh = folder / (hex(id) + ".new.dll");
    if (!std::filesystem::exists(fresh, ec)) return;
    std::filesystem::rename(fresh, folder / (hex(id) + ".dll"), ec);
    // with it, the code it was built from (the player's code.ips, luma_code.py); empty: the game's own
    const std::filesystem::path code = title_folder(id) / "luma-code.bin", next = title_folder(id) / "luma-code.bin.new";
    if (ec || !std::filesystem::exists(next, ec)) return;
    if (std::filesystem::file_size(next, ec)) std::filesystem::rename(next, code, ec);
    else std::filesystem::remove(code, ec), std::filesystem::remove(next, ec);
}

// its module, built from its update's code if it has one (tools/install_cia.py, install_title.ps1).
// One that could be better ("rebuild": entry points and modules learned at run time, module.cpp) runs
// all the same: what it lacks is interpreted
inline bool same_file(const std::filesystem::path &a, const std::filesystem::path &b) { // or neither is there
    std::error_code ec;
    const bool there = std::filesystem::exists(a, ec), other = std::filesystem::exists(b, ec);
    if (!there || !other) return there == other;
    if (std::filesystem::file_size(a, ec) != std::filesystem::file_size(b, ec)) return false;
    std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
    return std::equal(std::istreambuf_iterator<char>(x), {}, std::istreambuf_iterator<char>(y), {});
}
// the player's changes to its code (<sd>/luma/titles/<id>: code.ips, code.bin) are the ones it was built with
inline bool same_code(uint64_t id) {
    bool patching = true; // "Enable game patching" (luma_config.h, read by install_title.ps1 too)
    if (std::ifstream ini(dist() / "sdmc" / "luma" / "config.ini"); ini)
        for (std::string line; std::getline(ini, line);) {
            std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
            if (line == "enable_game_patching=0") patching = false;
        }
    const std::filesystem::path luma = dist() / "sdmc" / "luma" / (patching ? "titles" : "off") / hex(id), folder = title_folder(id);
    std::error_code ec; // luma-code.bin.new: its module with them is being built (take_new comes first)
    return built_in(id) || (!std::filesystem::exists(folder / "luma-code.bin.new", ec) && same_file(luma / "code.ips", folder / "luma.code.ips") && same_file(luma / "code.bin", folder / "luma.code.bin"));
}
// the plugin for it on the SD card is the one its module was built with (install_title.ps1), if they are used
inline bool same_plugin(uint64_t id) {
    if (uint32_t(id >> 32) != 0x00040000 || !SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "luma.plugins", false)) return true;
    const std::filesystem::path plugin = plugins::own_file(dist() / "sdmc", id);
    return plugin.empty() || same_file(plugin, title_folder(id) / "native-plugin.3gx");
}
// a Game Boy Advance game of the Virtual Console (agb.h): titles/GBAGame.dll runs it, nothing is built
inline bool is_gba(uint64_t id) { return uint32_t(id >> 32) == 0x00040000 && agb::is_game(title_folder(id) / "content.cxi"); }
inline bool has_program(uint64_t id) {
    std::error_code ec;
    if (is_gba(id)) return std::filesystem::exists(dist() / "titles" / "GBAGame.dll", ec);
    return std::filesystem::exists(dist() / "titles" / (hex(id) + ".dll"), ec) && same_code(id) && same_plugin(id) && same_update(id);
}

// an update (category 000e) belongs to the game with the same id in category 0000
inline uint64_t game_of(uint64_t id) {
    if (uint32_t(id >> 32) != 0x0004000E) return id;
    const uint64_t game = id & ~(uint64_t(0xFF) << 32), system = game | uint64_t(0x10) << 32; // or a built-in application's
    std::error_code ec;
    return !std::filesystem::exists(title_folder(game) / "content.cxi", ec) && std::filesystem::exists(title_folder(system) / "ncch.bin", ec) ? system : game;
}

inline bool building(uint64_t id) {
    std::error_code ec;
    const std::filesystem::path marker = import_dir() / (hex(id) + ".building");
    const auto since = std::filesystem::last_write_time(marker, ec);
    if (ec) return false;
#ifdef _WIN32
    // left by a build that was cut short (the PC turned off): every build, also one waiting for its
    // turn, holds install_title.ps1's mutex soon after it starts
    if (HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\HomeMenu3DS-build")) {
        CloseHandle(mutex);
        return true;
    }
    if (std::filesystem::file_time_type::clock::now() - since > std::chrono::seconds(60)) {
        std::filesystem::remove(marker, ec);
        return false;
    }
#endif
    return true;
}

// a "rebuild" not tried yet: what was learned after the last build began
inline bool can_improve(uint64_t id) {
    std::error_code ec;
    const auto wanted = std::filesystem::last_write_time(title_folder(id) / "rebuild", ec);
    if (ec) return false;
    const auto built = std::filesystem::last_write_time(import_dir() / (hex(id) + ".build.log"), ec);
    return ec || wanted > built;
}

#ifdef _WIN32
// the installer's own script, for what it left for later: the console opens before every program is native
inline std::wstring prepare_console(const std::wstring &what) {
    const std::filesystem::path kit = places::source_tree(dist());
    return L"\"" + (kit / "build/p/python/python.exe").wstring() + L"\" -u \"" + (kit / "home_menu/installer/prepare_console.py").wstring() + L"\" " + what;
}
// goes on with them in the background, also after the window is closed; one at a time, whatever the windows open
inline bool start_rest() {
    std::error_code ec;
    const std::filesystem::path kit = places::source_tree(dist());
    if (!places::installed(dist()) || own_nand() || !std::filesystem::exists(kit / "pending.txt", ec)) return false;
    std::wstring command = prepare_console(L"rest");
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | IDLE_PRIORITY_CLASS;
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, flags | CREATE_BREAKAWAY_FROM_JOB, nullptr, kit.c_str(), &si, &pi) &&
        !CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, flags, nullptr, kit.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return true;
}
// while something is played, that work stands still: it looks for this event
inline void playing(bool now) {
    static HANDLE event = nullptr;
    if (now && !event) event = CreateEventW(nullptr, TRUE, TRUE, L"Local\\Nativ3DS-playing");
    else if (!now && event) CloseHandle(event), event = nullptr;
}
#endif

// starts the build of a title installed in nand/title; false if it can't (no source tree, already
// native, not installed there). `why` says what happened, for the log
inline bool start(uint64_t id, std::string &why) {
    std::error_code ec;
    const std::filesystem::path root = places::source_tree(dist());
    const std::filesystem::path script = root / "home_menu" / "install_title.ps1";
    if (has_program(id) && !can_improve(id)) return why = "already native", false;
    if (uint32_t(id >> 32) == 0x0004008C) return why = "downloadable content: nothing to build", false;
    if (is_gba(id)) return why = "a Game Boy Advance game: titles/GBAGame.dll is missing", false;
    if (building(id)) return why = "already being built", true;
    if (is_applet(id)) { // only what the installer left for later (prepare_console.py)
        if (!places::installed(dist()) || !std::filesystem::exists(root / "system_dumps" / "applets" / hex(id) / "exheader.bin", ec))
            return why = "not extracted in system_dumps/applets", false;
    } else if (built_in(id)) {
        if (!std::filesystem::exists(root / "system_dumps" / "system_apps" / hex(id) / "exheader.bin", ec))
            return why = "not extracted in system_dumps/system_apps", false;
    } else if (!std::filesystem::exists(title_folder(id) / "content.cxi", ec))
        return why = "not installed in nand/title", false;
    if (!std::filesystem::exists(script, ec)) return why = "no source tree around the program", false;
#ifdef _WIN32
    std::filesystem::create_directories(import_dir(), ec);
    const std::filesystem::path marker = import_dir() / (hex(id) + ".building");
    const std::filesystem::path log = import_dir() / (hex(id) + ".build.log");
    std::ofstream(marker) << "install_title.ps1 " << hex(id) << "\n";
    const std::wstring name = std::filesystem::path(hex(id)).wstring();
    std::wstring command = L"cmd.exe /s /c \"" +
                           (is_applet(id) ? prepare_console(L"applet " + name)
                                          : L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\" " + name +
                                                (built_in(id) ? L" -SystemApp" : L" -SkipInstall")) + L" > \"" + log.wstring() + L"\" 2>&1 & del \"" + marker.wstring() + L"\"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const std::wstring directory = root.wstring();
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_BREAKAWAY_FROM_JOB | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                        directory.c_str(), &si, &pi) &&
        !CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | BELOW_NORMAL_PRIORITY_CLASS,
                        nullptr, directory.c_str(), &si, &pi)) {
        std::filesystem::remove(marker, ec);
        return why = "could not start powershell", false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    why = "building in the background: " + utf8(log);
    return true;
#else
    return why = "Windows only", false;
#endif
}

} // namespace native_build
