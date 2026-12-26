#pragma once
// How the window shows the two screens, in output pixels (enum Layout), over a blurred continuation of
// themselves or a colour (Backdrop), and how their pixels become the window's (Picture). What the player has
// chosen is the window's, for every program in it: the host keeps it in the properties home.layout, home.swap,
// home.backdrop and home.filter (the port's options in Settings, F9 and Tab). Side by side is the default.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <vector>

namespace home {

struct SplitView {
    static constexpr float TOP_W = 400, BOTTOM_W = 320, SCREEN_H = 240;

    enum Layout { SIDE_BY_SIDE, STACKED, LARGE_AND_SMALL, INSET, ONE_SCREEN, LAYOUTS };

    SDL_FRect rect[2]{}; // the upper and the lower screen; no width: it isn't shown
    int layout = SIDE_BY_SIDE;
    int first = 0; // the one drawn first: the other may be over it

    static int chosen(bool split) { // `split`: the program's own setting, from before there were more
        return std::clamp(int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.layout", split ? SIDE_BY_SIDE : STACKED)), 0, LAYOUTS - 1);
    }
    static bool swapped() { return SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.swap", false); }

    // lines the upper screen has more, above and below (tall_screen.py): only on a phone held upright
    static int tall() {
        static const int lines = [] {
            const char *e = std::getenv("HOME_TALL");
            return std::clamp(e ? std::atoi(e) : int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.tall_screen", 0)), 0, 400) & ~7;
        }();
        return lines;
    }

    // internal resolution that covers the split screens in an output of this size
    static int scale_for(int width, int height) {
        float k = std::min(float(width) / (TOP_W + BOTTOM_W), float(height) / SCREEN_H);
        if (chosen(true) >= LARGE_AND_SMALL) k = std::min(float(width) / TOP_W, float(height) / SCREEN_H); // one of them is larger
        return std::clamp(int(std::ceil(k - 0.01f)), 1, 4);
    }

    // the screens in an output of this size, `swap`: with the lower one as the main one
    void place(float w, float h, int which, bool swap) {
        layout = which, first = swap;
        SDL_FRect &a = rect[first], &b = rect[1 - first];
        const float aw = swap ? BOTTOM_W : TOP_W, bw = swap ? TOP_W : BOTTOM_W;
        const auto at = [](float x, float y, float wide, float high) { return SDL_FRect{std::round(x), std::round(y), std::round(wide), std::round(high)}; };
        if (which == SIDE_BY_SIDE) {
            const float k = std::min(w / (aw + bw), h / SCREEN_H);
            const float x = std::floor((w - (aw + bw) * k) / 2), y = std::floor((h - SCREEN_H * k) / 2);
            const float seam = std::round(x + aw * k);
            a = {x, y, seam - x, std::round(SCREEN_H * k)};
            b = {seam, y, std::round(bw * k), std::round(SCREEN_H * k)};
        } else if (which == STACKED) {
            const float k = std::min(w / TOP_W, h / (2 * SCREEN_H)), y = std::floor((h - 2 * SCREEN_H * k) / 2);
            a = {std::floor((w - aw * k) / 2), y, aw * k, SCREEN_H * k};
            b = {std::floor((w - bw * k) / 2), y + SCREEN_H * k, bw * k, SCREEN_H * k};
        } else if (which == LARGE_AND_SMALL) { // the other one at its foot, at SMALL of its scale
            constexpr float SMALL = 0.4f;
            const float k = std::min(w / (aw + bw * SMALL), h / SCREEN_H);
            const float x = (w - (aw + bw * SMALL) * k) / 2, y = (h - SCREEN_H * k) / 2;
            a = at(x, y, aw * k, SCREEN_H * k);
            b = at(a.x + a.w, 0, bw * SMALL * k, SCREEN_H * SMALL * k);
            b.y = a.y + a.h - b.h;
        } else { // as large as it fits, and the other one in the window's corner, or not at all
            const float k = std::min(w / aw, h / SCREEN_H);
            a = at((w - aw * k) / 2, (h - SCREEN_H * k) / 2, aw * k, SCREEN_H * k);
            b = {};
            if (which == INSET) {
                const float high = h * 0.32f, wide = high * bw / SCREEN_H, margin = h * 0.02f;
                b = at(w - wide - margin, h - high - margin, wide, high);
            }
        }
    }

    // phone: the lower screen is on the phone (phone_screen.h), the upper one fills the window
    void update(int width, int height, bool split, bool phone) {
#ifdef __ANDROID__ // side by side in landscape, one over the other in portrait, beside the buttons (android/host.cpp)
        const int side = int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.pad_side", 0));
        split = width > height, width -= 2 * side, height -= int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.pad_below", 0));
#endif
        const float w = float(std::max(width, 1)), h = float(std::max(height, 1));
        layout = SIDE_BY_SIDE, first = 0;
        if (tall()) { // each as wide as the output, the lower one at its foot
            const float upper = (SCREEN_H + 2 * float(tall())) / TOP_W, lower = SCREEN_H / BOTTOM_W; // heights, of the width
            const float used = std::min(w, h / (upper + lower)), x = std::floor((w - used) / 2);
            // the whole height, unless the buttons leave less room (tall() is chosen for it: within 1 %)
            const float all = used > 0.97f * w ? h : used * (upper + lower), wide = used > 0.97f * w ? w : used;
            rect[1] = {wide == w ? 0 : x, all - std::round(wide * lower), wide, std::round(wide * lower)};
            rect[0] = {rect[1].x, 0, wide, rect[1].y};
        } else if (phone) {
            const float k = std::min(w / TOP_W, h / SCREEN_H);
            rect[0] = {std::floor((w - TOP_W * k) / 2), std::floor((h - SCREEN_H * k) / 2), std::round(TOP_W * k), std::round(SCREEN_H * k)};
            rect[1] = {};
#ifdef __ANDROID__
        } else if (!split && w * (SCREEN_H / TOP_W + SCREEN_H / BOTTOM_W) <= h) { // upright: each as wide as the phone
            const float upper = std::round(w * SCREEN_H / TOP_W), lower = std::round(w * SCREEN_H / BOTTOM_W), y = std::floor((h - upper - lower) / 2);
            rect[0] = {0, y, w, upper}, rect[1] = {0, y + upper, w, lower};
#endif
        } else {
#ifdef __ANDROID__
            place(w, h, split ? SIDE_BY_SIDE : STACKED, false);
#else
            place(w, h, chosen(split), swapped());
#endif
        }
#ifdef __ANDROID__
        rect[0].x += float(side), rect[1].x += float(side);
#endif
    }

    // an output point to lower-screen coordinates; false if it isn't on the lower screen
    bool touch_at(float x, float y, float &tx, float &ty) const {
        const SDL_FRect &r = rect[1], &other = rect[0];
        if (first == 1 && x >= other.x && y >= other.y && x < other.x + other.w && y < other.y + other.h) return false; // over it
        if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) return false;
        tx = std::min((x - r.x) * BOTTOM_W / r.w, BOTTOM_W - 1);
        ty = std::min((y - r.y) * SCREEN_H / r.h, SCREEN_H - 1);
        return true;
    }
};

// What is behind the screens: their blurred continuation, scaled down and up again in steps, or a colour.
class Backdrop {
public:
    static constexpr uint32_t COLOURS[] = {0, 0x000000, 0xffffff, 0xdfdbd7, 0xb01020, 0x1a4f9c}; // from 1: black, white, the HOME Menu's grey, red, blue
    static int chosen() { return std::clamp(int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.backdrop", 0)), 0, int(std::size(COLOURS)) - 1); }

    // draws the backdrop over all of the current render target
    void draw(SDL_Renderer *renderer, const SplitView &view, SDL_Texture *top, SDL_Texture *bottom) {
        if (const int colour = chosen()) {
            const uint32_t rgb = COLOURS[colour];
            SDL_SetRenderDrawColor(renderer, uint8_t(rgb >> 16), uint8_t(rgb >> 8), uint8_t(rgb), 255);
            SDL_RenderClear(renderer);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            return;
        }
        SDL_Texture *const target = SDL_GetRenderTarget(renderer);
        static constexpr int W[STEPS] = {256, 64, 16, 4}, H[STEPS] = {144, 36, 9, 3};
        for (int i = 0; i < STEPS; i++) {
            if (step[i]) continue;
            step[i] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, W[i], H[i]);
            if (!step[i]) return;
            SDL_SetTextureScaleMode(step[i], SDL_SCALEMODE_LINEAR);
            SDL_SetTextureBlendMode(step[i], SDL_BLENDMODE_NONE);
        }
        // each screen's own edges continue outwards, over its part of the window
        SDL_SetRenderTarget(renderer, step[0]);
        SDL_Texture *const main = view.first ? bottom : top, *const other = view.first ? top : bottom;
        const SDL_FRect &a = view.rect[view.first], &b = view.rect[1 - view.first];
        if (view.layout == SplitView::SIDE_BY_SIDE || view.layout == SplitView::LARGE_AND_SMALL) {
            const float seam = b.w > 0 ? 256 * a.w / (a.w + b.w) : 256;
            const SDL_FRect left{0, 0, seam, 144}, right{seam, 0, 256 - seam, 144};
            SDL_RenderTexture(renderer, main, nullptr, &left);
            if (seam < 256) SDL_RenderTexture(renderer, other, nullptr, &right);
        } else SDL_RenderTexture(renderer, main, nullptr, nullptr);
        for (int i = 1; i < STEPS; i++) pass(renderer, step[i - 1], step[i]);
        for (int i = STEPS - 1; i > 0; i--) pass(renderer, step[i], step[i - 1]);
        SDL_SetRenderTarget(renderer, target);
        SDL_RenderTexture(renderer, step[0], nullptr, nullptr);
    }

    // both screens in their places
    template <class Draw> static void screens(const SplitView &view, Draw draw) {
        for (const int i : {view.first, 1 - view.first})
            if (view.rect[i].w > 0) draw(i);
    }

private:
    static constexpr int STEPS = 4;
    SDL_Texture *step[STEPS]{};

    static void pass(SDL_Renderer *renderer, SDL_Texture *from, SDL_Texture *to) {
        SDL_SetRenderTarget(renderer, to);
        SDL_RenderTexture(renderer, from, nullptr, nullptr);
    }
};

// A screen in its place in the window, as the player wants its pixels.
class Picture {
public:
    enum Filter { NORMAL, SMOOTH, SHARP, LCD, FILTERS };
    static int chosen() { return std::clamp(int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.filter", 0)), 0, FILTERS - 1); }
    static int look() { return chosen() * 16 + Backdrop::chosen(); } // another one: the window is drawn again

    void draw(SDL_Renderer *renderer, SDL_Texture *picture, int i, const SDL_FRect &rect) {
        const int filter = chosen(), w = int(i ? SplitView::BOTTOM_W : SplitView::TOP_W);
        if (filter == SMOOTH || filter == LCD) { // as many pixels as the console's screen has, first
            if (!small[i] && (small[i] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, int(SplitView::SCREEN_H))))
                SDL_SetTextureBlendMode(small[i], SDL_BLENDMODE_NONE);
            if (small[i]) {
                SDL_Texture *const target = SDL_GetRenderTarget(renderer);
                SDL_SetTextureScaleMode(picture, SDL_SCALEMODE_LINEAR);
                SDL_SetRenderTarget(renderer, small[i]);
                SDL_RenderTexture(renderer, picture, nullptr, nullptr);
                SDL_SetRenderTarget(renderer, target);
                picture = small[i];
            }
        }
        SDL_SetTextureScaleMode(picture, filter == NORMAL || filter == SMOOTH ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_PIXELART);
        SDL_RenderTexture(renderer, picture, nullptr, &rect);
        if (filter == LCD) lines(renderer, i, rect);
    }

private:
    SDL_Texture *small[2]{}, *grid[2]{};
    int grid_w[2]{}, grid_h[2]{};

    // the dark lines between the console's pixels, drawn once at the window's own resolution
    void lines(SDL_Renderer *renderer, int i, const SDL_FRect &rect) {
        const int w = int(rect.w), h = int(rect.h);
        const float across = rect.w / (i ? SplitView::BOTTOM_W : SplitView::TOP_W), down = rect.h / SplitView::SCREEN_H;
        if (across < 2 || w <= 0 || h <= 0) return; // too small to be seen but as stripes
        if (!grid[i] || grid_w[i] != w || grid_h[i] != h) {
            if (grid[i]) SDL_DestroyTexture(grid[i]);
            grid_w[i] = w, grid_h[i] = h;
            if (!(grid[i] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h))) return;
            constexpr float LINE = 0.16f, DARK = 0.42f; // how wide, of a pixel; how dark
            const auto covered = [](int at, float size) { // how much of the output pixel [at, at + 1) is line
                float sum = 0;
                for (int n = int(float(at) / size); n <= int(float(at + 1) / size); n++)
                    sum += std::max(0.0f, std::min(float(at + 1), float(n + 1) * size) - std::max(float(at), (float(n + 1) - LINE) * size));
                return std::min(sum, 1.0f);
            };
            std::vector<uint8_t> dots(size_t(w) * size_t(h) * 4, 0);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    dots[(size_t(y) * size_t(w) + size_t(x)) * 4 + 3] = uint8_t(255 * DARK * (1 - (1 - covered(y, down)) * (1 - covered(x, across))));
            SDL_UpdateTexture(grid[i], nullptr, dots.data(), w * 4);
            SDL_SetTextureBlendMode(grid[i], SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(grid[i], SDL_SCALEMODE_NEAREST);
        }
        SDL_RenderTexture(renderer, grid[i], nullptr, &rect);
    }
};

// how far a controller's stick is pushed before it counts, of 32767
inline int stick_zone() { return int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.stick_zone", 6000)); }

} // namespace home
