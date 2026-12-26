#pragma once
// What a game has in <sd>/luma/titles/<title> (as with Luma3DS), and its pictures in <sd>/DCIM. Turning a thing off only
// changes its name to <name>.off; what a new one replaces is kept beside it with the date.
#include "library.h"

namespace mods {
namespace fs = std::filesystem;

inline fs::path folder(uint64_t id) {
    std::string h = native_build::hex(id);
    for (char &c : h) c = char(std::toupper(static_cast<unsigned char>(c)));
    return library::sd() / "luma" / "titles" / h;
}
struct Part { const char *name, *es, *en; bool there, on; };
inline std::vector<Part> parts(uint64_t id) {
    std::vector<Part> v{{"romfs", "Archivos del juego (LayeredFS)", "Game files (LayeredFS)", false, false}, {"code.ips", "Parche del código (code.ips)", "Code patch (code.ips)", false, false},
                        {"cheats.txt", "Trucos (se eligen con F8 al jugar)", "Cheats (chosen with F8 while playing)", false, false}};
    std::error_code ec;
    for (Part &p : v) p.on = fs::exists(folder(id) / p.name, ec), p.there = p.on || fs::exists(folder(id) / (std::string(p.name) + ".off"), ec);
    return v;
}
inline void turn(uint64_t id, const Part &p) {
    std::error_code ec;
    const fs::path on = folder(id) / p.name, off = folder(id) / (std::string(p.name) + ".off");
    if (p.on && fs::exists(off, ec)) return; // both are there: neither is lost
    p.on ? fs::rename(on, off, ec) : fs::rename(off, on, ec);
}
inline bool put(const fs::path &from, const fs::path &to) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    const fs::path part = to.wstring() + L".part";
    fs::remove_all(part, ec), ec.clear();
    fs::copy(from, part, fs::copy_options::recursive, ec);
    if (ec) { std::error_code e2; fs::remove_all(part, e2); return false; }
    if (fs::exists(to, ec)) {
        char t[32];
        const time_t now = std::time(nullptr);
        std::strftime(t, sizeof t, " (%Y-%m-%d %H%M%S)", std::localtime(&now));
        fs::rename(to, to.wstring() + fs::path(t).wstring(), ec);
        if (ec) return false;
    }
    fs::rename(part, to, ec);
    return !ec;
}
// a mod's folder or a patch dropped on a game
inline bool add(uint64_t id, const fs::path &dropped) {
    std::error_code ec;
    if (!fs::is_directory(dropped, ec)) return put(dropped, folder(id) / "code.ips");
    fs::path in = dropped;
    for (const fs::path &inner : {dropped / "luma" / "titles" / folder(id).filename(), dropped / folder(id).filename()}) if (fs::is_directory(inner, ec)) in = inner;
    bool any = false, all = true;
    for (const char *name : {"romfs", "code.ips", "cheats.txt"}) if (fs::exists(in / name, ec)) any = true, all = put(in / name, folder(id) / name) && all;
    return any ? all : put(in, folder(id) / "romfs");
}

// the pictures taken in a game, the newest first: the console writes down which game each one is of
inline std::vector<fs::path> pictures(uint64_t id) {
    std::vector<fs::path> v;
    std::ifstream f(library::data() / "screenshots.txt");
    std::error_code ec;
    for (std::string line; std::getline(f, line);) {
        const size_t bar = line.find('|');
        if (bar == std::string::npos || std::strtoull(line.c_str() + bar + 1, nullptr, 16) != id) continue;
        const fs::path p = library::sd() / "DCIM" / "100NIN03" / fs::u8path(line.substr(0, bar)).filename();
        if (fs::exists(p, ec)) v.push_back(p);
    }
    std::reverse(v.begin(), v.end());
    return v;
}

} // namespace mods
