// The LCD framebuffers filled when the guest's CPU reads them (lcd_readback.cpp), with the host's
// picture of the screen. LcdRequest is shared with HomeMenu3DS.exe through the SDL global property
// home.lcd_request (plain C: nothing from C++ crosses between the modules).
#pragma once

#include <cstdint>

struct LcdRequest {
    enum : long { IDLE = 0, ASKED = 1, DONE = 2, FAILED = 3 };
    volatile long state; // Interlocked*: the module asks, the host answers
    int screen;          // 0 upper, 1 lower
    int width;           // 400 or 320 (240 lines)
    uint8_t *rgba;       // width x 240 RGBA, top of the screen first, for the host to fill
};

namespace lcd_readback {
// the HOME Menu: from now on the LCD buffers it shows are filled when it reads them
void start();
// before the kernel stops (module.cpp): pages open again, the handler goes
void stop();
// GSP: the screen now shows this buffer
void shown(uint32_t screen, uint32_t addr, uint32_t stride, uint32_t format);
} // namespace lcd_readback
