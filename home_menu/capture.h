#pragma once
// A program's picture as APT leaves it for an applet that runs over it (CaptureBufferInfo): each
// screen at its offset, in its framebuffer format, as the LCD reads it: the screen's columns (240
// pixels, from the bottom up), 256 pixels apart, in the GPU's 8x8 tiles (Morton order inside each).
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace capture {

// CaptureBufferInfo: size, 3D, then the upper screen's left and right offsets and format, then the
// lower screen's
struct Info {
    uint32_t size, is_3d;
    uint32_t top_left, top_right, top_format;
    uint32_t bottom_left, bottom_right, bottom_format;
};

// GSP's framebuffer formats
enum : uint32_t { RGBA8 = 0, BGR8 = 1, RGB565 = 2, RGB5A1 = 3, RGBA4 = 4 };

inline uint32_t bytes_per_pixel(uint32_t format) { return format == RGBA8 ? 4 : format == BGR8 ? 3 : 2; }
inline uint32_t screen_size(int width, uint32_t format) { return uint32_t(width) * 256 * bytes_per_pixel(format); }

// the default when the program sent none: BGR8, the upper screen then the lower one
inline Info default_info() {
    const uint32_t top = screen_size(400, BGR8), bottom = screen_size(320, BGR8);
    return {top + bottom, 0, 0, 0, BGR8, top, top, BGR8};
}

inline uint32_t morton(uint32_t x, uint32_t y) {
    static const uint32_t xs[] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static const uint32_t ys[] = {0x00, 0x02, 0x08, 0x0a, 0x20, 0x22, 0x28, 0x2a};
    return xs[x % 8] + ys[y % 8];
}

// RGBA rows (width x 240) into `out`, which has `room` bytes
inline void put_screen(const uint8_t *rgba, int width, uint32_t format, uint8_t *out, size_t room) {
    const uint32_t bpp = bytes_per_pixel(format);
    for (int x = 0; x < width; x++) {   // the LCD's row
        for (int i = 0; i < 240; i++) { // its pixel, from the bottom of the screen
            const uint8_t *p = rgba + (size_t(239 - i) * width + x) * 4;
            const size_t at = size_t(morton(i, x) + (i & ~7) * 8) * bpp + size_t(x & ~7) * 256 * bpp;
            if (at + bpp > room) continue;
            uint8_t *q = out + at;
            const uint32_t r = p[0], g = p[1], b = p[2];
            uint16_t v = 0;
            switch (format) {
            case RGBA8: q[0] = 255, q[1] = uint8_t(b), q[2] = uint8_t(g), q[3] = uint8_t(r); continue;
            case BGR8: q[0] = uint8_t(b), q[1] = uint8_t(g), q[2] = uint8_t(r); continue;
            case RGB565: v = uint16_t(r >> 3 << 11 | g >> 2 << 5 | b >> 3); break;
            case RGB5A1: v = uint16_t(r >> 3 << 11 | g >> 3 << 6 | b >> 3 << 1 | 1); break;
            default: v = uint16_t(r >> 4 << 12 | g >> 4 << 8 | b >> 4 << 4 | 0xF); break;
            }
            std::memcpy(q, &v, 2);
        }
    }
}

// both screens, where `info` places them, into memory of `room` bytes
inline void put(const Info &info, const uint8_t *top, const uint8_t *bottom, uint8_t *out, size_t room) {
    if (top && info.top_left < room) put_screen(top, 400, info.top_format, out + info.top_left, room - info.top_left);
    if (bottom && info.bottom_left < room)
        put_screen(bottom, 320, info.bottom_format, out + info.bottom_left, room - info.bottom_left);
}

} // namespace capture
