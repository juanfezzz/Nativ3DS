// Checks cheats.cpp's codes on plain memory (not part of any program; the runtime's headers are stubs).
#include "cheats.h"
#include "luma.h"
#include "memory.h"
#include <SDL3/SDL.h>
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
uint8_t *mem::base;
namespace hle { std::atomic<uint32_t> hid_held{0}, hid_touch{0}; }
namespace luma {
std::filesystem::path sd_root() { return "."; }
std::filesystem::path title_folder(uint64_t) { return "."; }
}
static uint32_t rd(uint32_t a) { uint32_t v; std::memcpy(&v, mem::ptr(a), 4); return v; }
static void wr(uint32_t a, uint32_t v) { std::memcpy(mem::ptr(a), &v, 4); }
static int bad = 0;
static void check(const char *what, uint32_t got, uint32_t want) { if (got != want) bad++, std::printf("WRONG %s: %08x, not %08x\n", what, got, want); }
int main() {
    mem::base = static_cast<uint8_t *>(VirtualAlloc(nullptr, 0x10000000, MEM_RESERVE, PAGE_READWRITE));
    VirtualAlloc(mem::ptr(0x100000), 0x100000, MEM_COMMIT, PAGE_READWRITE);
    std::ofstream("cheats.txt") <<
        "# a comment\n[writes]\n00180000 11223344\n10180004 0000BEEF\n20180006 0000007F\n"
        "[if equal]\n50180010 00000005\n00180014 AAAAAAAA\nD0000000 00000000\n00180018 BBBBBBBB\n"
        "[loop]\nC0000000 00000004\n00180020 00000009\nDC000000 00000004\nD2000000 00000000\n00180034 0000000C\n"
        "[pointer]\nB0180040 00000000\n00000008 CAFECAFE\nD2000000 00000000\n"
        "[keys]\nDD000000 00000003\n00180050 00000001\nD0000000 00000000\n"
        "[bytes]\nE0180060 0000000A\n04030201 08070605\n00000A09 00000000\n00180070 00000077\n"
        "[data]\nD5000000 00000010\nD4000000 00000005\nD6000000 00180080\n"
        "[half, masked]\n90180090 FF000034\n00180094 00000001\nD0000000 00000000\n"
        "[text]\n00100000 12345678\n[bad address]\n0C000000 00000001\n[float]\nF0000000 00000001\nF11800A0 3F800000\n"
        "[nested]\n50180010 00000006\n50180010 00000005\n001800B0 00000001\nD0000000 00000000\n001800B4 00000001\nD2000000 00000000\n001800B8 00000001\n";
    SetEnvironmentVariableA("HOME_CHEATS", "1"), _putenv("HOME_CHEATS=1");
    wr(0x180010, 5), wr(0x180040, 0x181000), wr(0x180090, 0x5534), wr(0x1800A0, 0x40000000);
    cheats::start(1, 0x110000);
    cheats::frame();
    check("write 32", rd(0x180000), 0x11223344), check("write 16, 8", rd(0x180004), 0x007FBEEF);
    check("condition", rd(0x180014), 0xAAAAAAAA), check("after it", rd(0x180018), 0xBBBBBBBB);
    for (int i = 0; i < 4; i++) check("loop", rd(0x180020 + i * 4), 9);
    check("loop's end", rd(0x180030), 0), check("after the loop", rd(0x180034), 0xC);
    check("pointer", rd(0x181008), 0xCAFECAFE), check("keys up", rd(0x180050), 0);
    check("bytes 0", rd(0x180060), 0x04030201), check("bytes 4", rd(0x180064), 0x08070605), check("bytes 8", rd(0x180068), 0x0A09), check("after the bytes", rd(0x180070), 0x77);
    check("data", rd(0x180080), 0x15), check("masked half", rd(0x180094), 1);
    check("text stays", rd(0x100000), 0), check("float", rd(0x1800A0), 0x40400000);
    check("nested", rd(0x1800B0), 0), check("in the outer one", rd(0x1800B4), 0), check("after D2", rd(0x1800B8), 1);
    hle::hid_held = 3;
    cheats::frame();
    check("keys down", rd(0x180050), 1);
    SDL_SetStringProperty(SDL_GetGlobalProperties(), "luma.cheats_on", "0000000000000");
    wr(0x180000, 0), cheats::frame(), check("off", rd(0x180000), 0);
    std::printf("%s", SDL_GetStringProperty(SDL_GetGlobalProperties(), "luma.cheats", ""));
    std::printf(bad ? "%d wrong\n" : "all right\n", bad);
    return bad != 0;
}
