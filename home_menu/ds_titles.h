#pragma once
// The Nintendo DS games on the SD card (.nds and .dsi files in its root, nds/ and roms/nds/, where
// TWiLight Menu++ keeps them; all in one folder, a DSi's too), as titles of the console: the HOME Menu has its own icon and banner for a DS title and
// reads the game's header and banner to fill them (fs:USER GetLegacyRomHeader and GetLegacyBannerData).
// Used by the modules (titles.cpp) and the host, which runs them in titles/DSGame.dll (home_menu/ds).

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ds_titles {

constexpr uint32_t CATEGORY = 0x00048004; // what is installed from DSiWare; a card would be 00048000
inline bool is_ds(uint64_t title) { return (uint32_t(title >> 32) & 0xFFFF8000) == 0x00048000; }
inline bool of_the_console(uint64_t title) { return is_ds(title) && uint32_t(title >> 32) != CATEGORY; } // "DS INTERNET"...: system-apps/<id>/content.dsi

struct Game {
    uint64_t id = 0;
    std::filesystem::path file;
    std::string code; // of 4 letters, as in "NTR-ADME-USA"
    uint64_t size = 0;
};

inline std::vector<Game> scan(const std::filesystem::path &sd) {
    namespace fs = std::filesystem;
    std::vector<fs::path> files;
    std::error_code ec;
    auto take = [&](const fs::directory_entry &e) {
        std::error_code e2;
        std::string ext = e.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if ((ext == ".nds" || ext == ".dsi") && e.is_regular_file(e2)) files.push_back(e.path());
    };
    for (const auto &e : fs::directory_iterator(sd, ec)) take(e);
    for (const char *folder : {"nds", "roms/nds", "roms/dsi"}) {
        fs::recursive_directory_iterator it(sd / folder, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (it->path().filename() == "sd" && it->is_directory()) it.disable_recursion_pending(); // homebrew's own card
            else take(*it);
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<Game> games;
    for (const fs::path &p : files) {
        uint8_t head[0x200];
        std::ifstream f(p, std::ios::binary);
        if (!f.read(reinterpret_cast<char *>(head), sizeof head)) continue;
        uint32_t arm9 = 0;
        std::memcpy(&arm9, head + 0x20, 4);
        if (arm9 < 0x100 || arm9 > 0x20000000) continue; // not a DS program
        Game g;
        g.file = p;
        g.size = fs::file_size(p, ec);
        g.code.assign(reinterpret_cast<const char *>(head + 0x0C), 4);
        uint32_t low = uint32_t(head[0x0C]) << 24 | uint32_t(head[0x0D]) << 16 | uint32_t(head[0x0E]) << 8 | head[0x0F];
        const bool named = std::all_of(g.code.begin(), g.code.end(), [](unsigned char c) { return std::isupper(c) || std::isdigit(c); });
        auto taken = [&](uint32_t n) { return std::any_of(games.begin(), games.end(), [&](const Game &o) { return uint32_t(o.id) == n; }); };
        if (!named || taken(low)) { // homebrew has no code of its own: from its name
            low = 2166136261u;
            for (const char8_t c : p.filename().u8string()) low = (low ^ uint8_t(c)) * 16777619u;
            low = (low & 0x00FFFFFF) | 0x4B000000; // 'K': DSiWare
            while (taken(low)) low++;
            g.code = "";
        }
        g.id = uint64_t(CATEGORY) << 32 | low;
        games.push_back(g);
    }
    return games;
}

} // namespace ds_titles
