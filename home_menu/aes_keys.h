// The user's own AES keys (Azahar's aes_keys.txt: name=32 hex digits), for the services that need a
// console key: download play's checksum (download_play.cpp) and APT's Wrap/Unwrap (apt_wrap.cpp).
// Nothing of them is kept in the repository. HOME_AES_KEYS=<file> picks another file.
#pragma once
#include "places.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace aes_keys {

using Key = std::array<uint8_t, 16>;

inline std::optional<Key> hex16(const std::string &s) {
    if (s.size() < 32) return std::nullopt;
    Key out{};
    for (size_t i = 0; i < 16; i++) {
        int v = 0;
        for (size_t j = 0; j < 2; j++) {
            const char c = s[i * 2 + j];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return std::nullopt;
            v = v << 4 | d;
        }
        out[i] = uint8_t(v);
    }
    return out;
}

// the first of the usual files that has keys
inline std::map<std::string, Key> load() {
    namespace fs = std::filesystem;
    const std::vector<fs::path> files = places::keys("aes_keys.txt", "HOME_AES_KEYS");
    std::map<std::string, Key> keys;
    for (const fs::path &f : files) {
        std::ifstream in(f);
        for (std::string line; std::getline(in, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            if (auto v = hex16(line.substr(eq + 1))) keys[line.substr(0, eq)] = *v;
        }
        if (!keys.empty()) break;
    }
    return keys;
}

// the hardware's key scrambler: rotl128((rotl128(X, 2) ^ Y) + C, 87)
inline Key scramble(const Key &x, const Key &y, const Key &c) {
    using u128 = unsigned __int128;
    auto big = [](const Key &b) {
        u128 v = 0;
        for (uint8_t byte : b) v = v << 8 | byte;
        return v;
    };
    auto rotl = [](u128 v, int n) { return v << n | v >> (128 - n); };
    const u128 normal = rotl((rotl(big(x), 2) ^ big(y)) + big(c), 87);
    Key key{};
    for (int i = 0; i < 16; i++) key[size_t(i)] = uint8_t(normal >> (8 * (15 - i)));
    return key;
}

// a keyslot's normal key: slot0x<NN>KeyN, or made from its key X and key Y
inline std::optional<Key> normal_key(const std::map<std::string, Key> &keys, int slot) {
    char name[32];
    std::snprintf(name, sizeof name, "slot0x%02XKeyN", slot);
    if (auto n = keys.find(name); n != keys.end()) return n->second;
    std::snprintf(name, sizeof name, "slot0x%02XKeyX", slot);
    const auto x = keys.find(name);
    std::snprintf(name, sizeof name, "slot0x%02XKeyY", slot);
    const auto y = keys.find(name);
    const auto c = keys.find("generatorConstant");
    if (x == keys.end() || y == keys.end() || c == keys.end()) return std::nullopt;
    return scramble(x->second, y->second, c->second);
}

} // namespace aes_keys
