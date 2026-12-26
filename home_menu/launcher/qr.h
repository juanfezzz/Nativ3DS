#pragma once
// A QR code for a short address: version 3 (29x29), byte mode, correction level L, mask 0. One block of
// 55 bytes and 15 of correction, so at most 53 characters.
#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace qr {

constexpr int SIZE = 29;
using Code = std::array<std::array<bool, SIZE>, SIZE>; // [y][x], true: dark

inline bool make(const std::string &text, Code &out) {
    constexpr int DATA = 55, CHECK = 15;
    if (text.size() > 53) return false;
    std::vector<bool> bits;
    auto put = [&](unsigned v, int n) { for (int i = n - 1; i >= 0; i--) bits.push_back(v >> i & 1); };
    put(4, 4), put(unsigned(text.size()), 8);
    for (const unsigned char c : text) put(c, 8);
    put(0, std::min<int>(4, DATA * 8 - int(bits.size())));
    while (bits.size() % 8) bits.push_back(false);
    for (int i = 0; int(bits.size()) < DATA * 8; i++) put(i % 2 ? 0x11 : 0xEC, 8);
    std::vector<uint8_t> all(DATA + CHECK);
    for (int i = 0; i < DATA * 8; i++) all[size_t(i / 8)] |= uint8_t(bits[size_t(i)] << (7 - i % 8));
    // Reed-Solomon over GF(256), 0x11D
    auto times = [](uint8_t a, uint8_t b) {
        int r = 0;
        for (int i = 7; i >= 0; i--) r = r << 1 ^ (r >> 7) * 0x11D, r ^= (b >> i & 1) * a;
        return uint8_t(r);
    };
    std::array<uint8_t, CHECK> by{};
    by[CHECK - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < CHECK; i++) {
        for (int j = 0; j < CHECK; j++) by[size_t(j)] = uint8_t(times(by[size_t(j)], root) ^ (j + 1 < CHECK ? by[size_t(j) + 1] : 0));
        root = times(root, 2);
    }
    std::array<uint8_t, CHECK> left{};
    for (int i = 0; i < DATA; i++) {
        const uint8_t f = all[size_t(i)] ^ left[0];
        for (int j = 0; j < CHECK; j++) left[size_t(j)] = uint8_t((j + 1 < CHECK ? left[size_t(j) + 1] : 0) ^ times(by[size_t(j)], f));
    }
    for (int i = 0; i < CHECK; i++) all[size_t(DATA + i)] = left[size_t(i)];

    Code fixed{};
    out = {};
    auto set = [&](int x, int y, bool dark) { if (x >= 0 && y >= 0 && x < SIZE && y < SIZE) out[size_t(y)][size_t(x)] = dark, fixed[size_t(y)][size_t(x)] = true; };
    for (int i = 0; i < SIZE; i++) set(6, i, i % 2 == 0), set(i, 6, i % 2 == 0);
    for (const auto &[cx, cy] : {std::pair{3, 3}, {SIZE - 4, 3}, {3, SIZE - 4}})
        for (int y = -4; y <= 4; y++)
            for (int x = -4; x <= 4; x++) {
                const int away = std::max(std::abs(x), std::abs(y));
                set(cx + x, cy + y, away != 2 && away != 4);
            }
    for (int y = -2; y <= 2; y++)
        for (int x = -2; x <= 2; x++) set(22 + x, 22 + y, std::max(std::abs(x), std::abs(y)) != 1);
    const int about = 1 << 3 | 0; // level L, mask 0
    int rest = about;
    for (int i = 0; i < 10; i++) rest = rest << 1 ^ (rest >> 9) * 0x537;
    const int format = (about << 10 | rest) ^ 0x5412;
    auto bit = [&](int i) { return bool(format >> i & 1); };
    for (int i = 0; i <= 5; i++) set(8, i, bit(i));
    set(8, 7, bit(6)), set(8, 8, bit(7)), set(7, 8, bit(8));
    for (int i = 9; i < 15; i++) set(14 - i, 8, bit(i));
    for (int i = 0; i < 8; i++) set(SIZE - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; i++) set(8, SIZE - 15 + i, bit(i));
    set(8, SIZE - 8, true);

    size_t at = 0;
    for (int right = SIZE - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int v = 0; v < SIZE; v++)
            for (int j = 0; j < 2; j++) {
                const int x = right - j, y = (right + 1) & 2 ? v : SIZE - 1 - v;
                if (fixed[size_t(y)][size_t(x)]) continue;
                const bool dark = at < all.size() * 8 && (all[at / 8] >> (7 - at % 8) & 1);
                at++;
                out[size_t(y)][size_t(x)] = dark != ((x + y) % 2 == 0);
            }
    }
    return true;
}

} // namespace qr
