// Checks pica_effects.py's effects on the real GPU renderer without a game: command lists that draw small
// pictures, and the pixels they must leave in memory. Built and run by test_pica_effects.sh; not in dist.
#include "memory.h"
#include "video/color.h"
#include "video/gpu/gpu.h"
#include "video/internal.h"
#include "video/pica.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

// the rest of the runtime, which nothing here uses
namespace kernel {
struct Thread;
Thread *current_thread() { return nullptr; }
void end_guest_thread() {}
std::atomic<bool> guest_stop{false};
void preempt_from_guest() {}
uint64_t ticks() { return 0; }
}
namespace mods {
const std::vector<std::filesystem::path> &texture_folders() { static std::vector<std::filesystem::path> none; return none; }
const std::string &game() { static std::string name = "test"; return name; }
}
namespace platform {
std::filesystem::path data_dir() { return "."; }
}

using namespace pica;
namespace {

constexpr uint32_t LIST = 0x20000000, VERTS = 0x20010000, TEXTURES = 0x20020000, TARGET = 0x18100000, MAP = 0x18200000;
constexpr uint32_t N = 64; // targets are 64 x 64
std::vector<uint32_t> list;
int failures = 0, checks = 0;

struct V {
    float p[4], c[4], t[4]; // position, colour, texture coordinates (u, v, w)
};

void reg(uint32_t id, uint32_t value) { list.push_back(value), list.push_back(id | 0xF0000); }
uint32_t f24(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    if (f == 0) return 0;
    return (b >> 31) << 23 | ((((b >> 23) & 0xFF) - 64) & 0x7F) << 16 | ((b >> 7) & 0xFFFF);
}
uint32_t f16(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    if (f == 0) return 0;
    return (b >> 31) << 15 | (((b >> 23) & 0xFF) - 112) << 10 | ((b >> 13) & 0x3FF);
}
uint32_t list_flags = 0;
void run() {
    std::memcpy(phys(LIST, uint32_t(list.size()) * 4), list.data(), list.size() * 4);
    run_command_list(to_virtual(LIST), uint32_t(list.size()) * 4, list_flags);
    list.clear();
}
void fill(uint32_t addr, uint32_t value) {
    auto *p = reinterpret_cast<uint32_t *>(phys(addr, N * N * 4));
    for (uint32_t i = 0; i < N * N; i++) p[i] = value;
    gpu::invalidate(to_virtual(addr), N * N * 4);
    gpu::memory_fill(to_virtual(addr), to_virtual(addr) + N * N * 4, value, 2 << 8);
}
uint32_t pixel(uint32_t addr, uint32_t x, uint32_t y) { // y from the top; R high ... A low
    gpu::before_cpu_read(to_virtual(addr), N * N * 4);
    uint32_t v;
    std::memcpy(&v, phys(addr, N * N * 4) + tiled_index(x, y, N) * 4, 4);
    return v;
}
void expect(const char *what, uint32_t got, uint32_t want, int off = 1) {
    checks++;
    bool ok = true;
    for (int s = 0; s < 32; s += 8) ok &= std::abs(int((got >> s) & 255) - int((want >> s) & 255)) <= off;
    if (!ok) failures++, std::printf("FAIL %s: %08x, expected %08x\n", what, got, want);
}

void setup(uint32_t target) {
    reg(0x2CB, 0); // the vertex shader: mov o0-o2, v0-v2
    for (uint32_t i = 0; i < 3; i++) reg(0x2CC, 0x13u << 26 | i << 21 | i << 12);
    reg(0x2CC, 0x22u << 26);
    reg(0x2D5, 0), reg(0x2D6, 0x36F);
    reg(0x2BA, 0x7FFF0000), reg(0x2B9, 0xA0000002), reg(0x2BB, 0x76543210), reg(0x2BC, 0xFEDCBA98), reg(0x2BD, 7);
    reg(0x242, 2), reg(0x24A, 0), reg(0x251, 2), reg(0x229, 0), reg(0x244, 0);
    reg(0x04F, 3), reg(0x050, 0x03020100), reg(0x051, 0x0B0A0908), reg(0x052, 0x1F100D0C);
    for (uint32_t i = 3; i < 7; i++) reg(0x050 + i, 0x1F1F1F1F);
    reg(0x040, 0), reg(0x041, f24(N / 2)), reg(0x043, f24(N / 2)), reg(0x068, 0), reg(0x065, 0);
    reg(0x04D, f24(-1)), reg(0x04E, 0), reg(0x06D, 1), reg(0x047, 0), reg(0x058, 0);
    reg(0x080, 0), reg(0x0E0, 0), reg(0x1C6, 1);
    for (uint32_t s : {0x0C0, 0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8}) // all stages: the one before
        reg(s, 0x000F000F), reg(s + 1, 0), reg(s + 2, 0), reg(s + 3, 0), reg(s + 4, 0);
    reg(0x0C0, 0); // the first: the vertex colour
    reg(0x100, 0xE40000), reg(0x102, 3), reg(0x104, 0), reg(0x105, 0), reg(0x106, 0), reg(0x107, 0xF00);
    reg(0x112, 0xF), reg(0x113, 0xF), reg(0x114, 0), reg(0x115, 0), reg(0x116, 3), reg(0x117, 2);
    reg(0x11C, 0), reg(0x11D, target >> 3), reg(0x11E, N | (N - 1) << 12 | 1 << 24);
    reg(0x11B, 0), reg(0x25E, 2);
}
void draw(const std::vector<V> &v) {
    static uint32_t at = 0;
    at = (at + 0x400) & 0x7FFF;
    std::memcpy(phys(VERTS + at, uint32_t(v.size() * sizeof(V))), v.data(), v.size() * sizeof(V));
    reg(0x200, VERTS >> 3), reg(0x201, 0xFFF), reg(0x202, 2u << 28);
    reg(0x203, at), reg(0x204, 0x210), reg(0x205, 3u << 28 | uint32_t(sizeof(V)) << 16);
    for (uint32_t i = 1; i < 12; i++) reg(0x203 + 3 * i, 0), reg(0x204 + 3 * i, 0), reg(0x205 + 3 * i, 0);
    reg(0x228, uint32_t(v.size())), reg(0x22A, 0), reg(0x22E, 1);
    run();
}
// a rectangle in clip space, one colour; depth 0 near - 1 far; texture coordinates at its corners
void rect(float x0, float y0, float x1, float y1, float depth, const float c[4], const float t[4][3] = nullptr) {
    V v[4] = {{{x0, y0, -depth, 1}}, {{x1, y0, -depth, 1}}, {{x0, y1, -depth, 1}}, {{x1, y1, -depth, 1}}};
    for (int i = 0; i < 4; i++) {
        for (int k = 0; k < 4; k++) v[i].c[k] = c[k];
        for (int k = 0; t && k < 3; k++) v[i].t[k] = t[i][k];
    }
    draw({v[0], v[1], v[2], v[2], v[1], v[3]});
}
const float WHITE[4] = {1, 1, 1, 1}, BLACK[4] = {0, 0, 0, 1};

void clip_and_flat() {
    fill(TARGET, 0x000000FF);
    setup(TARGET);
    const float plane[4] = {1, 0, 0, -0.25f}; // x >= 0.25 w stays
    reg(0x047, 1);
    for (uint32_t i = 0; i < 4; i++) reg(0x048 + i, f24(plane[i]));
    rect(-1, -1, 1, 1, 0.5f, WHITE);
    expect("clip plane, cut side", pixel(TARGET, 38, 20), 0x000000FF);
    expect("clip plane, kept side", pixel(TARGET, 42, 50), 0xFFFFFFFF);
    fill(TARGET, 0x000000FF);
    setup(TARGET);
    V a{{-1, -1, -0.5f, 1}, {1, 0, 0, 1}}, b{{3, -1, -0.5f, 1}, {0, 1, 0, 1}}, c{{-1, 3, -0.5f, 1}, {0, 0, 1, 1}};
    draw({a, b, c});
    const uint32_t mixed = pixel(TARGET, 2, 61);
    expect("interpolated colours", mixed >> 24 > 200 ? 0 : mixed, 0);
    setup(TARGET), reg(0x058, 1);
    draw({a, b, c});
    expect("flat shading: the last vertex", pixel(TARGET, 2, 61), 0x0000FFFF);
    setup(TARGET);
}

void logic() {
    const uint32_t d = 0x5A3C0FF1, s = 0xCC55F033;
    const float c[4] = {0xCC / 255.0f, 0x55 / 255.0f, 0xF0 / 255.0f, 0x33 / 255.0f};
    const uint32_t want[16] = {0, s & d, s & ~d, s, ~0u, ~s, d, ~d, ~(s & d), s | d, ~(s | d), s ^ d, ~(s ^ d), ~s & d, s | ~d, ~s | d};
    for (uint32_t op = 0; op < 16; op++) {
        fill(TARGET, d);
        setup(TARGET);
        reg(0x102, op);
        rect(-1, -1, 1, 1, 0.5f, c);
        char what[32];
        std::snprintf(what, sizeof what, "logic op %u", op);
        expect(what, pixel(TARGET, 30, 30), want[op], 0);
    }
}

// texture unit 0 with `type`, RGBA8, `size` square; the picture is it alone
void texture0(uint32_t type, uint32_t size, uint32_t addr) {
    reg(0x080, 1 | 1 << 12), reg(0x082, size << 16 | size), reg(0x083, type << 28), reg(0x084, 0), reg(0x08E, 0);
    reg(0x085, addr >> 3), reg(0x0C0, 0x00030003);
}

void cube() {
    // each face 8 x 8: red = 40 * face, green = column * 32, blue = row from the bottom * 32
    for (uint32_t f = 0; f < 6; f++)
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 8; x++) {
                const uint32_t v = (40 * f) << 24 | (x * 32) << 16 | ((7 - y) * 32) << 8 | 255;
                std::memcpy(phys(TEXTURES + f * 0x100, 0x100) + tiled_index(x, y, 8) * 4, &v, 4);
            }
    struct { float r[3]; uint32_t face, s, t; } dirs[] = { // OpenGL's table: which face, and where on it
        {{1, 0, 0}, 0, 4, 4},          {{-1, 0, 0}, 1, 4, 4},         {{0, 1, 0}, 2, 4, 4},
        {{0, -1, 0}, 3, 4, 4},         {{0, 0, 1}, 4, 4, 4},          {{0, 0, -1}, 5, 4, 4},
        {{1, -0.8f, 0.55f}, 0, 1, 7},  {{-1, -0.8f, 0.55f}, 1, 6, 7}, {{0.55f, 1, 0.8f}, 2, 6, 7},
        {{0.55f, -1, 0.8f}, 3, 6, 0},  {{0.55f, -0.8f, 1}, 4, 6, 7},  {{0.55f, -0.8f, -1}, 5, 1, 7},
    };
    for (auto &q : dirs) {
        fill(TARGET, 0);
        setup(TARGET);
        texture0(1, 8, TEXTURES);
        for (uint32_t f = 1; f < 6; f++) reg(0x085 + f, ((TEXTURES + f * 0x100) >> 3) & 0x3FFFFF);
        const float t[4][3] = {{q.r[0] + 0.01f, q.r[1] + 0.01f, q.r[2] + 0.01f}, {q.r[0] + 0.01f, q.r[1] + 0.01f, q.r[2] + 0.01f},
                               {q.r[0] + 0.01f, q.r[1] + 0.01f, q.r[2] + 0.01f}, {q.r[0] + 0.01f, q.r[1] + 0.01f, q.r[2] + 0.01f}};
        rect(-1, -1, 1, 1, 0.5f, WHITE, t);
        const uint32_t got = pixel(TARGET, 30, 30);
        char what[80];
        std::snprintf(what, sizeof what, "cube (%.2f %.2f %.2f)", q.r[0], q.r[1], q.r[2]);
        // straight ahead lands on the corner of four texels: only the face counts
        const bool centre = q.s == 4 && q.t == 4;
        expect(what, centre ? got & 0xFF0000FF : got, centre ? (40 * q.face) << 24 | 255 : (40 * q.face) << 24 | (q.s * 32) << 16 | (q.t * 32) << 8 | 255);
    }
}

// a cube of 32 x 32 faces with three levels, each of its own colour: which one a pixel takes
void cube_levels(int scale) { // drawn bigger, the levels change that much farther: the picture gains detail
    constexpr uint32_t STEP = 0x1800; // 32 x 32, 16 x 16 and 8 x 8 texels of 4 bytes
    const uint32_t colours[3] = {0xFF0000FF, 0x00FF00FF, 0x0000FFFF};
    for (uint32_t f = 0; f < 6; f++) {
        uint8_t *p = phys(TEXTURES + f * STEP, STEP);
        for (uint32_t l = 0; l < 3; l++)
            for (uint32_t i = 0; i < (32u * 32u >> (2 * l)); i++, p += 4) std::memcpy(p, &colours[l], 4);
    }
    // the whole target (64 x 64 pixels) sees `span` faces' width of +Z's 32 texels
    auto look = [scale](float span, uint32_t lod, bool enabled = true) {
        span *= float(scale);
        fill(TARGET, 0);
        setup(TARGET);
        texture0(1, 32, TEXTURES);
        reg(0x064, enabled), reg(0x084, lod);
        for (uint32_t f = 1; f < 6; f++) reg(0x085 + f, ((TEXTURES + f * STEP) >> 3) & 0x3FFFFF);
        const float t[4][3] = {{-span, -span, 1}, {span, -span, 1}, {-span, span, 1}, {span, span, 1}};
        rect(-1, -1, 1, 1, 0.5f, WHITE, t);
        return pixel(TARGET, 32, 31); // beside the middle: a wide span soon leaves the face
    };
    const uint32_t all = 2 << 16;
    expect("cube levels: near, the first", look(1, all), colours[0]);
    expect("cube levels: 2 texels a pixel, the second", look(4, all), colours[1]);
    expect("cube levels: 4 texels a pixel, the third", look(8, all), colours[2]);
    expect("cube levels: the highest one allowed", look(8, 1 << 16), colours[1]);
    expect("cube levels: the lowest one allowed", look(1, all | 1 << 24), colours[1]);
    expect("cube levels: the bias", look(1, all | 0x300), colours[2]);
    expect("cube levels: turned off", look(8, all, false), colours[0]);
}

void shadow() {
    auto map = [](float constant, float linear) {
        setup(MAP);
        reg(0x100, 0xE40003), reg(0x130, f16(constant) | f16(linear) << 16);
    };
    const float half[4] = {0, 0.5f, 0, 1};
    fill(MAP, 0xFFFFFFFF);
    map(1, 0);
    rect(-1, -1, 0, 1, 0.25f, BLACK); // solid, on the left
    expect("shadow map: depth kept", pixel(MAP, 10, 30), 0x3FFFFFFF);
    expect("shadow map: untouched", pixel(MAP, 50, 30), 0xFFFFFFFF, 0);
    map(1, 0);
    rect(-1, -1, 1, 1, 0.5f, BLACK); // farther: only counts on the right
    expect("shadow map: nearer stays", pixel(MAP, 10, 30), 0x3FFFFFFF);
    expect("shadow map: farther where empty", pixel(MAP, 50, 30), 0x7FFFFFFF);
    map(1, 0);
    rect(-1, -1, 1, 0, 0.4f, half); // penumbra, bottom half: before the right side only
    expect("penumbra behind the solid: nothing", pixel(MAP, 10, 50), 0x3FFFFFFF);
    expect("penumbra in front: light", pixel(MAP, 50, 50), 0x7FFFFF80);
    map(1.5f, -1);
    rect(0, 0, 1, 1, 0.25f, half); // 128 / (1.5 - 0.25 / 0.5) = 128
    expect("penumbra by distance", pixel(MAP, 50, 10), 0x7FFFFF80);

    // sampling it: w is the depth compared, perspective divides u and v by it
    auto look = [](float u, float v, float w, uint32_t bias, bool ortho) {
        fill(TARGET, 0);
        setup(TARGET);
        texture0(2, N, MAP);
        reg(0x08B, bias | uint32_t(ortho));
        const float k = ortho ? 1 : w;
        const float t[4][3] = {{u * k, v * k, w}, {u * k, v * k, w}, {u * k, v * k, w}, {u * k, v * k, w}};
        rect(-1, -1, 1, 1, 0.5f, WHITE, t);
        return pixel(TARGET, 30, 30);
    };
    expect("lit in front of the solid", look(0.2f, 0.5f, 0.2f, 0, true), 0xFFFFFFFF);
    expect("in shadow behind it", look(0.2f, 0.5f, 0.3f, 0, true), 0);
    expect("the bias brings it out", look(0.2f, 0.5f, 0.3f, 0x100000, true), 0xFFFFFFFF);
    expect("perspective", look(0.2f, 0.5f, 0.3f, 0, false), 0);
    expect("penumbra lit in part (v from the bottom)", look(0.8f, 0.2f, 0.45f, 0, true), 0x80808080);
    expect("outside the map", look(1.5f, 0.5f, 0.9f, 0, true), 0xFFFFFFFF);

    // a shadow cube: the map as its +Z face, light everywhere else
    const uint32_t lit = MAP + 0x10000;
    fill(lit, 0xFFFFFFFF);
    for (int far = 0; far < 2; far++) {
        fill(TARGET, 0);
        setup(TARGET);
        texture0(4, N, lit);
        for (uint32_t f = 1; f < 6; f++) reg(0x085 + f, ((f == 4 ? MAP : lit) >> 3) & 0x3FFFFF);
        reg(0x08B, 0);
        const float w = far ? 0.3f : 0.2f, r[3] = {-0.6f * w, 0, w};
        const float t[4][3] = {{r[0], r[1], r[2]}, {r[0], r[1], r[2]}, {r[0], r[1], r[2]}, {r[0], r[1], r[2]}};
        rect(-1, -1, 1, 1, 0.5f, WHITE, t);
        expect(far ? "shadow cube, behind" : "shadow cube, in front", pixel(TARGET, 30, 30), far ? 0 : 0xFFFFFFFF);
    }
}

float half(uint32_t v) {
    const int e = int((v >> 10) & 31);
    const float m = e ? std::ldexp(1.0f + float(v & 1023) / 1024.0f, e - 15) : std::ldexp(float(v & 1023) / 1024.0f, -14);
    return v & 0x8000 ? -m : m;
}
void near(const char *what, float got, float want, float off = 0.003f) {
    checks++;
    if (!(std::fabs(got - want) <= off)) failures++, std::printf("FAIL %s: %f, expected %f\n", what, got, want);
}

void gas(int scale) { // buffers of its own for each scale: it samples what the GPU has, not memory
    const uint32_t DEPTH = 0x18300000, GAS = 0x18400000 + uint32_t(scale) * 0x10000;
    const float grey[4] = {128 / 255.0f, 0, 0, 1}, quarter[4] = {64 / 255.0f, 0, 0, 1};
    const float a = 128 / 255.0f, sum = 192 / 255.0f;
    // something solid on the left at depth 0.5, nothing on the right (1)
    fill(TARGET, 0xFF);
    setup(TARGET);
    reg(0x107, 0x1F11), reg(0x114, 3), reg(0x115, 3), reg(0x116, 3), reg(0x11C, DEPTH >> 3);
    rect(-1, -1, 1, 1, 1, WHITE);
    reg(0x107, 0x1F11);
    rect(-1, -1, 0, 1, 0.5f, WHITE);
    auto first = [&](uint32_t func, bool depth = true) {
        setup(GAS);
        reg(0x100, 0xE40001), reg(0x125, 0), reg(0x126, func << 24 | 0x200); // twice the distance
        if (depth) reg(0x107, 0xF10), reg(0x114, 3), reg(0x116, 3), reg(0x11C, DEPTH >> 3);
    };
    auto d1 = [&](uint32_t x, uint32_t y) { return half(pixel(GAS, x, y) >> 16); };
    auto d2 = [&](uint32_t x, uint32_t y) { return half(pixel(GAS, x, y) & 0xFFFF); };
    fill(GAS, 0);
    first(3);
    rect(-1, -1, 1, 1, 0.25f, grey);
    near("gas: density", d1(50, 20), a);
    near("gas: all of it before nothing", d2(50, 20), a);
    near("gas: the part before the solid", d2(10, 20), a * 0.5f);
    first(3);
    rect(-1, -1, 1, 0, 0.75f, quarter); // the bottom half again, behind the solid
    near("gas: added up", d1(10, 50), sum);
    near("gas: none behind the solid", d2(10, 50), a * 0.5f);
    near("gas: the part before the far end", d2(50, 50), a + 64 / 255.0f * 0.5f);
    near("gas: the rest as it was", d1(10, 20), a);
    near("gas: greatest density", half(regs[0x125]), 0, 0); // not asked for yet
    list_flags = 1;
    setup(TARGET);
    run();
    list_flags = 0;
    near("gas: greatest density, asked for", half(regs[0x125]), sum);
    near("gas: its inverse", half(regs[0x0E5]), 1 / sum);
    for (uint32_t func = 0; func < 3; func++) {
        fill(GAS, 0);
        first(func);
        rect(-1, -1, 1, 1, 0.25f, grey);
        const float want[3] = {0, a, a * 0.5f};
        near("gas: depth function", d2(10, 20), want[func]);
        near("gas: density whatever the depth function", d1(10, 20), a);
    }
    fill(GAS, 0);
    first(3, false);
    rect(-1, -1, 1, 1, 0.25f, grey);
    near("gas: no depth buffer", d2(10, 20), a);

    // the second pass: left and right of the picture differ in d2 only
    fill(GAS, 0);
    first(3);
    rect(-1, -1, 1, 1, 0.25f, grey);
    const float across[4] = {0.5f, 0, 0, 1};
    auto look = [&](uint32_t x, bool cut, bool by_light, float max) {
        fill(TARGET, 0);
        setup(TARGET);
        texture0(0, N, GAS);
        reg(0x0C0, 0x000F000F);
        reg(0x0F8, 0x03000300);                     // stage 5: source 1 the vertex colour, source 3 the gas
        reg(0x0E0, 7 | (cut ? 8 : 0));
        reg(0x0E4, f16(1)), reg(0x0E5, f16(1 / max));
        reg(0x120, 0x804000), reg(0x121, 0xFF3300); // across 0 - 0.25, half taken in; from the viewer 0 - 0.2, all
        reg(0x122, 0xFF | (by_light ? 0x100 : 0));
        reg(0x123, 0);
        for (uint32_t i = 0; i < 8; i++) reg(0x124, 0x10 | 0x90 << 8 | 0 << 16); // red up, green down an eighth each
        for (uint32_t i = 0; i < 8; i++) reg(0x124, (i * 32) | (255 - i * 32) << 8 | 0x40 << 16);
        reg(0x0E6, 0);
        for (uint32_t i = 0; i < 128; i++) reg(0x0E8, i * 16 << 13 | 16); // opacity as it comes
        const float t[4][3] = {{0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}};
        rect(-1, -1, 1, 1, 0.5f, across, t);
        return pixel(TARGET, x, 30);
    };
    auto want = [](float at, float opacity) {
        const uint32_t v = uint32_t(at * 256 + 0.5f);
        return std::min(v, 255u) << 24 | uint32_t(std::max(255 - int(v), 0)) << 16 | 0x40 << 8 | uint32_t(opacity * 255 + 0.5f);
    };
    expect("gas: colour by density", look(50, false, false, 1), want(a, a), 3);
    expect("gas: opacity from the cut density", look(10, false, false, 1), want(a, a / 2), 3);
    expect("gas: colour by the cut density", look(10, true, false, 1), want(a / 2, a / 2), 3);
    expect("gas: by the greatest density", look(50, false, false, 2), want(a / 2, a), 3);
    const float light = 0.251f * (0.502f * (1 - 0.502f * a)) + 0.2f * (1 - a);
    expect("gas: colour by light", look(50, false, true, 1), want(light, a), 3);
}

} // namespace

int main() {
    SDL_Init(SDL_INIT_VIDEO);
    SDL_GPUDevice *dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, std::getenv("HOME_TEST_VALIDATE") != nullptr, "vulkan");
    if (!dev) return std::printf("no GPU: %s\n", SDL_GetError()), 2;
    mem::init();
    mem::commit(mem::VRAM_BASE, mem::VRAM_SIZE);
    mem::commit(mem::LINEAR_BASE, 0x100000);
    if (!gpu::init(dev)) return 2;
    for (int scale : {1, 3}) {
        const int before = failures;
        set_resolution_scale(scale);
        clip_and_flat(), logic(), cube(), cube_levels(scale), shadow(), gas(scale);
        std::printf("resolution x%d: %s\n", scale, failures == before ? "ok" : "wrong");
    }
    std::printf("%d checks, %d wrong\n", checks, failures);
    std::fflush(stdout);
    std::_Exit(failures ? 1 : 0);
}
