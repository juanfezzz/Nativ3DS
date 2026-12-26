// The LCD framebuffers as the CPU reads them, only when it does. Display transfers to the LCDs stay on
// the GPU (lcd_crop in prepare_runtime.py): the guest's framebuffer memory is never written. The
// HOME Menu reads its own (the top one at 0x1F1E6000, the lower at 0x1F48F000) with the CPU for the
// "current layout" pictures of Save/Load layout, which came out black. Each buffer the guest shows
// (GSP set_buffer) has its pages made inaccessible; the first CPU access faults, and from a guest
// thread the host draws the screen as it is now (the module's published LCD texture, home.top_screen /
// home.bottom_screen, read by the host's renderer: lcd_readback_request in host_main.cpp), written in
// the framebuffer's format and layout (its columns, from the bottom of the screen up) before the pages
// open again. Any other thread (the runtime's own copies) just gets the pages back. Only where
// lcd_readback::start was called (the HOME Menu): nothing changes for the other programs.
#include "lcd_readback.h"

#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <SDL3/SDL.h>
#include <windows.h>
#ifdef __ANDROID__
#include <cerrno>
#include <csignal>
#include <sys/mman.h>
#include <unistd.h>
#undef PAGE_SIZE
#endif

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

extern "C" uint8_t *recomp_mem;

namespace lcd_readback {
namespace {

#ifdef __ANDROID__
const uint32_t PAGE = uint32_t(sysconf(_SC_PAGESIZE)); // 16 KB on some phones
#else
constexpr uint32_t PAGE = 0x1000;
#endif
constexpr int WIDTHS[2] = {400, 320}; // the LCD's columns: top, lower

struct Watched {
    uint32_t addr = 0, stride = 0, format = 0;
    uint32_t first_page = 0, end_page = 0; // protected pages (guest addresses), 0 = none
};

std::mutex lock;
Watched watched[2];
PVOID handler = nullptr;
std::atomic<bool> running{false};
LcdRequest request; // shared with the host through the property home.lcd_request

uint32_t bytes_per_pixel(uint32_t format) {
    switch (format & 7) {
    case 0: return 4;          // RGBA8
    case 1: return 3;          // BGR8
    default: return 2;         // RGB565, RGB5A1, RGBA4
    }
}

void set_access(uint32_t first, uint32_t end, DWORD protection) {
    if (end <= first) return;
#ifdef __ANDROID__
    mprotect(recomp_mem + first, end - first, protection == PAGE_NOACCESS ? PROT_NONE : PROT_READ | PROT_WRITE);
#else
    DWORD old = 0;
    VirtualProtect(recomp_mem + first, end - first, protection, &old);
#endif
}

// with `lock`: the pages of watched[screen] open again
void release(int screen) {
    Watched &w = watched[screen];
    if (!w.end_page) return;
    set_access(w.first_page, w.end_page, PAGE_READWRITE);
    w.first_page = w.end_page = 0;
}

// RGBA rows (top of the screen first) -> the framebuffer: column x at x * stride, from the bottom up
void write_screen(const Watched &w, int screen, const uint8_t *rgba) {
    const int width = WIDTHS[screen];
    const uint32_t bpp = bytes_per_pixel(w.format);
    for (int x = 0; x < width; x++) {
        uint8_t *column = recomp_mem + w.addr + uint32_t(x) * w.stride;
        for (int y = 0; y < 240; y++) {
            const uint8_t *p = rgba + (size_t(y) * width + x) * 4;
            uint8_t *d = column + uint32_t(239 - y) * bpp;
            const uint8_t r = p[0], g = p[1], b = p[2];
            switch (w.format & 7) {
            case 0: d[0] = 0xFF, d[1] = b, d[2] = g, d[3] = r; break;
            case 1: d[0] = b, d[1] = g, d[2] = r; break;
            case 2: {
                const uint16_t v = uint16_t((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
                std::memcpy(d, &v, 2);
                break;
            }
            case 3: {
                const uint16_t v = uint16_t((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | 1);
                std::memcpy(d, &v, 2);
                break;
            }
            default: {
                const uint16_t v = uint16_t((r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | 0xF);
                std::memcpy(d, &v, 2);
            }
            }
        }
    }
}

// the program's code (the guest's threads, also the first one, which runs on the module's own
// thread) rather than the kernel's timer thread, the only other one that reads these buffers (GSP's
// copy to the window when the GPU has no frame for them)
bool on_guest_thread() {
    return std::this_thread::get_id() != kernel::k().timer_thread.get_id();
}

// asks the host for the screen as shown now (RGBA, WIDTHS[screen] x 240); false if it didn't answer
bool picture_from_host(int screen, std::vector<uint8_t> &rgba) {
    rgba.assign(size_t(WIDTHS[screen]) * 240 * 4, 0);
    request.screen = screen;
    request.width = WIDTHS[screen];
    request.rgba = rgba.data();
    InterlockedExchange(&request.state, long(LcdRequest::ASKED));
    const uint64_t until = SDL_GetTicks() + 1000;
    while (InterlockedCompareExchange(&request.state, 0, 0) == LcdRequest::ASKED && SDL_GetTicks() < until) Sleep(1);
    const LONG state = InterlockedExchange(&request.state, LcdRequest::IDLE);
    request.rgba = nullptr;
    return state == LcdRequest::DONE;
}

LONG CALLBACK on_fault(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->ExceptionRecord->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t at = uintptr_t(e->ExceptionRecord->ExceptionInformation[1]);
    if (at < uintptr_t(recomp_mem) || at - uintptr_t(recomp_mem) >= 0x100000000ull) return EXCEPTION_CONTINUE_SEARCH;
    const uint32_t guest = uint32_t(at - uintptr_t(recomp_mem));
    std::unique_lock lk(lock);
    int screen = -1;
    for (int s = 0; s < 2; s++)
        if (watched[s].end_page && guest >= watched[s].first_page && guest < watched[s].end_page) screen = s;
    if (screen < 0) return EXCEPTION_CONTINUE_SEARCH;
    const Watched w = watched[screen];
    release(screen);
    const uint32_t size = WIDTHS[screen] * w.stride;
    if (!on_guest_thread() || guest < w.addr || guest >= w.addr + size) {
        static int told = 0;
        if (told++ < 6) LOG("lcd: %08x touched by %s: pages opened", guest, on_guest_thread() ? "a guest thread outside the buffer" : "another thread");
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // the program reads what it shows: the picture comes from the host (without our lock: the host's
    // loop must not wait on it)
    lk.unlock();
    std::vector<uint8_t> rgba;
    if (picture_from_host(screen, rgba)) {
        write_screen(w, screen, rgba.data());
        static int told = 0;
        if (told++ < 4) LOG("lcd: the program reads its %s LCD (%08x): the shown picture is written there", screen ? "lower" : "upper", w.addr);
    } else {
        LOG("lcd: no picture of the %s LCD from the host", screen ? "lower" : "upper");
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

#ifdef __ANDROID__ // the same with a signal
struct sigaction before[2];
void on_signal(int number, siginfo_t *info, void *context) {
    const int saved = errno;
    EXCEPTION_RECORD record{};
    record.ExceptionCode = DWORD(EXCEPTION_ACCESS_VIOLATION), record.NumberParameters = 2;
    record.ExceptionInformation[1] = uintptr_t(info->si_addr);
    EXCEPTION_POINTERS pointers{&record, nullptr};
    const bool ours = on_fault(&pointers) == EXCEPTION_CONTINUE_EXECUTION;
    errno = saved;
    if (ours) return;
    const struct sigaction &other = before[number == SIGBUS];
    if (other.sa_flags & SA_SIGINFO && other.sa_sigaction) other.sa_sigaction(number, info, context);
    else if (other.sa_handler != SIG_DFL && other.sa_handler != SIG_IGN) other.sa_handler(number);
    else sigaction(number, &other, nullptr); // it happens again, without this handler
}
#endif

} // namespace

void start() {
    std::lock_guard lk(lock);
    if (running) return;
    request = {};
    SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.lcd_request", &request);
#ifdef __ANDROID__
    struct sigaction action{};
    action.sa_sigaction = on_signal, action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &action, &before[0]), sigaction(SIGBUS, &action, &before[1]);
#else
    handler = AddVectoredExceptionHandler(1, on_fault);
#endif
    running = true;
}

void stop() {
    std::lock_guard lk(lock);
    if (!running) return;
    running = false;
    for (int s = 0; s < 2; s++) release(s);
    SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.lcd_request", nullptr);
#ifdef __ANDROID__
    sigaction(SIGSEGV, &before[0], nullptr), sigaction(SIGBUS, &before[1], nullptr); // this module may be unloaded next
#endif
    if (handler) RemoveVectoredExceptionHandler(handler), handler = nullptr;
}

void shown(uint32_t screen, uint32_t addr, uint32_t stride, uint32_t format) {
    if (!running.load(std::memory_order_relaxed) || screen > 1 || !stride) return;
    // GSP gets the physical address: VRAM is at 0x18000000 there, 0x1F000000 for the program
    if (addr >= 0x18000000 && addr < 0x18600000) addr = addr - 0x18000000 + 0x1F000000;
    {
        static bool told[2];
        if (!told[screen]) told[screen] = true, LOG("lcd: the %s LCD shows %08x (stride %u, format %u): read on demand", screen ? "lower" : "upper", addr, stride, format);
    }
    const uint32_t size = WIDTHS[screen] * stride;
    if (addr < 0x1F000000 || addr + size > 0x1F600000) return; // VRAM only: the GPU's LCD buffers
    std::lock_guard lk(lock);
    Watched &w = watched[screen];
    uint32_t first = addr & ~(PAGE - 1), end = (addr + size + PAGE - 1) & ~(PAGE - 1);
    if (PAGE > 0x1000) // large pages: only those with nothing else in them, or a neighbour's use would open them all
        first = (addr + PAGE - 1) & ~(PAGE - 1), end = (addr + size) & ~(PAGE - 1);
    if (w.end_page && w.first_page == first && w.end_page == end && w.format == format && w.stride == stride) return;
    release(screen);
    // the other screen's pages may share one at the edges: released first, protected again below
    w = {addr, stride, format, first, end};
    set_access(first, end, PAGE_NOACCESS);
}

} // namespace lcd_readback
