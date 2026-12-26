// HomeMenuCore.dll: the real USA HOME Menu (0004003000008F02), recompiled.
#include "program.h"

#include "launch.h"
#include "lcd_readback.h"
#include "log.h"
#include "memory.h"
#include "title_dialog.h"

#include <mutex>
#include <vector>

namespace hle { void home_library_result(const LibraryApplet *result); }
namespace frontend {
extern bool publish_screens; // prepare_runtime.py: published_screens (for lcd_readback)
}

namespace program {

const uint64_t ID = 0x0004003000008F02;
const char *const NAME = "USA HOME Menu";

void attach(const ModuleHost *host) {
    launch::set_host(host);
    title_dialog::attach();
    lcd_readback::start(); // Save/Load layout reads the LCDs with the CPU
    frontend::publish_screens = true; // the pictures lcd_readback asks the host for
    if (host->suspended_title) launch::resume_state(host->suspended_title);
}

void notify(ModuleNotice what) {
    switch (what) {
    case ModuleNotice::ApplicationClosed: launch::closed(); break;
    case ModuleNotice::PowerButton: hle::home_notify(hle::NOTIFICATION_POWER_BUTTON); break;
    case ModuleNotice::OrderToClose: hle::home_notify(hle::NOTIFICATION_ORDER_TO_CLOSE); break;
    case ModuleNotice::HomeButton: hle::home_notify(hle::NOTIFICATION_HOME_BUTTON); break;
    case ModuleNotice::ApplicationSuspended: launch::suspended(); break;
    }
}

// RGBA rows -> BGR8 as the menu reads a capture: the LCD's columns (screen column x, from the bottom
// of the screen up), 256 pixels apart, in the GPU's 8x8 tiles (Morton order inside each tile), as APT
// leaves them on the console
uint32_t morton(uint32_t x, uint32_t y) {
    static const uint32_t xs[] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static const uint32_t ys[] = {0x00, 0x02, 0x08, 0x0a, 0x20, 0x22, 0x28, 0x2a};
    return xs[x % 8] + ys[y % 8];
}

void put_screen(const uint8_t *rgba, int width, uint32_t address) {
    uint8_t *out = mem::ptr(address);
    for (int x = 0; x < width; x++) {          // the LCD's row
        for (int i = 0; i < CAPTURE_HEIGHT; i++) { // its pixel
            const uint8_t *p = rgba + (size_t(CAPTURE_HEIGHT - 1 - i) * width + x) * 4;
            uint8_t *q = out + (morton(i, x) + (i & ~7) * 8) * 3 + (x & ~7) * hle::CAPTURE_STRIDE;
            q[0] = p[2];
            q[1] = p[1];
            q[2] = p[0];
        }
    }
}

std::mutex capture_lock;
std::vector<uint8_t> pending_top, pending_bottom; // until the menu asks for them

// kept until the menu asks for it: its memory may not be there yet
void capture(const uint8_t *top, const uint8_t *bottom) {
    std::lock_guard lk(capture_lock);
    pending_top.assign(top, top + size_t(CAPTURE_TOP_WIDTH) * CAPTURE_HEIGHT * 4);
    pending_bottom.assign(bottom, bottom + size_t(CAPTURE_BOTTOM_WIDTH) * CAPTURE_HEIGHT * 4);
}

void library_result(const LibraryApplet *result) { hle::home_library_result(result); }

void library_message(const LibraryApplet *) {}

} // namespace program

namespace hle {
void home_write_capture() {
    std::lock_guard lk(program::capture_lock);
    if (program::pending_top.empty()) return;
    program::put_screen(program::pending_top.data(), CAPTURE_TOP_WIDTH, CAPTURE_ADDRESS);
    program::put_screen(program::pending_bottom.data(), CAPTURE_BOTTOM_WIDTH, CAPTURE_ADDRESS + CAPTURE_TOP_SIZE);
    program::pending_top.clear(), program::pending_bottom.clear();
    LOG("home: the application's picture is in VRAM at %#x", CAPTURE_ADDRESS);
}

} // namespace hle
