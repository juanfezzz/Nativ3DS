#pragma once
// A title's name and icon, for the window (its title bar and taskbar icon) and Discord: the SMDH
// ("icon" in the ExeFS of its NCCH, decrypted as this program keeps them). Names in the console's
// language (cfg: 0 JP, 1 EN, 2 FR, 3 DE, 4 IT, 5 ES, ...), English if that one is empty. The large
// icon is 48x48 RGB565 in 8x8 tiles with their pixels in Morton order.

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace title_identity {

struct Identity {
    std::string name;            // short description, one line
    std::string product;         // e.g. CTR-P-AREE
    std::vector<uint8_t> rgba;   // 48x48, empty without an icon
};

inline std::string utf8_of(const uint16_t *s, size_t n) {
    std::string out;
    for (size_t i = 0; i < n && s[i]; ++i) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00), ++i;
        if (c == '\n') c = ' ';
        if (c < 0x80) out += char(c);
        else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
        else if (c < 0x10000) out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
        else out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 0x3F)), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
    }
    return out;
}

inline Identity from_smdh(const std::vector<uint8_t> &smdh, int language) {
    Identity id;
    if (smdh.size() < 0x36C0 || std::memcmp(smdh.data(), "SMDH", 4) != 0) return id;
    auto name_in = [&](int lang) {
        uint16_t s[0x40];
        std::memcpy(s, smdh.data() + 8 + lang * 0x200, sizeof s);
        return utf8_of(s, 0x40);
    };
    id.name = language >= 0 && language < 16 ? name_in(language) : "";
    if (id.name.empty()) id.name = name_in(1);
    id.rgba.resize(48 * 48 * 4);
    const uint8_t *icon = smdh.data() + 0x24C0;
    for (int i = 0; i < 48 * 48; ++i) {
        const int tile = i / 64, in = i % 64;
        int x = 0, y = 0; // the Morton index: x in the even bits, y in the odd ones
        for (int b = 0; b < 3; ++b) x |= ((in >> (2 * b)) & 1) << b, y |= ((in >> (2 * b + 1)) & 1) << b;
        x += tile % 6 * 8, y += tile / 6 * 8;
        const uint16_t p = uint16_t(icon[i * 2] | icon[i * 2 + 1] << 8);
        uint8_t *o = &id.rgba[(y * 48 + x) * 4];
        o[0] = uint8_t((p >> 11 & 31) * 255 / 31), o[1] = uint8_t((p >> 5 & 63) * 255 / 63);
        o[2] = uint8_t((p & 31) * 255 / 31), o[3] = 255;
    }
    return id;
}

// the identity of the title in this NCCH (its ExeFS icon), or nothing
inline Identity of_ncch(const std::filesystem::path &path, int language) {
    std::ifstream f(path, std::ios::binary);
    uint8_t header[0x200];
    if (!f.read(reinterpret_cast<char *>(header), sizeof header) || std::memcmp(header + 0x100, "NCCH", 4) != 0) return {};
    uint32_t exefs;
    std::memcpy(&exefs, header + 0x1A0, 4);
    const uint64_t base = uint64_t(exefs) * 0x200;
    uint8_t files[0xA0];
    f.seekg(std::streamoff(base));
    if (!exefs || !f.read(reinterpret_cast<char *>(files), sizeof files)) return {};
    for (int i = 0; i < 10; ++i) {
        if (std::strncmp(reinterpret_cast<char *>(files + i * 16), "icon", 8) != 0) continue;
        uint32_t offset, size;
        std::memcpy(&offset, files + i * 16 + 8, 4), std::memcpy(&size, files + i * 16 + 12, 4);
        std::vector<uint8_t> smdh(size);
        f.seekg(std::streamoff(base + 0x200 + offset));
        if (!f.read(reinterpret_cast<char *>(smdh.data()), size)) return {};
        Identity id = from_smdh(smdh, language);
        id.product.assign(reinterpret_cast<char *>(header + 0x150), strnlen(reinterpret_cast<char *>(header + 0x150), 16));
        return id;
    }
    return {};
}

// a Nintendo DS game's (.nds): its banner's 32x32 icon (16 colours, the first one clear) in the middle of
// a light tile, as the HOME Menu shows it, and the first lines of its name (the last one is its maker)
inline Identity of_nds(const std::filesystem::path &path, int language) {
    Identity id;
    std::ifstream f(path, std::ios::binary);
    uint32_t at = 0;
    std::vector<uint8_t> b(0x840);
    if (!f.seekg(0x68).read(reinterpret_cast<char *>(&at), 4) || !at || !f.seekg(at) ||
        !f.read(reinterpret_cast<char *>(b.data()), std::streamsize(b.size())))
        return id;
    uint16_t text[0x80];
    std::memcpy(text, b.data() + 0x240 + (language >= 0 && language < 6 ? language : 1) * 0x100, sizeof text);
    size_t n = 0, last = 0, lines = 1;
    for (; n < 0x80 && text[n]; n++)
        if (text[n] == '\n') last = n, lines++;
    id.name = utf8_of(text, lines > 1 ? last : n);
    id.rgba.assign(48 * 48 * 4, 0xF0);
    for (size_t i = 3; i < id.rgba.size(); i += 4) id.rgba[i] = 255;
    for (int i = 0; i < 32 * 32; i++) {
        const int tile = i / 64, x = i % 8 + tile % 4 * 8, y = i / 8 % 8 + tile / 4 * 8;
        const int c = b[0x20 + i / 2] >> (i & 1 ? 4 : 0) & 15;
        if (!c) continue;
        const uint16_t p = uint16_t(b[0x220 + c * 2] | b[0x221 + c * 2] << 8);
        uint8_t *o = &id.rgba[((y + 8) * 48 + x + 8) * 4];
        for (int k = 0; k < 3; k++) o[k] = uint8_t((p >> (5 * k) & 31) * 255 / 31);
    }
    return id;
}

} // namespace title_identity
