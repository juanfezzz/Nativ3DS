// Luma3DS's plugin loader (.3gx): see plugins.h. Written from the behaviour of its sources (file format,
// memory layout, the header the plugin finds at 0x07000000), not from their code.
#include "plugins.h"

#include "dump.h"
#include "game_code.h"
#include "interpreter.h"
#include "log.h"
#include "luma.h"
#include "plugin_file.h"
#include "memory.h"

#include "hle/service.h"
#include "kernel/kernel.h"
#include "video/gpu/gpu.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>

namespace kernel {
bool set_overlay(const std::string &name, uint32_t mapping, bool on); // kernel.cpp (prepare_runtime.py: cro_overlays)
}

namespace plugins {
bool loaded = false, any_changed = false;
std::string module_name;
bool native = false, prepares_itself = false;
std::filesystem::path file;

namespace {
namespace fs = std::filesystem;

constexpr uint32_t HEADER = 0x07000000, HEADER_SIZE = 0x100, HEAP = 0x06000000;
constexpr uint32_t EVENTS = 0x07FF0000;  // the two words the loader and the plugin signal each other with
constexpr uint32_t KERNEL_PAGE = 0xFFFF9000, PROCESS = 0xFFFA0000, CODE_SET = 0xFFFA1000;
constexpr uint32_t CURRENT_PROCESS = 0xFFFF8001;
constexpr uint32_t REGION_SIZES[4] = {5u << 20, 2u << 20, 10u << 20, 5u << 20};

uint32_t word(const std::vector<uint8_t> &f, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= f.size()) std::memcpy(&v, &f[at], 4);
    return v;
}

struct Plugin {
    uint32_t version = 0, flags = 0, checksum = 0, load_args[4] = {};
    uint32_t code_at = 0, rodata_at = 0, data_at = 0, code = 0, rodata = 0, data = 0, bss = 0, load_function = 0;
    std::vector<uint32_t> titles;
};

// "3GX$0001" (without rodata, flags nor a load function) and "3GX$0002"/"3GX$0003"
bool parse(const std::vector<uint8_t> &f, Plugin &p, std::string &why) {
    if (f.size() < 0x60 || std::memcmp(f.data(), "3GX$000", 7)) return why = "it isn't a 3GX plugin", false;
    const char kind = char(f[7]);
    p.version = word(f, 8);
    size_t targets;
    if (kind == '1') {
        p.code = word(f, 0x0C), p.code_at = word(f, 0x10);
        targets = 0x34;
    } else if (kind == '2' || kind == '3') {
        constexpr size_t INFOS = 0x10; // four strings (length, offset), then the flags
        p.flags = word(f, INFOS + 0x20), p.checksum = word(f, INFOS + 0x24);
        for (int i = 0; i < 4; i++) p.load_args[i] = word(f, INFOS + 0x28 + 4 * i);
        constexpr size_t EXE = INFOS + 0x48;
        p.code_at = word(f, EXE), p.rodata_at = word(f, EXE + 4), p.data_at = word(f, EXE + 8);
        p.code = word(f, EXE + 12), p.rodata = word(f, EXE + 16), p.data = word(f, EXE + 20);
        p.bss = word(f, EXE + 24), p.load_function = word(f, EXE + 28);
        targets = EXE + 40;
    } else
        return why = "its format is newer than this loader", false;
    for (uint32_t i = 0, n = std::min<uint32_t>(word(f, targets), 256), at = word(f, targets + 4); i < n; i++)
        p.titles.push_back(word(f, at + 4 * i));
    const uint64_t whole = uint64_t(p.code) + p.rodata + p.data;
    if (!p.code || p.code_at + whole > f.size()) return why = "the file is cut short", false;
    return true;
}

// The kernel's own objects a plugin copies through a "backdoor" function: the current process and its
// code set, with its name, title and id where a New 3DS's and an old one's kernels have them
void kernel_objects(uint64_t title) {
    mem::commit(KERNEL_PAGE, 0x1000);
    mem::commit(PROCESS, 0x2000);
    mem::write32(KERNEL_PAGE + 4, PROCESS);
    for (uint32_t at : {0xB0u, 0xB8u}) {
        mem::write32(PROCESS + at, CODE_SET);
        mem::write32(PROCESS + at + 4, 1); // the process's id, as svcGetProcessId says
    }
    for (uint32_t at : {0x7Cu, 0x84u}) mem::write32(PROCESS + at, CODE_SET + 0x800); // its resource limits
    // pages of its text, constants, and data with bss, from the ExHeader's
    const auto &x = dump().exheader();
    auto field = [&x](size_t at) { uint32_t v = 0; if (at + 4 <= x.size()) std::memcpy(&v, x.data() + at, 4); return v; };
    mem::write32(CODE_SET + 0x44, field(0x14));
    mem::write32(CODE_SET + 0x48, field(0x24));
    mem::write32(CODE_SET + 0x4C, field(0x34) + uint32_t(mem::page_up(field(0x3C)) >> 12));
    std::memcpy(mem::ptr(CODE_SET + 0x50), "game\0\0\0\0", 8);
    std::memcpy(mem::ptr(CODE_SET + 0x5C), &title, 8);
}

uint32_t physical(uint32_t va) {
    if (va >= mem::VRAM_BASE && va < mem::VRAM_BASE + mem::VRAM_SIZE) return va - mem::VRAM_BASE + 0x18000000;
    if (va >= mem::LINEAR_BASE && va < mem::LINEAR_BASE + 0x10000000) return va - mem::LINEAR_BASE + 0x20000000;
    // the rest has none here: its own, which nothing on the console has there (they must be below 0x30000000,
    // or CTRPluginFramework doesn't add bit 31, which the interpreter brings back)
    return va < 0x10200000 && mem::is_committed(va) ? va : 0;
}

} // namespace

static uint32_t image_size = 0, checksum = 0;
constexpr uint32_t SCRATCH = EVENTS + 0x200;
static std::vector<uint8_t> changed_words; // one a word of the text: functions that are interpreted now
static void text_written(uint32_t address, uint32_t bytes);
static void screen_access(uint32_t address);

void load(uint64_t title) {
    if (!SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "luma.plugins", false) && !std::getenv("HOME_PLUGINS")) return;
    const fs::path path = file_for(luma::sd_root(), title);
    if (path.empty()) return;
    std::ifstream in(path, std::ios::binary);
    const std::vector<uint8_t> file(std::istreambuf_iterator<char>(in), {});
    Plugin p;
    std::string why;
    const std::string name = path.filename().string();
    if (!parse(file, p, why)) {
        LOG("plugins: %s: %s", name.c_str(), why.c_str());
        return;
    }
    if (!p.titles.empty() && std::find(p.titles.begin(), p.titles.end(), uint32_t(title)) == p.titles.end())
        {
        LOG("plugins: %s isn't for this title", name.c_str());
        return;
    }
    const uint32_t image = p.code + p.rodata + p.data;
    const uint32_t exe = (HEADER_SIZE + image + p.bss + 0x1000) & ~0xFFFu, region = REGION_SIZES[p.flags >> 2 & 3];
    if (exe >= region) {
        LOG("plugins: %s is too big for its memory", name.c_str());
        return;
    }
    mem::commit(HEADER, exe);
    mem::commit(HEAP, region - exe);
    mem::commit(EVENTS, 0x1000);
    mem::commit(0x05000000, 0x400000); // a New 3DS's extra memory, which plugins find at 0x9F000000
    kernel::k().regions[HEADER] = {exe, 7, 5};
    kernel::k().regions[HEAP] = {region - exe, 7, 5};
    std::memcpy(mem::ptr(HEADER + HEADER_SIZE), &file[p.code_at], image);
    const uint32_t by_default = path.filename() == "default.3gx";
    if (file[7] == '1') { // the older layout: where its path is comes before, and no timeout
        const std::string where = "/luma/plugins/" + (by_default ? std::string() : path.parent_path().filename().string() + "/") + name;
        std::memcpy(mem::ptr(EVENTS + 0x100), where.c_str(), std::min<size_t>(where.size() + 1, 0xFF));
        const uint32_t header[] = {0x24584733, p.version, HEAP, region - exe, exe, physical(EVENTS + 0x100), by_default, EVENTS, EVENTS + 4};
        for (uint32_t i = 0; i < std::size(header); i++) mem::write32(HEADER + 4 * i, header[i]);
    } else {
        const uint32_t header[] = {0x24584733, p.version, HEAP, region - exe, exe, by_default, EVENTS, EVENTS + 4};
        for (uint32_t i = 0; i < std::size(header); i++) mem::write32(HEADER + 4 * i, header[i]);
        const uint64_t reply_timeout = 10000000000ull;
        std::memcpy(mem::ptr(HEADER + 0x28), &reply_timeout, 8);
    }
    kernel_objects(title);
    changed_words.assign(size_t(mem::read32(CODE_SET + 0x44)) << 10, 0);
    interpreter::watch_text(mem::CODE_BASE, uint32_t(changed_words.size() * 4));
    interpreter::hooks.text_written = text_written;
    interpreter::hooks.screen_access = screen_access;
    interpreter::hooks.thread_id = [] { const auto *t = kernel::current_thread(); return t ? t->id : 0u; };
    loaded = true;
    LOG("plugins: %s (format %c, version %#x): %#x bytes at %08x, %#x of memory", name.c_str(), file[7], p.version, exe, HEADER,
        region - exe);
    plugins::file = path, prepares_itself = p.flags & 1, image_size = image;
    if (prepares_itself && p.load_function + 128 <= file.size()) { // up to a nop; it gets the code's place and its arguments
        uint32_t at = SCRATCH;
        for (int i = 0; i < 32 && word(file, p.load_function + 4 * i) != 0xE320F000; i++, at += 4) mem::write32(at, word(file, p.load_function + 4 * i));
        mem::write32(at, 0xE12FFF1E);
        for (int i = 0; i < 4; i++) mem::write32(SCRATCH + 0x100 + 4 * i, p.load_args[i]);
        checksum = p.checksum;
    }
}

uint32_t image_end() { return HEADER + HEADER_SIZE + image_size; }

static uint32_t crc32(const uint8_t *p, size_t n) { // zlib's, as plugin_code.py names it
    uint32_t c = ~0u;
    for (; n--; p++) {
        c ^= *p;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

uint32_t map_again(uint32_t at, uint32_t size, uint32_t now, uint32_t pc) {
    LOG("plugins: memory at %08x is asked for at %08x too, by %08x", now, at, pc);
    mem::commit(at, size);
    // The game's code only sees the real one, so that is where the game has it. A plugin can map it first, and
    // also makes the game's own request (CTRPluginFramework hooks it): Nintendo's library takes the places from
    // 0x10000000 up, and the plugins ones above those
    if (pc >= 0x05000000 && pc < 0x08000000 && now < at && now >= 0x10000000) return interpreter::add_alias(at, size, now), now;
    std::memcpy(mem::ptr(at), mem::ptr(now), size); // the game's comes second: the plugin follows it there
    interpreter::add_alias(now, size, at);
    return at;
}

// ---- the game's code, changed by the plugin ----

bool changed(uint32_t address) {
    const uint32_t at = (address - mem::CODE_BASE) >> 2;
    return address >= mem::CODE_BASE && at < changed_words.size() && changed_words[at];
}

// memory for code within a jump's reach of the title's DLL
static uint8_t *code_near(const void *function) {
    static uint8_t *page = nullptr;
    static size_t used = 0;
    if (!page || used + 32 > 0x10000) {
        page = nullptr, used = 0;
        const uintptr_t middle = reinterpret_cast<uintptr_t>(function) & ~uintptr_t(0xFFFF);
        for (uintptr_t away = 0x10000; away < 0x60000000 && !page; away += 0x10000)
            for (uintptr_t at : {middle - away, middle + away})
                if (!page) page = static_cast<uint8_t *>(VirtualAlloc(reinterpret_cast<void *>(at), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        if (!page) return nullptr;
    }
    used += 32;
    return page + used - 32;
}

// the compiled function goes to the interpreter instead: callers in compiled code call it by its address
static bool divert(void *function, uint32_t address) {
    uint8_t *stub = code_near(function);
    if (!stub) return false;
    void (*const run)(Ctx *, uint32_t) = interpreter::run;
    stub[0] = 0xBA, std::memcpy(stub + 1, &address, 4);                              // mov edx, address
    stub[5] = 0x48, stub[6] = 0xB8, std::memcpy(stub + 7, &run, 8);                  // mov rax, run
    stub[15] = 0xFF, stub[16] = 0xE0;                                                // jmp rax
    const int64_t away = stub - (static_cast<uint8_t *>(function) + 5);
    const int32_t near_by = int32_t(away);
    DWORD before = 0;
    if (away != near_by || !VirtualProtect(function, 5, PAGE_EXECUTE_READWRITE, &before)) return false;
    uint8_t jump[5] = {0xE9};
    std::memcpy(jump + 1, &near_by, 4);
    std::memcpy(function, jump, 5);
    VirtualProtect(function, 5, before, &before);
    FlushInstructionCache(GetCurrentProcess(), function, 5);
    return true;
}

static void text_written(uint32_t address, uint32_t bytes) {
    const RecompEntry *begin = game_code::functions(), *end = begin + game_code::function_count();
    for (uint32_t at = address & ~3u; at < address + bytes; at += 4) {
        const RecompEntry *e = std::upper_bound(begin, end, at, [](uint32_t a, const RecompEntry &f) { return a < f.addr; });
        // the function it is in, and the ones that start before it and may go through it too: up to one that
        // begins as functions do, or that follows a function's end
        while (e != begin) {
            --e;
            if (at - e->addr > 0x4000) break;
            uint8_t &known = changed_words[(e->addr - mem::CODE_BASE) >> 2];
            if (known) break; // and those before it, then
            const bool diverted = divert(reinterpret_cast<void *>(e->fn), e->addr);
            known = 1, any_changed = true;
            interpreter::hooks.generation->fetch_add(1, std::memory_order_acq_rel);
            LOG("plugins: %08x is changed (at %08x): interpreted from now on%s", e->addr, at, diverted ? "" : ", but compiled code still calls the original");
            const uint32_t word = mem::read32(e->addr), before = mem::read32(e->addr - 4);
            if ((word & 0xFFFF4000) == 0xE92D4000 || before == 0xE12FFF1E || (before & 0xFFFF8000) == 0xE8BD8000 || e->addr == at) break;
        }
    }
}

void enter(Ctx *ctx) {
    if (!loaded) return;
    const Ctx before = *ctx;
    if (prepares_itself) {
        ctx->r[0] = HEADER + HEADER_SIZE, ctx->r[1] = HEADER + HEADER_SIZE + image_size, ctx->r[2] = SCRATCH + 0x100;
        interpreter::run(ctx, SCRATCH);
        if (ctx->r[0] != checksum) {
            LOG("plugins: its code is damaged (checksum %08x, it should be %08x): it isn't run", ctx->r[0], checksum);
            *ctx = before, loaded = false;
            return;
        }
        *ctx = before;
    }
    char name[24];
    std::snprintf(name, sizeof name, "plugin_%08x", crc32(mem::ptr(HEADER + HEADER_SIZE), image_size));
    module_name = name, native = kernel::set_overlay(name, HEADER, true) && !std::getenv("HOME_PLUGIN_INTERPRET");
    if (!native) kernel::set_overlay(name, HEADER, false);
    LOG("plugins: the plugin starts (%s, %s)", name, native ? "recompiled" : "interpreted: slow");
    mem::write32(0x1FF800F0, 1); // Luma's word in the configuration page: a plugin is running
    if (ready) ready(mem::ptr(HEADER + HEADER_SIZE), image_size);
    ctx->r[13] -= 0x40; // Luma's hook has the game's registers on the stack, the status word first
    std::memset(mem::ptr(ctx->r[13]), 0, 0x40);
    mem::write32(ctx->r[13], 0x10);
    recomp_call_indirect(ctx, HEADER + HEADER_SIZE);
    *ctx = before;
    LOG("plugins: the game starts");
}

// ---- the screens ----
//
// The game's pictures stay on the GPU; a plugin draws over them with the CPU, in the LCD's buffers. The first
// time it touches a buffer after a new picture, the picture is written there, as on the console. What
// it changes from that goes over the GPU's picture in the window (drawn_over).

struct Buffer {
    uint32_t screen = 0, address = 0, stride = 0, format = 0;
    uint64_t looked = ~0ull, picture = 0; // pica::gpu's counts: at the last look, and of the picture written here
    std::vector<uint8_t> original;        // the picture as written here, until the plugin's changes
    int columns() const { return screen ? 320 : 400; }
    uint32_t bytes() const { return stride * uint32_t(columns()); }
    uint32_t bpp() const { return (format & 7) == 0 ? 4 : (format & 7) == 1 ? 3 : 2; }
};
static Buffer buffers[8];
static std::mutex buffers_lock;
// each screen's registers: its two buffers and which one it shows
static struct { uint32_t buffer[2] = {}, stride = 0, format = 0, shows = 0; } lcd[2];
void (*show_buffer)(uint32_t screen, uint32_t address) = nullptr;

void shown(uint32_t screen, uint32_t address, uint32_t stride, uint32_t format) {
    if (!loaded || !address) return;
    std::lock_guard lk(buffers_lock);
    auto &l = lcd[screen];
    if (l.buffer[l.shows] != address) l.shows ^= 1, l.buffer[l.shows] = address; // a third buffer takes the older's place
    l.stride = stride, l.format = format;
    static int next = 0;
    Buffer *b = std::find_if(std::begin(buffers), std::end(buffers), [&](const Buffer &x) { return x.address == address; });
    if (b == std::end(buffers)) b = &buffers[next++ % 8], *b = Buffer{};
    if (b->screen != screen || b->stride != stride || b->format != format) b->picture = 0, b->looked = ~0ull;
    b->screen = screen, b->address = address, b->stride = stride, b->format = format;
    interpreter::watch_screen(address, b->bytes());
}

static void screen_access(uint32_t address) {
    const uint64_t pictures = pica::gpu::lcd_pictures.load(std::memory_order_acquire);
    for (Buffer &b : buffers) {
        if (address - b.address >= b.bytes() || b.looked == pictures) continue;
        b.looked = pictures;
        std::vector<uint8_t> rgba;
        const uint64_t picture = pica::gpu::read_lcd_picture(b.address, b.columns(), b.picture, rgba);
        static const bool log_screens = std::getenv("HOME_PLUGIN_SCREENS") != nullptr; // each buffer the plugin touches
        if (log_screens) LOG("plugins: touches %08x of screen %u's buffer %08x: picture %llu, had %llu", address, b.screen, b.address, (unsigned long long)picture, (unsigned long long)b.picture);
        if (!picture || picture == b.picture) continue; // none on the GPU, or the one that is here already
        std::lock_guard lk(buffers_lock);
        const uint32_t bpp = b.bpp();
        for (int x = 0; x < b.columns(); x++) {
            uint8_t *d = mem::ptr(b.address + uint32_t(x) * b.stride);
            for (int y = 239; y >= 0; y--, d += bpp) {
                const uint8_t *p = &rgba[(size_t(y) * size_t(b.columns()) + size_t(x)) * 4];
                const uint8_t red = p[0], green = p[1], blue = p[2];
                uint16_t v = 0;
                switch (b.format & 7) {
                case 0: d[0] = 255, d[1] = blue, d[2] = green, d[3] = red; continue;
                case 1: d[0] = blue, d[1] = green, d[2] = red; continue;
                case 2: v = uint16_t(red >> 3 << 11 | green >> 2 << 5 | blue >> 3); break;
                case 3: v = uint16_t(red >> 3 << 11 | green >> 3 << 6 | blue >> 3 << 1 | 1); break;
                default: v = uint16_t(red >> 4 << 12 | green >> 4 << 8 | blue >> 4 << 4 | 15);
                }
                std::memcpy(d, &v, 2);
            }
        }
        b.original.assign(mem::ptr(b.address), mem::ptr(b.address) + b.bytes());
        b.picture = picture;
    }
}

// The plugin copies the game's picture between the two buffers it shows in turns: which of the pictures on the
// GPU this buffer's memory is nearest to goes under (`address` becomes its buffer), the same for both. Each
// over its own, they would take turns between two frames of the game, one of them at the console's size
static const uint8_t *over_picture(uint32_t screen, uint32_t &address, int &pixels, const char *&why) {
    static std::vector<uint8_t> over[2];
    static uint32_t last[2] = {};
    std::lock_guard lk(buffers_lock);
    why = "never touched";
    const Buffer *shown = std::find_if(std::begin(buffers), std::end(buffers), [&](const Buffer &b) { return b.address == address; });
    if (shown == std::end(buffers) || !shown->picture || shown->original.size() != shown->bytes()) return nullptr;
    why = "a newer picture";
    if (pica::gpu::lcd_picture(address) != shown->picture) return nullptr; // not touched yet
    why = "as it was";
    const uint8_t *now = mem::ptr(address);
    if (!std::memcmp(now, shown->original.data(), shown->original.size())) return nullptr;
    const uint32_t bpp = shown->bpp(), stride = shown->stride, format = shown->format & 7;
    const int columns = shown->columns();
    auto differences = [&](const Buffer &b, int most) { // in pixels; it stops at `most`
        int n = 0;
        for (int x = 0; x < columns && n < most; x++) {
            const size_t line = size_t(x) * stride;
            if (!std::memcmp(now + line, &b.original[line], 240 * bpp)) continue;
            for (size_t at = line; at < line + 240 * bpp; at += bpp) n += std::memcmp(now + at, &b.original[at], bpp) != 0;
        }
        return n;
    };
    const Buffer *base = shown;
    int least = differences(*shown, INT_MAX);
    for (const Buffer &b : buffers) {
        if (&b == shown || b.screen != screen || !b.picture || b.stride != stride || b.format != shown->format || b.original.size() != shown->original.size()) continue;
        if (pica::gpu::lcd_picture(b.address) != b.picture) continue;
        // as near as the shown one: the one that was under the last time, or it would change at each refresh
        const bool last_one = b.address == last[screen];
        if (const int n = differences(b, least + last_one); n < least + last_one) base = &b, least = n;
    }
    address = last[screen] = base->address, pixels = least;
    over[screen].assign(size_t(columns) * 240 * 4, 0);
    for (int x = 0; x < columns; x++)
        for (int y = 0; y < 240; y++) {
            const size_t at = size_t(x) * stride + size_t(239 - y) * bpp;
            if (!std::memcmp(now + at, &base->original[at], bpp)) continue;
            uint8_t *p = &over[screen][(size_t(y) * size_t(columns) + size_t(x)) * 4];
            uint32_t v = 0;
            std::memcpy(&v, now + at, bpp);
            auto five = [](uint32_t n) { n &= 31; return uint8_t(n << 3 | n >> 2); };
            switch (format) {
            case 0: p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8); break;
            case 1: p[0] = uint8_t(v >> 16), p[1] = uint8_t(v >> 8), p[2] = uint8_t(v); break;
            case 2: p[0] = five(v >> 11), p[1] = uint8_t((v >> 5 & 63) << 2 | (v >> 9 & 3)), p[2] = five(v); break;
            case 3: p[0] = five(v >> 11), p[1] = five(v >> 6), p[2] = five(v >> 1); break;
            default: p[0] = uint8_t((v >> 12 & 15) * 17), p[1] = uint8_t((v >> 8 & 15) * 17), p[2] = uint8_t((v >> 4 & 15) * 17);
            }
            p[3] = 255;
        }
    return over[screen].data();
}

const uint8_t *drawn_over(uint32_t screen, uint32_t &address) {
    const uint32_t shows = address;
    int pixels = 0;
    const char *why = "";
    const uint8_t *over = over_picture(screen, address, pixels, why);
    // HOME_PLUGIN_SCREENS: what each refresh shows of the plugin, when it changes
    static const bool log_screens = std::getenv("HOME_PLUGIN_SCREENS") != nullptr;
    static int before[2] = {}, same[2] = {};
    static uint32_t under[2] = {};
    if (log_screens && (pixels != before[screen] || address != under[screen])) {
        LOG("plugins: screen %u, buffer %08x over the picture of %08x: %d pixels of the plugin%s%s, after %d refreshes with %d", screen, shows, address, pixels, over ? "" : ": ", over ? "" : why, same[screen], before[screen]);
        before[screen] = pixels, under[screen] = address, same[screen] = 0;
    }
    same[screen]++;
    return over;
}

// 0x90400000: the GPU's and the screens' registers. What was written is what is read
static std::map<uint32_t, uint32_t> registers;
static std::mutex registers_lock;

uint32_t io_read(uint32_t address) {
    if (const uint32_t screen = address >= 0x90400500; address >= 0x90400400 && address < 0x90400600) {
        const uint32_t at = address & 0xFF;
        std::lock_guard lk(buffers_lock);
        const auto &l = lcd[screen];
        if (at == 0x68 || at == 0x94) return physical(l.buffer[0]);
        if (at == 0x6C || at == 0x98) return physical(l.buffer[1]);
        if (at == 0x5C) return (screen ? 320u : 400u) << 16 | 240;
        if (at == 0x70) return l.format;
        if (at == 0x78) return l.shows;
        if (at == 0x90) return l.stride;
    }
    std::lock_guard lk(registers_lock);
    const auto it = registers.find(address);
    static int told = 0;
    if (told < 40) told++, LOG("plugins: reads register %08x", address);
    return it == registers.end() ? 0 : it->second;
}

void io_write(uint32_t address, uint32_t value) {
    if (address == 0x90400478 || address == 0x90400578) { // the plugin shows the buffer it drew in
        const uint32_t screen = address == 0x90400578;
        uint32_t now = 0;
        {
            std::lock_guard lk(buffers_lock);
            lcd[screen].shows = value & 1;
            now = lcd[screen].buffer[value & 1];
        }
        if (static int told = 0; told < 12) told++, LOG("plugins: shows its buffer %u (%08x) of screen %u", value & 1, now, screen);
        if (now && show_buffer) show_buffer(screen, now);
        return;
    }
    if (const uint32_t at = address & 0xFFFFFEFF; at == 0x90400468 || at == 0x9040046C) { // where they are
        std::lock_guard lk(buffers_lock);
        const uint32_t va = value >= 0x18000000 && value < 0x18600000 ? value - 0x18000000 + mem::VRAM_BASE : value - 0x20000000 + mem::LINEAR_BASE;
        lcd[address >= 0x90400500].buffer[at == 0x9040046C] = va;
        return;
    }
    std::lock_guard lk(registers_lock);
    static int told = 0;
    if (told < 40) told++, LOG("plugins: writes register %08x = %08x", address, value);
    registers[address & ~3u] = value;
}

static std::shared_ptr<kernel::Event> exit_event;
static bool exiting = false;
// the newer plugins hear from the loader through a word in memory (Luma's PLG_Event), waited on with the
// arbiter that "plg:ldr" gives them, and answer in the word after it
static kernel::Handle arbiter = 0;
constexpr uint32_t ABOUT_TO_EXIT = 4, WAITING = 0xFFFFFFFF;

void closing() {
    if (!loaded) return;
    std::lock_guard lk(kernel::k().lock);
    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "luma.game_stopped", false);
    kernel::schedule_timer(700000000, [] { // called with the kernel's lock
        bool stopped = false;
        for (const auto &t : kernel::k().threads) stopped |= t->stopped && t->state != kernel::ThreadState::Dead;
        if (!stopped) return;
        LOG("plugins: the game stands still under the plugin's menu: it is closed as it is");
        if (exit_event && !exiting) exiting = true, exit_event->signal();
        kernel::schedule_timer(1500000000, [] { SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "luma.game_stopped", true); });
    });
}

bool svc(Ctx *c, uint32_t number, const Lock &lock, uint32_t &result) {
    result = 0;
    switch (number) {
    case 0x03: { // the game ends: the plugin hears of it first and saves its settings, as Luma's kernel does
        if (exiting || (!exit_event && !arbiter)) return false;
        exiting = true;
        if (!exit_event) {
            const uint32_t pc = c->r[15];
            mem::write32(EVENTS, ABOUT_TO_EXIT), mem::write32(EVENTS + 4, WAITING);
            lock.unlock(lock.of);
            c->r[0] = arbiter, c->r[1] = EVENTS, c->r[2] = 0, c->r[3] = 1, c->r[4] = c->r[5] = 0; // wakes who waits on it
            recomp_svc(c, 0x22, pc);
            for (int i = 0; i < 200 && mem::read32(EVENTS + 4) == WAITING; i++) {
                c->r[0] = 10000000, c->r[1] = 0;
                recomp_svc(c, 0x0A, pc);
            }
            lock.relock(lock.of);
            LOG("plugins: the plugin has %s", mem::read32(EVENTS + 4) == WAITING ? "not answered" : "ended");
            return false;
        }
        kernel::Thread *waits = exit_event->waiters.empty() ? nullptr : exit_event->waiters.front();
        exit_event->signal();
        const uint32_t pc = c->r[15];
        lock.unlock(lock.of);
        for (int i = 0; i < 200 && waits && waits->state != kernel::ThreadState::Dead; i++) { // 2 s at most
            c->r[0] = 10000000, c->r[1] = 0;
            recomp_svc(c, 0x0A, pc);
        }
        lock.relock(lock.of);
        LOG("plugins: the plugin has %s", waits && waits->state == kernel::ThreadState::Dead ? "ended" : "not ended by itself");
        return false;
    }
    case 0x33: // OpenProcess(id): only the game is here (a plugin patches the fs module to open files anywhere)
        if (c->r[1] == 1) return false;
        result = 0xD9001818;
        return true;
    case 0x80: { // CustomBackdoor(function, arguments...): it runs as the kernel
        const uint32_t function = c->r[0], lr = c->r[14], r1 = c->r[1], r2 = c->r[2], r3 = c->r[3];
        c->r[0] = r1, c->r[1] = r2, c->r[2] = r3;
        lock.unlock(lock.of);
        recomp_call_indirect(c, function);
        lock.relock(lock.of);
        result = c->r[0];
        c->r[1] = r1, c->r[2] = r2, c->r[3] = r3, c->r[14] = lr;
        return true;
    }
    case 0x90: // ConvertVAToPA(address, write)
        result = physical(c->r[0]);
        return true;
    case 0xA0: { // MapProcessMemoryEx(process, destination, source process, source, size)
        const uint32_t to = c->r[1], from = c->r[3], size = uint32_t(mem::page_up(c->r[4]));
        LOG("plugins: MapProcessMemoryEx(%08x, %08x, %08x, %08x, %#x)", c->r[0], to, c->r[2], from, size);
        // 0xFFFFFFF2: the newer form, with flags in r5 and the process in r6
        const uint32_t process = c->r[0] == 0xFFFFFFF2 ? c->r[6] : c->r[0];
        if (process != CURRENT_PROCESS || c->r[2] != CURRENT_PROCESS || !mem::is_committed(from)) {
            result = 0xD8E007F7;
            return true;
        }
        mem::commit(to, size); // only the plugin, interpreted, looks there
        interpreter::add_alias(to, size, from);
        kernel::k().regions[to] = {size, 7, 5};
        return true;
    }
    case 0xA1: return true; // UnmapProcessMemoryEx
    case 0xA3: { // ControlMemoryUnsafe(out, address, size, operation, permissions): memory where it says
        const uint32_t at = c->r[1], size = uint32_t(mem::page_up(c->r[2])), operation = c->r[3] & 0xFF;
        LOG("plugins: ControlMemoryUnsafe(%08x, %08x, %#x, %u)", c->r[0], at, size, operation);
        if (operation == 3) mem::commit(at, size), kernel::k().regions[at] = {size, 7, 5};
        else if (operation == 1) kernel::k().regions.erase(at);
        if (c->r[0]) mem::write32(c->r[0], at);
        return true;
    }
    case 0xB2: // TranslateHandle: there is no kernel object behind a handle here
        c->r[1] = 0, result = 0xD8E007F7;
        return true;
    case 0xB3: {            // ControlProcess(process, operation, a, b)
        const uint32_t operation = c->r[1];
        if (operation == 2 || operation == 3) { // an event for: the memory map changes, the process ends
            auto event = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, operation == 2 ? "memory map changed" : "process ends");
            if (operation == 3) exit_event = event;
            mem::write32(c->r[2], kernel::add_handle(event));
        } else if (operation == 4) { // GetPAFromVA(out, address)
            mem::write32(c->r[2], physical(c->r[3]));
        } else if (operation == 5) { // ScheduleThreads(pause or resume, predicate(thread)): the game stands still
            const uint32_t predicate = c->r[3];
            const bool stop = c->r[2] != 0;
            const Ctx before = *c;
            const auto threads = kernel::k().threads; // as they are now
            for (const auto &t : threads) {
                if (t.get() == kernel::current_thread() || t->state == kernel::ThreadState::Dead) continue;
                if (!stop && !t->stopped) continue;
                bool chosen = true;
                if (predicate) { // it looks for its own mark in the thread's local storage, +0x94 of a KThread
                    mem::write32(CODE_SET + 0xA00 + 0x94, t->ctx.tls);
                    c->r[0] = CODE_SET + 0xA00;
                    lock.unlock(lock.of);
                    recomp_call_indirect(c, predicate);
                    lock.relock(lock.of);
                    chosen = c->r[0] != 0;
                }
                if (chosen) t->stopped = stop;
            }
            game_stopped = stop;
            *c = before;
        } else if (operation != 1) { // 1: all its memory can be written and executed, which it can
            LOG("plugins: ControlProcess(%08x, %u, %08x, %08x)", c->r[0], operation, c->r[2], c->r[3]);
        }
        return true;
    }
    default: return false;
    }
}

} // namespace plugins

// ---- "plg:ldr", Rosalina's port for plugins ----

namespace hle {
struct PluginPort : Service {
    PluginPort() : Service("plg:ldr") {}
    static std::string text(uint32_t at) {
        std::string s;
        for (int i = 0; at && i < 1024 && *mem::ptr(at + i); i++) s += char(*mem::ptr(at + i));
        return s;
    }
    void handle(Request &req) override {
        switch (req.id()) {
        case 2: req.reply(2, 0).push(1); break; // IsEnabled
        case 8: req.reply(2, 0).push(1u << 24 | 0u << 16 | 3u << 8); break; // its version, 1.0.3
        case 9: { // GetArbiter
            if (!plugins::arbiter) plugins::arbiter = kernel::add_handle(std::make_shared<kernel::AddressArbiter>());
            auto r = req.reply(1, 2);
            r.push_handles({plugins::arbiter});
            break;
        }
        case 10: { // GetPluginPath(buffer of 255 bytes)
            const auto &f = plugins::file;
            const std::string own = f.parent_path().filename().string(), path = "/luma/plugins/" + (own == "plugins" ? "" : own + "/") + f.filename().string();
            const uint32_t to = req.arg(1), descriptor = req.arg(0);
            std::memcpy(mem::ptr(to), path.c_str(), std::min<size_t>(path.size() + 1, 255));
            auto r = req.reply(1, 2);
            r.push(descriptor), r.push(to);
            break;
        }
        case 5: { // a list to choose from, in Rosalina: nothing is changed
            const uint32_t descriptor = req.arg(1), states = req.arg(2);
            auto r = req.reply(1, 2);
            r.push(descriptor), r.push(states);
            break;
        }
        case 6: case 7: // a message (7: with an error code)
            LOG("plugins: it says: %s: %s", text(req.arg(req.id() == 7 ? 2 : 1)).c_str(), text(req.arg(req.id() == 7 ? 4 : 3)).c_str());
            req.reply(1, 0);
            break;
        // turning the loader on or off, the next plugin, Rosalina's menu, and moving the plugin out of memory
        // under the HOME Menu, which has its own here
        case 3: case 4: case 11: case 12: case 13: case 14: req.reply(1, 0); break;
        default: req.reply(1, 0, 0xD900182F);
        }
    }
};

std::shared_ptr<Service> plugin_loader() {
    static auto s = std::make_shared<PluginPort>();
    return plugins::loaded ? s : nullptr;
}
} // namespace hle
