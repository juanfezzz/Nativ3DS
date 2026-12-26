#pragma once
// The model in three dimensions a title shows in the HOME Menu's upper screen, out of its own banner ("CBMD": models "CGFX"
// with their textures, materials and animations). It is drawn here by the processor, as the console's GPU combines it.
#include "library.h"

#include <array>
#include <cmath>
#include <functional>
#include <thread>

namespace banner {

struct V3 { float x = 0, y = 0, z = 0; };
using M = std::array<float, 12>; // 3 rows of 4
inline M times(const M &a, const M &b) {
    M r;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++) r[size_t(i * 4 + j)] = a[size_t(i * 4)] * b[size_t(j)] + a[size_t(i * 4 + 1)] * b[size_t(4 + j)] + a[size_t(i * 4 + 2)] * b[size_t(8 + j)] + (j == 3 ? a[size_t(i * 4 + 3)] : 0);
    return r;
}
inline V3 point(const M &m, V3 v) { return {m[0] * v.x + m[1] * v.y + m[2] * v.z + m[3], m[4] * v.x + m[5] * v.y + m[6] * v.z + m[7], m[8] * v.x + m[9] * v.y + m[10] * v.z + m[11]}; }
inline V3 turned(const M &m, V3 v) { return {m[0] * v.x + m[1] * v.y + m[2] * v.z, m[4] * v.x + m[5] * v.y + m[6] * v.z, m[8] * v.x + m[9] * v.y + m[10] * v.z}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 unit(V3 v) { const float l = std::sqrt(dot(v, v)); return l > 1e-6f ? V3{v.x / l, v.y / l, v.z / l} : V3{0, 0, 1}; }

inline std::vector<uint8_t> unpacked(const uint8_t *p, size_t n) { // LZ11, or as it is
    if (n < 8 || p[0] != 0x11) return {p, p + n};
    const size_t size = p[1] | p[2] << 8 | p[3] << 16;
    std::vector<uint8_t> o;
    o.reserve(size);
    for (size_t at = 4; at < n && o.size() < size;) {
        const int f = p[at++];
        for (int b = 7; b >= 0 && at < n && o.size() < size; b--) {
            if (!(f >> b & 1)) { o.push_back(p[at++]); continue; }
            if (at + 4 > n) return o;
            const int k = p[at] >> 4;
            size_t len, back;
            if (k == 0) len = size_t((p[at] & 15) << 4 | p[at + 1] >> 4) + 0x11, back = size_t((p[at + 1] & 15) << 8 | p[at + 2]), at += 3;
            else if (k == 1) len = size_t((p[at] & 15) << 12 | p[at + 1] << 4 | p[at + 2] >> 4) + 0x111, back = size_t((p[at + 2] & 15) << 8 | p[at + 3]), at += 4;
            else len = size_t(k) + 1, back = size_t((p[at] & 15) << 8 | p[at + 1]), at += 2;
            if (back >= o.size()) return o;
            while (len--) o.push_back(o[o.size() - back - 1]);
        }
    }
    return o;
}

struct Texture { int w = 0, h = 0; std::vector<uint8_t> px; };

inline void decode(const uint8_t *d, size_t n, int w, int h, int f, Texture &t) {
    static const int bits[14] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    if (w < 8 || h < 8 || w > 1024 || h > 1024 || f > 13 || size_t(w) * size_t(h) * size_t(bits[f]) / 8 > n) return;
    t.w = w, t.h = h, t.px.assign(size_t(w) * size_t(h) * 4, 255);
    const auto put = [&](int x, int y, int r, int g, int b, int a) { uint8_t *p = &t.px[size_t(y * w + x) * 4]; p[0] = uint8_t(r), p[1] = uint8_t(g), p[2] = uint8_t(b), p[3] = uint8_t(a); };
    for (int ty = 0, tile = 0; ty < h; ty += 8) for (int tx = 0; tx < w; tx += 8, tile++) {
        const uint8_t *s = d + size_t(tile) * size_t(bits[f]) * 8;
        if (f >= 12) { // ETC1: four blocks of 4x4
            for (int q = 0; q < 4; q++) {
                uint64_t alpha = ~0ull, v;
                if (f == 13) std::memcpy(&alpha, s, 8), s += 8;
                std::memcpy(&v, s, 8), s += 8;
                const uint32_t lo = uint32_t(v), hi = uint32_t(v >> 32);
                const bool flip = hi & 1, diff = hi >> 1 & 1;
                int c[2][3];
                for (int k = 0; k < 3; k++) {
                    const int e = 24 - 8 * k, by = int(hi >> e & 255);
                    if (diff) { int x = by >> 3, y = by & 7; if (y > 3) y -= 8; y += x; c[0][k] = x << 3 | x >> 2, c[1][k] = (y & 31) << 3 | (y & 31) >> 2; }
                    else c[0][k] = (by >> 4) * 17, c[1][k] = (by & 15) * 17;
                }
                static const int step[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
                const int table[2] = {int(hi >> 5 & 7), int(hi >> 2 & 7)};
                for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) {
                    const int i = x * 4 + y, half = flip ? y > 1 : x > 1;
                    int m = step[table[half]][lo >> i & 1];
                    if (lo >> (16 + i) & 1) m = -m;
                    const auto one = [&](int k) { return std::clamp(c[half][k] + m, 0, 255); };
                    put(tx + (q & 1) * 4 + x, ty + (q >> 1) * 4 + y, one(0), one(1), one(2), int(alpha >> (4 * i) & 15) * 17);
                }
            }
            continue;
        }
        for (int i = 0; i < 64; i++) {
            const int x = tx + ((i & 1) | (i >> 1 & 2) | (i >> 2 & 4)), y = ty + ((i >> 1 & 1) | (i >> 2 & 2) | (i >> 3 & 4));
            const uint8_t *p = s + i * bits[f] / 8;
            const int v = bits[f] >= 16 ? p[0] | p[1] << 8 : bits[f] == 8 ? p[0] : (p[0] >> (4 * (i & 1)) & 15) * 17;
            const auto five = [](int k) { k &= 31; return k << 3 | k >> 2; };
            switch (f) {
            case 0: put(x, y, p[3], p[2], p[1], p[0]); break;
            case 1: put(x, y, p[2], p[1], p[0], 255); break;
            case 2: put(x, y, five(v >> 11), five(v >> 6), five(v >> 1), v & 1 ? 255 : 0); break;
            case 3: put(x, y, five(v >> 11), (v >> 5 & 63) << 2 | (v >> 9 & 3), five(v), 255); break;
            case 4: put(x, y, (v >> 12) * 17, (v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17); break;
            case 5: put(x, y, p[1], p[1], p[1], p[0]); break;
            case 6: put(x, y, p[1], p[0], 0, 255); break;
            case 9: put(x, y, (v >> 4) * 17, (v >> 4) * 17, (v >> 4) * 17, (v & 15) * 17); break;
            case 8: case 11: put(x, y, 0, 0, 0, v); break;
            default: put(x, y, v, v, v, 255);
            }
        }
    }
}

struct Curve {
    struct Key { float t, v, in, out; int way = 2; }; // way: 0 it stays until the next, 1 a line, 2 a curve
    bool there = false;
    std::vector<Key> keys;
    float at(float t) const {
        if (keys.empty()) return 0;
        if (t <= keys[0].t) return keys[0].v;
        for (size_t i = 1; i < keys.size(); i++) if (t < keys[i].t) {
            const Key &a = keys[i - 1], &b = keys[i];
            const float n = b.t - a.t, k = (t - a.t) / n;
            if (a.way == 0 || n <= 0) return a.v;
            if (a.way == 1) return a.v + (b.v - a.v) * k;
            const float k2 = k * k, k3 = k2 * k;
            return a.v * (2 * k3 - 3 * k2 + 1) + b.v * (3 * k2 - 2 * k3) + (a.out * (k3 - 2 * k2 + k) + b.in * (k3 - k2)) * n;
        }
        return keys.back().v;
    }
};

struct Bone { std::string name; int parent = -1; V3 s{1, 1, 1}, r, t; M inverse{}; bool faces = false; Curve c[9]; std::vector<std::array<float, 4>> quats; std::vector<V3> moves, sizes; float frames = 1; bool animated = false; };
struct Vertex { V3 p, n; float c[4]{1, 1, 1, 1}, uv[3][2]{}; uint8_t bone[4]{}; float weight[4]{1, 0, 0, 0}; };
struct Part { std::vector<int> bones; int skin = 0; std::vector<uint32_t> faces; };
struct Shape { std::vector<Vertex> v; std::vector<Part> parts; bool normals = false, colours = false; };
struct Coords { int from = 0, kind = 0, maker = 0; float s[2]{1, 1}, r = 0, t[2]{}, m[6]{1, 0, 0, 0, 1, 0}; Curve cs[2], cr, ct[2]; bool animated = false; };
// a curve of the light of a material, by the angle it asks for
struct Table {
    bool one_side = false;
    std::vector<float> v;
    float at(float x) const { return v.size() < 256 ? 1 : one_side ? v[size_t(std::clamp(int(x * 256), 0, 255))] : v[size_t(std::clamp(int(std::floor(x * 128)), -128, 127) & 255)]; }
};
struct Curved { std::string name; int by = 0; float scale = 1; const Table *table = nullptr; };
struct Stage { int constant = 0; uint32_t src = 0, op = 0, mode = 0, scale = 0; };
struct Material {
    std::string name, map_name[3];
    const Texture *map[3]{};
    uint32_t wrap[3]{}, border[3]{}, flags = 0, blend = 0x01010000, alpha = 0, buffer = 0, buffer_colour = 0;
    float colour[11][4]{}; // emission, ambient, diffuse, two speculars, six constants
    Curve moves[11][4];
    float frames = 1;
    int cull = 0, layer = 0, lights = 0; // lights: which of the scene's groups
    bool test = true, writes = true;
    Coords coords[3];
    int used = 0;
    int shines = 0, kind = 0, fresnel = 0; // which curves it uses, and what the console can use at once
    Curved curve[6]; // reflection red, green, blue; the two highlights; fresnel
    Stage stage[6];
};
struct Mesh { int shape = 0, material = 0, order = 0; };
struct Light { std::string name; bool point = false, sky = false; // sky: ambient below, diffuse above
    float ambient[4]{}, diffuse[4]{}, shine[4]{}, shine2[4]{}; V3 to, at; };
struct Model { std::vector<Bone> bones; std::vector<Material> materials; std::vector<Shape> shapes; std::vector<Mesh> meshes; float frames = 1; V3 size{1, 1, 1}, at; size_t scene = 0; };

class Reader {
    const std::vector<uint8_t> &d;

public:
    explicit Reader(const std::vector<uint8_t> &b) : d(b) {}
    uint32_t u32(size_t o) const { uint32_t v = 0; if (o + 4 <= d.size()) std::memcpy(&v, &d[o], 4); return v; }
    int u8(size_t o) const { return o < d.size() ? d[o] : 0; }
    int u16(size_t o) const { return u8(o) | u8(o + 1) << 8; }
    float f32(size_t o) const { const uint32_t v = u32(o); float f; std::memcpy(&f, &v, 4); return std::isfinite(f) ? f : 0; }
    V3 v3(size_t o) const { return {f32(o), f32(o + 4), f32(o + 8)}; }
    size_t ref(size_t o) const { const int32_t v = int32_t(u32(o)); const int64_t r = int64_t(o) + v; return v && r > 0 && r < int64_t(d.size()) ? size_t(r) : 0; }
    std::string text(size_t o) const { std::string s; while (o && u8(o) && s.size() < 4000) s += char(u8(o++)); return s; }
    std::vector<size_t> list(size_t o) const { std::vector<size_t> r; const size_t p = ref(o + 4); for (uint32_t i = 0; p && i < std::min(u32(o), 4096u); i++) if (const size_t e = ref(p + 4 * i)) r.push_back(e); return r; }
    std::vector<std::pair<std::string, size_t>> dict(size_t o) const {
        std::vector<std::pair<std::string, size_t>> r;
        const size_t p = ref(o + 4);
        for (uint32_t i = 0; p && i < std::min(u32(o), 4096u); i++) if (const size_t e = ref(p + 0x24 + 16 * i + 4)) r.push_back({text(ref(p + 0x24 + 16 * i)), e});
        return r;
    }
    Curve curve(size_t o) const {
        Curve c;
        for (uint32_t part = 0; part < std::clamp(u32(o + 0x10), 1u, 16u); part++) piece(c, ref(o + 0x14 + 4 * part));
        return c;
    }
    void piece(Curve &c, size_t s) const {
        if (!s || (c.there && f32(s + 4) <= f32(s))) return; // (the last one may last nothing)
        c.there = true;
        const uint32_t kind = u32(s + 8), n = std::min(u32(s + 12), 5000u), q = kind >> 5 & 7;
        size_t at = s + 20;
        float k = 1, off = 0, speed = 1;
        if (q != 0 && q != 3 && q != 6) k = f32(at), off = f32(at + 4), at += 8; // (the frames of kind 4 are always in 32nds)
        if (q != 0 && q != 3 && q != 4 && q != 6) speed = f32(at), at += 4;
        const auto low = [](int v, int b) { return v & 1 << (b - 1) ? v - (1 << b) : v; };
        for (uint32_t i = 0; i < n; i++) {
            Curve::Key x{};
            switch (q) {
            case 0: x = {f32(at), f32(at + 4), f32(at + 8), f32(at + 12)}, at += 16; break;
            case 1: x = {float(u32(at) & 0xFFF) * speed, float(u32(at) >> 12) * k + off, float(int16_t(u16(at + 4))) / 256, float(int16_t(u16(at + 6))) / 256}, at += 8; break;
            case 2: { const int z = u8(at + 3) | u8(at + 4) << 8 | u8(at + 5) << 16; x = {float(u8(at)) * speed, float(u16(at + 1)) * k + off, float(low(z & 0xFFF, 12)) / 32, float(low(z >> 12, 12)) / 32}, at += 6; break; }
            case 3: x = {f32(at), f32(at + 4), f32(at + 8), f32(at + 8)}, at += 12; break;
            case 4: x = {float(u16(at)) / 32 * speed, float(u16(at + 2)) * k + off, float(int16_t(u16(at + 4))) / 256, 0}, x.out = x.in, at += 6; break;
            case 5: { const uint32_t z = u32(at); x = {float(z & 255) * speed, float(z >> 8 & 0xFFF) * k + off, float(low(int(z >> 20), 12)) / 32, 0}, x.out = x.in, at += 4; break; }
            case 6: x = {f32(at), f32(at + 4), 0, 0}, at += 8; break;
            default: x = {float(u32(at) & 0xFFF) * speed, float(u32(at) >> 12) * k + off, 0, 0}, at += 4;
            }
            x.t += f32(s), x.way = int(std::min(kind >> 2 & 3, 2u)), c.keys.push_back(x); // its time counts from where the piece begins
        }
    }
    Curve value(size_t o, bool there, bool constant) const { // one number of an animation
        Curve c;
        if (!there) return c;
        if (constant) { c.there = true, c.keys = {{0, f32(o), 0, 0}}; return c; }
        return ref(o) ? curve(ref(o)) : c;
    }
};

class Banner {
    std::map<std::string, Texture> textures_;
    std::vector<Model> models_;
    std::map<std::string, Table> tables_;
    struct Scene { std::vector<Light> lights; std::map<int, std::vector<std::string>> groups; }; // groups: of lights, by name
    std::vector<Scene> scenes_; // one for each file
    float left_ = 0, right_ = 0, top_ = 0, low_ = 0, far_ = 38; // what it takes of the view, and where the eye is

    void read(const std::vector<uint8_t> &b) {
        const Reader r(b);
        if (r.u32(0) != 0x58464743 || r.u32(0x14) != 0x41544144) return; // "CGFX", "DATA"
        for (const auto &[name, t] : r.dict(0x24)) if (r.u32(t) == 0x20000011) {
            const size_t at = r.ref(t + 0x48);
            if (Texture x; at) { decode(&b[at], b.size() - at, int(r.u32(t + 0x1C)), int(r.u32(t + 0x18)), int(r.u32(t + 0x34)), x); if (x.w) textures_[name] = std::move(x); }
        }
        Scene scene;
        for (const auto &[set, l] : r.dict(0x2C)) if (r.u32(l) == 0x04000000) for (const auto &[name, e] : r.dict(l + 0x18)) if (const size_t c = r.ref(e + 16); c && r.u32(e + 12) >= 0x410) {
            Table &t = tables_[set + "/" + name];
            t.one_side = r.u32(e + 8) & 1;
            for (size_t i = 0; i < 2; i++) for (size_t k = 0; k < 128; k++) t.v.push_back(float(r.u32(c + 0x208 * i + (k ? 4 + 4 * k : 0)) & 0xFFF) / 4095);
        }
        for (const auto &[name, l] : r.dict(0x4C)) if (r.u32(l) == 0x400000A2 && r.u32(l + 0xB4)) {
            Light x;
            x.name = name;
            x.point = r.u32(l + 0xB8) == 1;
            for (size_t i = 0; i < 4; i++) x.ambient[i] = r.f32(l + 0xBC + 4 * i), x.diffuse[i] = r.f32(l + 0xCC + 4 * i), x.shine[i] = r.f32(l + 0xDC + 4 * i), x.shine2[i] = r.f32(l + 0xEC + 4 * i);
            x.at = r.v3(l + 0x48);
            const V3 to = r.v3(l + 0x10C);
            x.to = unit({-to.x, -to.y, -to.z});
            scene.lights.push_back(x);
        }
        for (const auto &[name, l] : r.dict(0x4C)) if (r.u32(l) == 0x40000422) { // the light that comes from everywhere
            Light x;
            x.name = name;
            for (size_t i = 0; i < 4; i++) x.ambient[i] = r.f32(l + 0xB8 + 4 * i);
            scene.lights.push_back(x);
        }
        for (const auto &[name, l] : r.dict(0x4C)) if (r.u32(l) == 0x40000122) {
            Light x;
            x.name = name, x.sky = true;
            for (size_t i = 0; i < 4; i++) x.ambient[i] = r.f32(l + 0xB8 + 4 * i), x.diffuse[i] = r.f32(l + 0xC8 + 4 * i);
            x.to = unit(r.v3(l + 0xD8));
            scene.lights.push_back(x);
        }
        for (const auto &[name, e] : r.dict(0x5C)) for (const size_t s : r.list(e + 0x20)) {
            auto &to = scene.groups[int(r.u32(s))];
            for (const size_t l : r.list(s + 4)) to.push_back(r.text(r.ref(l + 4)));
        }
        for (const auto &[name, m] : r.dict(0x1C)) models_.push_back(model(r, m)), models_.back().scene = scenes_.empty() || !scene.lights.empty() ? scenes_.size() : 0;
        scenes_.push_back(std::move(scene));
        if (models_.empty()) return;
        for (const size_t table : {size_t(0x64), size_t(0x6C)}) for (const auto &[name, a] : r.dict(table)) {
            Model &m = models_.back();
            const float frames = std::max(1.f, r.f32(a + 0x14));
            for (const auto &[who, e] : r.dict(a + 0x18)) if (table == 0x64) skeletal(r, m, who, e, frames); else material(r, m, who, e, frames);
        }
    }
    static void skeletal(const Reader &r, Model &m, const std::string &who, size_t e, float frames) {
        const uint32_t flags = r.u32(e), kind = r.u32(e + 0x10);
        for (Bone &b : m.bones) if (b.name == who) {
            b.animated = true, b.frames = frames;
            if (kind == 5) for (size_t i = 0, k = 0; i < 10; i++) if (i != 6) b.c[k] = r.value(e + 0x14 + 4 * i, !(flags >> (16 + i) & 1), flags >> (6 + i) & 1), k++;
            if (kind == 8) {
                const size_t n = size_t(frames) + 1;
                if (const size_t o = r.ref(e + 0x14)) for (size_t i = 0; i < (r.u32(o + 12) ? 1 : n); i++) b.quats.push_back({r.f32(o + 16 + 20 * i), r.f32(o + 20 + 20 * i), r.f32(o + 24 + 20 * i), r.f32(o + 28 + 20 * i)});
                if (const size_t o = r.ref(e + 0x18)) for (size_t i = 0; i < (r.u32(o + 12) ? 1 : n); i++) b.moves.push_back(r.v3(o + 16 + 16 * i));
                if (const size_t o = r.ref(e + 0x1C)) for (size_t i = 0; i < (r.u32(o + 12) ? 1 : n); i++) b.sizes.push_back(r.v3(o + 16 + 16 * i));
            }
        }
    }
    static void material(const Reader &r, Model &m, const std::string &who, size_t e, float frames) {
        const size_t q = who.find('"'), z = who.find('"', q + 1);
        if (q == who.npos || z == who.npos) return;
        const std::string name = who.substr(q + 1, z - q - 1), what = who.substr(z);
        const uint32_t flags = r.u32(e);
        for (Material &t : m.materials) if (t.name == name) {
            t.frames = frames;
            if (const size_t c = what.find("TextureCoordinators["); c != what.npos) {
                const int i = what[c + 20] - '0';
                if (i < 0 || i > 2) continue;
                Coords &x = t.coords[i];
                x.animated = true;
                if (what.find("Rotate") != what.npos) x.cr = r.value(e + 0x14, !(flags >> 1 & 1), flags & 1);
                else for (size_t k = 0; k < 2; k++) (what.find("Scale") != what.npos ? x.cs : x.ct)[k] = r.value(e + 0x14 + 4 * k, !(flags >> (2 + k) & 1), flags >> k & 1);
            } else if (const size_t k = what.find("MaterialColor."); k != what.npos) {
                static const char *const names[] = {"Emission", "Ambient", "Diffuse", "Specular0", "Specular1", "Constant0", "Constant1", "Constant2", "Constant3", "Constant4", "Constant5"};
                for (size_t n = 0; n < 11; n++) if (what.compare(k + 14, std::string::npos, names[n]) == 0)
                    for (size_t i = 0; i < 4; i++) t.moves[n][i] = r.value(e + 0x14 + 4 * i, !(flags >> (4 + i) & 1), flags >> i & 1);
            }
        }
    }
    static Model model(const Reader &r, size_t m) {
        Model o;
        o.size = r.v3(m + 0x30), o.at = r.v3(m + 0x48);
        for (const size_t s : r.list(m + 0xB4)) if (r.u8(s + 0x24)) o.meshes.push_back({int(r.u32(s + 0x18)), int(r.u32(s + 0x1C)), r.u8(s + 0x25)});
        if (r.u32(m) & 0x80) if (const size_t k = r.ref(m + 0xE0))
            for (const auto &[name, b] : r.dict(k + 0x18)) {
                const size_t at = r.u32(b + 8);
                if (at > 255) continue;
                if (o.bones.size() <= at) o.bones.resize(at + 1);
                Bone &x = o.bones[at];
                x.name = name, x.parent = int(r.u32(b + 12)), x.s = r.v3(b + 0x20), x.r = r.v3(b + 0x2C), x.t = r.v3(b + 0x38), x.faces = r.u32(b + 0xD4) != 0;
                for (size_t i = 0; i < 12; i++) x.inverse[i] = r.f32(b + 0xA4 + 4 * i);
            }
        for (const size_t s : r.list(m + 0xC4)) o.shapes.push_back(shape(r, s));
        for (const auto &[name, t] : r.dict(m + 0xBC)) o.materials.push_back(material(r, name, t));
        return o;
    }
    static Shape shape(const Reader &r, size_t s) {
        Shape o;
        const auto number = [&](size_t at, uint32_t kind, size_t i) { return kind == 0x1400 ? float(int8_t(r.u8(at + i))) : kind == 0x1401 ? float(r.u8(at + i)) : kind == 0x1402 ? float(int16_t(r.u16(at + 2 * i))) : r.f32(at + 4 * i); };
        const auto put = [&](Vertex &v, uint32_t what, const float *f, size_t n) {
            if (what == 0) v.p = {f[0], f[1], f[2]};
            if (what == 1) v.n = {f[0], f[1], f[2]}, o.normals = true;
            if (what == 3) { for (size_t i = 0; i < 4; i++) v.c[i] = i < n ? f[i] : 1; o.colours = true; }
            if (what >= 4 && what <= 6) v.uv[what - 4][0] = f[0], v.uv[what - 4][1] = f[1];
            if (what == 7) for (size_t i = 0; i < n; i++) v.bone[i] = uint8_t(f[i]);
            if (what == 8) for (size_t i = 0; i < 4; i++) v.weight[i] = i < n ? f[i] : 0;
        };
        const V3 off = r.v3(s + 0x20);
        const auto buffers = r.list(s + 0x38);
        for (const size_t b : buffers) if (r.u32(b) == 0x40000002) {
            const size_t stride = r.u32(b + 0x24), from = r.ref(b + 0x18);
            if (!stride || !from) continue;
            o.v.resize(std::max(o.v.size(), std::min<size_t>(r.u32(b + 0x14) / stride, 65536)));
            for (const size_t a : r.list(b + 0x28)) {
                const uint32_t what = r.u32(a + 4), kind = r.u32(a + 0x24);
                const size_t n = std::min(r.u32(a + 0x28), 4u), at = from + r.u32(a + 0x30);
                const float k = r.f32(a + 0x2C);
                for (size_t i = 0; i < o.v.size(); i++) {
                    float f[4]{};
                    for (size_t c = 0; c < n; c++) f[c] = number(at + i * stride, kind, c) * (what == 7 ? 1 : k);
                    put(o.v[i], what, f, n);
                }
            }
        }
        for (const size_t b : buffers) if (r.u32(b) == 0x80000000) {
            float f[4]{};
            const size_t n = std::min(r.u32(b + 0x10), 4u), from = r.ref(b + 0x1C);
            for (size_t i = 0; from && i < n; i++) f[i] = r.f32(from + 4 * i);
            for (Vertex &v : o.v) put(v, r.u32(b + 4), f, n);
        }
        for (Vertex &v : o.v) v.p = {v.p.x + off.x, v.p.y + off.y, v.p.z + off.z};
        for (const size_t p : r.list(s + 0x2C)) {
            Part x;
            const size_t bones = r.ref(p + 4);
            for (uint32_t i = 0; bones && i < std::min(r.u32(p), 32u); i++) x.bones.push_back(int(r.u32(bones + 4 * i)));
            x.skin = int(r.u32(p + 8));
            for (const size_t f : r.list(p + 12)) for (const size_t z : r.list(f)) {
                const size_t at = r.ref(z + 12);
                const bool wide = r.u32(z) == 0x1403;
                const size_t n = std::min<size_t>(r.u32(z + 8) / (wide ? 2 : 1), 200000);
                std::vector<uint32_t> i;
                for (size_t k = 0; at && k < n; k++) i.push_back(uint32_t(wide ? r.u16(at + 2 * k) : r.u8(at + k)));
                const int mode = r.u8(z + 4);
                for (size_t k = 0; k + 2 < i.size(); k += mode ? 1 : 3) {
                    const uint32_t t[3] = {mode == 2 ? i[0] : i[k], i[k + 1], i[k + 2]};
                    if (std::max({t[0], t[1], t[2]}) >= o.v.size()) continue;
                    const bool odd = mode == 1 && k & 1;
                    x.faces.insert(x.faces.end(), {t[0], odd ? t[2] : t[1], odd ? t[1] : t[2]});
                }
            }
            o.parts.push_back(std::move(x));
        }
        return o;
    }
    static Material material(const Reader &r, const std::string &name, size_t t) {
        Material o;
        o.name = name, o.flags = r.u32(t + 0x18), o.layer = int(r.u32(t + 0x20));
        for (size_t i = 0; i < 11; i++) for (size_t k = 0; k < 4; k++) o.colour[i][k] = r.f32(t + 0x24 + 16 * i + 4 * k);
        const size_t b = t + 0x104;
        o.cull = int(r.u32(b + 12) & 3);
        o.test = r.u32(b + 20) & 1, o.writes = r.u32(b + 20) >> 1 & 1, o.blend = r.u32(b + 68);
        o.lights = int(r.u32(b + 404));
        o.used = int(std::min(r.u32(b + 100), 3u));
        for (size_t i = 0; i < 3; i++) {
            const size_t c = b + 104 + 88 * i;
            Coords &x = o.coords[i];
            x.from = int(std::min(r.u32(c), 2u)), x.kind = int(r.u32(c + 4)), x.maker = int(r.u32(c + 12));
            for (size_t k = 0; k < 2; k++) x.s[k] = r.f32(c + 16 + 4 * k), x.t[k] = r.f32(c + 28 + 4 * k);
            x.r = r.f32(c + 24);
            for (size_t k = 0; k < 3; k++) x.m[k] = r.f32(c + 40 + 4 * k), x.m[3 + k] = r.f32(c + 56 + 4 * k);
            x.m[2] += r.f32(c + 52), x.m[5] += r.f32(c + 68); // the move is in the last column
            if (const size_t p = r.ref(b + 4 * (92 + i)))
                if (const size_t q = r.ref(p + 8)) o.map_name[i] = r.text(r.ref(q + (r.u32(q) == 0x20000004 ? 0x18 : 0x0C))), o.wrap[i] = r.u32(p + 0x24), o.border[i] = r.u32(p + 0x18);
        }
        const size_t f = r.ref(b + 4 * 97);
        if (f) {
            o.shines = int(r.u32(f + 16)), o.kind = int(r.u32(f + 20)), o.fresnel = int(r.u32(f + 24));
            const size_t l = r.ref(f + 0x28);
            for (size_t i = 0; l && i < 6; i++) if (const size_t x = r.ref(l + 4 * i)) if (const size_t y = r.ref(x + 8)) {
                static const float scales[8] = {1, 2, 4, 8, 1, 1, 0.25f, 0.5f};
                o.curve[i] = {r.text(r.ref(y + 4)) + "/" + r.text(r.ref(y + 8)), int(r.u32(x)), scales[r.u32(x + 4) & 7], nullptr};
                if (r.u32(y) != 0x40000000) o.curve[i].name.clear();
            }
        }
        for (size_t i = f; f && i < f + 0x80; i += 4) if (r.u32(i) == 0x804F00C0) {
            for (size_t k = 0; k < 6; k++) {
                const size_t c = i - 8 + 28 * k;
                o.stage[k] = {int(std::min(r.u32(c), 5u)), r.u32(c + 4), r.u32(c + 12), r.u32(c + 16), r.u32(c + 24)};
            }
            for (size_t k = i + 28 * 5 + 16; k < i + 28 * 6 + 64; k += 4) {
                if ((r.u32(k + 4) & 0xFFFF) == 0x104) o.alpha = r.u32(k);
                if ((r.u32(k + 4) & 0xFFFF) == 0xFD) o.buffer_colour = r.u32(k);
                if ((r.u32(k + 4) & 0xFFFF) == 0xE0) o.buffer = r.u32(k);
            }
            break;
        }
        return o;
    }

    // ---- drawing ----

    struct Point { float x, y, z, w, a[18]; }; // vertex colour, the two lights (rgb), three pairs of coordinates, how opaque the lights are; over w
    struct Tri { Point p[3]; };
    struct Batch { const Material *m; float colour[11][4]; std::vector<Tri> tris; int layer, order; float depth; };

    static constexpr float TURN = 600;
    static M placed(const Bone &b, float time) {
        const float t = b.animated ? std::fmod(time, b.frames) : 0;
        V3 s = b.s, r = b.r, p = b.t;
        float *const to[9] = {&s.x, &s.y, &s.z, &r.x, &r.y, &r.z, &p.x, &p.y, &p.z};
        for (size_t i = 0; i < 9; i++) if (b.c[i].there) *to[i] = b.c[i].at(t);
        const auto now = [&](const auto &v) { return v[std::min(size_t(t), v.size() - 1)]; };
        if (!b.moves.empty()) p = now(b.moves);
        if (!b.sizes.empty()) s = now(b.sizes);
        M m;
        if (!b.quats.empty()) {
            const auto [x, y, z, w] = now(b.quats);
            m = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 0, 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 0, 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), 0};
        } else {
            const float cx = std::cos(r.x), sx = std::sin(r.x), cy = std::cos(r.y), sy = std::sin(r.y), cz = std::cos(r.z), sz = std::sin(r.z);
            m = {cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx, 0, sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx, 0, -sy, cy * sx, cy * cx, 0};
        }
        for (size_t i = 0; i < 3; i++) m[i * 4] *= s.x, m[i * 4 + 1] *= s.y, m[i * 4 + 2] *= s.z;
        m[3] = p.x, m[7] = p.y, m[11] = p.z;
        return m;
    }
    static std::vector<M> posed(const Model &m, float time) {
        std::vector<M> w(m.bones.size());
        std::vector<bool> done(m.bones.size());
        const std::function<void(size_t, int)> one = [&](size_t i, int depth) {
            if (done[i] || depth > 64) return;
            done[i] = true, w[i] = placed(m.bones[i], time);
            const int up = m.bones[i].parent;
            if (up >= 0 && size_t(up) < w.size()) one(size_t(up), depth + 1), w[i] = times(w[size_t(up)], w[i]);
            else { // the HOME Menu goes round every banner, once in ten seconds; what looks at the eye stays, and what must not turn has the opposite move of its own
                const float a = -std::fmod(time, TURN) / TURN * 6.2831853f, c = std::cos(a), n = std::sin(a);
                w[i] = times(M{c, 0, n, 0, 0, 1, 0, 0, -n, 0, c, 0}, w[i]);
            }
            if (m.bones[i].faces) { // it always looks at the eye
                M &x = w[i];
                const float a = std::sqrt(x[0] * x[0] + x[4] * x[4] + x[8] * x[8]), b = std::sqrt(x[1] * x[1] + x[5] * x[5] + x[9] * x[9]), c = std::sqrt(x[2] * x[2] + x[6] * x[6] + x[10] * x[10]);
                x = {a, 0, 0, x[3], 0, b, 0, x[7], 0, 0, c, x[11]};
            }
        };
        for (size_t i = 0; i < w.size(); i++) one(i, 0);
        const M all{m.size.x, 0, 0, m.at.x, 0, m.size.y, 0, m.at.y, 0, 0, m.size.z, m.at.z};
        for (M &x : w) x = times(all, x);
        return w;
    }
    template <class F> static void each(const Model &m, float time, F f) { // every vertex of every part, where it is then
        const auto world = posed(m, time);
        const M still{m.size.x, 0, 0, m.at.x, 0, m.size.y, 0, m.at.y, 0, 0, m.size.z, m.at.z};
        for (const Mesh &h : m.meshes) {
            if (size_t(h.shape) >= m.shapes.size() || size_t(h.material) >= m.materials.size()) continue;
            const Shape &s = m.shapes[size_t(h.shape)];
            for (const Part &p : s.parts) {
                std::vector<std::pair<V3, V3>> v(s.v.size());
                const auto bone = [&](size_t i) -> const M & { return i < p.bones.size() && size_t(p.bones[i]) < world.size() ? world[size_t(p.bones[i])] : still; };
                std::vector<M> skin;
                if (p.skin == 2) for (size_t i = 0; i < p.bones.size(); i++) skin.push_back(size_t(p.bones[i]) < world.size() ? times(world[size_t(p.bones[i])], m.bones[size_t(p.bones[i])].inverse) : still);
                for (size_t i = 0; i < v.size(); i++) {
                    const Vertex &x = s.v[i];
                    if (p.skin == 2) {
                        V3 a, n;
                        float all = 0;
                        for (size_t k = 0; k < 4; k++) if (x.weight[k] > 0 && x.bone[k] < skin.size()) {
                            const V3 q = point(skin[x.bone[k]], x.p), y = turned(skin[x.bone[k]], x.n);
                            const float g = x.weight[k];
                            a = {a.x + q.x * g, a.y + q.y * g, a.z + q.z * g}, n = {n.x + y.x * g, n.y + y.y * g, n.z + y.z * g}, all += g;
                        }
                        if (all > 0) a = {a.x / all, a.y / all, a.z / all};
                        v[i] = {a, unit(n)};
                    } else { const M &b = bone(p.skin == 1 ? x.bone[0] : 0); v[i] = {point(b, x.p), unit(turned(b, x.n))}; }
                }
                f(h, s, p, v);
            }
        }
    }

    struct Picture { int w, h; std::vector<float> depth; std::vector<std::array<float, 4>> px; };

    static void sample(const Texture *t, uint32_t wrap, uint32_t border, float u, float v, float *o) {
        if (!t || !t->w) { o[0] = o[1] = o[2] = 0, o[3] = 1; return; }
        const float x = u * float(t->w) - 0.5f, y = (1 - v) * float(t->h) - 0.5f, fx = std::floor(x), fy = std::floor(y), a = x - fx, b = y - fy;
        const auto at = [](int i, int n, uint32_t how) {
            if (how == 2) return ((i % n) + n) % n;
            if (how == 3) { i = ((i % (2 * n)) + 2 * n) % (2 * n); return i < n ? i : 2 * n - 1 - i; }
            return std::clamp(i, 0, n - 1);
        };
        const uint32_t hu = wrap >> 12 & 7, hv = wrap >> 8 & 7;
        if ((hu == 1 && (u < 0 || u > 1)) || (hv == 1 && (v < 0 || v > 1))) { for (int i = 0; i < 4; i++) o[i] = float(border >> (8 * i) & 255) / 255; return; }
        const int x0 = at(int(fx), t->w, hu), x1 = at(int(fx) + 1, t->w, hu), y0 = at(int(fy), t->h, hv), y1 = at(int(fy) + 1, t->h, hv);
        const uint8_t *p = &t->px[size_t(y0 * t->w + x0) * 4], *q = &t->px[size_t(y0 * t->w + x1) * 4], *r = &t->px[size_t(y1 * t->w + x0) * 4], *s = &t->px[size_t(y1 * t->w + x1) * 4];
        const float k0 = (1 - a) * (1 - b) / 255, k1 = a * (1 - b) / 255, k2 = (1 - a) * b / 255, k3 = a * b / 255;
        for (int i = 0; i < 4; i++) o[i] = float(p[i]) * k0 + float(q[i]) * k1 + float(r[i]) * k2 + float(s[i]) * k3;
    }

    static void shade(const Batch &b, const float *a, float *out) {
        const Material &m = *b.m;
        float source[16][4] = {};
        for (int i = 0; i < 4; i++) source[0][i] = a[i];
        for (int i = 0; i < 3; i++) source[1][i] = a[4 + i], source[2][i] = a[7 + i];
        source[1][3] = a[16], source[2][3] = a[17];
        for (size_t i = 0; i < 3; i++) if (m.map[i]) sample(m.map[i], m.wrap[i], m.border[i], a[10 + 2 * i], a[11 + 2 * i], source[3 + i]);
        float buffer[4], next[4];
        for (int i = 0; i < 4; i++) buffer[i] = next[i] = float(m.buffer_colour >> (8 * i) & 255) / 255;
        float *const last = source[15];
        for (size_t k = 0; k < 6; k++) {
            const Stage &s = m.stage[k];
            std::memcpy(source[13], buffer, sizeof buffer);
            std::memcpy(buffer, next, sizeof buffer);
            std::memcpy(source[14], b.colour[5 + s.constant], 16);
            float in[3][4];
            for (int i = 0; i < 3; i++) {
                const float *c = source[s.src >> (4 * i) & 15], *d = source[s.src >> (16 + 4 * i) & 15];
                const uint32_t op = s.op >> (4 * i) & 15, oa = s.op >> (12 + 4 * i) & 7;
                for (int e = 0; e < 3; e++) { const float v = op < 2 ? c[e] : op < 4 ? c[3] : op < 8 ? c[0] : op < 12 ? c[1] : c[2]; in[i][e] = op & 1 ? 1 - v : v; }
                const float v = d[oa < 2 ? 3 : oa < 4 ? 0 : oa < 6 ? 1 : 2];
                in[i][3] = oa & 1 ? 1 - v : v;
            }
            float r[4];
            const uint32_t how[2] = {s.mode & 15, s.mode >> 16 & 15};
            for (int e = 0; e < 4; e++) {
                const float x = in[0][e], y = in[1][e], z = in[2][e];
                switch (how[e == 3]) {
                case 0: r[e] = x; break;
                case 1: r[e] = x * y; break;
                case 2: r[e] = x + y; break;
                case 3: r[e] = x + y - 0.5f; break;
                case 4: r[e] = x * z + y * (1 - z); break;
                case 5: r[e] = x - y; break;
                case 6: case 7: r[e] = 4 * ((in[0][0] - 0.5f) * (in[1][0] - 0.5f) + (in[0][1] - 0.5f) * (in[1][1] - 0.5f) + (in[0][2] - 0.5f) * (in[1][2] - 0.5f)); break;
                case 8: r[e] = x * y + z; break;
                case 9: r[e] = std::min(1.f, x + y) * z; break;
                default: r[e] = x;
                }
                r[e] = std::clamp(r[e], 0.f, 1.f);
            }
            for (int e = 0; e < 4; e++) last[e] = std::min(1.f, r[e] * float(1 << (s.scale >> (e == 3 ? 16 : 0) & 3)));
            if (k < 4) { if (m.buffer >> (8 + k) & 1) std::memcpy(next, last, 12); if (m.buffer >> (12 + k) & 1) next[3] = last[3]; }
        }
        std::memcpy(out, last, 16);
    }

    static void fill(Picture &o, const Batch &b, int from, int to) {
        const Material &m = *b.m;
        const uint32_t sf = m.blend >> 16 & 15, df = m.blend >> 20 & 15;
        const int w = o.w;
        for (const Tri &t : b.tris) {
            const Point &p = t.p[0], &q = t.p[1], &r = t.p[2];
            const float area = (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
            if (std::fabs(area) < 1e-4f) continue;
            const int y0 = std::max(from, int(std::floor(std::min({p.y, q.y, r.y})))), y1 = std::min(to, int(std::ceil(std::max({p.y, q.y, r.y}))) + 1);
            const int x0 = std::max(0, int(std::floor(std::min({p.x, q.x, r.x})))), x1 = std::min(w, int(std::ceil(std::max({p.x, q.x, r.x}))) + 1);
            for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
                const float px = float(x) + 0.5f, py = float(y) + 0.5f;
                const float k1 = ((px - p.x) * (r.y - p.y) - (py - p.y) * (r.x - p.x)) / area, k2 = ((q.x - p.x) * (py - p.y) - (q.y - p.y) * (px - p.x)) / area, k0 = 1 - k1 - k2;
                if (k0 < 0 || k1 < 0 || k2 < 0) continue;
                const float iw = 1 / (p.w * k0 + q.w * k1 + r.w * k2), z = iw - float(m.layer) * 1e-4f; // how far: only its inverse is even on the screen
                float &d = o.depth[size_t(y * w + x)];
                if (m.test && z > d + 1e-5f) continue;
                float a[18], c[4];
                for (int i = 0; i < 18; i++) a[i] = (p.a[i] * k0 + q.a[i] * k1 + r.a[i] * k2) * iw;
                shade(b, a, c);
                if (m.alpha & 1) {
                    const int v = int(c[3] * 255 + 0.5f), z_ = int(m.alpha >> 8 & 255);
                    const bool pass[8] = {false, true, v == z_, v != z_, v < z_, v <= z_, v > z_, v >= z_};
                    if (!pass[m.alpha >> 4 & 7]) continue;
                }
                if (m.writes) d = z;
                auto &g = o.px[size_t(y * w + x)];
                const auto factor = [&](uint32_t f, int i) { return f == 0 ? 0.f : f == 1 ? 1.f : f == 2 ? c[i] : f == 3 ? 1 - c[i] : f == 4 ? g[size_t(i)] : f == 5 ? 1 - g[size_t(i)] : f == 6 ? c[3] : f == 7 ? 1 - c[3] : f == 8 ? g[3] : f == 9 ? 1 - g[3] : 1.f; };
                if (const uint32_t how = m.blend & 7; how == 1 || how == 2) { // what it draws is taken from what there is (or the other way round)
                    float taken = 0;
                    for (int i = 0; i < 3; i++) {
                        const float x = c[i] * factor(sf, i), y_ = g[size_t(i)] * factor(df, i);
                        taken += x / 3, g[size_t(i)] = std::clamp(how == 1 ? x - y_ : y_ - x, 0.f, 1.f);
                    }
                    if (how == 2) g[3] += (1 - g[3]) * std::min(1.f, taken); // where there is nothing, what is behind the banner darkens
                    continue;
                }
                const float cover = df == 0 ? 1 : df == 1 ? 0 : c[3];
                for (int i = 0; i < 3; i++) g[size_t(i)] = std::min(1.f, c[i] * factor(sf, i) + g[size_t(i)] * factor(df, i));
                g[3] = cover + g[3] * (1 - cover);
            }
        }
    }

    // how much of the view it takes: as far as its own logo and figures reach, over its whole animation
    void frame() {
        std::vector<float> xs, ys;
        for (const Model &m : models_) for (int k = 0; k < 6; k++)
            each(m, float(k) * m.frames / 6, [&](const Mesh &, const Shape &, const Part &p, const std::vector<std::pair<V3, V3>> &v) {
                float a = 1e9f, b = -1e9f, c = 1e9f, d = -1e9f;
                for (const uint32_t i : p.faces) { const float z = far_ - v[i].first.z; if (z < 1) continue; const float x = v[i].first.x / z, y = v[i].first.y / z; a = std::min(a, x), b = std::max(b, x), c = std::min(c, y), d = std::max(d, y); }
                if (b > a && b - a < 2.05f && d - c < 1.42f) xs.insert(xs.end(), {a, b}), ys.insert(ys.end(), {c, d}); // not a scenery that goes on out of the screen
            });
        if (xs.empty()) xs = {-0.63f, 0.63f}, ys = {-0.38f, 0.38f};
        left_ = std::max(-0.73f, *std::min_element(xs.begin(), xs.end())), right_ = std::min(0.73f, *std::max_element(xs.begin(), xs.end()));
        low_ = std::max(-0.46f, *std::min_element(ys.begin(), ys.end())), top_ = std::min(0.46f, *std::max_element(ys.begin(), ys.end()));
        if (right_ - left_ < 0.05f) left_ = -0.63f, right_ = 0.63f;
        if (top_ - low_ < 0.05f) low_ = -0.38f, top_ = 0.38f;
        // and only what is really seen of that
        const int w = 224, h = std::max(8, int(float(w) / shape()));
        const float scale = std::min(float(w) / (right_ - left_), float(h) / (top_ - low_)) * 0.97f, mx = (left_ + right_) / 2, my = (top_ + low_) / 2;
        float frames = 1;
        int x0 = w, x1 = -1, y0 = h, y1 = -1;
        for (const Model &m : models_) frames = std::max(frames, m.frames);
        for (int k = 0; k < 10; k++) {
            const auto seen = draw(w, h, frames * float(k) / 10);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
                if (seen[size_t(y * w + x) * 4 + 3] > 20) x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
        if (x1 - x0 < 12 || y1 - y0 < 6) return;
        const auto side = [&](int x) { return (float(x) - float(w) / 2) / scale + mx; };
        const auto line = [&](int y) { return (float(h) / 2 - float(y)) / scale + my; };
        const float l = side(x0 - 1), r = side(x1 + 2), t = line(y0 - 1), b = line(y1 + 2);
        left_ = std::max(left_, l), right_ = std::min(right_, r), top_ = std::min(top_, t), low_ = std::max(low_, b);
    }

public:
    bool open(const std::filesystem::path &file, int language) { // language: as the banner numbers them
        const auto b = library::bytes_of(file);
        if (b.size() < 0x90 || std::memcmp(b.data(), "CBMD", 4)) return false;
        const auto at = [&](size_t i) { uint32_t v = 0; std::memcpy(&v, &b[8 + 4 * i], 4); return size_t(v); };
        if (!at(0) || at(0) >= b.size()) return false;
        read(unpacked(&b[at(0)], b.size() - at(0)));
        for (const size_t i : language == 5 ? std::array<size_t, 6>{12, 5, 10, 1, 11, 4} : std::array<size_t, 6>{10, 1, 12, 5, 11, 4})
            if (at(i) && at(i) < b.size()) { read(unpacked(&b[at(i)], b.size() - at(i))); break; }
        for (Model &m : models_) {
            for (Material &t : m.materials) for (size_t i = 0; i < 3; i++) if (const auto x = textures_.find(t.map_name[i]); x != textures_.end()) t.map[i] = &x->second;
            for (Material &t : m.materials) for (Curved &c : t.curve) if (const auto x = tables_.find(c.name); x != tables_.end()) c.table = &x->second;
            for (const Bone &x : m.bones) m.frames = std::max(m.frames, x.frames);
            for (const Material &x : m.materials) m.frames = std::max(m.frames, x.frames);
        }
        if (models_.empty()) return false;
        for (Model &m : models_) m.frames = std::max(m.frames, TURN);
        frame();
        return true;
    }
    float shape() const { return (right_ - left_) / (top_ - low_); } // its width over its height
    // the picture at a moment (60 frames a second), its colours multiplied by how opaque they are
    std::vector<uint8_t> draw(int w, int h, float time) const {
        Picture o{w, h, std::vector<float>(size_t(w * h), 1e9f), std::vector<std::array<float, 4>>(size_t(w * h))};
        const float k = std::min(float(w) / (right_ - left_), float(h) / (top_ - low_)) * 0.97f, mx = (left_ + right_) / 2, my = (top_ + low_) / 2;
        std::vector<Batch> all;
        for (const Model &m : models_)
            each(m, time, [&](const Mesh &e, const Shape &s, const Part &p, const std::vector<std::pair<V3, V3>> &v) {
                const Material &t = m.materials[size_t(e.material)];
                Batch b{&t, {}, {}, t.layer, e.order, 0};
                if (t.layer && !p.faces.empty()) { for (const uint32_t i : p.faces) b.depth += v[i].first.z; b.depth /= float(p.faces.size()); } // what can be seen through: the farthest first
                const float now = std::fmod(time, t.frames);
                for (size_t i = 0; i < 11; i++) for (size_t c = 0; c < 4; c++) b.colour[i][c] = t.moves[i][c].there ? t.moves[i][c].at(now) : t.colour[i][c];
                float uv[3][6];
                for (size_t i = 0; i < 3; i++) {
                    const Coords &x = t.coords[i];
                    std::memcpy(uv[i], x.m, sizeof x.m);
                    if (!x.animated) continue;
                    const float sx = x.cs[0].there ? x.cs[0].at(now) : x.s[0], sy = x.cs[1].there ? x.cs[1].at(now) : x.s[1], tx = x.ct[0].there ? x.ct[0].at(now) : x.t[0], ty = x.ct[1].there ? x.ct[1].at(now) : x.t[1];
                    const float a = x.cr.there ? x.cr.at(now) : x.r, c = std::cos(a), n = std::sin(a);
                    const float r[6] = {sx * c, sy * n, sx * (-0.5f * c - 0.5f * n + 0.5f - tx), -sx * n, sy * c, sy * (0.5f * n - 0.5f * c + 0.5f - ty)};
                    const float max[6] = {sx * c, -sx * n, -sx * c * (tx + 0.5f) - sx * n * (ty - 0.5f) + 0.5f, sy * n, sy * c, -sy * n * (tx + 0.5f) + sy * c * (ty - 0.5f) + 0.5f}; // made with 3ds Max: about the middle
                    std::memcpy(uv[i], x.maker == 2 ? max : r, sizeof r);
                }
                const auto &lights_ = scenes_[m.scene].lights;
                const auto &groups_ = scenes_[m.scene].groups;
                const auto group = groups_.find(t.lights);
                std::vector<Point> ps(v.size());
                for (size_t i = 0; i < v.size(); i++) {
                    const V3 &x = v[i].first, &n = v[i].second;
                    const Vertex &from = s.v[i];
                    Point &q = ps[i];
                    const float depth = far_ - x.z;
                    q.w = 1 / std::max(depth, 0.5f), q.z = depth - float(t.layer) * 1e-4f;
                    q.x = float(w) / 2 + (x.x * q.w - mx) * k, q.y = float(h) / 2 - (x.y * q.w - my) * k;
                    float one[3], two[3]{}, sky[3]{}, clear[2] = {1, 1};
                    bool hemisphere = false;
                    for (size_t c = 0; c < 3; c++) one[c] = b.colour[0][c];
                    const V3 eye = unit({-x.x, -x.y, far_ - x.z});
                    for (const Light &l : lights_) {
                        if (group != groups_.end() && std::find(group->second.begin(), group->second.end(), l.name) == group->second.end()) continue;
                        if (l.sky) {
                            const float up = dot(n, l.to) * 0.5f + 0.5f;
                            for (size_t c = 0; c < 3; c++) sky[c] = std::min(1.f, (l.ambient[c] + (l.diffuse[c] - l.ambient[c]) * up) * b.colour[1][c]);
                            hemisphere = s.normals && t.flags & 4;
                            continue;
                        }
                        const V3 to = l.point ? unit({l.at.x - x.x, l.at.y - x.y, l.at.z - x.z}) : l.to;
                        const float facing = dot(n, to), lit = std::max(0.f, facing);
                        const V3 between{to.x + eye.x, to.y + eye.y, to.z + eye.z}, half = unit(between);
                        const float by[4] = {dot(n, half), dot(eye, half), dot(n, eye), facing}, wide = dot(between, between), geo = wide > 0 ? std::min(1.f, lit / wide) : 0;
                        const auto curve = [&](size_t i, bool on) { const Curved &c = t.curve[i]; return on && c.table && c.by < 4 ? c.table->at(by[c.by]) * c.scale : 1.f; };
                        const bool reflects = t.shines & 0x20 && t.kind != 3, tints = t.kind == 4 || t.kind == 5 || t.kind == 7;
                        const float shown = t.shines & 1 && facing <= 0 ? 0.f : 1.f, d0 = curve(3, t.shines & 2 && t.kind != 1) * (t.shines & 8 ? geo : 1), d1 = curve(4, t.shines & 4 && t.kind != 0 && t.kind != 1 && t.kind != 5) * (t.shines & 16 ? geo : 1);
                        if (t.fresnel && t.kind != 0 && t.kind != 2 && t.kind != 4) { const float f = std::clamp(curve(5, true), 0.f, 1.f); if (t.fresnel & 1) clear[0] = f; if (t.fresnel & 2) clear[1] = f; }
                        for (size_t c = 0; c < 3; c++) {
                            one[c] += l.ambient[c] * b.colour[1][c] + l.diffuse[c] * b.colour[2][c] * lit;
                            two[c] += shown * (l.shine[c] * b.colour[3][c] * d0 + l.shine2[c] * (reflects ? curve(tints ? c : 0, true) : b.colour[4][c]) * d1);
                        }
                    }
                    for (size_t c = 0; c < 3; c++) {
                        q.a[c] = hemisphere ? sky[c] : s.colours ? from.c[c] : t.flags & 2 ? one[c] : b.colour[2][c];
                        q.a[4 + c] = lights_.empty() || !s.normals ? 1 : std::min(1.f, one[c]), q.a[7 + c] = std::min(1.f, two[c]);
                    }
                    q.a[3] = (s.colours ? from.c[3] : 1) * b.colour[2][3];
                    for (size_t c = 0; c < 3; c++) {
                        const Coords &z = t.coords[c];
                        const float a = z.kind == 2 ? n.x * 0.5f + 0.5f : from.uv[z.from][0], y = z.kind == 2 ? n.y * 0.5f + 0.5f : from.uv[z.from][1];
                        q.a[10 + 2 * c] = uv[c][0] * a + uv[c][1] * y + uv[c][2], q.a[11 + 2 * c] = uv[c][3] * a + uv[c][4] * y + uv[c][5];
                    }
                    q.a[16] = clear[0], q.a[17] = clear[1];
                    for (float &c : q.a) c *= q.w;
                }
                for (size_t i = 0; i + 2 < p.faces.size(); i += 3) {
                    const Tri x{{ps[p.faces[i]], ps[p.faces[i + 1]], ps[p.faces[i + 2]]}};
                    const float turn = (x.p[1].x - x.p[0].x) * (x.p[2].y - x.p[0].y) - (x.p[1].y - x.p[0].y) * (x.p[2].x - x.p[0].x); // under 0: its front
                    if ((t.cull == 2 && turn > 0) || (t.cull == 1 && turn < 0)) continue;
                    b.tris.push_back(x);
                }
                if (!b.tris.empty()) all.push_back(std::move(b));
            });
        std::stable_sort(all.begin(), all.end(), [](const Batch &a, const Batch &b) { return a.layer != b.layer ? a.layer < b.layer : a.order != b.order ? a.order < b.order : a.depth < b.depth; });
        std::vector<std::thread> hands;
        constexpr int BANDS = 3;
        for (int i = 0; i < BANDS; i++) hands.emplace_back([&, i] { for (const Batch &b : all) fill(o, b, h * i / BANDS, h * (i + 1) / BANDS); });
        for (auto &t : hands) t.join();
        std::vector<uint8_t> px(size_t(w * h) * 4);
        for (size_t i = 0; i < o.px.size(); i++) for (size_t c = 0; c < 4; c++) px[i * 4 + c] = uint8_t(std::clamp(o.px[i][c], 0.f, 1.f) * 255 + 0.5f);
        return px;
    }
};

} // namespace banner
