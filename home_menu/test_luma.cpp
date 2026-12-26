// Checks luma.cpp's LayeredFS on a real RomFS (home_menu/test_luma.cpp is not part of any program):
//   test_luma <content.cxi> <folder>
// every file of the game is found in the new RomFS as the SDK does (through the hash tables) and reads the
// same, or as the folder's file; the folder's new files are there too.
#include "luma.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>
using Bytes = std::vector<uint8_t>;
static uint32_t u32(const Bytes &b, size_t a) { uint32_t v; std::memcpy(&v, &b.at(a + 3) - 3, 4); return v; }
struct Fs {
    std::function<uint64_t(uint64_t, void *, uint64_t)> read;
    Bytes h, dh, dm, fh, fm;
    void open() {
        h.resize(0x28), read(0, h.data(), 0x28);
        Bytes *t[] = {&dh, &dm, &fh, &fm};
        for (int i = 0; i < 4; i++) t[i]->resize(u32(h, 8 + i * 8)), read(u32(h, 4 + i * 8), t[i]->data(), t[i]->size());
    }
    static uint32_t hash(uint32_t p, const std::u16string &n) { uint32_t v = p ^ 123456789; for (char16_t c : n) v = (v >> 5 | v << 27) ^ c; return v; }
    static std::u16string name(const Bytes &t, size_t at) { std::u16string s(u32(t, at) / 2, 0); if (!s.empty()) std::memcpy(s.data(), &t.at(at + 4), s.size() * 2); return s; }
    bool find(const std::u16string &path, uint64_t &off, uint64_t &size) {
        uint32_t dir = 0; size_t from = 0;
        for (;;) {
            const size_t slash = path.find(u'/', from);
            const std::u16string part = path.substr(from, slash - from);
            const bool file = slash == path.npos;
            const Bytes &b = file ? fh : dh, &m = file ? fm : dm;
            uint32_t e = u32(b, hash(dir, part) % (b.size() / 4) * 4);
            while (e != ~0u && !(u32(m, e) == dir && name(m, e + (file ? 0x1C : 0x14)) == part)) e = u32(m, e + (file ? 0x18 : 0x10));
            if (e == ~0u) return false;
            if (file) { std::memcpy(&off, &m[e + 8], 8), std::memcpy(&size, &m[e + 0x10], 8), off += u32(h, 0x24); return true; }
            dir = e, from = slash + 1;
        }
    }
    void list(std::vector<std::u16string> &out, uint32_t d = 0, std::u16string prefix = u"") {
        for (uint32_t f = u32(dm, d + 12); f != ~0u; f = u32(fm, f + 4)) out.push_back(prefix + name(fm, f + 0x1C));
        for (uint32_t c = u32(dm, d + 8); c != ~0u; c = u32(dm, c + 4)) list(out, c, prefix + name(dm, c + 0x14) + u"/");
    }
};
int main(int, char **argv) {
    std::ifstream f(argv[1], std::ios::binary);
    Bytes n(0x200); f.read((char *)n.data(), 0x200);
    const uint64_t romfs = uint64_t(u32(n, 0x1B0)) * 0x200;
    Bytes iv(0x60); f.seekg(std::streamoff(romfs)), f.read((char *)iv.data(), 0x60);
    const uint64_t block = 1ull << u32(iv, 0x4C), base = romfs + (0x60 + u32(iv, 8) + block - 1) / block * block, size = u32(iv, 0x44);
    luma::Layer::Read original = [&](uint64_t at, void *out, uint64_t want) { if (at >= size) return uint64_t(0); want = std::min(want, size - at); f.clear(), f.seekg(std::streamoff(base + at)), f.read((char *)out, std::streamsize(want)); return uint64_t(f.gcount()); };
    auto layer = luma::Layer::make(original, size, std::filesystem::u8path(argv[2]));
    if (!layer) return std::puts("no layer"), 1;
    Fs a, b; a.read = original, b.read = [&](uint64_t at, void *o, uint64_t w) { return layer->read(original, at, o, w); };
    a.open(), b.open();
    std::vector<std::u16string> before, after; a.list(before), b.list(after);
    int bad = 0, equal = 0, changed = 0; uint64_t bytes = 0;
    for (auto &p : after) {
        uint64_t bo, bs, ao = 0, as = 0;
        if (!b.find(p, bo, bs)) { bad++; continue; }
        const bool was = a.find(p, ao, as);
        const auto host = std::filesystem::u8path(argv[2]) / std::filesystem::path(p);
        const uint64_t w = std::min<uint64_t>(bs, 1 << 20);
        Bytes x(w), y(w);
        b.read(bo, x.data(), w);
        if (std::filesystem::is_regular_file(host)) { std::ifstream g(host, std::ios::binary); g.read((char *)y.data(), std::streamsize(w)); changed++; bad += x != y || bs != std::filesystem::file_size(host); }
        else { a.read(ao, y.data(), w); equal++; bad += !was || x != y || as != bs; }
        bytes += w;
    }
    for (auto &p : before) { uint64_t o, s; bad += !b.find(p, o, s); }
    std::printf("%zu files before, %zu after: %d the game's, %d the folder's, %d wrong (%.0f MB read)\n", before.size(), after.size(), equal, changed, bad, double(bytes) / 1e6);
    return bad != 0;
}
