#pragma once
// The notice while a program is made native (native_build.h), over the picture of what was there: a window
// in the console's manner with the program's icon and name, a bar, how much is done and how long it still
// takes, and a button that goes back to the HOME Menu while the work goes on by itself. Only where the HOME
// Menu isn't there to show its own dialog (title_dialog.cpp): a title that another one starts, a .3dsx.
// Drawn here (no Nintendo picture in it) with the console's font, if it was dumped (home-menu-font.bcfnt).
#include "native_build.h"
#include "preparing_time.h"
#include "title_identity.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace preparing {

// ---- drawing: a picture in memory, with smooth edges ----

struct Color { uint8_t r, g, b; float a = 1; };
inline Color mix(Color x, Color y, float t) {
    return {uint8_t(x.r + (y.r - x.r) * t), uint8_t(x.g + (y.g - x.g) * t), uint8_t(x.b + (y.b - x.b) * t), x.a + (y.a - x.a) * t};
}

class Canvas {
public:
    int w, h;
    std::vector<float> px; // premultiplied
    Canvas(int width, int height) : w(width), h(height), px(size_t(width) * size_t(height) * 4) {}
    void put(int x, int y, Color c, float cover) {
        const float a = c.a * std::clamp(cover, 0.0f, 1.0f);
        if (a <= 0 || x < 0 || y < 0 || x >= w || y >= h) return;
        float *p = &px[(size_t(y) * size_t(w) + size_t(x)) * 4];
        const float v[4] = {c.r / 255.0f * a, c.g / 255.0f * a, c.b / 255.0f * a, a};
        for (int i = 0; i < 4; i++) p[i] = v[i] + p[i] * (1 - a);
    }
    // a rounded rectangle, from `top` to `bottom`; `soft` > 0: a shadow that wide; `clip`: only between these rows
    void box(SDL_FRect r, float radius, Color top, Color bottom, float soft = 0, float from = -1e9f, float to = 1e9f, float right = 1e9f) {
        radius = std::min({radius, r.w / 2, r.h / 2});
        for (int y = int(std::max(from, r.y - soft - 1)); y <= int(std::min(to, r.y + r.h + soft + 1)); y++)
            for (int x = int(r.x - soft - 1); x <= int(std::min(right, r.x + r.w + soft + 1)); x++) {
                const float qx = std::fabs(x + 0.5f - r.x - r.w / 2) - r.w / 2 + radius, qy = std::fabs(y + 0.5f - r.y - r.h / 2) - r.h / 2 + radius;
                const float d = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - radius;
                float cover = 0.5f - d;
                if (soft > 0) cover = std::clamp(0.5f - d / (2 * soft), 0.0f, 1.0f), cover *= cover;
                if (y < from || y + 1 > to) continue;
                if (right < 1e8f) cover = std::min(cover, right - x);
                if (cover > 0) put(x, y, mix(top, bottom, std::clamp((y + 0.5f - r.y) / r.h, 0.0f, 1.0f)), cover);
            }
    }
    void image(const std::vector<uint8_t> &rgba, int iw, int ih, SDL_FRect r, float radius) {
        for (int y = int(r.y); y < int(r.y + r.h); y++)
            for (int x = int(r.x); x < int(r.x + r.w); x++) {
                const float qx = std::fabs(x + 0.5f - r.x - r.w / 2) - r.w / 2 + radius, qy = std::fabs(y + 0.5f - r.y - r.h / 2) - r.h / 2 + radius;
                const float d = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) - radius;
                const float u = std::clamp((x + 0.5f - r.x) / r.w * iw - 0.5f, 0.0f, iw - 1.0f), v = std::clamp((y + 0.5f - r.y) / r.h * ih - 0.5f, 0.0f, ih - 1.0f);
                const int x0 = int(u), y0 = int(v), x1 = std::min(x0 + 1, iw - 1), y1 = std::min(y0 + 1, ih - 1);
                auto at = [&](int c) {
                    auto p = [&](int a, int b) { return float(rgba[(size_t(b) * size_t(iw) + size_t(a)) * 4 + size_t(c)]); };
                    const float fx = u - x0, fy = v - y0;
                    return uint8_t((p(x0, y0) * (1 - fx) + p(x1, y0) * fx) * (1 - fy) + (p(x0, y1) * (1 - fx) + p(x1, y1) * fx) * fy);
                };
                put(x, y, {at(0), at(1), at(2)}, 0.5f - d);
            }
    }
};

// the console's font (BCFNT, A4 sheets)
class Font {
public:
    bool load(const std::filesystem::path &path) {
        std::ifstream f(path, std::ios::binary);
        d_.assign(std::istreambuf_iterator<char>(f), {});
        if (d_.size() < 0x40 || (std::memcmp(d_.data(), "CFNT", 4) && std::memcmp(d_.data(), "CFNU", 4))) return false;
        const size_t finf = u16(6);
        tglp_ = u32(finf + 0x10) - 8;
        if (std::memcmp(d_.data() + tglp_, "TGLP", 4) || u16(tglp_ + 0x12) != 11) return false;
        cell_w = d_[tglp_ + 8], cell_h = d_[tglp_ + 9];
        for (size_t at = u32(finf + 0x18) - 8, n = 0; n < 256 && at + 20 < d_.size(); n++) {
            const uint32_t first = u16(at + 8), last = u16(at + 10), method = u16(at + 12);
            if (method == 0) for (uint32_t c = first; c <= last; c++) glyph_[c] = u16(at + 20) + c - first;
            else if (method == 1) { for (uint32_t c = first; c <= last; c++) if (const uint32_t g = u16(at + 20 + 2 * size_t(c - first)); g != 0xFFFF) glyph_[c] = g; }
            else for (uint32_t i = 0; i < u16(at + 20); i++) glyph_[u16(at + 22 + 4 * i)] = u16(at + 24 + 4 * i);
            const uint32_t next = u32(at + 16);
            if (!next) break;
            at = next - 8;
        }
        cwdh_ = u32(finf + 0x14) - 8;
        return true;
    }
    explicit operator bool() const { return cell_h != 0; }
    float width(const std::string &text, float size) const {
        float x = 0;
        for (const uint32_t c : codes(text)) x += metrics(glyph(c))[2] * size / cell_h;
        return x;
    }
    // `size`: a line's height, in the canvas's pixels; `y`: its top
    void draw(Canvas &to, float x, float y, float size, const std::string &text, Color color, float bold = 0) const {
        const float k = size / cell_h, sharp = std::clamp(k * 1.1f, 1.0f, 2.4f);
        for (const uint32_t c : codes(text)) {
            const uint32_t g = glyph(c);
            const auto m = metrics(g);
            const float left = x + m[0] * k;
            for (int py = int(y); py <= int(y + size) + 1; py++)
                for (int qx = int(left) - 1; qx <= int(left + (m[1] + 1) * k + bold) + 1; qx++) {
                    const float v = (py + 0.5f - y) / k - 0.5f, u = (qx + 0.5f - left) / k - 0.5f;
                    float a = sample(g, m[1], u, v);
                    if (bold > 0) a = std::max(a, sample(g, m[1], u - bold / k, v));
                    to.put(qx, py, color, (a - 0.5f) * sharp + 0.5f + (sharp - 1) * 0.1f * (a > 0));
                }
            x += m[2] * k;
        }
    }
    bool has(uint32_t code) const { return glyph_.count(code) != 0; }
    int cell_w = 0, cell_h = 0;

    static std::vector<uint32_t> codes(const std::string &s) {
        std::vector<uint32_t> out;
        for (size_t i = 0; i < s.size();) {
            const uint8_t b = uint8_t(s[i]);
            const int n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
            uint32_t c = n == 1 ? b : b & (0x3F >> (n - 1));
            for (int k = 1; k < n && i + size_t(k) < s.size(); k++) c = c << 6 | (uint8_t(s[i + size_t(k)]) & 0x3F);
            out.push_back(c), i += size_t(n);
        }
        return out;
    }

private:
    uint16_t u16(size_t at) const { return at + 2 <= d_.size() ? uint16_t(d_[at] | d_[at + 1] << 8) : 0; }
    uint32_t u32(size_t at) const { return uint32_t(u16(at)) | uint32_t(u16(at + 2)) << 16; }
    uint32_t glyph(uint32_t code) const {
        const auto g = glyph_.find(code);
        return g != glyph_.end() ? g->second : glyph_.count('?') ? glyph_.at('?') : 0;
    }
    std::array<int, 3> metrics(uint32_t g) const { // left, width, advance
        for (size_t at = cwdh_, n = 0; n < 64 && at + 16 < d_.size(); n++) {
            if (const uint32_t first = u16(at + 8), last = u16(at + 10); g >= first && g <= last) {
                const size_t e = at + 16 + size_t(g - first) * 3;
                if (e + 3 <= d_.size()) return {int8_t(d_[e]), d_[e + 1], d_[e + 2]};
            }
            const uint32_t next = u32(at + 12);
            if (!next) break;
            at = next - 8;
        }
        return {0, cell_w, cell_w};
    }
    float texel(uint32_t g, int width, int x, int y) const {
        if (x < 0 || y < 0 || x >= width || y >= cell_h) return 0;
        const uint32_t columns = u16(tglp_ + 0x14), rows = u16(tglp_ + 0x16), sheet_w = u16(tglp_ + 0x18);
        const uint32_t in = g % (columns * rows), sx = in % columns * uint32_t(cell_w + 1) + 1 + uint32_t(x), sy = in / columns * uint32_t(cell_h + 1) + 1 + uint32_t(y);
        uint32_t i = (sy / 8 * (sheet_w / 8) + sx / 8) * 64;
        for (int b = 0; b < 3; b++) i |= (sx >> b & 1) << (2 * b) | (sy >> b & 1) << (2 * b + 1);
        const size_t at = u32(tglp_ + 0x1C) + size_t(g / (columns * rows)) * u32(tglp_ + 0x0C) + i / 2;
        return at < d_.size() ? float(d_[at] >> (i & 1 ? 4 : 0) & 15) / 15 : 0;
    }
    float sample(uint32_t g, int width, float u, float v) const {
        const int x = int(std::floor(u)), y = int(std::floor(v));
        const float fx = u - x, fy = v - y;
        return (texel(g, width, x, y) * (1 - fx) + texel(g, width, x + 1, y) * fx) * (1 - fy) +
               (texel(g, width, x, y + 1) * (1 - fx) + texel(g, width, x + 1, y + 1) * fx) * fy;
    }
    std::vector<uint8_t> d_;
    std::map<uint32_t, uint32_t> glyph_;
    size_t tglp_ = 0, cwdh_ = 0;
};

// ---- the notice ----

class Popup {
public:
    void show(uint64_t id, int language, bool first_time) {
        id_ = id, spanish_ = language == 5, first_time_ = first_time;
        how_far_.start(id), shown_at_ = SDL_GetTicks(), ready_at_ = failed_at_ = leaving_at_ = 0;
        percent_ = 0, bar_ = 0, pressed_ = hover_ = false;
        drawn_.clear();
        if (!font_) font_.load(native_build::dist() / "home-menu-font.bcfnt");
        std::ifstream f(native_build::title_folder(id) / "icon.bin", std::ios::binary);
        const std::vector<uint8_t> smdh{std::istreambuf_iterator<char>(f), {}};
        who_ = title_identity::from_smdh(smdh, language);
    }
    void fail(std::string why = "") {
        if (!failed_at_) failed_at_ = SDL_GetTicks(), why_ = std::move(why);
    }
    // the program is there: the full bar is seen for a moment; true once it may start
    bool ready() {
        if (!ready_at_) ready_at_ = SDL_GetTicks();
        if (SDL_GetTicks() - ready_at_ >= 700) leave();
        return gone();
    }
    void leave() { if (!leaving_at_) leaving_at_ = SDL_GetTicks(); } // it fades out, and what was behind lights up
    bool done() const { return ready_at_ != 0; }
    bool leaving() const { return leaving_at_ != 0; }
    bool gone() const { return leaving_at_ && SDL_GetTicks() - leaving_at_ >= OUT_MS; }
    // true: back to the HOME Menu (the button, B or A). HOME is the host's
    bool event(const SDL_Event &e, SDL_Renderer *r) {
        if (SDL_GetTicks() - shown_at_ < 600 || ready_at_ || leaving_at_) return false;
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            return !e.key.repeat && (e.key.scancode == SDL_SCANCODE_J || e.key.scancode == SDL_SCANCODE_K || e.key.scancode == SDL_SCANCODE_ESCAPE);
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: return e.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH || e.gbutton.button == SDL_GAMEPAD_BUTTON_EAST;
        case SDL_EVENT_MOUSE_MOTION: hover_ = over(r, e.motion.x, e.motion.y); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: pressed_ = e.button.button == SDL_BUTTON_LEFT && over(r, e.button.x, e.button.y); break;
        case SDL_EVENT_MOUSE_BUTTON_UP: return std::exchange(pressed_, false) && over(r, e.button.x, e.button.y);
        default: break;
        }
        return false;
    }
    // the whole window: `behind` darker, and the notice over it
    void draw(SDL_Renderer *r, SDL_Texture *behind) {
        const uint64_t now = SDL_GetTicks();
        float in = std::min(1.0f, float(now - shown_at_) / 220.0f);
        in = 1 - (1 - in) * (1 - in) * (1 - in);
        if (leaving_at_) in *= 1 - std::min(1.0f, float(now - leaving_at_) / OUT_MS);
        SDL_SetRenderLogicalPresentation(r, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
        SDL_SetRenderScale(r, 1, 1), SDL_SetRenderViewport(r, nullptr), SDL_SetRenderClipRect(r, nullptr);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        if (behind) {
            const uint8_t light = uint8_t(255 - 140 * in);
            SDL_SetTextureColorMod(behind, light, light, light);
            SDL_RenderTexture(r, behind, nullptr, nullptr);
            SDL_SetTextureColorMod(behind, 255, 255, 255);
        }
        advance(now);
        int w = 0, h = 0;
        SDL_GetCurrentRenderOutputSize(r, &w, &h);
        const float s = std::clamp(std::min(h / 440.0f, w / 400.0f), 1.0f, 6.0f);
        paint(r, s);
        if (!texture_) return;
        const float k = 0.9f + 0.1f * in, cw = (W + 2 * M) * s * k, ch = (H + 2 * M) * s * k;
        const SDL_FRect to{std::round((w - cw) / 2), std::round((h - ch) / 2), cw, ch};
        const uint8_t a = uint8_t(255 * in);
        SDL_SetTextureColorMod(texture_, a, a, a), SDL_SetTextureAlphaMod(texture_, a);
        SDL_RenderTexture(r, texture_, nullptr, &to);
        button_ = {to.x + (M + 0) * s * k, to.y + (M + H - B) * s * k, W * s * k, B * s * k};
        if (in >= 1 && !failed_at_ && bar_ > 2) { // a light that runs along the bar
            const float x = to.x + (M + 20) * s, y = to.y + (M + BAR) * s, width = (W - 40) * s * bar_ / 100;
            const SDL_Rect clip{int(x), int(y), int(width), int(14 * s)};
            SDL_SetRenderClipRect(r, &clip);
            const float at = float(now % 2200) / 2200 * (width + 120 * s) - 60 * s;
            SDL_Vertex v[6];
            const float xs[3] = {x + at - 40 * s, x + at, x + at + 40 * s}, alpha[3] = {0, 0.38f, 0};
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 2; j++) v[i * 2 + j] = {{xs[i], y + (j ? 13 : 1) * s}, {1, 1, 1, alpha[i]}, {0, 0}};
            const int order[12] = {0, 1, 2, 1, 2, 3, 2, 3, 4, 3, 4, 5};
            SDL_BlendMode mode;
            SDL_GetRenderDrawBlendMode(r, &mode);
            SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
            SDL_RenderGeometry(r, nullptr, v, 6, order, 12);
            SDL_SetRenderDrawBlendMode(r, mode);
            SDL_SetRenderClipRect(r, nullptr);
        }
    }
    void forget() { // its picture belongs to the renderer
        if (texture_) SDL_DestroyTexture(texture_), texture_ = nullptr;
        drawn_.clear();
    }

private:
    static constexpr uint64_t OUT_MS = 160;
    static constexpr float W = 340, H = 206, M = 18, B = 40, BAR = 96; // the window, its margin, its button, where the bar is

    bool over(SDL_Renderer *r, float x, float y) const {
        int w = 0, h = 0, ow = 0, oh = 0;
        SDL_GetWindowSize(SDL_GetRenderWindow(r), &w, &h), SDL_GetCurrentRenderOutputSize(r, &ow, &oh);
        const SDL_FPoint p{w ? x * ow / w : x, h ? y * oh / h : y};
        return SDL_PointInRectFloat(&p, &button_);
    }
    void advance(uint64_t now) {
        const float dt = moved_at_ && now - moved_at_ < 500 ? (now - moved_at_) / 1000.0f : 0;
        moved_at_ = now;
        if (failed_at_) return;
        how_far_.advance(now);
        is_ = how_far_.is, percent_ = how_far_.percent;
        if (ready_at_) percent_ = 100;
        bar_ += (percent_ - bar_) * std::min(1.0f, dt * (ready_at_ ? 9.0f : 2.5f));
        if (percent_ - bar_ < 0.05f) bar_ = percent_;
    }
    const char *say(const char *es, const char *en) const { return spanish_ ? es : en; }
    std::string time_left() const {
        if (ready_at_) return say("¡Listo!", "Ready!");
        return how_far_.time_left(spanish_);
    }
    std::string fit(std::string text, float size, float width) const {
        if (font_.width(text, size) <= width) return text;
        while (!text.empty() && font_.width(text + "...", size) > width) {
            while (!text.empty() && (uint8_t(text.back()) & 0xC0) == 0x80) text.pop_back();
            if (!text.empty()) text.pop_back();
        }
        while (!text.empty() && text.back() == ' ') text.pop_back();
        return text + "...";
    }
    std::vector<std::string> lines(const std::string &text, float size, float width, size_t most) const {
        std::vector<std::string> out;
        std::istringstream words(text);
        for (std::string word; words >> word;) {
            if (!out.empty() && font_.width(out.back() + " " + word, size) <= width) out.back() += " " + word;
            else if (out.size() < most) out.push_back(word);
            else out.back() += " " + word;
        }
        for (std::string &line : out) line = fit(line, size, width);
        return out;
    }

    void paint(SDL_Renderer *r, float s) {
        char percent[16];
        std::snprintf(percent, sizeof percent, "%d %%", int(bar_ + 0.5f));
        const std::string time = time_left();
        const std::string now = std::to_string(s) + "|" + percent + "|" + time + "|" + std::to_string(int(bar_ * (W - 40) * s / 100)) + "|" +
                                std::to_string(is_.waiting) + std::to_string(failed_at_) + std::to_string(pressed_) + std::to_string(hover_);
        if (texture_ && now == drawn_ && owner_ == r) return;
        drawn_ = now, owner_ = r;
        const int cw = int(std::ceil((W + 2 * M) * s)), ch = int(std::ceil((H + 2 * M) * s));
        Canvas c(cw, ch);
        auto at = [&](float x, float y, float w, float h) { return SDL_FRect{(M + x) * s, (M + y) * s, w * s, h * s}; };
        auto text = [&](float x, float y, float size, const std::string &t, Color color, float bold = 0) {
            if (font_) font_.draw(c, (M + x) * s, (M + y) * s, size * s, t, color, bold * s);
        };
        const Color dark{70, 70, 74}, grey{122, 122, 128}, blue{22, 142, 206};
        // the window: a shadow, a white edge, the paper, and the button at its foot
        c.box(at(0, 5, W, H), 14 * s, {0, 0, 0, 0.55f}, {0, 0, 0, 0.55f}, 11 * s);
        c.box(at(0, 0, W, H), 14 * s, {255, 255, 255}, {214, 214, 218});
        c.box(at(1.5f, 1.5f, W - 3, H - 3), 12.5f * s, {251, 251, 252}, {236, 236, 239});
        const float top = (M + H - B) * s;
        const Color light = pressed_ ? Color{112, 200, 238} : hover_ ? Color{228, 246, 255} : Color{246, 246, 248};
        const Color deep = pressed_ ? Color{62, 170, 222} : hover_ ? Color{190, 230, 250} : Color{216, 216, 222};
        c.box(at(1.5f, H - B - 14, W - 3, B + 12.5f), 12.5f * s, light, deep, 0, std::round(top));
        c.box({(M + 1.5f) * s, std::round(top), (W - 3) * s, std::max(1.0f, std::round(s * 0.7f))}, 0, {196, 196, 202}, {196, 196, 202});
        // the program
        if (!who_.rgba.empty()) {
            c.box(at(18, 19, 52, 52), 9 * s, {0, 0, 0, 0.35f}, {0, 0, 0, 0.35f}, 3 * s);
            c.box(at(17, 16, 54, 54), 10 * s, {255, 255, 255}, {226, 226, 230});
            c.image(who_.rgba, 48, 48, at(20, 19, 48, 48), 7 * s);
        }
        const float x = who_.rgba.empty() ? 20.0f : 82.0f, width = W - x - 16;
        auto name = lines(who_.name.empty() ? say("Programa", "Program") : who_.name, 21 * s, width * s, 2);
        float y = name.size() > 1 ? 13.0f : 21.0f;
        for (const auto &line : name) text(x, y, 21, line, dark, 0.35f), y += 20;
        const std::string doing = failed_at_ ? say("No se ha podido preparar", "It could not be prepared")
                                  : ready_at_ ? say("Abriendo...", "Opening...")
                                  : is_.waiting ? say("Esperando su turno...", "Waiting for its turn...")
                                  : first_time_ ? say("Preparando el programa...", "Preparing the program...")
                                                : say("Actualizando el programa...", "Updating the program...");
        text(x, y + 1, 17, doing, failed_at_ ? Color{206, 62, 52} : blue);
        if (failed_at_) {
            y = 88;
            for (const auto &line : lines(why_.empty() ? say("Ábrelo otra vez para volver a intentarlo. Si sigue igual, el motivo está en el registro de la carpeta dist/nand/import.",
                                                             "Open it again to retry. If it fails again, the log in dist/nand/import says why.")
                                                       : why_, 17 * s, (W - 40) * s, 4))
                text(20, y, 17, line, dark), y += 18;
        } else {
            // the bar: a groove, and what is done
            c.box(at(20, BAR, W - 40, 14), 7 * s, {178, 178, 186}, {212, 212, 218});
            c.box(at(21, BAR + 1.5f, W - 42, 12), 6 * s, {204, 204, 211}, {224, 224, 229});
            if (bar_ > 0.3f) {
                const float right = (M + 20 + (W - 40) * bar_ / 100) * s;
                const float long_enough = std::max(14.0f, (W - 40) * bar_ / 100);
                c.box(at(20, BAR, long_enough, 14), 7 * s, {24, 138, 204}, {14, 112, 178}, 0, -1e9f, 1e9f, right);
                c.box(at(21, BAR + 1, long_enough - 2, 12), 6 * s, {112, 212, 248}, {32, 160, 222}, 0, -1e9f, 1e9f, right);
            }
            if (!is_.waiting || ready_at_) text(20, BAR + 19, 19, percent, dark, 0.3f);
            if (!time.empty()) text(W - 20 - font_.width(time, 17 * s) / s, BAR + 20, 17, time, dark);
            const std::string note = is_.waiting ? say("Antes tiene que terminar otro programa.", "Another program has to finish first.")
                                     : first_time_ ? say("Solo hace falta la primera vez que se abre.", "Only needed the first time it is opened.")
                                                   : say("Ha cambiado desde la última vez.", "It has changed since the last time.");
            text(20, BAR + 43, 15, fit(note, 15 * s, (W - 40) * s), grey);
        }
        const std::string back = std::string(font_.has(0xE001) ? "\xEE\x80\x81 " : "") + say("Volver al menú HOME", "Back to the HOME Menu");
        text((W - font_.width(back, 19 * s) / s) / 2, H - B + 10, 19, back, dark);

        if (texture_ && (int(texture_->w) != cw || int(texture_->h) != ch)) SDL_DestroyTexture(texture_), texture_ = nullptr;
        if (!texture_) {
            texture_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, cw, ch);
            if (!texture_) return;
            SDL_SetTextureBlendMode(texture_, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
        }
        std::vector<uint8_t> out(c.px.size());
        for (size_t i = 0; i < out.size(); i++) out[i] = uint8_t(std::clamp(c.px[i], 0.0f, 1.0f) * 255 + 0.5f);
        SDL_UpdateTexture(texture_, nullptr, out.data(), cw * 4);
    }

    uint64_t id_ = 0, shown_at_ = 0, moved_at_ = 0, ready_at_ = 0, failed_at_ = 0, leaving_at_ = 0;
    bool spanish_ = true, first_time_ = true, pressed_ = false, hover_ = false;
    float percent_ = 0, bar_ = 0;
    Progress how_far_;
    Estimate is_;
    std::string why_, drawn_;
    title_identity::Identity who_;
    Font font_;
    SDL_FRect button_{};
    SDL_Texture *texture_ = nullptr;
    SDL_Renderer *owner_ = nullptr;
};

} // namespace preparing
