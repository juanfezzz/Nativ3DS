#pragma once
// What the launcher lists: the titles of nand/title, the DS games of the SD, and the system's programs; what was played
// (play_history.h), and what the launcher keeps about each (<data>/launcher.ini).
#include "../agb.h"
#include "../ds_titles.h"
#include "../native_build.h"
#include "../play_history.h"
#include "../title_identity.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace library {
namespace fs = std::filesystem;

enum Kind { N3DS, NDS, GBA, SNES, NES, GB, GG, HOMEBREW, SYSTEM, KINDS };
inline const char *const KIND_NAMES[] = {"3DS", "DS", "GBA", "SNES", "NES", "GB / GBC", "Game Gear", "Homebrew", "System"};
enum Tag { NO_TAG, PLAYING, DONE, TO_PLAY, ALL_OF_IT, TAGS };

struct Game {
    uint64_t id = 0;
    std::string name, code; // code: the four letters of its product
    Kind kind = N3DS;
    std::vector<uint8_t> icon; // 48x48 RGBA
    fs::path file;             // a DS game's
    uint64_t size = 0;
    bool ready = false, building = false;
    uint32_t last = 0;    // minutes since 2000, 0: never
    uint32_t minutes = 0; // played
    uint32_t times = 0;
    bool favourite = false;
    int tag = NO_TAG;
};

inline fs::path data() {
    const char *d = std::getenv("HOME_DATA_DIR");
    return d && *d ? fs::u8path(d) : native_build::dist() / "userdata" / "home-menu";
}
inline fs::path sd() {
    const char *d = std::getenv("HOME_DATA_DIR");
    return d && *d ? fs::u8path(d) / "sdmc" : native_build::dist() / "sdmc";
}

inline std::string line_of(const fs::path &file, const std::string &key) {
    std::ifstream f(file);
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind(key + "=", 0) == 0) return line.substr(key.size() + 1);
    }
    return "";
}
// one line changes, the others stay; the file is replaced whole, so a crash leaves the old one
inline void write_line(const fs::path &file, const std::string &key, const std::string &value) {
    std::vector<std::string> lines;
    bool found = false;
    {
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind(key + "=", 0) == 0) line = key + "=" + value, found = true;
            lines.push_back(line);
        }
    }
    if (!found) lines.push_back(key + "=" + value);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path fresh = file.wstring() + L".new";
    {
        std::ofstream out(fresh, std::ios::trunc);
        for (const auto &line : lines) out << line << "\n";
        if (!out.flush()) return;
    }
    fs::rename(fresh, file, ec);
}
inline std::string kept(const std::string &key, const std::string &otherwise = "") {
    const std::string v = line_of(data() / "launcher.ini", key);
    return v.empty() ? otherwise : v;
}
inline void keep(const std::string &key, const std::string &value) { write_line(data() / "launcher.ini", key, value); }

inline std::set<uint64_t> kept_ids(const std::string &key) {
    std::set<uint64_t> r;
    std::istringstream s(kept(key));
    for (std::string id; s >> id;) r.insert(std::strtoull(id.c_str(), nullptr, 16));
    return r;
}
inline void keep_ids(const std::string &key, const std::set<uint64_t> &ids) {
    std::string s;
    for (const uint64_t id : ids) s += (s.empty() ? "" : " ") + native_build::hex(id);
    keep(key, s);
}

inline uint64_t size_of(const fs::path &folder) {
    uint64_t n = 0;
    std::error_code ec;
    for (const auto &e : fs::recursive_directory_iterator(folder, ec))
        if (std::error_code e2; e.is_regular_file(e2)) n += e.file_size(e2);
    return n;
}
inline std::vector<uint8_t> bytes_of(const fs::path &file) {
    std::ifstream f(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

// Virtual Console: Nintendo's product codes say the machine (CTR-N-TAAE, KTR-N-UAAE)
inline Kind kind_of(uint64_t id, const std::string &product, bool gba) {
    if (uint32_t(id >> 32) == 0x00040010) return SYSTEM;
    if (gba) return GBA;
    if (product.rfind("KTR-N-U", 0) == 0) return SNES;
    const uint32_t unique = uint32_t(id) >> 8;
    const bool sold = product.size() == 10 && (product.rfind("CTR-", 0) == 0 || product.rfind("KTR-", 0) == 0) &&
                      std::all_of(product.begin() + 6, product.end(), [](unsigned char c) { return std::isupper(c) || std::isdigit(c); });
    const std::string tail = product.size() == 10 ? product.substr(9) : "";
    if (uint32_t(id >> 32) == 0x0004000F || !sold || !std::strchr("EPJSKTCDFHIRUVWXYZ6A", tail[0]) || unique >= 0x3000) return HOMEBREW;
    if (product[4] != 'N') return N3DS;
    switch (product[6]) {
    case 'T': return NES;
    case 'Q': case 'R': return GB;
    case 'G': return GG;
    case 'P': return GBA;
    default: return N3DS;
    }
}

struct Played { uint32_t last = 0, minutes = 0, times = 0, longest = 0; std::vector<std::pair<uint32_t, uint32_t>> sessions; }; // when, how long
inline std::map<uint64_t, Played> played() {
    std::map<uint64_t, Played> r;
    std::map<uint64_t, uint32_t> open;
    const std::vector<uint8_t> b = play_history::load(data());
    for (size_t at = 0; at + play_history::ENTRY <= b.size(); at += play_history::ENTRY) {
        uint64_t id;
        uint32_t info;
        std::memcpy(&id, &b[at], 8), std::memcpy(&info, &b[at + 8], 4);
        const uint32_t when = info >> 4;
        Played &p = r[id];
        p.last = std::max(p.last, when);
        if ((info & 15) == 0) open[id] = when, p.times++;
        else if (const auto o = open.find(id); o != open.end()) {
            if (when >= o->second && when - o->second < 24 * 60) p.minutes += when - o->second, p.longest = std::max(p.longest, when - o->second), p.sessions.push_back({o->second, when - o->second});
            open.erase(o);
        }
    }
    return r;
}

// has_program compares files: only when the list is made, and while something is prepared
inline std::vector<Game> scan(int language) {
    std::vector<Game> games;
    std::error_code ec;
    const auto history = played();
    const auto favourites = kept_ids("favourites");
    auto add = [&](Game g) {
        if (const auto h = history.find(g.id); h != history.end()) g.last = h->second.last, g.minutes = h->second.minutes, g.times = h->second.times;
        g.favourite = favourites.count(g.id);
        g.tag = std::clamp(std::atoi(kept("tag_" + native_build::hex(g.id), "0").c_str()), 0, TAGS - 1);
        games.push_back(std::move(g));
    };
    const fs::path system = native_build::dist() / "system-apps";
    for (const fs::path &root : {native_build::nand() / "title", system})
        for (const auto &e : fs::directory_iterator(root, ec)) {
            const std::string name = e.path().filename().string();
            if (name.size() != 16) continue;
            Game g;
            g.id = std::strtoull(name.c_str(), nullptr, 16);
            const uint32_t category = uint32_t(g.id >> 32);
            const bool app = root == system;
            if (app ? category != 0x00040010 : category != 0x00040000 && category != 0x0004000F && category != 0x00040002) continue;
            const fs::path content = e.path() / "content.cxi";
            if (!fs::exists(content, ec)) continue;
            auto id = title_identity::from_smdh(bytes_of(e.path() / "icon.bin"), language);
            if (id.name.empty()) continue;
            if (app) { // the menu doesn't show those that say so (SMDH, visible)
                const auto smdh = bytes_of(e.path() / "icon.bin");
                if (smdh.size() < 0x2029 || !(smdh[0x2028] & 1)) continue;
            }
            char product[17] = {};
            std::ifstream(content, std::ios::binary).seekg(0x150).read(product, 16);
            g.ready = native_build::has_program(g.id), g.building = native_build::building(g.id);
            if (app && !g.ready) continue; // the menu says when they are, or never (New 3DS's)
            g.name = id.name, g.icon = std::move(id.rgba);
            if (std::strlen(product) == 10) g.code = std::string(product).substr(6);
            g.kind = kind_of(g.id, product, !app && agb::is_game(content));
            g.size = size_of(e.path());
            add(std::move(g));
        }
    for (const ds_titles::Game &d : ds_titles::scan(sd())) {
        Game g;
        g.id = d.id, g.kind = NDS, g.file = d.file, g.size = d.size;
        char code[5] = {};
        std::ifstream(d.file, std::ios::binary).seekg(12).read(code, 4), g.code = code;
        auto id = title_identity::of_nds(d.file, language);
        g.name = id.name.empty() ? native_build::utf8(d.file.stem()) : id.name, g.icon = std::move(id.rgba);
        g.ready = fs::exists(native_build::dist() / "titles" / "DSGame.dll", ec);
        add(std::move(g));
    }
    return games;
}

} // namespace library
