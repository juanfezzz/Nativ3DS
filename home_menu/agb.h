#pragma once
// Game Boy Advance games on a 3DS (Virtual Console). Their program (.code) isn't a 3DS's: it is the game's own
// ROM, followed by how the console has to show and save it. The console restarts as a GBA (AGB_FIRM) to run
// one; here titles/GBAGame.dll does (home_menu/ds/gba_module.cpp), with nothing to recompile.
//   the last 16 bytes: ".CAA", 1, where the list of sections is, 16 for each; a section: kind (0 the ROM,
//   1 its settings), where, size, 0; settings: 0, the ROM's size, the kind of save memory, the buttons the
//   console presses when it is closed, save timings, how much of a picture stays in the next one, a table of colours
// Used by the modules (titles.cpp), the host and the installer.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace agb {

using Bytes = std::vector<uint8_t>;
inline uint32_t word(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

struct Game {
    Bytes rom;
    uint64_t title = 0;
    int save_kind = -1;   // -1: not said (found out by the emulator)
    int ghosting = 0xFF;  // 0xFF: none of the picture before
    Bytes colours;        // 256 x RGB, or empty
};

namespace detail {
struct Code {
    uint64_t at = 0;
    uint32_t size = 0;
    bool compressed = false;
    uint64_t title = 0;
};
inline bool find_code(std::ifstream &f, Code &c) {
    uint8_t head[0x210], table[0xA0];
    if (!f.read(reinterpret_cast<char *>(head), sizeof head) || std::memcmp(head + 0x100, "NCCH", 4) != 0) return false;
    const uint64_t exefs = uint64_t(word(head + 0x1A0)) * 0x200;
    if (!exefs || !word(head + 0x180) || !f.seekg(std::streamoff(exefs)).read(reinterpret_cast<char *>(table), sizeof table)) return false;
    for (int i = 0; i < 10; i++)
        if (std::memcmp(table + i * 16, ".code\0\0", 8) == 0) {
            c.at = exefs + 0x200 + word(table + i * 16 + 8), c.size = word(table + i * 16 + 12);
            c.compressed = head[0x20D] & 1;
            c.title = uint64_t(word(head + 0x11C)) << 32 | word(head + 0x118);
            return c.size >= 0x20;
        }
    return false;
}
// the console's compression runs backwards: `in` ends where the file does, and the last `wanted` bytes of the
// program (0: all of them) come out first
inline Bytes unpack(const Bytes &in, size_t wanted) {
    if (in.size() < 8) return {};
    const uint32_t end = word(&in[in.size() - 8]), extra = word(&in[in.size() - 4]);
    const size_t packed = end & 0xFFFFFF, footer = end >> 24;
    if (footer < 8 || footer > packed || extra > 0x4000000 || (!wanted && packed > in.size())) return {};
    const size_t limit = packed < in.size() ? in.size() - packed : 0, whole = in.size() + extra;
    if (!wanted) wanted = whole;
    Bytes out(wanted);
    size_t src = in.size() - footer, left = wanted;
    while (src > limit && left) {
        const uint8_t flags = in[--src];
        for (int bit = 0x80; bit && src > limit && left; bit >>= 1) {
            if (!(flags & bit)) {
                out[--left] = in[--src];
                continue;
            }
            if (src < limit + 2) return {};
            src -= 2;
            const int v = in[src] | in[src + 1] << 8;
            const size_t back = size_t(v & 0xFFF) + 3;
            for (int n = (v >> 12) + 3; n > 0 && left; n--) {
                if (left - 1 + back >= wanted) return {};
                left--, out[left] = out[left + back];
            }
        }
    }
    if (left && wanted == whole && left <= in.size()) std::copy(in.begin(), in.begin() + std::ptrdiff_t(left), out.begin()); // stored as it is
    else if (left) return {};
    return out;
}
inline bool is_footer(const uint8_t *p) { return std::memcmp(p, ".CAA", 4) == 0 && word(p + 4) == 1; }
} // namespace detail

// is this NCCH a Game Boy Advance game?
inline bool is_game(const std::filesystem::path &ncch) {
    static std::mutex lock;
    static std::map<std::filesystem::path, std::pair<std::filesystem::file_time_type, bool>> known;
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(ncch, ec);
    if (ec) return false;
    std::lock_guard lk(lock);
    if (const auto it = known.find(ncch); it != known.end() && it->second.first == time) return it->second.second;
    bool yes = false;
    std::ifstream f(ncch, std::ios::binary);
    if (detail::Code c; f && detail::find_code(f, c)) {
        Bytes tail(c.compressed ? std::min<uint32_t>(c.size, 0x1000) : 16);
        if (f.seekg(std::streamoff(c.at + c.size - tail.size())).read(reinterpret_cast<char *>(tail.data()), std::streamsize(tail.size()))) {
            if (c.compressed) tail = detail::unpack(tail, 16);
            yes = tail.size() >= 16 && detail::is_footer(tail.data());
        }
    }
    known[ncch] = {time, yes};
    return yes;
}

inline bool read(const std::filesystem::path &ncch, Game &game, std::string &why) {
    std::ifstream f(ncch, std::ios::binary);
    detail::Code c;
    if (!f || !detail::find_code(f, c)) return why = "it has no program", false;
    Bytes code(c.size);
    if (c.size > 0x4000000 || !f.seekg(std::streamoff(c.at)).read(reinterpret_cast<char *>(code.data()), c.size)) return why = "it can't be read", false;
    if (c.compressed) code = detail::unpack(code, 0);
    if (code.size() < 16 || !detail::is_footer(&code[code.size() - 16])) return why = "it isn't a Game Boy Advance game", false;
    game.title = c.title;
    const uint32_t list = word(&code[code.size() - 8]), size = word(&code[code.size() - 4]);
    for (uint32_t at = 0; at + 16 <= size && uint64_t(list) + at + 16 <= code.size(); at += 16) {
        const uint8_t *s = &code[list + at];
        const uint32_t kind = word(s), from = word(s + 4), n = word(s + 8);
        if (uint64_t(from) + n > code.size()) continue;
        if (kind == 0) game.rom.assign(code.begin() + from, code.begin() + from + n);
        if (kind == 1 && n >= 0x324) {
            const uint8_t *p = &code[from];
            game.save_kind = int(word(p + 8) & 15);
            if (const uint32_t g = word(p + 0x20); g >= 1 && g < 0xFF) game.ghosting = int(g);
            game.colours.assign(p + 0x24, p + 0x324);
        }
    }
    if (game.rom.size() < 0xC0) return why = "its ROM isn't where it says", false;
    return true;
}

} // namespace agb
