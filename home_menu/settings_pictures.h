#pragma once
// The pictures of the port's pages of Settings (settings_port.cpp), in the window of the upper screen. Nothing in
// them is made up: small pictures of the user's own HOME Menu, as its templates have (the host keeps them:
// keep_menu_screens in host_main.cpp), placed as the window would place them, and Settings' own drawings
// (settings_port.py takes them out of the user's copy: the consoles, the hand...).
#include "split_view.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace settings_pictures {

constexpr int WIDE = 512, HIGH = 256;              // the texture
constexpr float UNITS = 192, SCALE = WIDE / UNITS; // what the drawings are measured in; 0, 0 is the middle

struct Sprite {
    int w = 0, h = 0;
    std::vector<uint8_t> dots; // light, alpha
};
inline std::map<std::string, Sprite> sprites;

inline void load(const std::string &file) {
    if (!sprites.empty()) return;
    std::ifstream in(file, std::ios::binary);
    char name[16];
    while (in.read(name, sizeof name)) {
        uint16_t size[2];
        if (!in.read(reinterpret_cast<char *>(size), 4)) break;
        Sprite s{size[0], size[1], std::vector<uint8_t>(size_t(size[0]) * size[1] * 2)};
        if (!in.read(reinterpret_cast<char *>(s.dots.data()), std::streamsize(s.dots.size()))) break;
        sprites[std::string(name, strnlen(name, sizeof name))] = std::move(s);
    }
}

struct Photo { // one of the console's screens, RGBA
    const uint8_t *dots = nullptr;
    int w = 0, h = 0;
    bool colour(float x, float y, float *rgb) const { // 0 to 1
        const float fx = std::clamp(x * float(w) - 0.5f, 0.0f, float(w) - 1.001f), fy = std::clamp(y * float(h) - 0.5f, 0.0f, float(h) - 1.001f);
        const int ix = int(fx), iy = int(fy);
        const float u = fx - float(ix), v = fy - float(iy);
        const uint8_t *p = dots + (size_t(iy) * w + ix) * 4, *q = p + size_t(w) * 4;
        for (int i = 0; i < 3; i++) rgb[i] = (p[i] * (1 - u) + p[i + 4] * u) * (1 - v) + (q[i] * (1 - u) + q[i + 4] * u) * v;
        return true;
    }
};
inline Photo upper_photo, lower_photo; // none: Settings' drawings in their place
inline uint32_t behind = 0;            // the backdrop chosen (split_view.h)
inline const uint8_t *icons = nullptr; // of the last games: 48x48 RGBA each

struct Colour {
    float r, g, b;
};
constexpr Colour of(uint32_t rgb) { return {float(rgb >> 16 & 255), float(rgb >> 8 & 255), float(rgb & 255)}; }
constexpr Colour LINE = of(0x333333), WHITE = of(0xffffff), GREY = of(0xc8c8c8), BROWN = of(0x746a4c); // the drawings' own

struct Box {
    float x, y, w, h, r, turn = 0;
};

class Canvas {
public:
    Canvas() : pixels_(size_t(WIDE) * HIGH, Pixel{WHITE, 0}) {}

    void box(const Box &b, Colour p, float grow = 0, float alpha = 1) {
        const float c = std::cos(b.turn * 0.0174533f), s = std::sin(b.turn * 0.0174533f), w = b.w + 2 * grow, h = b.h + 2 * grow, r = b.r + grow;
        const float reach = b.turn != 0 ? std::hypot(w, h) / 2 : std::max(w, h) / 2;
        area(b.x - reach, b.y - reach, b.x + reach, b.y + reach, alpha, p, [=](float x, float y) {
            const float px = (x - b.x) * c + (y - b.y) * s, py = (y - b.y) * c - (x - b.x) * s;
            const float dx = std::abs(px) - w / 2 + r, dy = std::abs(py) - h / 2 + r;
            return std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r;
        });
    }
    // boxes as one thing: a white edge, the line, the inside
    void art(const std::vector<Box> &boxes, Colour inside = WHITE, float line = 1.3f) {
        for (const Box &b : boxes) box(b, WHITE, line + 0.9f);
        for (const Box &b : boxes) box(b, LINE, line);
        for (const Box &b : boxes) box(b, inside);
    }
    void line(float x0, float y0, float x1, float y1, float wide, Colour p) {
        box({(x0 + x1) / 2, (y0 + y1) / 2, std::hypot(x1 - x0, y1 - y0) + wide, wide, wide / 2, std::atan2(y1 - y0, x1 - x0) * 57.29578f}, p);
    }
    // one of Settings' drawings, from its middle. `ink`: its dark parts in another colour
    void sprite(const std::string &name, float cx, float cy, float scale, float narrow = 1, const Colour *ink = nullptr, float alpha = 1, float turn = 0) {
        const auto found = sprites.find(name);
        if (found == sprites.end()) return;
        const Sprite &s = found->second;
        const float c = std::cos(turn * 0.0174533f), n = std::sin(turn * 0.0174533f);
        const float reach = std::hypot(float(s.w), float(s.h)) * scale / 2;
        for (int y = dot(cy - reach, HIGH); y <= dot(cy + reach, HIGH); y++)
            for (int x = dot(cx - reach, WIDE); x <= dot(cx + reach, WIDE); x++) {
                const float ux = unit(x, WIDE) - cx, uy = unit(y, HIGH) - cy;
                float light, a;
                sample(s, (ux * c + uy * n) / (scale * narrow) + float(s.w) / 2 - 0.5f, (uy * c - ux * n) / scale + float(s.h) / 2 - 0.5f, light, a);
                if (a <= 0) continue;
                const float l = light / 255;
                put(x, y, ink ? Colour{ink->r + (255 - ink->r) * l, ink->g + (255 - ink->g) * l, ink->b + (255 - ink->b) * l} : Colour{light, light, light}, a * alpha);
            }
    }

    // `with`: (how far across, how far down, the colour), for each dot of a box
    template <class F> void fill(float cx, float cy, float w, float h, F with) {
        const float half = 0.5f / SCALE;
        for (int y = dot(cy - h / 2, HIGH); y <= dot(cy + h / 2, HIGH); y++)
            for (int x = dot(cx - w / 2, WIDE); x <= dot(cx + w / 2, WIDE); x++) {
                const float ux = unit(x, WIDE) - cx + w / 2, uy = unit(y, HIGH) - cy + h / 2;
                const float a = std::clamp((std::min({ux, w - ux, uy, h - uy}) + half) * SCALE, 0.0f, 1.0f);
                if (a <= 0) continue;
                float sum[3] = {};
                for (int i = 0; i < 9; i++) { // a photo is larger than its place
                    float rgb[3];
                    with((ux + (float(i % 3) - 1) / 3 / SCALE) / w, (uy + (float(i / 3) - 1) / 3 / SCALE) / h, rgb);
                    for (int k = 0; k < 3; k++) sum[k] += rgb[k] / 9;
                }
                put(x, y, {sum[0], sum[1], sum[2]}, a);
            }
    }

    uint32_t rgba8(int x, int y) const {
        const Pixel &p = pixels_[size_t(y) * WIDE + x];
        const auto eight = [](float v) { return uint32_t(std::clamp(v + 0.5f, 0.0f, 255.0f)); };
        return eight(p.colour.r) << 24 | eight(p.colour.g) << 16 | eight(p.colour.b) << 8 | eight(p.alpha * 255);
    }

private:
    struct Pixel {
        Colour colour;
        float alpha;
    };
    std::vector<Pixel> pixels_;

    static int dot(float v, int size) { return std::clamp(int(std::floor(v * SCALE + float(size) / 2)), 0, size - 1); }
    static float unit(int v, int size) { return (float(v) + 0.5f - float(size) / 2) / SCALE; }

    static void sample(const Sprite &s, float x, float y, float &light, float &alpha) { // Catmull-Rom
        const int ix = int(std::floor(x)), iy = int(std::floor(y));
        const auto weight = [](float t, float *w) {
            w[0] = ((-t + 2) * t - 1) * t / 2, w[1] = ((3 * t - 5) * t * t + 2) / 2, w[2] = ((-3 * t + 4) * t + 1) * t / 2, w[3] = (t - 1) * t * t / 2;
        };
        float wx[4], wy[4], l = 0, a = 0;
        weight(x - float(ix), wx), weight(y - float(iy), wy);
        for (int j = 0; j < 4; j++)
            for (int i = 0; i < 4; i++) {
                const int px = ix + i - 1, py = iy + j - 1;
                if (px < 0 || py < 0 || px >= s.w || py >= s.h) continue;
                const uint8_t *d = &s.dots[(size_t(py) * s.w + px) * 2];
                const float w = wx[i] * wy[j] * float(d[1]) / 255;
                a += w, l += w * float(d[0]);
            }
        light = a > 0.01f ? std::clamp(l / a, 0.0f, 255.0f) : 0;
        alpha = std::clamp((a - 0.5f) * 1.7f + 0.5f, 0.0f, 1.0f); // as sharp as the rest
        if (a < 0.02f) alpha = 0;
    }
    void put(int x, int y, Colour c, float a) {
        Pixel &q = pixels_[size_t(y) * WIDE + x];
        const float out = a + q.alpha * (1 - a);
        const auto mix = [&](float v, float under) { return (v * a + under * q.alpha * (1 - a)) / out; };
        q.colour = {mix(c.r, q.colour.r), mix(c.g, q.colour.g), mix(c.b, q.colour.b)};
        q.alpha = out;
    }
    template <class F> void area(float x0, float y0, float x1, float y1, float alpha, Colour p, F distance) {
        for (int y = dot(y0 - 1, HIGH); y <= dot(y1 + 1, HIGH); y++)
            for (int x = dot(x0 - 1, WIDE); x <= dot(x1 + 1, WIDE); x++) {
                const float a = std::clamp(0.5f - distance(unit(x, WIDE), unit(y, HIGH)) * SCALE, 0.0f, 1.0f) * alpha;
                if (a > 0) put(x, y, p, a);
            }
    }
};

// ---- the things in them ----

inline void upper(Canvas &c, float x, float y, float w) { // the console's upper screen
    const float h = w * 0.6f;
    if (upper_photo.dots) return c.fill(x, y, w, h, [](float u, float v, float *rgb) { upper_photo.colour(u, v, rgb); });
    c.box({x, y, w, h, 0}, GREY);
    c.sprite("OCAMautoObj", x, y + h * 0.02f, h * 0.88f / 128);
}
inline void lower(Canvas &c, float x, float y, float w) { // and the touch screen
    const float h = w * 0.75f;
    if (lower_photo.dots) return c.fill(x, y, w, h, [](float u, float v, float *rgb) { lower_photo.colour(u, v, rgb); });
    c.box({x, y, w, h, 0}, GREY);
    c.sprite("APBllnBtn", x, y + h * 0.03f, h * 0.84f / 82);
}
// the window's inside: the screens in front of themselves, out of focus
inline void backdrop(Canvas &c, float x, float y, float w, float h) {
    if (behind && behind < std::size(home::Backdrop::COLOURS)) return c.box({x, y, w, h, 0}, of(home::Backdrop::COLOURS[behind]));
    if (!upper_photo.dots || !lower_photo.dots) return c.box({x, y, w, h, 0}, LINE);
    constexpr int ACROSS = 10, DOWN = 5;
    static float small[DOWN][ACROSS][3];
    for (int j = 0; j < DOWN; j++)
        for (int i = 0; i < ACROSS; i++) {
            const Photo &p = i < ACROSS * 5 / 9 ? upper_photo : lower_photo;
            const float at = i < ACROSS * 5 / 9 ? float(i) / 5 : float(i - 5) / 5;
            float sum[3] = {}, rgb[3];
            for (int k = 0; k < 64; k++) {
                p.colour(at + (float(k % 8) + 0.5f) / 40, (float(j) + (float(k / 8) + 0.5f) / 8) / DOWN, rgb);
                for (int m = 0; m < 3; m++) sum[m] += rgb[m] / 64;
            }
            std::copy(sum, sum + 3, small[j][i]);
        }
    c.fill(x, y, w, h, [](float u, float v, float *rgb) {
        const float fx = std::clamp(u * ACROSS - 0.5f, 0.0f, ACROSS - 1.001f), fy = std::clamp(v * DOWN - 0.5f, 0.0f, DOWN - 1.001f);
        const int ix = int(fx), iy = int(fy);
        const auto ease = [](float t) { return t * t * (3 - 2 * t); };
        const float a = ease(fx - float(ix)), b = ease(fy - float(iy));
        for (int k = 0; k < 3; k++)
            rgb[k] = 0.82f * ((small[iy][ix][k] * (1 - a) + small[iy][ix + 1][k] * a) * (1 - b) + (small[iy + 1][ix][k] * (1 - a) + small[iy + 1][ix + 1][k] * a) * b);
    });
}
inline void frame(Canvas &c, float x, float y, float w, float h) { // as a printed photo
    for (int i = 4; i > 0; i--) c.box({x, y + 1.2f, w, h, 1}, of(0x6b6335), 2 + float(i) * 0.8f, 0.09f);
    c.box({x, y, w, h, 0.5f}, WHITE, 2.2f);
}
inline void side_by_side(Canvas &c, float x, float y, float w, bool swapped) { // in a window so wide
    const float s = w / 720;
    if (swapped) lower(c, x - 200 * s, y, 320 * s), upper(c, x + 160 * s, y, 400 * s);
    else upper(c, x - 160 * s, y, 400 * s), lower(c, x + 200 * s, y, 320 * s);
}
// `name`: an option (settings_port.cpp) and `choice`, or a page
inline Canvas draw(const std::string &name, uint32_t choice) {
    Canvas c;
    constexpr float W = 150, H = 84.4f, Y = -2; // the window
    if (name == "layout" || name == "port_screens") {
        frame(c, 0, Y, W, H), backdrop(c, 0, Y, W, H);
        switch (choice) {
        case 0: side_by_side(c, 0, Y, W, false); break;
        case 1: upper(c, 0, Y - H / 4, H / 0.6f / 2), lower(c, 0, Y + H / 4, H / 0.75f / 2); break;
        case 2: upper(c, -23.5f, Y, 103), lower(c, 51.5f, Y + 13.5f, 47 * 0.98f); break;
        case 3: upper(c, 0, Y, H / 0.6f), lower(c, W / 2 - 29, Y + H / 2 - 22.5f, 50); break;
        default: upper(c, 0, Y, H / 0.6f);
        }
    } else if (name == "back") {
        behind = choice;
        frame(c, 0, Y, W, H), backdrop(c, 0, Y, W, H), side_by_side(c, 0, Y, W, false);
    } else if ((name == "filter" || name == "port_image") && upper_photo.dots) { // a piece of the picture, large
        const float w = 148, h = w * 0.6f;
        frame(c, 0, Y, w, h);
        c.fill(0, Y, w, h, [choice](float u, float v, float *rgb) {
            constexpr float PIECE = 0.12f; // 48 of the console's dots across
            const float x = (0.44f + u * PIECE) * 400, y = (0.42f + v * PIECE) * 240;
            if (choice == home::Picture::NORMAL) return void(upper_photo.colour(x / 400, y / 240, rgb));
            if (choice == home::Picture::SMOOTH) {
                float sum[3] = {};
                for (int i = 0; i < 4; i++) {
                    upper_photo.colour((x + (i & 1 ? 0.7f : -0.7f)) / 400, (y + (i & 2 ? 0.7f : -0.7f)) / 240, rgb);
                    for (int k = 0; k < 3; k++) sum[k] += rgb[k] / 4;
                }
                return void(std::copy(sum, sum + 3, rgb));
            }
            upper_photo.colour((std::floor(x) + 0.5f) / 400, (std::floor(y) + 0.5f) / 240, rgb);
            if (choice == home::Picture::LCD && (x - std::floor(x) > 0.84f || y - std::floor(y) > 0.84f))
                for (int k = 0; k < 3; k++) rgb[k] *= 0.58f;
        });
    } else if (name == "swap") {
        frame(c, 0, Y, W, H), backdrop(c, 0, Y, W, H), side_by_side(c, 0, Y, W, choice != 0);
    } else if (name == "full") {
        frame(c, 0, Y, W, H); // the monitor's picture, and the window in it
        const float part = choice ? 1 : 0.62f;
        if (!choice) c.box({0, Y, W, H, 0}, GREY), frame(c, 0, Y, W * part, H * part);
        backdrop(c, 0, Y, W * part, H * part), side_by_side(c, 0, Y, W * part, false);
    } else if (name == "stereo") {
        const float w = 148, h = w * 0.6f;
        frame(c, 0, Y, w, h);
        if (choice == 0 || !upper_photo.dots) upper(c, 0, Y, w);
        else if (choice == 1)
            c.fill(0, Y, w, h, [](float u, float v, float *rgb) {
                float other[3];
                upper_photo.colour(u - 0.012f, v, rgb), upper_photo.colour(u + 0.012f, v, other);
                rgb[1] = other[1], rgb[2] = other[2];
            });
        else c.fill(0, Y, w, h, [](float u, float v, float *rgb) { upper_photo.colour(u < 0.5f ? u * 2 : u * 2 - 1, v, rgb); });
    } else if (name == "res") { // a piece of the picture, large: how fine its dots are
        const float w = 148, h = w * 0.6f, dots = choice ? 30.0f * choice : 0;
        frame(c, 0, Y, w, h);
        c.fill(0, Y, w, h, [dots](float u, float v, float *rgb) {
            if (dots) u = (std::floor(u * dots) + 0.5f) / dots, v = (std::floor(v * dots * 0.6f) + 0.5f) / (dots * 0.6f);
            upper_photo.colour(0.3f + u * 0.4f, 0.3f + v * 0.4f, rgb);
        });
    } else if (name == "volume") {
        constexpr const char *digits[][3] = {{"Number1", "Number0", "Number0"}, {"Number7", "Number5"}, {"Number5", "Number0"}, {"Number2", "Number5"}, {"Number0"}};
        const uint32_t i = std::min(choice, 4u);
        const int count = i == 0 ? 3 : i == 4 ? 1 : 2;
        c.sprite("I_Sound", -30 - count * 8.0f, 0, 1.6f, 1, &BROWN);
        for (int d = 0; d < count; d++) c.sprite(digits[i][d], 16 - count * 8.0f + d * 28.0f, 0, 0.9f, 1, &BROWN);
    } else if (name == "mic") {
        c.sprite("I_Mic", 0, 0, 1.7f, 1, &BROWN, choice == 1 ? 0.3f : 1);
    } else if (name == "camera") {
        c.sprite("OCAMautoMan", 0, 0, 0.9f, 1, nullptr, choice == 1 ? 0.3f : 1);
    } else if (name == "port_list" || name == "port_list2" || name == "port_game" || name == "forget") {
        if (choice && icons && name != "forget") { // the game's own icon
            const Photo icon{icons + (choice - 1) * 48 * 48 * 4, 48, 48};
            frame(c, 0, Y, 80, 80), c.fill(0, Y, 80, 80, [&](float u, float v, float *rgb) { icon.colour(u, v, rgb); });
        } else c.sprite("IconTop", 0, 0, 1, 1, &BROWN);
    } else if (name == "port_padset" || name == "gyro") {
        c.sprite("Wireless", 0, 0, 0.95f);
    } else if (name == "port_keys" || name == "buttons" || name == "zone" || name == "shake") {
        c.sprite("CTR", 0, 0, 0.72f);
    } else if (name == "motion") {
        if (choice == 4) c.sprite("CTR", 0, 0, 0.72f);
        else c.sprite("Wireless", 0, 0, 0.95f);
    } else if (name == "phone") {
        if (choice) {
            frame(c, -34, Y - 5, 112, 67.2f), upper(c, -34, Y - 5, 112);
            c.box({56, 21, 68, 38, 5}, WHITE, 1.4f), c.box({56, 21, 68, 38, 5}, LINE), lower(c, 56, 21, 46);
        } else frame(c, 0, Y, W, H), backdrop(c, 0, Y, W, H), side_by_side(c, 0, Y, W, false);
    } else if (name == "model" || name == "port_top") { // Settings has no drawing of a 3DS XL nor of the small New 3DS: the other one's, by size
        constexpr const char *consoles[] = {"CTR", "CTR", "CTR_F", "CTR_SC", "CTR_SC", "CTR_J"};
        constexpr float sizes[] = {0.62f, 0.73f, 0.84f, 0.62f, 0.73f, 0.73f};
        const uint32_t i = std::min(choice, 5u);
        c.sprite(consoles[i], 0, 0, sizes[i]);
    } else if (name == "fps") {
        const float w = 148, h = w * 0.6f;
        frame(c, 0, Y, w, h), upper(c, 0, Y, w);
        if (choice) {
            c.box({-w / 2 + 20, Y - h / 2 + 13, 36, 21, 0}, LINE, 0, 0.85f);
            c.sprite("Number6", -w / 2 + 12.5f, Y - h / 2 + 13, 0.4f, 1, &WHITE), c.sprite("Number0", -w / 2 + 27.5f, Y - h / 2 + 13, 0.4f, 1, &WHITE);
        }
    } else if (name == "discord") {
        c.sprite("3Dset_02", choice ? -48.0f : 0.0f, 0, 0.86f);
        if (choice) frame(c, 40, Y, 96, 57.6f), upper(c, 40, Y, 96); // what they are playing
    } else if (name == "port_controls") {
        c.sprite("Wireless", 0, 0, 0.95f);
    } else if (name == "port_other") {
        c.sprite("IconTop", 0, 0, 1, 1, &BROWN);
    }
    return c;
}

} // namespace settings_pictures
