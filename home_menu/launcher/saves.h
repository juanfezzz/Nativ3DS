#pragma once
// Copies of a game's save data, only when the player asks: <data>/backups/saves/<title>/<date>/ with note.txt and what the
// game had (save: games/<title>; extdata: its own extdata; game.sav: a DS game's). Restoring one first keeps what there was
// in "before", so that it can be undone.
#include "pc.h"

namespace saves {
namespace fs = std::filesystem;

struct Slot { fs::path folder; std::string note; std::string when; uint64_t size = 0; bool before = false; };

inline fs::path folder(uint64_t id) { return library::data() / "backups" / "saves" / native_build::hex(id); }

// where each part lives while it is played
inline std::vector<std::pair<const char *, fs::path>> parts(const library::Game &g) {
    if (g.kind == library::NDS) return {{"game.sav", g.file.parent_path() / "saves" / (g.file.stem().wstring() + L".sav")}};
    std::vector<std::pair<const char *, fs::path>> v{{"save", library::data() / "games" / native_build::hex(g.id)}};
    std::ifstream f(native_build::title_folder(g.id) / "content.cxi", std::ios::binary);
    uint8_t h[0x20] = {}; // the storage information of its ExHeader
    if (f.seekg(0x200 + 0x230).read(reinterpret_cast<char *>(h), sizeof h) && !(h[0x1F] & 2)) {
        uint64_t ext;
        std::memcpy(&ext, h, 8);
        if (ext && ext >> 32 == 0) v.push_back({"extdata", library::data() / "extdata" / native_build::hex(ext)});
    }
    return v;
}
inline bool any(const library::Game &g) {
    std::error_code ec;
    for (const auto &[n, p] : parts(g)) if (fs::exists(p, ec)) return true;
    return false;
}
inline bool busy() { // the console may be writing them
    const HANDLE h = pc::console_running();
    if (h) CloseHandle(h);
    return h != nullptr;
}
inline bool put(const fs::path &from, const fs::path &to) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    return !ec;
}
inline bool keep(const library::Game &g, const std::string &note, bool before = false) {
    std::error_code ec;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[32];
    std::snprintf(name, sizeof name, "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const fs::path to = folder(g.id) / (before ? "before" : name), part = to.wstring() + L".part";
    fs::remove_all(part, ec);
    bool some = false;
    for (const auto &[n, p] : parts(g)) {
        if (!fs::exists(p, ec)) continue;
        if (!put(p, part / n)) return fs::remove_all(part, ec), false;
        some = true;
    }
    if (!some) return false;
    std::ofstream(part / "note.txt", std::ios::binary) << note;
    std::ofstream(part / "date.txt", std::ios::binary) << name;
    if (before) fs::remove_all(to, ec);
    fs::rename(part, to, ec);
    return !ec;
}
inline std::vector<Slot> all(uint64_t id) { // the last one first
    std::vector<Slot> v;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(folder(id), ec)) {
        if (!e.is_directory(ec) || e.path().extension() == ".part") continue;
        auto line = [&](const char *f) { std::ifstream i(e.path() / f, std::ios::binary); std::string s; std::getline(i, s); return s; };
        Slot s{e.path(), line("note.txt"), line("date.txt"), library::size_of(e.path()), e.path().filename() == "before"};
        if (s.when.size() == 15) v.push_back(std::move(s));
    }
    std::sort(v.begin(), v.end(), [](const Slot &a, const Slot &b) { return a.when > b.when; });
    return v;
}
inline bool restore(const library::Game &g, const Slot &s) {
    std::error_code ec;
    const auto where = parts(g);
    std::vector<fs::path> fresh; // everything is copied before anything is changed
    for (const auto &[n, p] : where) {
        const fs::path part = p.wstring() + L".new";
        fs::remove_all(part, ec);
        if (!fs::exists(s.folder / n, ec)) continue;
        if (!put(s.folder / n, part)) { for (const auto &f : fresh) fs::remove_all(f, ec); return fs::remove_all(part, ec), false; }
        fresh.push_back(part);
    }
    if (fresh.empty()) return false;
    if (any(g) && !s.before && !keep(g, "", true)) { for (const auto &f : fresh) fs::remove_all(f, ec); return false; }
    bool good = true;
    for (const auto &[n, p] : where) {
        const fs::path part = p.wstring() + L".new", old = p.wstring() + L".old";
        if (!fs::exists(part, ec)) continue;
        fs::remove_all(old, ec);
        if (fs::exists(p, ec)) fs::rename(p, old, ec);
        if (ec) { fs::remove_all(part, ec), good = false; continue; }
        fs::rename(part, p, ec);
        if (ec) fs::rename(old, p, ec), good = false;
        else fs::remove_all(old, ec);
    }
    return good;
}
inline void remove(const Slot &s) { std::error_code ec; fs::remove_all(s.folder, ec); }

} // namespace saves
