#pragma once
// Luma3DS's homebrew loader, for the host (Windows only). On a console with Luma, opening the Homebrew
// Launcher's title runs sdmc:/boot.3dsx instead, and the launcher says through the port "hb:ldr" which
// .3dsx its title runs next (hbldr.cpp keeps that in SDL's global properties). Here a .3dsx becomes a
// title of its own the first time it is opened: relocated at 0x00100000 as Luma does, in an NCCH that
// install_title.ps1 recompiles like any other, in nand/title/0004000f<hash of the file> (AM never lists
// that category). Its RomFS isn't in the NCCH: the program reads it from its own .3dsx on the SD card.

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace hbldr {

constexpr uint64_t LAUNCHER = 0x000400000D921E00ULL; // Homebrew_Launcher.cia
constexpr uint32_t CATEGORY = 0x0004000F;
constexpr uint32_t BASE = 0x00100000;

inline bool is_3dsx(uint64_t title) { return uint32_t(title >> 32) == CATEGORY; }

using Bytes = std::vector<uint8_t>;
inline uint32_t u32(const Bytes &b, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= b.size()) std::memcpy(&v, &b[at], 4);
    return v;
}
inline void put(Bytes &b, size_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); }
inline Bytes whole(const std::filesystem::path &p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

struct Image {
    Bytes code;                                         // text, rodata and data, each on its own pages
    uint32_t text = 0, rodata = 0, data = 0, bss = 0;   // sizes; bss with the page of settings after it
    Bytes smdh;
};

inline bool relocate(const Bytes &f, Image &out, std::string &why) {
    if (f.size() < 0x20 || std::memcmp(f.data(), "3DSX", 4) != 0) return why = "not a .3dsx", false;
    const uint32_t header = f[4] | f[5] << 8, tables = (f[6] | f[7] << 8) / 4;
    const uint32_t sizes[3] = {u32(f, 0x10), u32(f, 0x14), u32(f, 0x18)}, bss = u32(f, 0x1C);
    auto page = [](uint32_t n) { return (n + 0xFFF) & ~0xFFFu; };
    if (sizes[0] > 0x4000000 || sizes[1] > 0x4000000 || sizes[2] > 0x4000000 || bss > sizes[2] || tables < 2 || tables > 16)
        return why = "its header is damaged", false;
    const uint32_t start[4] = {0, page(sizes[0]), page(sizes[0]) + page(sizes[1]), page(sizes[0]) + page(sizes[1]) + page(sizes[2])};
    const uint32_t stored[3] = {sizes[0], sizes[1], sizes[2] - bss};
    size_t at = header + size_t(tables) * 4 * 3;
    if (at + size_t(stored[0]) + stored[1] + stored[2] > f.size()) return why = "it is cut short", false;
    Bytes image(start[3], 0);
    for (int s = 0; s < 3; s++) {
        if (stored[s]) std::memcpy(&image[start[s]], &f[at], stored[s]);
        at += stored[s];
    }
    // the segments are linked one after another from 0: with their pages, that is just their base
    for (int s = 0; s < 3; s++)
        for (uint32_t t = 0; t < tables; t++) {
            const uint32_t count = u32(f, header + (s * tables + t) * 4);
            if (at + size_t(count) * 4 > f.size()) return why = "its relocations are cut short", false;
            size_t pos = start[s];
            for (uint32_t i = 0; t < 2 && i < count; i++) {
                const uint32_t skip = f[at + i * 4] | f[at + i * 4 + 1] << 8, patch = f[at + i * 4 + 2] | f[at + i * 4 + 3] << 8;
                pos += size_t(skip) * 4;
                for (uint32_t k = 0; k < patch && pos + 4 <= start[s + 1]; k++, pos += 4) {
                    const uint32_t word = u32(image, pos), kind = word >> 28, target = BASE + (word & 0x0FFFFFFF);
                    if (kind > t) return why = "it has a relocation of an unknown kind", false;
                    const uint32_t relative = target - (BASE + uint32_t(pos));
                    put(image, pos, t == 0 ? target : kind == 0 ? relative : relative & 0x7FFFFFFF);
                }
            }
            at += size_t(count) * 4;
        }
    image.resize(start[2] + stored[2]);
    out.code = std::move(image);
    out.text = sizes[0], out.rodata = sizes[1], out.data = stored[2];
    out.bss = start[3] + 0x1000 - (start[2] + stored[2]);
    if (header >= 44) {
        const uint32_t from = u32(f, 32), size = u32(f, 36);
        if (size && size_t(from) + size <= f.size()) out.smdh.assign(f.begin() + from, f.begin() + from + size);
    }
    return true;
}

// the title a .3dsx is, made if it isn't there yet; 0 and why if it can't be
inline uint64_t title_of(const std::filesystem::path &file, const std::filesystem::path &nand, std::string &why) {
    std::error_code ec;
    const Bytes f = whole(file);
    if (f.empty()) return why = "there is no " + file.filename().string() + " on the SD card", 0;
    uint32_t hash = 2166136261u;
    for (uint8_t b : f) hash = (hash ^ b) * 16777619u;
    const uint64_t id = uint64_t(CATEGORY) << 32 | hash;
    char name[17];
    std::snprintf(name, sizeof name, "%016llx", static_cast<unsigned long long>(id));
    const std::filesystem::path folder = nand / name;
    if (std::filesystem::exists(folder / "content.cxi", ec)) return id;

    Image image;
    if (!relocate(f, image, why)) return 0;
    // the launcher's own headers, with this program's sizes and id
    Bytes ncch(0xA00);
    {
        std::ifstream in(nand / "000400000d921e00" / "content.cxi", std::ios::binary);
        if (!in.read(reinterpret_cast<char *>(ncch.data()), std::streamsize(ncch.size()))) return why = "the Homebrew Launcher isn't installed", 0;
    }
    auto aligned = [](size_t n) { return (n + 0x1FF) & ~size_t(0x1FF); };
    const size_t exefs = 0xA00, icon_at = aligned(image.code.size()), end = exefs + 0x200 + icon_at + aligned(image.smdh.size());
    std::memcpy(&ncch[0x108], &id, 8), std::memcpy(&ncch[0x118], &id, 8);
    put(ncch, 0x104, uint32_t(end / 0x200));
    put(ncch, 0x190, 0), put(ncch, 0x194, 0), put(ncch, 0x198, 0), put(ncch, 0x19C, 0); // no plain region, no logo
    put(ncch, 0x1A0, uint32_t(exefs / 0x200)), put(ncch, 0x1A4, uint32_t((end - exefs) / 0x200)), put(ncch, 0x1A8, 1);
    put(ncch, 0x1B0, 0), put(ncch, 0x1B4, 0), put(ncch, 0x1B8, 0);
    uint8_t *x = &ncch[0x200];
    std::memcpy(x, "3dsx_app", 8);
    x[0x0D] &= ~1; // its code isn't compressed
    auto put_set = [&](size_t at, uint32_t address, uint32_t size) {
        put(ncch, 0x200 + at, address), put(ncch, 0x200 + at + 4, (size + 0xFFF) >> 12), put(ncch, 0x200 + at + 8, size);
    };
    const uint32_t ro = BASE + ((image.text + 0xFFF) & ~0xFFFu), rw = ro + ((image.rodata + 0xFFF) & ~0xFFFu);
    put_set(0x10, BASE, image.text), put(ncch, 0x21C, 0x8000);
    put_set(0x20, ro, image.rodata);
    put_set(0x30, rw, image.data), put(ncch, 0x23C, image.bss);
    std::memcpy(x + 0x200, &id, 8);
    x[0x20D] = uint8_t((x[0x20D] & 0xF0) | 1); // a New 3DS gives it 124 MB
    x[0x20F] = 0x30;
    for (size_t at = 0x370; at < 0x3E0; at += 4)
        if (u32(ncch, 0x200 + at) >> 25 == 0x7E) put(ncch, 0x200 + at, 0xFC00023A); // for this system's kernel
    Bytes files(0x200, 0);
    std::memcpy(files.data(), ".code", 5), put(files, 8, 0), put(files, 12, uint32_t(image.code.size()));
    if (!image.smdh.empty()) std::memcpy(&files[16], "icon", 4), put(files, 24, uint32_t(icon_at)), put(files, 28, uint32_t(image.smdh.size()));
    std::filesystem::create_directories(folder, ec);
    const std::filesystem::path made = folder / "content.tmp";
    {
        std::ofstream o(made, std::ios::binary | std::ios::trunc);
        auto write = [&](const Bytes &b, size_t to) {
            o.write(reinterpret_cast<const char *>(b.data()), std::streamsize(b.size()));
            const Bytes zeros(to - b.size(), 0);
            o.write(reinterpret_cast<const char *>(zeros.data()), std::streamsize(zeros.size()));
        };
        write(ncch, 0xA00), write(files, 0x200), write(image.code, icon_at), write(image.smdh, aligned(image.smdh.size()));
        if (!o) return why = "its program could not be written", 0;
    }
    std::ofstream(folder / "ncch.bin", std::ios::binary).write(reinterpret_cast<const char *>(ncch.data()), 0x200);
    if (!image.smdh.empty())
        std::ofstream(folder / "icon.bin", std::ios::binary).write(reinterpret_cast<const char *>(image.smdh.data()), std::streamsize(image.smdh.size()));
    std::ofstream(folder / "3dsx.txt") << file.filename().string() << "\n";
    std::filesystem::rename(made, folder / "content.cxi", ec);
    if (ec) return why = ec.message(), 0;
    return id;
}

// what the launcher's title runs now (SetTarget, else the launcher itself), used once
inline uint64_t next(const std::filesystem::path &sd, const std::filesystem::path &nand, std::string &what, std::string &why) {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    what = SDL_GetStringProperty(g, "hb.target", "");
    if (what.empty()) {
        what = "/boot.3dsx";
        SDL_SetStringProperty(g, "hb.argv", ""); // hbldr.cpp: just its own name
    }
    SDL_SetStringProperty(g, "hb.target", "");
    SDL_SetStringProperty(g, "hb.running", what.c_str());
    std::string relative = what;
    while (!relative.empty() && relative.front() == '/') relative.erase(0, 1);
    const std::filesystem::path path = std::filesystem::u8path(relative);
    for (const auto &part : path)
        if (part == "..") return why = "a path outside the SD card", 0;
    return title_of(sd / path, nand, why);
}

} // namespace hbldr
