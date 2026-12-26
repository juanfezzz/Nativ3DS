#pragma once
// The launcher's drawing: round shapes, soft shadows and glass made of triangles, its own letters (type.h) and the console's own
// icons (installer/looks.py --launcher). A page is drawn anew each time and says what can be chosen in it; the mouse, the keyboard
// and a controller all go through that.
#include "../console_looks.h"
#include "type.h"

#include <cmath>
#include <functional>

namespace ui {
namespace look = console_looks;
using Colour = SDL_FColor;

constexpr Colour rgb(unsigned v, float a = 1) { return {float(v >> 16 & 255) / 255, float(v >> 8 & 255) / 255, float(v & 255) / 255, a}; }
constexpr Colour BACK = rgb(0x0B0C0F), RED = rgb(0xE60012), WHITE = rgb(0xFFFFFF), SOFT = rgb(0xFFFFFF, 0.86f), GREY = rgb(0xFFFFFF, 0.60f), DIM = rgb(0xFFFFFF, 0.38f),
                 GOLD = rgb(0xFFCB45), INK = rgb(0x101114), GLASS = rgb(0xFFFFFF, 0.10f), FAINT = rgb(0xFFFFFF, 0.06f), SHEET = rgb(0x17191E, 0.97f);
inline Colour faded(Colour c, float a) { c.a *= a; return c; }
inline Colour mixed(Colour a, Colour b, float t) { t = std::clamp(t, 0.f, 1.f); return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t}; }

inline SDL_Renderer *R;
inline float W = 1280, H = 720; // in the page's own pixels
inline float opacity = 1;       // of what is drawn now
inline bool moving = false;     // something is halfway: another frame

inline bool off = false; // a window over the page has it all
struct Item { int id; SDL_FRect r; bool list; };
inline std::vector<Item> items, before; // what this frame has, and the one on screen
inline int focus = 0;                   // the chosen one
inline bool by_mouse = true, show_focus = false;
inline SDL_FPoint mouse{-1, -1};
inline int pressed_on = 0;
inline bool down = false, up = false, enter = false; // in this frame
inline std::function<void(const char *)> sound;
inline SDL_FRect clip{0, 0, 1e6f, 1e6f};

inline bool inside(const SDL_FRect &r, SDL_FPoint p) { return p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h; }

inline std::map<int, float> values;
inline uint64_t frame_ms = 16;
inline float ease(int id, float to, float speed = 14) {
    const auto [v, first] = values.try_emplace(id, to);
    float &x = v->second;
    x += (to - x) * (1 - std::exp(-speed * float(frame_ms) / 1000));
    if (std::fabs(to - x) < 0.004f * std::max(1.f, std::fabs(to))) x = to;
    else moving = true;
    return x;
}

// the same with a little weight: it goes past and comes back
struct Swing { float x, v; };
inline std::map<int, Swing> swings;
inline float spring(int id, float to, float stiff = 340, float brake = 25) {
    const auto [at, first] = swings.try_emplace(id, Swing{to, 0});
    Swing &s = at->second;
    const float unit = std::max(1.f, std::fabs(to));
    if (std::fabs(to - s.x) < 0.0015f * unit && std::fabs(s.v) < 0.02f * unit) return s = {to, 0}, to;
    for (float t = float(std::min<uint64_t>(frame_ms, 40)) / 1000; t > 0; t -= 0.004f) {
        const float d = std::min(t, 0.004f);
        s.v += ((to - s.x) * stiff - s.v * brake) * d, s.x += s.v * d;
    }
    return moving = true, s.x;
}
inline void put(int id, float to) { swings[id] = {to, 0}; }

inline int named(const char *name) { const auto n = look::named.find(name); return n == look::named.end() ? -1 : n->second; }

inline void picture(SDL_Texture *t, SDL_FRect r, Colour c = {1, 1, 1, 1}, const SDL_FRect *from = nullptr) {
    if (!t) return;
    SDL_SetTextureColorModFloat(t, c.r, c.g, c.b), SDL_SetTextureAlphaModFloat(t, c.a * opacity);
    SDL_RenderTexture(R, t, from, &r);
}
inline void sprite(const char *name, SDL_FRect r, Colour c = {1, 1, 1, 1}) {
    if (const int t = named(name); t >= 0) picture(look::textures[size_t(t)], r, c);
}
inline void icon(const char *name, float cx, float cy, float size, Colour c = {1, 1, 1, 1}) { // as wide or as tall as `size`
    const int t = named(name);
    if (t < 0) return;
    float w, h;
    SDL_GetTextureSize(look::textures[size_t(t)], &w, &h);
    const float k = size / std::max(w, h);
    sprite(name, {cx - w * k / 2, cy - h * k / 2, w * k, h * k}, c);
}
inline void fill(SDL_FRect r, Colour c) {
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColorFloat(R, c.r, c.g, c.b, c.a * opacity), SDL_RenderFillRect(R, &r);
}

// ---- shapes: rings of points around a rounded rectangle, each ring with its own distance and strength ----

inline float pixel = 1; // one of the screen's, in the page's
struct Ring { float out, a; };
inline void around(SDL_FRect r, float radius, std::vector<SDL_FPoint> &p, float out, int n) {
    r = {r.x - out, r.y - out, r.w + 2 * out, r.h + 2 * out};
    radius = std::clamp(radius + out, 0.01f, std::max(0.01f, std::min(r.w, r.h) / 2));
    const float cx[] = {r.x + r.w - radius, r.x + radius, r.x + radius, r.x + r.w - radius}, cy[] = {r.y + r.h - radius, r.y + r.h - radius, r.y + radius, r.y + radius};
    for (int q = 0; q < 4; q++)
        for (int i = 0; i <= n; i++) {
            const float a = (float(q) + float(i) / float(n)) * 1.5707963f;
            p.push_back({cx[q] + radius * std::cos(a), cy[q] + radius * std::sin(a)});
        }
}
inline void shape(SDL_FRect r, float radius, const std::vector<Ring> &rings, Colour top, Colour bottom, bool filled = true, SDL_Texture *t = nullptr, const SDL_FRect *from = nullptr) {
    if (r.w <= 0 || r.h <= 0 || opacity * std::max(top.a, bottom.a) < 0.002f) return;
    radius = std::min(radius, std::min(r.w, r.h) / 2);
    const int n = std::clamp(int(radius * type::scale / 3), 4, 24), each = 4 * (n + 1);
    static std::vector<SDL_FPoint> p;
    static std::vector<SDL_Vertex> v;
    static std::vector<int> o;
    p.clear(), v.clear(), o.clear();
    for (const Ring &g : rings) around(r, radius, p, g.out, n);
    float tw = 1, th = 1;
    SDL_FRect f{0, 0, 1, 1};
    if (t) SDL_GetTextureSize(t, &tw, &th), f = from ? SDL_FRect{from->x / tw, from->y / th, from->w / tw, from->h / th} : f, SDL_SetTextureColorModFloat(t, 1, 1, 1), SDL_SetTextureAlphaModFloat(t, 1);
    auto add = [&](SDL_FPoint q, float a) {
        const float x = (q.x - r.x) / r.w, y = std::clamp((q.y - r.y) / r.h, 0.f, 1.f);
        Colour c = mixed(top, bottom, y);
        c.a *= a * opacity;
        v.push_back({q, c, {f.x + std::clamp(x, 0.f, 1.f) * f.w, f.y + y * f.h}});
    };
    for (size_t i = 0; i < p.size(); i++) add(p[i], rings[i / size_t(each)].a);
    for (int g = 0; g + 1 < int(rings.size()); g++)
        for (int i = 0; i < each; i++) {
            const int a = g * each + i, b = g * each + (i + 1) % each;
            for (const int q : {a, b, b + each, a, b + each, a + each}) o.push_back(q);
        }
    if (filled) {
        add({r.x + r.w / 2, r.y + r.h / 2}, rings[0].a);
        for (int i = 0; i < each; i++) for (const int q : {int(v.size()) - 1, i, (i + 1) % each}) o.push_back(q);
    }
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(R, t, v.data(), int(v.size()), o.data(), int(o.size()));
}
inline void box(SDL_FRect r, float radius, Colour c) { shape(r, radius, {{-pixel / 2, 1}, {pixel / 2, 0}}, c, c); }
inline void box(SDL_FRect r, float radius, Colour top, Colour bottom) { shape(r, radius, {{-pixel / 2, 1}, {pixel / 2, 0}}, top, bottom); }
inline void image(SDL_Texture *t, SDL_FRect r, float radius, Colour c = {1, 1, 1, 1}, const SDL_FRect *from = nullptr) { if (t) shape(r, radius, {{-pixel / 2, 1}, {pixel / 2, 0}}, c, c, true, t, from); }
inline void outline(SDL_FRect r, float radius, float thick, Colour c) { shape(r, radius, {{-pixel / 2, 0}, {pixel / 2, 1}, {thick - pixel / 2, 1}, {thick + pixel / 2, 0}}, c, c, false); }
inline void shadow(SDL_FRect r, float radius, float wide, float a, float lower = 6) {
    r.y += lower;
    shape(r, radius, {{-wide * 0.5f, 1}, {-wide * 0.2f, 0.86f}, {0, 0.62f}, {wide * 0.25f, 0.36f}, {wide * 0.5f, 0.17f}, {wide * 0.75f, 0.06f}, {wide, 0}}, rgb(0, a), rgb(0, a));
}
inline void glow(SDL_FRect r, float radius, float wide, Colour c) {
    shape(r, radius, {{0, 1}, {wide * 0.2f, 0.6f}, {wide * 0.45f, 0.27f}, {wide * 0.7f, 0.09f}, {wide, 0}}, c, c, false);
}

// ---- letters: `size` as Windows counts it, in the page's pixels ----

inline bool of_the_console(const std::string &s) { return s.size() == 3 && uint8_t(s[0]) == 0xEE && uint8_t(s[1]) < 0x84; } // its buttons
inline float width(const std::string &s, float size, bool bold = false) { return of_the_console(s) ? look::width(look::decode(s), size * 25 / 30) : type::width(s, size, bold); }
inline std::string fit(const std::string &s, float size, float w, bool bold = false) {
    if (width(s, size, bold) <= w) return s;
    std::string r = s;
    while (!r.empty() && width(r + "\u2026", size, bold) > w) {
        while (!r.empty() && (r.back() & 0xC0) == 0x80) r.pop_back();
        if (!r.empty()) r.pop_back();
    }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r + "\u2026";
}
// one of the small pictures, turned and larger or smaller; lines: only its edge
inline void sign(const std::string &s, float cx, float cy, float size, Colour c, float turn = 0, float large = 1, bool lines = false) {
    if (c.a * opacity < 0.004f) return;
    const type::Line &l = type::line(s, size, lines);
    if (!l.t) return;
    const float k = type::scale, px = float(type::pixels(size));
    const SDL_FPoint middle{(l.w / 2) / k * large, (px * 0.6625f + 2) / k * large};
    const SDL_FRect r{cx - middle.x, cy - middle.y, l.w / k * large, l.h / k * large};
    SDL_SetTextureColorModFloat(l.t, c.r, c.g, c.b), SDL_SetTextureAlphaModFloat(l.t, c.a * opacity);
    SDL_RenderTextureRotated(R, l.t, nullptr, &r, double(turn), &middle, SDL_FLIP_NONE);
}
inline float text(const std::string &s, float x, float y, float size, Colour c = WHITE, float align = 0, bool bold = false) { // y: the capitals' middle
    if (s.empty()) return 0;
    const float w = width(s, size, bold);
    if (c.a * opacity < 0.004f) return w;
    if (of_the_console(s)) {
        const float was = look::scale;
        look::scale = 1, look::origin = {0, 0}, look::zoom = 1;
        look::write(s, x - w * align + w / 2, y, w + 1, size, 4, 1, size * 25 / 30, size, 0, c, opacity);
        look::scale = was;
        return w;
    }
    const type::Line &l = type::line(s, size, bold);
    const float k = type::scale, px = float(type::pixels(size));
    const float left = std::round((x - w * align) * k) - 3, top = std::round(y * k - px * (type::sign_in(s) ? 0.6625f : 0.745f)) - 2; // on the screen's own pixels: sharp
    picture(l.t, {left / k, top / k, l.w / k, l.h / k}, c);
    return w;
}
inline std::vector<std::string> wrap(const std::string &s, float size, float w, size_t most) {
    std::vector<std::string> lines{""};
    std::string word;
    auto end = [&] {
        std::string &l = lines.back();
        if (l.empty()) l = word;
        else if (width(l + " " + word, size) <= w) l += " " + word;
        else lines.push_back(word);
        word.clear();
    };
    for (const char c : s) {
        if (c == ' ' || c == '\n') { if (!word.empty()) end(); if (c == '\n') lines.push_back(""); }
        else word += c;
    }
    if (!word.empty()) end();
    if (lines.size() > most) {
        for (size_t i = most; i < lines.size(); i++) lines[most - 1] += " " + lines[i];
        lines.resize(most);
    }
    for (auto &l : lines) l = fit(l, size, w);
    return lines;
}
inline float paragraph(const std::string &s, float x, float y, float size, float w, Colour c = GREY, size_t most = 12) {
    for (const auto &l : wrap(s, size, w, most)) text(l, x, y, size, c), y += size * 1.5f;
    return y;
}

// ---- what can be chosen ----

// true when it is: clicked, or accepted with the keyboard or a controller
inline bool item(int id, SDL_FRect r, bool list = false) {
    if (off) return false;
    items.push_back({id, r, list});
    const bool over = inside(r, mouse) && inside(clip, mouse);
    if (over && by_mouse && focus != id) focus = id;
    if (over && down) pressed_on = id;
    const bool clicked = over && up && pressed_on == id;
    return clicked || (enter && focus == id);
}
inline bool chosen(int id) { return !off && focus == id && (by_mouse ? inside(clip, mouse) : show_focus); }

enum Look { PLAIN, MAIN, QUIET };
inline SDL_FRect grown(SDL_FRect r, float k) { return {r.x - r.w * (k - 1) / 2, r.y - r.h * (k - 1) / 2, r.w * k, r.h * k}; }
inline bool button(int id, SDL_FRect r, const std::string &label, Look as = PLAIN, const char *pic = nullptr, bool on = true) {
    const bool hit = item(id, r) && on;
    const float h = ease(id * 4 + 1, chosen(id) && on ? 1.f : 0.f, 18), g = spring(id * 4 + 1, chosen(id) && on ? 1.f : 0.f), p = ease(id * 4 + 2, pressed_on == id ? 1.f : 0.f, 30);
    r = grown(r, 1 + std::min(0.05f, 8 / r.w) * g - 0.03f * p);
    const float round = r.h / 2;
    if (as == MAIN) {
        box(r, round, on ? mixed(RED, rgb(0xFF1F33), h) : FAINT);
        if (h > 0.01f) outline({r.x - 3, r.y - 3, r.w + 6, r.h + 6}, round + 3, 2.2f, rgb(0xFFFFFF, 0.95f * h));
    } else box(r, round, mixed(on ? as == QUIET ? FAINT : GLASS : rgb(0xFFFFFF, 0.04f), rgb(0xFFFFFF, 0.96f), h));
    const Colour ink = !on ? DIM : as == MAIN ? WHITE : mixed(WHITE, INK, h);
    const float size = std::clamp(r.h * 0.35f, 13.f, 18.f), gap = pic ? size + (label.empty() ? 0 : 12) : 0;
    const std::string s = label.empty() ? "" : fit(label, size, r.w - 28 - gap, true);
    const float w = width(s, size, true) + gap, x = r.x + (r.w - w) / 2, y = r.y + r.h / 2;
    if (pic) icon(pic, x + size / 2, y, size * 1.35f, ink);
    text(s, x + gap, y, size, ink, 0, true);
    if (hit && sound) sound("SE_CTR_COMMON_BUTTON");
    return hit;
}
inline float row(int id, SDL_FRect r) { // the light behind the chosen line
    const float h = ease(id * 4 + 1, chosen(id) ? 1.f : 0.f, 18);
    box({r.x, r.y + 2, r.w, r.h - 4}, 18, rgb(0xFFFFFF, 0.07f + 0.13f * h));
    return h;
}
inline bool toggle(int id, SDL_FRect r, const std::string &label, bool &on, const std::string &about = "", bool list = false, float in = 20, bool own = false) { // in: where its words begin
    const bool hit = item(id, r, list);
    if (hit) { on = !on; if (sound) sound(on ? "SE_CTR_HOME_CHECK_BTN" : "SE_CTR_HOME_CHECK_BTN_OFF"); }
    row(id, r);
    const float v = spring(id * 4 + 3, on ? 1.f : 0.f), tw = 46, th = 26;
    const SDL_FRect t{r.x + r.w - tw - 20, r.y + (r.h - th) / 2, tw, th};
    box(t, th / 2, mixed(rgb(0xFFFFFF, 0.16f), RED, v));
    const SDL_FRect knob{t.x + 3 + (tw - th) * v, t.y + 3, th - 6, th - 6};
    shadow(knob, 10, 5, 0.3f, 1), box(knob, 10, WHITE);
    const float y = about.empty() ? r.y + r.h / 2 : r.y + r.h / 2 - 11;
    text(fit(label, 16, r.w - tw - 40 - in, true), r.x + in, y, 16, own ? GOLD : WHITE, 0, true);
    if (!about.empty()) text(fit(about, 13, r.w - tw - 40 - in), r.x + in, y + 22, 13, GREY);
    return hit;
}
// one of several, with arrows at its sides when it is the chosen one
inline int nudge = 0; // the arrows on one of these: to which side
inline int pick(int id, SDL_FRect r, const std::string &label, const std::string &value, bool own = false, const std::string &about = "", float in = 20, int at = 0, int count = 0) {
    const bool hit = item(id, r, true);
    const float h = row(id, r), vw = std::min(230.f, r.w * 0.42f), v = r.y + r.h / 2, y = about.empty() ? v : v - 11;
    text(fit(label, 16, r.w - vw - in - 26, true), r.x + in, y, 16, own ? GOLD : WHITE, 0, true);
    if (!about.empty()) text(fit(about, 13, r.w - vw - in - 26), r.x + in, y + 22, 13, GREY);
    const SDL_FRect b{r.x + r.w - vw - 14, v - 21, vw, 42};
    box(b, 21, rgb(0x000000, 0.22f + 0.10f * h));
    static std::map<int, std::pair<int, float>> were; // which it was, and to which side it went
    auto &w = were.try_emplace(id, at, 1.f).first->second;
    if (w.first != at) w = {at, (at > w.first) == (std::abs(at - w.first) == 1) ? 1.f : -1.f}, put(id * 4 + 3, 0);
    const float t = std::clamp(spring(id * 4 + 3, 1, 260, 24), 0.f, 1.2f), was = opacity;
    opacity *= std::min(1.f, t);
    text(fit(value, 14.5f, vw - 72, true), b.x + vw / 2 + 22 * w.second * (1 - t), count > 1 ? v - 4 : v, 14.5f, WHITE, 0.5f, true);
    opacity = was;
    const bool left = by_mouse && mouse.x < b.x + vw / 2 && mouse.x >= b.x;
    for (const int s : {-1, 1}) sign(s < 0 ? "\uF01B" : "\uE76C", b.x + vw / 2 + float(s) * (vw / 2 - 20), v, 14, rgb(0xFFFFFF, 0.45f + 0.55f * (chosen(id) && left == (s < 0) ? h : 0)));
    for (int i = 0; i < count; i++) {
        const float on = ease(-(3000 + id * 8 + i), i == at ? 1.f : 0.f, 16), d = 4 + 8 * on;
        box({b.x + vw / 2 + (float(i) - float(count - 1) / 2) * 9 - d / 2 + (i > at ? 4.f : i < at ? -4.f : 0.f), v + 11, d, 4}, 2, mixed(rgb(0xFFFFFF, 0.30f), WHITE, on));
    }
    if (hit && sound) sound("SE_CTR_HOME_SLIDE_BTN_EDGE");
    return !hit ? 0 : nudge ? nudge : up && left ? -1 : 1;
}

// the nearest one that way
inline bool go(int dx, int dy) {
    by_mouse = false, show_focus = true;
    const auto at = std::find_if(before.begin(), before.end(), [](const Item &i) { return i.id == focus; });
    if (at == before.end()) {
        if (!before.empty()) focus = before.front().id;
        return !before.empty();
    }
    const SDL_FRect a = at->r;
    const Item *best = nullptr;
    float least = 1e9f;
    for (const Item &i : before) {
        if (i.id == focus) continue;
        if (dx && at->list && !i.list) continue; // what scrolls passes under other things
        const SDL_FRect &b = i.r;
        const float gap = dx > 0 ? b.x - (a.x + a.w) : dx < 0 ? a.x - (b.x + b.w) : dy > 0 ? b.y - (a.y + a.h) : a.y - (b.y + b.h);
        if (gap < -6) continue;
        const float off_ = dx ? std::max({0.f, b.y - (a.y + a.h), a.y - (b.y + b.h)}) : std::max({0.f, b.x - (a.x + a.w), a.x - (b.x + b.w)});
        if (dx && off_ > 0) continue; // sideways, only along its own line
        const float middle = dx ? std::fabs(a.y + a.h / 2 - b.y - b.h / 2) : std::fabs(a.x + a.w / 2 - b.x - b.w / 2);
        const float d = std::max(0.f, gap) + off_ * 4 + middle * 0.3f;
        if (d < least) least = d, best = &i;
    }
    if (!best) return false;
    focus = best->id;
    return true;
}

} // namespace ui
