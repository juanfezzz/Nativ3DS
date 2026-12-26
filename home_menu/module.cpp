// A recompiled system title as a module (src/module_api.h) of HomeMenu3DS.exe (host_main.cpp): the
// same in each one; what is the program's own is in program.h (HomeMenuCore.dll: menu_program.cpp,
// ManualApplet.dll: manual_program.cpp).
#include "module_api.h"
#include "program.h"

#include "dump.h"
#include "tls_bridge.h"
#include "console_model.h"
#include "lcd_readback.h"
#include "room_client.h"
#include "friends.h"
#include "frontend/frontend.h"
#include "game_code.h"
#include "host.h"
#include "kernel/kernel.h"
#include "loader.h"
#include "log.h"
#include "luma.h"
#include "cheats.h"
#include "memory.h"
#include "native_build.h"
#include "platform.h"
#include "plugins.h"
#include "video/pica.h"

#include "sdl_track.h"

#include <utility>
#include <set>
#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdio>
#include <cwchar>
#include <cxxabi.h>
#include <map>
#include <mutex>
#include <vector>
#include <algorithm>
#include <cstring>
#include <atomic>
#include <chrono>
#include <thread>
#ifdef _WIN32
#include <tlhelp32.h>
#endif
#include <filesystem>
#include <fstream>
#include <string>
#include <memory>
#include <cctype>
#include <functional>

#ifdef __ANDROID__
namespace pica::gpu {
void stop_warming();
}
#endif

namespace game_code {
const RecompEntry *functions() { return recomp_functions; }
size_t function_count() { return recomp_function_count; }
}

namespace kernel {
void set_paused(bool paused);
bool paused();                // prepare_runtime.py: hang_report
unsigned long timer_thread(); // its Windows thread id
extern void (*missing_code)(uint32_t target, uint32_t lr); // prepare_runtime.py: missing_code
}
namespace hle {
void connection_at_start(); // net.cpp
void csnd_pause(bool paused); // csnd.cpp
void prepare_3dsx(uint32_t end); // hbldr.cpp
extern bool microphone_from_pc; // src/microphone.cpp
extern int microphone_pretend;
void csnd_stop();
extern std::atomic<uint64_t> gsp_vblanks; // prepare_runtime.py: hang_report
void gsp_report(std::FILE *to);
extern std::function<void(const std::string &name, uint32_t at, uint32_t size, const std::vector<uint8_t> &file)> ldr_ro_loaded;
extern std::function<void(const std::vector<uint8_t> &file)> ldr_ro_static;
void boss_stop(); // boss.cpp
void cecd_stop(); // cecd.cpp
void motion_stop(); // motion.cpp
void camera_stop(); // camera.cpp
void camera_pause(bool paused);
}

namespace {
const ModuleHost *host_program = nullptr;
std::filesystem::path title_folder; // nand/title/<id> or system-apps/<id>: an installed title's

// The program jumped to code the recompiler didn't find (a function only reached through a pointer
// it didn't take for one): the interpreter runs it (interpreter.cpp) and the address goes to the
// title's entries.txt (or, in a CRO module, to cro/<name>_<address>.entries.txt), which
// install_title.ps1 hands to the recompiler. The "rebuild" marker says the title's DLL can be better:
// the host builds it again in the background once the program is closed (native_build.h).
// An address learned before and still missing is not rebuilt again (it isn't code the recompiler takes)
struct LoadedModule {
    std::string name;
    uint32_t start, end;
    std::string file; // cro/<file>.cro and .entries.txt
};
std::vector<LoadedModule> loaded_modules;

void rebuild_later(const char *reason) {
    std::ofstream(title_folder / "rebuild", std::ios::app) << reason << "\n";
    LOG("entries: %s: rebuilt when it is closed", reason);
}

// a line at the end of a list of the title's folder; false if it was there
bool add_line(const std::filesystem::path &file, const std::string &line) {
    static std::mutex lock; // any guest thread can come here
    std::lock_guard lk(lock);
    std::string known;
    if (std::ifstream in{file}) known.assign(std::istreambuf_iterator<char>(in), {});
    if (known.find(line) != std::string::npos) return false;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::app) << line << "\n";
    return true;
}

// A CRO module the program loads (ldr_ro.cpp) runs only if it was recompiled at that address
// (cro.py): one this title's module doesn't have yet is kept in its folder (cro/<name>_<address>.cro, as
// the program passed it) with a line in cro_layout.txt, which install_title.ps1 recompiles with the
// program, along with every other module of its RomFS at the same address (cro.py find). Until then it
// is interpreted. Mario Party: The Top 100 has a hundred, one per minigame
void learn_module(const std::string &name, uint32_t at, uint32_t size, const std::vector<uint8_t> &file) {
    std::string safe;
    for (char c : name) safe += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    char base[96];
    std::snprintf(base, sizeof base, "%s_%08x", safe.empty() ? "module" : safe.c_str(), at);
    const std::filesystem::path layout = title_folder / "cro_layout.txt", cro = title_folder / "cro" / (std::string(base) + ".cro");
    std::string known;
    if (std::ifstream in{layout}) known.assign(std::istreambuf_iterator<char>(in), {});
    // no file: ldr:ro found its own table (recompiled at this address, from cro_layout.txt or from
    // home_menu/cro_layout/<id>.txt)
    const bool is_known = file.empty() || known.find(std::string(base) + ".cro") != std::string::npos;
    std::erase_if(loaded_modules, [&](const LoadedModule &m) { return at < m.end && m.start < at + size; }); // unloaded
    loaded_modules.push_back({name, at, at + size, base});
    if (is_known || file.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(cro.parent_path(), ec);
    std::ofstream(cro, std::ios::binary).write(reinterpret_cast<const char *>(file.data()), std::streamsize(file.size()));
    char line[32];
    std::snprintf(line, sizeof line, " %08x\n", at);
    std::ofstream(layout, std::ios::app) << "cro/" << base << ".cro" << line;
    rebuild_later(("the module " + std::string(base) + " is new").c_str());
}

// The program's static.crs (ldr:ro Initialize): the functions it exports to its modules, which the
// modules call by address and the recompiler only finds through it. Kept in the title's folder, where
// install_title.ps1 takes them as entry points (Mario Party: The Top 100 exports 3264, and learning
// them one jump at a time would take a run each); a new or changed one rebuilds the title
void learn_static(const std::vector<uint8_t> &file) {
    const std::filesystem::path crs = title_folder / "static.crs";
    std::string old;
    if (std::ifstream in{crs, std::ios::binary}) old.assign(std::istreambuf_iterator<char>(in), {});
    if (old.size() == file.size() && std::memcmp(old.data(), file.data(), file.size()) == 0) return; // bytes, not chars
    std::ofstream(crs, std::ios::binary).write(reinterpret_cast<const char *>(file.data()), std::streamsize(file.size()));
    rebuild_later("its static.crs is new (what it exports to its modules)");
}

void learn_entry(uint32_t target, uint32_t lr) {
    if (title_folder.empty()) return;
    if (target >= 0x05000000 && target < 0x08000000) { // a plugin's, or code it wrote
        char entry[16];
        std::snprintf(entry, sizeof entry, "%08x", target);
        if (plugins::native && target >= 0x07000100 && target < plugins::image_end() && add_line(title_folder / (plugins::module_name + ".entries.txt"), entry))
            rebuild_later((std::string(entry) + " in its plugin").c_str());
        return;
    }
    char line[16];
    std::snprintf(line, sizeof line, "%08x", target);
    std::filesystem::path file = title_folder / "entries.txt";
    std::string where = "the program";
    for (const LoadedModule &m : loaded_modules)
        if (target >= m.start && target < m.end)
            file = title_folder / "cro" / (m.file + ".entries.txt"), where = "the module " + m.name;
    if (!add_line(file, line)) {
        LOG("entries: %s was learned before and is still not recompiled (lr=%08x)", line, lr);
        return;
    }
    rebuild_later((std::string(line) + " in " + where).c_str());
}

void play(const char *path) {
    hle::microphone_from_pc = true; // mic:u records from the PC's microphone
    // tests: never that one, but silence ("blow": somebody blowing every other second)
    if (const char *m = std::getenv("HOME_NO_MICROPHONE")) hle::microphone_pretend = std::strcmp(m, "blow") ? 1 : 2;
    // an installed update (tools/install_cia.py: update.cxi next to the game), once this module was built
    // from its code (install_title.ps1 leaves native-update there): its code, and its RomFS over the game's
    const std::filesystem::path dump_path = std::filesystem::u8path(path), folder = dump_path.parent_path();
    std::error_code ec;
    // (a built-in application's update is in nand/title)
    const std::filesystem::path update_file =
        (folder.parent_path().filename() == "system-apps" ? native_build::update_folder(program::ID) : folder) / "update.cxi";
    const bool update = std::filesystem::exists(update_file, ec) && std::filesystem::exists(folder / "native-update", ec);
    open_dump(dump_path, update ? update_file : std::filesystem::path());
    if (folder.parent_path().filename() == "title" || folder.parent_path().filename() == "system-apps") {
        title_folder = folder;
        kernel::missing_code = learn_entry;
        hle::ldr_ro_loaded = learn_module;
        hle::ldr_ro_static = learn_static;
    }
    if (dump().program_id() != program::ID)
        fatal("%s is not the %s (%08x%08x)", path, program::NAME, uint32_t(program::ID >> 32), uint32_t(program::ID));
    // the player's Luma3DS files for it: its code as this module was built from it (install_title.ps1),
    // files over its RomFS, its region and language
    if (std::ifstream f{title_folder / "luma-code.bin", std::ios::binary}; !title_folder.empty() && f) {
        dump().replace_code(std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()));
        LOG("luma: the game's code with code.ips/code.bin");
    }
    if (std::error_code ec; !title_folder.empty() && std::filesystem::is_directory(title_folder / "port-romfs", ec))
        dump().layer(title_folder / "port-romfs"); // the port's options inside Settings (settings_port.py)
    luma::apply(program::ID, title_folder);
    // the Internet Browser: its secure connections go through Windows (tls_bridge.h)
    if (program::ID == 0x0004003000009402ULL && !std::getenv("HOME_NO_TLS_BRIDGE")) {
        const char *data = std::getenv("HOME_DATA_DIR");
        const char *base = SDL_GetBasePath();
        std::string dir = base ? base : ".";
        while (dir.size() > 1 && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
        tls_bridge::enable(dump(), data && *data ? std::filesystem::u8path(data)
                                                 : std::filesystem::u8path(dir) / "userdata" / "home-menu");
    }
    // The linear heap of an application made for system 8.0 or later (kernel 2.44) is at 0x30000000, as
    // on the console. The menu and its applets keep the older place, which they were tried with.
    if (const uint32_t kind = uint32_t(program::ID >> 32) & 0xFFFF; kind != 0x0030) {
        const auto &header = dump().exheader();
        for (size_t at = 0x370; at + 4 <= 0x3E0 && at + 4 <= header.size(); at += 4) { // ARM11 kernel descriptors
            uint32_t descriptor;
            std::memcpy(&descriptor, header.data() + at, 4);
            if (descriptor >> 25 == 0x7E && (descriptor & 0xFFFF) >= 0x22C) mem::LINEAR_BASE = 0x30000000;
        }
        LOG("%s: linear memory at %08x", program::NAME, mem::LINEAR_BASE);
    }
    mem::init();
    static GameImage image = load_game();
    if (uint32_t(program::ID >> 32) == 0x00040000) cheats::start(program::ID, mem::CODE_BASE + (dump().exheader()[0x18] | dump().exheader()[0x19] << 8 | dump().exheader()[0x1A] << 16 | dump().exheader()[0x1B] << 24));
    if (uint32_t(program::ID >> 32) == 0x0004000F) hle::prepare_3dsx(uint32_t(mem::page_up(uint64_t(image.data_end) + image.bss_size)));
    kernel::init(image);
    if (uint32_t(program::ID >> 32) == 0x00040000) {
        // a plugin that isn't recompiled in this module yet (install_title.ps1) is, once the game closes; one
        // that prepares its code itself is kept as it is in memory for that
        if (!title_folder.empty() && !std::getenv("HOME_DATA_DIR"))
            plugins::ready = [](const uint8_t *image, size_t size) {
                if (plugins::native) return;
                std::error_code ec;
                const auto kept = title_folder / (plugins::module_name + ".img");
                if (plugins::prepares_itself && !std::filesystem::exists(kept, ec)) {
                    std::ofstream(kept, std::ios::binary).write(reinterpret_cast<const char *>(image), std::streamsize(size));
                    std::filesystem::copy_file(kept, title_folder / "plugin.img", std::filesystem::copy_options::overwrite_existing, ec);
                    rebuild_later("its plugin is new");
                }
            };
        plugins::load(program::ID);
    }
    // SYSCOREVER (+0x10), UNITINFO (+0x14: bit 0 = a retail console; the UDS library puts 0x10 or
    // 0x90 into the local communication id with it, and a real 3DS only finds the first), and the
    // system and base memory regions of a regular 3DS (the application's is set)
    mem::write32(mem::CONFIG_PAGE + 0x10, 2);
    mem::ptr(mem::CONFIG_PAGE + 0x14)[0] = 1;
    hle::connection_at_start();
    mem::write32(mem::CONFIG_PAGE + 0x44, 0x02C00000);
    mem::write32(mem::CONFIG_PAGE + 0x48, 0x01400000);
    // APPMEMTYPE (+0x30) and APPMEMALLOC (+0x40, also the resource limit's memory): what the
    // ExHeader asks for. A New 3DS game (Minecraft: 124 MB) gets its New 3DS mode only on a New 3DS
    // (console_model.cpp); elsewhere, its Old 3DS one
    {
        uint32_t type = image.old_memory_mode, size = 0x04000000;
        switch (image.old_memory_mode) {
        case 2: size = 0x06000000; break; // 96 MB
        case 3: size = 0x05000000; break; // 80 MB
        case 4: size = 0x04800000; break; // 72 MB
        case 5: size = 0x02000000; break; // 32 MB
        default: type = 0; break;         // 64 MB
        }
        if (console_model::is_new() && image.new_memory_mode >= 1 && image.new_memory_mode <= 3) {
            type = 5 + image.new_memory_mode;                                  // 6, 7, 8
            size = image.new_memory_mode == 2 ? 0x0B200000 : 0x07C00000;       // 178 MB, 124 MB
        }
        mem::write32(mem::CONFIG_PAGE + 0x30, type);
        mem::write32(mem::CONFIG_PAGE + 0x40, size);
        // SYSTEM = FCRAM - APPLICATION - BASE (3dbrew, Memory layout): 128 MB and a 20 MB BASE on a 3DS,
        // 256 MB and a 32 MB BASE in the New 3DS modes
        const bool big = type >= 6;
        const uint32_t base = big ? 0x02000000 : 0x01400000, fcram = big ? 0x10000000 : 0x08000000;
        mem::write32(mem::CONFIG_PAGE + 0x44, fcram - size - base);
        mem::write32(mem::CONFIG_PAGE + 0x48, base);
        if (type) LOG("memory: application region of %u MB (mode %u)", size >> 20, type);
    }
    // the shared page's battery state: on the charger, full (the menu draws its icon from here)
    mem::ptr(mem::SHARED_PAGE + 0x85)[0] = 5 << 2 | 1;
    // 3dbrew, Configuration Memory: the kernel and FIRM versions (revision, minor, major: 2.58.0, the
    // last system's; they were 0, an impossible FIRM), PTM's "hardware info written" bit, and the
    // menu's title ID (MENUTID, ACTIVEMENUTID: the USA HOME Menu)
    for (uint32_t at : {0x00u, 0x60u}) {
        uint8_t *v = mem::ptr(mem::CONFIG_PAGE + at);
        v[0] = 0, v[1] = 0, v[2] = 58, v[3] = 2;
    }
    mem::write32(mem::CONFIG_PAGE + 0x64, 2); // FIRM_SYSCOREVER, as SYSCOREVER
    mem::ptr(mem::SHARED_PAGE + 0x86)[0] = 1;
    for (uint32_t at : {0xA0u, 0xA8u}) {
        mem::write32(mem::SHARED_PAGE + at, 0x00008F02);
        mem::write32(mem::SHARED_PAGE + at + 4, 0x00040030);
    }
    kernel::run(image);
}

// ---- the hang report ----
//
// A module that stops getting VBlanks while it isn't paused is stuck (once: "gsp: thread 0's
// interrupt queue is full", its interrupt thread waiting for good on a clear event). After
// HANG_SECONDS without one, this says once, in the log, what everything was doing: the kernel's
// timers, GSP's queues, the guest threads and every native thread's call stack (DLL + offset; the
// timer thread, which raises the VBlanks, is marked). It watches from a thread of its own: the
// timer thread is the one that may be stuck. HOME_HANG_SECONDS changes the wait (0: off).
std::thread hang_watch;
std::atomic<bool> hang_watch_stop{false};

#ifdef _WIN32
// The nearest function symbol before an offset in one of our DLLs, from the COFF symbol table it
// carries (read from the file the first time, only for a report). Empty for DLLs without one.
struct Symbols {
    std::vector<std::pair<uint32_t, std::string>> by_rva; // sorted
};
std::string symbol_at(const char *path, uint32_t rva) {
    static std::map<std::string, Symbols> loaded;
    auto [it, fresh] = loaded.try_emplace(path);
    Symbols &table = it->second;
    if (fresh) {
        std::ifstream f(path, std::ios::binary);
        std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto u32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= b.size()) std::memcpy(&v, &b[at], 4); return v; };
        auto u16 = [&](size_t at) { uint16_t v = 0; if (at + 2 <= b.size()) std::memcpy(&v, &b[at], 2); return v; };
        const uint32_t pe = u32(0x3C);
        if (b.size() > pe + 24 && u32(pe) == 0x4550) {
            const size_t coff = pe + 4;
            const uint32_t symtab = u32(coff + 8), count = u32(coff + 12);
            const uint16_t sections = u16(coff + 2), optional = u16(coff + 16);
            const size_t section_table = coff + 20 + optional;
            const size_t strings = size_t(symtab) + size_t(count) * 18;
            for (uint32_t i = 0; symtab && i < count; i++) {
                const size_t at = symtab + size_t(i) * 18;
                if (at + 18 > b.size()) break;
                const int16_t section = int16_t(u16(at + 12));
                const uint8_t type_hi = uint8_t(u16(at + 14) >> 4), storage = uint8_t(b[at + 16]), aux = uint8_t(b[at + 17]);
                if (section > 0 && section <= sections && (storage == 2 || storage == 3) && (type_hi == 2 || storage == 2)) {
                    std::string name;
                    if (u32(at) == 0) {
                        const size_t o = strings + u32(at + 4);
                        if (o < b.size()) name = &b[o];
                    } else {
                        name.assign(&b[at], strnlen(&b[at], 8));
                    }
                    const uint32_t va = u32(section_table + size_t(section - 1) * 40 + 12);
                    if (!name.empty() && name[0] != '.') table.by_rva.push_back({va + u32(at + 8), name});
                }
                i += aux;
            }
            std::sort(table.by_rva.begin(), table.by_rva.end());
        }
    }
    auto at = std::upper_bound(table.by_rva.begin(), table.by_rva.end(), std::make_pair(rva, std::string("\xff")));
    if (at == table.by_rva.begin()) return "";
    --at;
    std::string name = at->second;
    int status = 0;
    if (char *plain = abi::__cxa_demangle(name.c_str(), nullptr, nullptr, &status)) {
        if (!status) name = plain;
        std::free(plain);
    }
    if (name.size() > 90) name = name.substr(0, 90) + "...";
    char off[24];
    std::snprintf(off, sizeof off, "+%#x", rva - at->first);
    return name + off;
}

std::string where_is(uintptr_t address) {
    HMODULE m = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &m))
        GetModuleFileNameA(m, path, MAX_PATH);
    const char *name = std::strrchr(path, '\\');
    const uint32_t rva = uint32_t(address - uintptr_t(m));
    char text[300];
    std::snprintf(text, sizeof text, "%s+%#x", name ? name + 1 : path, rva);
    // our own DLLs: the function too
    if (m && (std::strstr(path, "HomeMenu") || std::strstr(path, "Applet") || std::strstr(path, "\\titles\\") ||
              std::strstr(path, "\\applets\\")))
        if (std::string f = symbol_at(path, rva); !f.empty()) return std::string(text) + " (" + f + ")";
    return text;
}

// Another thread's native stack. It is suspended only while its frames are read (no allocation,
// no output then: it may hold the heap's or stderr's lock).
int native_frames(DWORD id, uintptr_t *frames, int most) {
    HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
    if (!t) return 0;
    int n = 0;
    if (SuspendThread(t) != DWORD(-1)) {
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(t, &c)) {
            while (n < most && c.Rip) {
                frames[n++] = c.Rip;
                DWORD64 base = 0;
                RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
                if (!f) { // a leaf function: the return address is on top of the stack
                    if (!c.Rsp) break;
                    c.Rip = *reinterpret_cast<DWORD64 *>(c.Rsp);
                    c.Rsp += 8;
                    continue;
                }
                void *handler_data = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &handler_data, &frame, nullptr);
            }
        }
        ResumeThread(t);
    }
    CloseHandle(t);
    return n;
}

void report_hang(int seconds) {
    std::fprintf(stderr, "HANG REPORT: %s has had no VBlank for %d s and isn't paused\n", program::NAME, seconds);
    {
        std::unique_lock lk(kernel::k().lock, std::defer_lock);
        bool locked = false;
        for (int i = 0; i < 20 && !(locked = lk.try_lock()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!locked) {
            std::fprintf(stderr, "kernel: its lock has been held for 200 ms and more (see the stacks below)\n");
        } else {
            const auto &timers = kernel::k().timers;
            const uint64_t now = kernel::ticks();
            if (timers.empty()) std::fprintf(stderr, "kernel: no timers queued\n");
            else
                std::fprintf(stderr, "kernel: %zu timers queued; the next is due in %.1f ms\n", timers.size(),
                             double(int64_t(timers.begin()->first - now)) * 1000.0 / 268111856.0);
            lk.unlock();
        }
    }
    hle::gsp_report(stderr);
    kernel::dump_threads(stderr);
    const DWORD self = GetCurrentThreadId(), timer = DWORD(kernel::timer_thread());
    std::fprintf(stderr, "--- native threads (the timer thread is %lu) ---\n", timer);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == self) continue;
        uintptr_t frames[32];
        const int n = native_frames(te.th32ThreadID, frames, 32);
        std::fprintf(stderr, "thread %lu%s:", te.th32ThreadID, te.th32ThreadID == timer ? " [timer thread]" : "");
        for (int i = 0; i < n; i++) std::fprintf(stderr, "%s%s", i ? " < " : " ", where_is(frames[i]).c_str());
        std::fprintf(stderr, "\n");
    }
    CloseHandle(snap);
    std::fprintf(stderr, "--- end of the hang report ---\n");
    std::fflush(stderr);
}

// HOME_PROFILE=<from>:<seconds>: after <from> seconds, where this program's threads spend the processor:
// each busy thread's stack every 2 ms, then in the log, by thread, the functions it was in (alone, and
// with what they call)
void profile() {
    double from = 0, length = 0;
    if (const char *env = std::getenv("HOME_PROFILE"); !env || std::sscanf(env, "%lf:%lf", &from, &length) != 2) return;
    const auto start = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    while (!hang_watch_stop && elapsed() < from) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    struct Seen {
        HANDLE handle = nullptr;
        ULONG64 cycles = 0;
        int samples = 0;
        std::map<std::vector<uintptr_t>, int> stacks;
    };
    std::map<DWORD, Seen> threads;
    int rounds = 0;
    while (!hang_watch_stop && elapsed() < from + length) {
        if (rounds++ % 250 == 0) {
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 te{};
            te.dwSize = sizeof te;
            for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != GetCurrentThreadId() && !threads.count(te.th32ThreadID))
                    threads[te.th32ThreadID].handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
            CloseHandle(snap);
        }
        for (auto &[id, t] : threads) {
            ULONG64 now = 0;
            if (!t.handle || !QueryThreadCycleTime(t.handle, &now)) continue;
            const ULONG64 used = now - std::exchange(t.cycles, now);
            if (used < 1000000 || used == now) continue; // it slept for most of it
            uintptr_t frames[40];
            const int n = native_frames(id, frames, 40);
            t.samples++;
            if (n) t.stacks[std::vector<uintptr_t>(frames, frames + n)]++;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::fprintf(stderr, "--- profile of %s: %d rounds in %.1f s ---\n", program::NAME, rounds, length);
    for (auto &[id, t] : threads) {
        if (t.handle) CloseHandle(t.handle);
        if (t.samples * 20 < rounds) continue;
        std::map<std::string, int> alone, with;
        for (const auto &[stack, times] : t.stacks) {
            std::set<std::string> once;
            for (size_t i = 0; i < stack.size(); i++) {
                std::string f = where_is(stack[i]);
                if (const size_t at = f.find('('); at != f.npos) f = f.substr(at + 1); // the function without the DLL
                if (const size_t at = f.rfind("+0x"); at != f.npos) f.resize(at);
                if (i == 0) alone[f] += times;
                if (once.insert(f).second) with[f] += times;
            }
        }
        std::fprintf(stderr, "thread %lu: busy in %d%% of the rounds\n", id, t.samples * 100 / rounds);
        for (const auto &[title, all] : {std::pair{"alone", &alone}, std::pair{"with what it calls", &with}}) {
            std::vector<std::pair<int, std::string>> order;
            for (const auto &[f, n] : *all) order.push_back({n, f});
            std::sort(order.rbegin(), order.rend());
            std::fprintf(stderr, "  %s:\n", title);
            for (size_t i = 0; i < order.size() && i < 24; i++) std::fprintf(stderr, "    %5.1f%% %s\n", order[i].first * 100.0 / t.samples, order[i].second.c_str());
        }
    }
    std::fflush(stderr);
}
#else // elsewhere: what the runtime itself knows
void report_hang(int seconds) {
    std::fprintf(stderr, "HANG REPORT: %s has had no VBlank for %d s and isn't paused\n", program::NAME, seconds);
    hle::gsp_report(stderr);
    kernel::dump_threads(stderr);
}
void profile() {}
#endif
std::thread profiler;

void watch_hangs() {
    const char *env = std::getenv("HOME_HANG_SECONDS");
    const int limit = env ? std::atoi(env) : 10;
    if (limit <= 0) return;
    const bool test = std::getenv("HOME_HANG_TEST") != nullptr; // the report once, stuck or not
    uint64_t last = hle::gsp_vblanks.load();
    auto since = std::chrono::steady_clock::now();
    bool told = false;
    while (!hang_watch_stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const uint64_t now = hle::gsp_vblanks.load();
        const auto t = std::chrono::steady_clock::now();
        if (!test && (now != last || now == 0 || kernel::paused())) { // moving, not started yet, or paused on purpose
            last = now, since = t, told = false;
            continue;
        }
        const int still = int(std::chrono::duration_cast<std::chrono::seconds>(t - since).count());
        if (still >= limit && !told) {
            told = true; // once each time it stops
            if (test) hang_watch_stop = true;
            report_hang(still);
        }
    }
}

bool start(const ModuleHost *given) {
    if (given->version != MODULE_VERSION) return false;
    host_program = given;
    auto &c = host::config();
    c.font = std::filesystem::u8path(given->font);
    c.window = given->window, c.renderer = given->renderer, c.device = given->device;
    host::notices().exited = [](int code) { host_program->exited(code); };
    host::notices().failed = [](const char *message) { host_program->failed(message); };
    log_cfg::init();
    fatal_hook = [](const char *message) { luma::write_crash(program::ID, message); };
    program::attach(given);
    try {
        frontend::begin(play, given->image, false, true);
    } catch (const host::Ended &) {
        return false;
    }
    hang_watch_stop = false;
    hang_watch = std::thread(watch_hangs);
    if (std::getenv("HOME_PROFILE")) profiler = std::thread(profile);
    return true;
}

bool frame() {
    try {
        return frontend::frame();
    } catch (const host::Ended &) {
        return false; // the host has been told
    }
}

void pause(bool paused) {
    kernel::set_paused(paused);
    hle::camera_pause(paused);
    frontend::pause_audio(paused);
    hle::csnd_pause(paused);
}

void dump_threads() {
    kernel::write_calls(); // the control command `calls 0`
    kernel::dump_threads();
    hle::gsp_report(stderr);
    // HOME_DUMP_WORDS=<address>:<words>,...: the program's memory, in hexadecimal
    const char *at = std::getenv("HOME_DUMP_WORDS");
    while (at && *at) {
        char *end = nullptr;
        const uint32_t address = uint32_t(std::strtoul(at, &end, 16));
        const uint32_t words = *end == ':' ? uint32_t(std::strtoul(end + 1, &end, 16)) : 16;
        for (uint32_t i = 0; i < words && mem::is_committed(address + i * 4); i++) {
            if (i % 8 == 0) std::fprintf(stderr, "%s%08x:", i ? "\n" : "", address + i * 4);
            std::fprintf(stderr, " %08x", mem::read32(address + i * 4));
        }
        std::fprintf(stderr, "\n");
        if (*end != ',') break;
        at = end + 1;
    }
}

#ifdef _WIN32
void fault(const void *exception_record) {
    const auto *r = static_cast<const EXCEPTION_RECORD *>(exception_record);
    uint32_t guest = 0;
    if (recomp_mem && r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
        mem::guest_address(reinterpret_cast<void *>(r->ExceptionInformation[1]), &guest))
        std::fprintf(stderr, "fatal: guest memory %s fault at %08x\n", r->ExceptionInformation[0] ? "write" : "read",
                     guest);
    luma::write_crash(program::ID, nullptr, guest);
    // the DLL an address is in, and where in it (the fault can be in a driver or a system DLL)
    auto where = [](const void *address) {
        HMODULE m = nullptr;
        wchar_t path[MAX_PATH] = L"?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(address), &m))
            GetModuleFileNameW(m, path, MAX_PATH);
        const wchar_t *name = std::wcsrchr(path, L'\\');
        char text[300];
        std::snprintf(text, sizeof text, "%ls+%#llx", name ? name + 1 : path,
                      (unsigned long long)(uintptr_t(address) - uintptr_t(m)));
        return std::string(text);
    };
    std::fprintf(stderr, "fatal: host exception %08lx at %s\n", r->ExceptionCode, where(r->ExceptionAddress).c_str());
    // the native calls that led there (this runs on the faulting thread)
    void *frames[48];
    const USHORT count = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < count; i++) std::fprintf(stderr, "  native %2u: %s\n", i, where(frames[i]).c_str());
    print_trace();
    kernel::dump_threads();
}
#else
void fault(const void *) { kernel::dump_threads(); }
#endif

void stop() {
    hang_watch_stop = true;
    if (hang_watch.joinable()) hang_watch.join();
    if (profiler.joinable()) profiler.join();
    frontend::pause_audio(true);
    hle::csnd_stop();
    lcd_readback::stop(); // before the kernel stops: the LCD pages open again
    friends::stop(); // its thread signals the guest's events: before the kernel stops
    hle::boss_stop(); // SpotPass's thread too
    hle::cecd_stop();
    hle::motion_stop();
    hle::camera_stop(); // before the DLL is unloaded (its loader lock)
    kernel::stop();
    tls_bridge::stop_all(); // after the guest: no new connections
    room::client_stop(); // after the kernel: its timer thread polled it (local_play.cpp)
    frontend::join_game();
    pica::stop_workers();
#ifdef __ANDROID__
    pica::gpu::stop_warming(); // fast_shaders.py
#endif
    frontend::stop();
    sdl_track::release_all(host_program->device);
    mem::release();
    platform::release_instance();
    log_cfg::stop();
}

void event(const SDL_Event *e) { frontend::event(*e); }

const ModuleApi api{MODULE_VERSION, start, event, frame, pause, program::notify, dump_threads, fault, stop,
                    program::capture, program::library_result, program::library_message};
} // namespace

MODULE_EXPORT const ModuleApi *module_api() { return &api; }
