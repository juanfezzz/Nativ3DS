#pragma once
// PICA200 procedural texture (texture unit 3), as Citra describes it: registers 0xA8-0xAD and the tables
// uploaded through 0xAF (index 0-7, table 8-11) and 0xB0-0xB7. citro2d (homebrew: 3DS Link, FBI's
// successors) runs every draw through it: texenv 1 mixes the texture with the vertex color by its alpha and
// texenv 2 tints by its color, so without it text drawn with the system font vanished.
// The software rasterizer calls proctex::sample; the GPU renderer does the same in pica.frag.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace proctex {

enum : uint32_t { REG0 = 0xA8, REG_LUT_INDEX = 0xAF, REG_LUT_DATA = 0xB0 };
enum Table { NOISE = 0, RGB_MAP = 2, ALPHA_MAP = 3, COLOR = 4, COLOR_DIFF = 5 };

struct State {
    uint32_t reg[6] = {}; // 0xA8-0xAD
    uint32_t lut[6][256] = {};
};

// 128-entry tables: value 12 bits (/4095), signed 12-bit difference to the next
inline float lookup(const uint32_t *table, float coord) {
    const int i = std::clamp(int(coord * 128.0f), 0, 127);
    const float frac = coord * 128.0f - float(i);
    const uint32_t e = table[i];
    const float diff = float(int32_t(e << 8) >> 20) / 4095.0f;
    return float(e & 0xFFF) / 4095.0f + frac * diff;
}

inline float f16(uint32_t v) {
    v &= 0xFFFF;
    if ((v & 0x7FFF) == 0) return 0.0f;
    const uint32_t bits = ((v & 0x8000) << 16) | ((((v >> 10) & 0x1F) + 127 - 15) << 23) | ((v & 0x3FF) << 13);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

inline float rand1(unsigned v) {
    static constexpr unsigned table[16] = {0, 4, 10, 8, 4, 9, 7, 12, 5, 15, 13, 14, 11, 15, 2, 11};
    return float(((v % 9 + 2) * 3 & 0xF) ^ table[(v / 9) & 0xF]);
}

inline float rand2(unsigned x, unsigned y) {
    static constexpr unsigned table[16] = {10, 2, 15, 8, 0, 7, 4, 5, 5, 13, 2, 6, 13, 9, 3, 14};
    const unsigned u2 = unsigned(rand1(x));
    unsigned v2 = unsigned(rand1(y));
    v2 += (u2 & 3) == 1 ? 4 : 0;
    v2 ^= (u2 & 1) * 6;
    v2 += 10 + u2;
    v2 &= 0xF;
    v2 ^= table[u2];
    return -1.0f + float(v2) * 2.0f / 15.0f;
}

inline float noise(const State &s, float u, float v) {
    const float fu = f16(s.reg[3]), fv = f16(s.reg[3] >> 16);
    const float pu = float(s.reg[1] >> 16) / 4096.0f, pv = float(s.reg[2] >> 16) / 4096.0f;
    const float x = 9.0f * fu * std::fabs(u + pu), y = 9.0f * fv * std::fabs(v + pv);
    const int xi = int(x), yi = int(y);
    const float xf = x - float(xi), yf = y - float(yi);
    const float g0 = rand2(xi, yi) * (xf + yf), g1 = rand2(xi + 1, yi) * (xf + yf - 1);
    const float g2 = rand2(xi, yi + 1) * (xf + yf - 1), g3 = rand2(xi + 1, yi + 1) * (xf + yf - 2);
    const float xn = lookup(s.lut[NOISE], xf), yn = lookup(s.lut[NOISE], yf);
    return (g0 * (1 - xn) + g1 * xn) * (1 - yn) + (g2 * (1 - xn) + g3 * xn) * yn;
}

inline float shift(float v, uint32_t mode, uint32_t clamp) {
    const float offset = clamp == 3 ? 1.0f : 0.5f;
    if (mode == 1) return offset * float((int(v) / 2) % 2);
    if (mode == 2) return offset * float(((int(v) + 1) / 2) % 2);
    return 0.0f;
}

inline float clamp_coord(float c, uint32_t mode) {
    switch (mode) {
    case 0: return c > 1.0f ? 0.0f : c; // to zero
    case 1: return std::min(c, 1.0f);   // to edge
    case 2: return std::fmod(c, 1.0f);  // symmetrical repeat
    case 3: {                           // mirrored repeat
        const int i = int(c);
        const float f = c - float(i);
        return i % 2 == 0 ? f : 1.0f - f;
    }
    case 4: return c <= 0.5f ? 0.0f : 1.0f; // pulse
    default: return c;
    }
}

inline float combine(float u, float v, uint32_t f, const uint32_t *map) {
    float x;
    switch (f) {
    case 0: x = u; break;
    case 1: x = u * u; break;
    case 2: x = v; break;
    case 3: x = v * v; break;
    case 4: x = (u + v) * 0.5f; break;
    case 5: x = (u * u + v * v) * 0.5f; break;
    case 6: x = std::min(std::sqrt(u * u + v * v), 1.0f); break;
    case 7: x = std::min(u, v); break;
    case 8: x = std::max(u, v); break;
    case 9: x = std::min(((u + v) * 0.5f + std::sqrt(u * u + v * v)) * 0.5f, 1.0f); break;
    default: x = u;
    }
    return lookup(map, x);
}

// RGBA (0-255) of the procedural texture at (u, v)
inline void sample(const State &s, float u, float v, uint8_t out[4]) {
    const uint32_t r0 = s.reg[0];
    const uint32_t uclamp = r0 & 7, vclamp = (r0 >> 3) & 7, cfunc = (r0 >> 6) & 0xF, afunc = (r0 >> 10) & 0xF;
    const bool separate = (r0 >> 14) & 1, noisy = (r0 >> 15) & 1;
    u = std::fabs(u), v = std::fabs(v);
    const float us = shift(v, (r0 >> 16) & 3, uclamp), vs = shift(u, (r0 >> 18) & 3, vclamp);
    if (noisy) {
        const float n = noise(s, u, v);
        u = std::fabs(u + n * float(int16_t(s.reg[1])) / 4095.0f);
        v = std::fabs(v + n * float(int16_t(s.reg[2])) / 4095.0f);
    }
    u = clamp_coord(u + us, uclamp), v = clamp_coord(v + vs, vclamp);
    const float coord = combine(u, v, cfunc, s.lut[RGB_MAP]);
    const uint32_t filter = s.reg[4] & 7, width = (s.reg[4] >> 11) & 0xFF, offset = s.reg[5] & 0xFF;
    const float index = float(offset) + std::clamp(coord, 0.0f, 1.0f) * float(width ? width - 1 : 0);
    const int i = std::clamp(int(index), 0, 255);
    const uint32_t c = s.lut[COLOR][i], d = s.lut[COLOR_DIFF][i];
    const bool linear = filter == 1 || filter == 3 || filter == 5;
    const float frac = linear ? index - float(int(index)) : 0.0f;
    for (int k = 0; k < 4; k++) {
        const float value = float((c >> (8 * k)) & 0xFF) + frac * float(int8_t(d >> (8 * k)));
        out[k] = uint8_t(std::clamp(value + 0.5f, 0.0f, 255.0f));
    }
    if (!linear) {
        const int n = std::clamp(int(std::round(index)), 0, 255);
        for (int k = 0; k < 4; k++) out[k] = uint8_t(s.lut[COLOR][n] >> (8 * k));
    }
    if (separate) out[3] = uint8_t(std::clamp(combine(u, v, afunc, s.lut[ALPHA_MAP]) * 255.0f + 0.5f, 0.0f, 255.0f));
}

} // namespace proctex
