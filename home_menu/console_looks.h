#pragma once
// Draws the console's own layouts, pictures and letters, which installer/looks.py took from the user's files
// (screens.txt and t<n>.rgba in `folder`): the installer's pages, and the host's notice (preparing_popup.h).
#include <SDL3/SDL.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace console_looks {

inline float scale = 3;             // screen pixels to one of the console's
inline SDL_FPoint origin{0, 0};   // where the console's screen begins
inline const std::string &(*translate)(const std::string &) = nullptr; // of what it writes
inline SDL_Renderer *R;
inline std::string folder;
inline std::vector<SDL_Texture *> textures;
inline std::vector<int> wraps;

struct Quad { int tex; float x, y, w, h, uv[8]; SDL_FColor c[4]; float a; };
struct Text { std::string name; float x, y, w, h; int org, align; float sx, sy, ls; SDL_FColor c; float a; };
struct Item { int kind, at; };
struct Layout { std::vector<Item> items; std::vector<Quad> quads; std::vector<Text> texts; std::vector<SDL_FRect> bounds; };
inline std::map<std::string, Layout> layouts;
struct Glyph { int x, y, left, wide, advance; };
inline std::map<int, Glyph> glyphs;
inline std::map<std::string, int> named;
inline int font_w = 1, font_h = 1;

// the pictures belong to the renderer
inline void forget() {
    for (SDL_Texture *t : textures) SDL_DestroyTexture(t);
    textures.clear(), wraps.clear(), layouts.clear(), glyphs.clear(), named.clear();
}

inline SDL_FColor colour(const std::string &s) {
    const unsigned v = unsigned(std::stoul(s.size() == 6 ? s + "ff" : s, nullptr, 16));
    return {float(v >> 24) / 255, float(v >> 16 & 255) / 255, float(v >> 8 & 255) / 255, float(v & 255) / 255};
}

inline bool load() {
    std::ifstream in(std::filesystem::u8path(folder + "screens.txt"));
    std::string line, kind;
    Layout *l = nullptr;
    int count = 0;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        s >> kind;
        if (kind == "L") { s >> kind; l = &layouts[kind]; }
        else if (kind == "Q") {
            Quad q; std::string c;
            s >> q.tex >> q.x >> q.y >> q.w >> q.h;
            for (float &v : q.uv) s >> v;
            for (SDL_FColor &v : q.c) s >> c, v = colour(c);
            s >> q.a;
            count = std::max(count, q.tex + 1);
            l->items.push_back({0, int(l->quads.size())}), l->quads.push_back(q);
        } else if (kind == "T") {
            Text t; std::string c;
            s >> t.name >> t.x >> t.y >> t.w >> t.h >> t.org >> t.align >> t.sx >> t.sy >> t.ls >> c >> t.a;
            t.c = colour(c);
            l->items.push_back({1, int(l->texts.size())}), l->texts.push_back(t);
        } else if (kind == "B") { SDL_FRect r; s >> r.x >> r.y >> r.w >> r.h; l->bounds.push_back(r); }
        else if (kind == "G") { int c; Glyph g; s >> c >> g.x >> g.y >> g.left >> g.wide >> g.advance; glyphs[c] = g; }
        else if (kind == "N") { std::string n; int t; s >> n >> t; named[n] = t, count = std::max(count, t + 1); }
    }
    for (int i = 0; i < count; i++) {
        size_t size = 0;
        auto *d = static_cast<uint8_t *>(SDL_LoadFile((folder + "t" + std::to_string(i) + ".rgba").c_str(), &size));
        if (!d) return false;
        const int w = d[0] | d[1] << 8, h = d[2] | d[3] << 8;
        SDL_Texture *t = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
        SDL_UpdateTexture(t, nullptr, d + 8, w * 4);
        SDL_SetTextureBlendMode(t, d[4] & 16 ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND), SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
        textures.push_back(t), wraps.push_back(d[4] & 15);
        if (named.count("font") && named["font"] == i) font_w = w, font_h = h;
        SDL_free(d);
    }
    return !layouts.empty();
}

// what is drawn: a layout's middle (in the console's pixels), its opacity
struct At { float x, y, a; };

inline float zoom = 1; // about the middle of the touch screen: a notice comes and goes a little smaller or larger

inline void quad(int tex, const SDL_FPoint (&p)[4], const float *uv, const SDL_FColor (&c)[4], float a) {
    SDL_Vertex v[4];
    for (int i = 0; i < 4; i++) v[i] = {{((p[i].x - 160) * zoom + 160) * scale + origin.x, ((p[i].y - 120) * zoom + 120) * scale + origin.y}, {c[i].r, c[i].g, c[i].b, c[i].a * a}, {uv[2 * i], uv[2 * i + 1]}};
    const int index[] = {0, 1, 2, 2, 1, 3};
    const auto mode = [](int w) { return w ? SDL_TEXTURE_ADDRESS_WRAP : SDL_TEXTURE_ADDRESS_CLAMP; };
    SDL_SetRenderTextureAddressMode(R, mode(wraps[size_t(tex)] & 3), mode(wraps[size_t(tex)] >> 2));
    SDL_RenderGeometry(R, textures[size_t(tex)], v, 4, index, 6);
}

inline void picture(int tex, float x, float y, float w, float h, SDL_FRect uv, float a) {
    const SDL_FColor c[4] = {{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}};
    const float t[8] = {uv.x, uv.y, uv.x + uv.w, uv.y, uv.x, uv.y + uv.h, uv.x + uv.w, uv.y + uv.h};
    quad(tex, {{x, y}, {x + w, y}, {x, y + h}, {x + w, y + h}}, t, c, a);
}

inline std::vector<int> decode(const std::string &s) {
    std::vector<int> r;
    const char *p = s.c_str();
    while (const Uint32 c = SDL_StepUTF8(&p, nullptr)) r.push_back(int(c));
    return r;
}

inline float advance(int c, float sx) { const auto g = glyphs.find(c); return g == glyphs.end() ? 0 : float(g->second.advance) * sx / 25; }

inline float width(const std::vector<int> &s, float sx) { float w = 0; for (int c : s) w += advance(c, sx); return w; }

// one text as the console's library sets it: `org` its place in the box (0-8), `align` its lines' (0: as org)
inline void write(const std::string &spanish, float x, float y, float w, float h, int org, int align, float sx, float sy, float ls, SDL_FColor c, float a) {
    const std::string &text = translate ? translate(spanish) : spanish;
    std::vector<std::vector<int>> lines(1);
    for (int ch : decode(text)) if (ch == '\n') lines.emplace_back(); else lines.back().push_back(ch);
    float widest = 0;
    for (const auto &l : lines) widest = std::max(widest, width(l, sx));
    const float squeeze = widest > w && w > 0 ? w / widest : 1; // never outside its box
    sx *= squeeze, widest *= squeeze;
    const float tall = float(lines.size()) * sy + float(lines.size() - 1) * ls;
    const float left = x - w / 2 + (w - widest) * float(org % 3) / 2;
    float top = y - h / 2 + (h - tall) * float(org / 3) / 2;
    const int each = align ? align - 1 : org % 3;
    const float kx = sx / 25, font_w = float(console_looks::font_w), font_h = float(console_looks::font_h);
    const SDL_FColor cs[4] = {c, c, c, c};
    for (const auto &l : lines) {
        float at = left + (widest - width(l, sx)) * float(each) / 2;
        for (int ch : l) {
            const auto g = glyphs.find(ch);
            if (g == glyphs.end()) continue;
            const Glyph &q = g->second;
            if (q.wide) {
                const float gx = at + float(q.left) * kx, gw = float(q.wide) * kx, u = float(q.x), v = float(q.y);
                const float uv[8] = {u / font_w, v / font_h, (u + float(q.wide)) / font_w, v / font_h,
                                     u / font_w, (v + 30) / font_h, (u + float(q.wide)) / font_w, (v + 30) / font_h};
                quad(named["font"], {{gx, top}, {gx + gw, top}, {gx, top + sy}, {gx + gw, top + sy}}, uv, cs, a);
            }
            at += float(q.advance) * kx;
        }
        top += sy + ls;
    }
}

using Words = std::map<std::string, std::string>; // what each of a layout's texts says
inline void draw(const std::string &name, At at, const Words &words = {}) {
    const Layout &l = layouts[name];
    for (const Item &i : l.items) {
        if (!i.kind) {
            const Quad &q = l.quads[size_t(i.at)];
            const float x = at.x + q.x, y = at.y + q.y;
            quad(q.tex, {{x, y}, {x + q.w, y}, {x, y + q.h}, {x + q.w, y + q.h}}, q.uv, q.c, q.a * at.a);
        } else {
            const Text &t = l.texts[size_t(i.at)];
            const auto w = words.find(t.name);
            if (w != words.end()) write(w->second, at.x + t.x, at.y + t.y, t.w, t.h, t.org, t.align, t.sx, t.sy, t.ls, t.c, t.a * at.a);
        }
    }
}

} // namespace console_looks
