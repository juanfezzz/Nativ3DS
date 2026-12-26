// Installs a .cia (or a loose NCCH: an installed title's .app, a .cxi) in the HOME Menu's NAND,
// <dist>/nand/title/<title id>/, decrypted, with no Python: what tools/install_cia.py does, the same
// files (content.cxi, manual.cfa, dlp_child.cfa, ncch.bin, icon.bin, banner.bin, title.json), and an
// update (0004000e...) as update.cxi + update.json in its game's folder.
//
// Decryption with the user's own keys (aes_keys.h: aes_keys.txt; seeds from seeddb.bin next to it):
// - CIA (3dbrew "CIA", "Ticket"): the title key, AES-CBC with keyslot 0x3D (KeyY = common key of the
//   ticket's index; IV = title id + zeros); each encrypted content AES-CBC with it (IV = the content
//   index, big-endian, + zeros)
// - NCCH (3dbrew "NCCH"): NormalKey = scrambler(KeyX, KeyY = the signature's first 16 bytes); slot 0x2C
//   for the ExHeader and the ExeFS but .code; .code and the RomFS the secondary slot (0x25, 0x18, 0x1B);
//   with a seed, KeyY = SHA-256(KeyY + seed)[:16]. AES-CTR: versions 0/2, partition id reversed +
//   section (1 ExHeader, 2 ExeFS, 3 RomFS); version 1, the partition id + the byte offset
// Contents are processed in pieces (games of several GB), in place.
#pragma once

#include "aes_keys.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cia_installer {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Key = aes_keys::Key;

struct Result {
    bool ok = false;
    std::string title_id, name, message; // message: what failed, or what was installed
};

constexpr size_t PIECE = 16u << 20;

inline uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
inline uint64_t be64(const uint8_t *p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
inline uint16_t be16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }
inline uint32_t le32(const uint8_t *p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline uint64_t le64(const uint8_t *p) { uint64_t v; std::memcpy(&v, p, 8); return v; }
inline uint64_t align(uint64_t n, uint64_t a = 64) { return (n + a - 1) / a * a; }

inline std::string hex64(uint64_t v) {
    char s[17];
    std::snprintf(s, sizeof s, "%016llx", (unsigned long long)v);
    return s;
}

// the keys, looked up without caring about case (aes_keys.txt spells them in several ways)
struct Keys {
    std::map<std::string, Key> values;
    std::map<uint64_t, std::array<uint8_t, 16>> seeds;

    static std::string lower(std::string s) {
        for (char &c : s) c = char(std::tolower(uint8_t(c)));
        return s;
    }
    static Keys load() {
        Keys k;
        for (auto &[name, key] : aes_keys::load()) k.values[lower(name)] = key;
        // seeddb.bin: count, 12 bytes, then (title id, seed, 8 bytes) each
        const std::vector<fs::path> files = places::keys("seeddb.bin", "HOME_SEEDDB");
        for (const fs::path &f : files) {
            std::ifstream in(f, std::ios::binary);
            Bytes d{std::istreambuf_iterator<char>(in), {}};
            if (d.size() < 0x10) continue;
            const uint32_t count = le32(d.data());
            for (uint32_t i = 0; i < count; i++) {
                const size_t at = 0x10 + size_t(i) * 0x20;
                if (at + 0x18 > d.size()) break;
                std::array<uint8_t, 16> seed{};
                std::memcpy(seed.data(), &d[at + 8], 16);
                k.seeds[le64(&d[at])] = seed;
            }
            break;
        }
        return k;
    }
    const Key &get(const std::string &name) const {
        auto it = values.find(lower(name));
        if (it == values.end()) throw std::runtime_error("aes_keys.txt has no " + name);
        return it->second;
    }
    Key normal(int slot, const Key &key_y) const {
        char name[24];
        std::snprintf(name, sizeof name, "slot0x%02XKeyX", slot);
        return aes_keys::scramble(get(name), key_y, get("generatorConstant"));
    }
    bool empty() const { return values.empty(); }
};

inline Bytes sha256(const uint8_t *data, size_t size) {
    Bytes out(32);
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data), ULONG(size), out.data(), 32);
    return out;
}

// AES-128 from Windows (ECB); CTR and CBC are made from it
struct Aes {
    BCRYPT_KEY_HANDLE key = nullptr;
    explicit Aes(const Key &k) {
        if (BCryptGenerateSymmetricKey(BCRYPT_AES_ECB_ALG_HANDLE, &key, nullptr, 0, const_cast<PUCHAR>(k.data()), 16, 0))
            throw std::runtime_error("Windows' AES could not be set up");
    }
    ~Aes() {
        if (key) BCryptDestroyKey(key);
    }
    Aes(const Aes &) = delete;
    Aes &operator=(const Aes &) = delete;

    void ecb(uint8_t *data, size_t size, bool decrypt = false) const {
        ULONG done = 0;
        (decrypt ? BCryptDecrypt : BCryptEncrypt)(key, data, ULONG(size), nullptr, nullptr, 0, data, ULONG(size), &done, 0);
    }
    // data ^= the keystream from counter (big-endian) + block
    void ctr(uint8_t *data, size_t size, std::array<uint8_t, 16> counter, uint64_t block) const {
        auto add = [](std::array<uint8_t, 16> &c, uint64_t n) {
            unsigned carry = 0;
            for (int i = 15; i >= 0; i--) {
                const unsigned sum = c[size_t(i)] + unsigned(n & 0xFF) + carry;
                c[size_t(i)] = uint8_t(sum), carry = sum >> 8, n >>= 8;
            }
        };
        add(counter, block);
        Bytes stream;
        for (size_t at = 0; at < size;) {
            const size_t n = std::min<size_t>(size - at, 1u << 20), blocks = (n + 15) / 16;
            stream.resize(blocks * 16);
            for (size_t i = 0; i < blocks; i++) std::memcpy(&stream[i * 16], counter.data(), 16), add(counter, 1);
            ecb(stream.data(), stream.size());
            for (size_t i = 0; i < n; i++) data[at + i] ^= stream[i];
            at += n;
        }
    }
    // decrypts whole blocks in place; iv becomes the one for what follows
    void cbc_decrypt(uint8_t *data, size_t size, std::array<uint8_t, 16> &iv) const {
        if (!size) return;
        std::array<uint8_t, 16> next;
        std::memcpy(next.data(), data + size - 16, 16);
        Bytes cipher(data, data + size);
        ecb(data, size, true);
        for (size_t i = 0; i < size; i++) data[i] ^= i < 16 ? iv[i] : cipher[i - 16];
        iv = next;
    }
};

// decrypts size bytes at offset of the file in place, keystream from counter + block
inline void ctr_region(std::fstream &f, const Aes &aes, uint64_t offset, uint64_t size, const std::array<uint8_t, 16> &counter) {
    Bytes piece;
    for (uint64_t done = 0; done < size;) {
        const size_t n = size_t(std::min<uint64_t>(PIECE, size - done));
        piece.resize(n);
        f.seekg(std::streamoff(offset + done));
        f.read(reinterpret_cast<char *>(piece.data()), std::streamsize(n));
        aes.ctr(piece.data(), n, counter, done / 16);
        f.seekp(std::streamoff(offset + done));
        f.write(reinterpret_cast<const char *>(piece.data()), std::streamsize(n));
        done += n;
    }
}

// decrypts in place the NCCH of the file (opened in and out); false if it wasn't encrypted
inline bool decrypt_ncch(std::fstream &f, const Keys &keys) {
    uint8_t h[0x200];
    f.seekg(0);
    if (!f.read(reinterpret_cast<char *>(h), sizeof h) || std::memcmp(h + 0x100, "NCCH", 4) != 0)
        throw std::runtime_error("not an NCCH");
    const uint8_t *flags = h + 0x188;
    if (flags[7] & 0x04) return false; // NoCrypto
    if (keys.empty()) throw std::runtime_error("the NCCH is encrypted: aes_keys.txt is needed");
    if (flags[7] & 0x01) throw std::runtime_error("fixed-key NCCH (development titles) not handled");
    int secondary_slot;
    switch (flags[3]) {
    case 0x00: secondary_slot = 0x2C; break;
    case 0x01: secondary_slot = 0x25; break;
    case 0x0A: secondary_slot = 0x18; break;
    case 0x0B: secondary_slot = 0x1B; break;
    default: throw std::runtime_error("unknown NCCH crypto method");
    }
    Key key_y{}, secondary_y{};
    std::memcpy(key_y.data(), h, 16);
    secondary_y = key_y;
    if (flags[7] & 0x20) { // seed
        const uint64_t program = le64(h + 0x118);
        auto s = keys.seeds.find(program);
        if (s == keys.seeds.end()) throw std::runtime_error("no seed for " + hex64(program) + " in seeddb.bin");
        Bytes check(s->second.begin(), s->second.end());
        check.insert(check.end(), h + 0x118, h + 0x120);
        if (std::memcmp(sha256(check.data(), check.size()).data(), h + 0x114, 4) != 0)
            throw std::runtime_error("the seed for " + hex64(program) + " does not match");
        Bytes both(key_y.begin(), key_y.end());
        both.insert(both.end(), s->second.begin(), s->second.end());
        std::memcpy(secondary_y.data(), sha256(both.data(), both.size()).data(), 16);
    }
    const Aes primary(keys.normal(0x2C, key_y)), secondary(keys.normal(secondary_slot, secondary_y));
    const uint16_t version = uint16_t(h[0x112] | h[0x113] << 8);
    auto counter = [&](uint8_t section, uint64_t offset) {
        std::array<uint8_t, 16> c{};
        if (version == 1) {
            std::memcpy(c.data(), h + 0x108, 8);
            for (int i = 0; i < 8; i++) c[size_t(8 + i)] = uint8_t(offset >> (8 * (7 - i)));
        } else {
            for (int i = 0; i < 8; i++) c[size_t(i)] = h[0x108 + 7 - i];
            c[8] = section;
        }
        return c;
    };
    if (le32(h + 0x180)) ctr_region(f, primary, 0x200, 0x800, counter(1, 0x200)); // ExHeader + access descriptor
    const uint64_t exefs_off = uint64_t(le32(h + 0x1A0)) * 0x200, exefs_size = uint64_t(le32(h + 0x1A4)) * 0x200;
    if (exefs_size) {
        Bytes original(static_cast<size_t>(exefs_size));
        f.seekg(std::streamoff(exefs_off));
        f.read(reinterpret_cast<char *>(original.data()), std::streamsize(exefs_size));
        Bytes plain = original;
        const auto base = counter(2, exefs_off);
        primary.ctr(plain.data(), plain.size(), base, 0);
        if (secondary_slot != 0x2C || (flags[7] & 0x20))
            for (int i = 0; i < 10; i++) {
                const uint8_t *e = &plain[size_t(i) * 16];
                const uint32_t off = le32(e + 8), size = le32(e + 12);
                if (std::strncmp(reinterpret_cast<const char *>(e), ".code", 8) != 0 || !size) continue;
                const size_t start = 0x200 + off; // the keystream goes on from the ExeFS's start
                if (start + size > plain.size()) throw std::runtime_error("the ExeFS's .code is out of bounds");
                std::memcpy(&plain[start], &original[start], size);
                // the keystream must start at a block; .code starts at one (ExeFS files are aligned)
                secondary.ctr(&plain[start], size, base, start / 16);
            }
        f.seekp(std::streamoff(exefs_off));
        f.write(reinterpret_cast<const char *>(plain.data()), std::streamsize(plain.size()));
    }
    const uint64_t romfs_off = uint64_t(le32(h + 0x1B0)) * 0x200, romfs_size = uint64_t(le32(h + 0x1B4)) * 0x200;
    if (romfs_size) ctr_region(f, secondary, romfs_off, romfs_size, counter(3, romfs_off));
    const char crypto = 0, flag7 = char((flags[7] & ~0x21) | 0x04);
    f.seekp(0x188 + 3), f.write(&crypto, 1);
    f.seekp(0x188 + 7), f.write(&flag7, 1);
    f.flush();
    return true;
}

inline Key title_key(const Bytes &ticket, const Keys &keys) {
    if (ticket.size() < 4) throw std::runtime_error("the ticket is too short");
    size_t body;
    switch (be32(ticket.data())) {
    case 0x10003: body = 4 + 0x23C; break;
    case 0x10004: body = 4 + 0x13C; break;
    case 0x10005: body = 4 + 0x7C; break;
    default: throw std::runtime_error("unknown ticket signature");
    }
    if (ticket.size() < body + 0xB2) throw std::runtime_error("the ticket is too short");
    Key encrypted{};
    std::memcpy(encrypted.data(), &ticket[body + 0x7F], 16);
    std::array<uint8_t, 16> iv{};
    std::memcpy(iv.data(), &ticket[body + 0x9C], 8);
    const Aes aes(keys.normal(0x3D, keys.get("common" + std::to_string(ticket[body + 0xB1]))));
    aes.cbc_decrypt(encrypted.data(), 16, iv);
    return encrypted;
}

struct Content {
    uint32_t id;
    uint16_t index;
    bool encrypted;
    uint64_t size, offset;
    uint16_t type = 0;
    bool here = true;
};

inline Bytes exefs_file(const fs::path &ncch, const char *name) {
    std::ifstream f(ncch, std::ios::binary);
    uint8_t h[0x200], table[0x200];
    if (!f.read(reinterpret_cast<char *>(h), sizeof h)) return {};
    const uint64_t exefs = uint64_t(le32(h + 0x1A0)) * 0x200;
    if (!exefs) return {};
    f.seekg(std::streamoff(exefs));
    if (!f.read(reinterpret_cast<char *>(table), sizeof table)) return {};
    for (int i = 0; i < 10; i++) {
        const uint8_t *e = table + i * 16;
        if (std::strncmp(reinterpret_cast<const char *>(e), name, 8) != 0 || !le32(e + 12)) continue;
        Bytes out(le32(e + 12));
        f.seekg(std::streamoff(exefs + 0x200 + le32(e + 8)));
        f.read(reinterpret_cast<char *>(out.data()), std::streamsize(out.size()));
        return out;
    }
    return {};
}

// content c of the CIA into `to`, decrypted with the title key, then its NCCH
inline void install_content(std::ifstream &cia, const Content &c, const std::optional<Key> &key, const fs::path &to, const Keys &keys) {
    {
        std::ofstream out(to, std::ios::binary | std::ios::trunc);
        std::optional<Aes> aes;
        if (c.encrypted) {
            if (!key) throw std::runtime_error("encrypted CIA: aes_keys.txt is needed");
            aes.emplace(*key);
        }
        std::array<uint8_t, 16> iv{};
        iv[0] = uint8_t(c.index >> 8), iv[1] = uint8_t(c.index);
        cia.seekg(std::streamoff(c.offset));
        Bytes piece;
        for (uint64_t left = c.size; left;) {
            const size_t n = size_t(std::min<uint64_t>(PIECE, left));
            piece.resize(n);
            if (!cia.read(reinterpret_cast<char *>(piece.data()), std::streamsize(n)))
                throw std::runtime_error("the CIA is shorter than its TMD says");
            if (aes) aes->cbc_decrypt(piece.data(), n & ~size_t(15), iv);
            out.write(reinterpret_cast<const char *>(piece.data()), std::streamsize(n));
            left -= n;
        }
    }
    std::fstream n(to, std::ios::binary | std::ios::in | std::ios::out);
    char magic[4] = {};
    n.seekg(0x100), n.read(magic, 4);
    if (std::memcmp(magic, "NCCH", 4) != 0)
        throw std::runtime_error("content " + std::to_string(c.index) + ": not an NCCH (wrong key?)");
    decrypt_ncch(n, keys);
}

inline std::string utf8_path(const fs::path &p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

inline std::string json_escape(const std::string &s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (uint8_t(c) < 0x20) continue;
        out += c;
    }
    return out;
}

inline std::string utf8_of(const std::u16string &s) {
    std::string out;
    for (char16_t c : s) {
        if (c < 0x80) out += char(c);
        else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
        else out += char(0xE0 | c >> 12), out += char(0x80 | ((c >> 6) & 0x3F)), out += char(0x80 | (c & 0x3F));
    }
    return out;
}

// the program's files next to it, title.json, the update kept, and the folder in its place
inline Result finish(const fs::path &source, const fs::path &partial, const fs::path &target, const std::string &tid,
                     uint16_t version, const std::vector<std::string> &done) {
    const fs::path program = partial / "content.cxi";
    if (!fs::is_regular_file(program)) throw std::runtime_error("the CIA has no content 0");
    uint8_t h[0x200];
    {
        std::ifstream n(program, std::ios::binary);
        n.read(reinterpret_cast<char *>(h), sizeof h);
    }
    std::ofstream(partial / "ncch.bin", std::ios::binary).write(reinterpret_cast<const char *>(h), sizeof h);
    const Bytes icon = exefs_file(program, "icon"), banner = exefs_file(program, "banner");
    if (!icon.empty()) std::ofstream(partial / "icon.bin", std::ios::binary).write(reinterpret_cast<const char *>(icon.data()), std::streamsize(icon.size()));
    if (!banner.empty()) std::ofstream(partial / "banner.bin", std::ios::binary).write(reinterpret_cast<const char *>(banner.data()), std::streamsize(banner.size()));
    std::string name;
    if (icon.size() >= 0x36C0) { // the English short name
        std::u16string n;
        for (size_t i = 0; i < 0x40; i++) {
            const char16_t c = char16_t(icon[0x208 + i * 2] | icon[0x209 + i * 2] << 8);
            if (!c) break;
            n += c;
        }
        name = utf8_of(n);
    }
    std::string product(reinterpret_cast<const char *>(h + 0x150), strnlen(reinterpret_cast<const char *>(h + 0x150), 0x10));
    {
        std::ofstream j(partial / "title.json");
        j << "{\n  \"title_id\": \"" << tid << "\",\n  \"version\": " << version << ",\n  \"name\": \"" << json_escape(name)
          << "\",\n  \"source\": \"" << json_escape(utf8_path(source)) << "\",\n  \"files\": [";
        for (size_t i = 0; i < done.size(); i++) j << (i ? ", " : "") << "\"" << done[i] << "\"";
        j << "],\n  \"product_code\": \"" << json_escape(product) << "\"\n}\n";
    }
    std::error_code ec;
    for (const char *kept : {"update.cxi", "update.json", "native-update"}) // its update stays
        if (fs::is_regular_file(target / kept)) fs::copy_file(target / kept, partial / kept, fs::copy_options::overwrite_existing, ec);
    fs::remove_all(target, ec);
    fs::rename(partial, target);
    Result r;
    r.ok = true, r.title_id = tid, r.name = name.empty() ? product : name;
    r.message = tid + " " + r.name + ": installed";
    return r;
}

// does the ticket's content index give content `index`? (3dbrew "Ticket": the rights, 0x84 bytes per 1024 contents)
inline bool has_right(const Bytes &ticket, uint16_t index) {
    const size_t body = be32(ticket.data()) == 0x10003 ? 4 + 0x23C : be32(ticket.data()) == 0x10004 ? 4 + 0x13C : 4 + 0x7C;
    const size_t at = body + 0x164;
    if (ticket.size() < at + 0x14) return false;
    const uint32_t headers = be32(&ticket[at + 8]), count = be16(&ticket[at + 12]), size = be16(&ticket[at + 14]);
    for (uint32_t i = 0; i < count && at + headers + size_t(i + 1) * size <= ticket.size() && size >= 0x14; i++) {
        const uint8_t *h = &ticket[at + headers + size_t(i) * size];
        if (be16(h + 0x10) != 3) continue; // content rights
        for (uint32_t k = 0; k < be32(h + 4); k++) {
            const size_t field = at + be32(h) + size_t(k) * be32(h + 8);
            if (field + 0x84 > ticket.size()) return false;
            const uint16_t first = be16(&ticket[field + 2]);
            if (index < first || index >= first + 1024) continue;
            const uint16_t bit = uint16_t(index - first);
            return ticket[field + 4 + bit / 8u] >> (bit % 8) & 1;
        }
    }
    return false;
}

// downloadable content: every content as <index>.cfa, and contents.txt (dlc.h)
inline Result install_dlc(std::ifstream &cia, const fs::path &cia_path, const fs::path &dist, uint64_t title_id, uint16_t version,
                          const Bytes &ticket, const std::vector<Content> &contents, const uint8_t *, const std::optional<Key> &key,
                          const Keys &keys) {
    const std::string tid = hex64(title_id);
    const fs::path target = dist / "nand" / "title" / tid, partial = target.parent_path() / (tid + ".partial");
    std::error_code ec;
    fs::remove_all(partial, ec);
    fs::create_directories(partial);
    std::ostringstream list;
    const size_t body = be32(ticket.data()) == 0x10003 ? 4 + 0x23C : be32(ticket.data()) == 0x10004 ? 4 + 0x13C : 4 + 0x7C;
    list << "version " << version << " ticket " << std::hex << be64(&ticket[body + 0x90]) << std::dec << "\n";
    size_t here = 0, owned = 0;
    for (const Content &c : contents) {
        const bool right = has_right(ticket, c.index);
        if (c.here) install_content(cia, c, key, partial / (std::to_string(c.index) + ".cfa"), keys), here++;
        owned += right;
        list << c.index << " " << std::hex << c.id << " " << c.type << std::dec << " " << c.size << " " << c.here << " " << right << "\n";
    }
    std::ofstream(partial / "contents.txt", std::ios::binary) << list.str();
    fs::remove_all(target, ec);
    fs::rename(partial, target);
    Result r;
    r.ok = true, r.title_id = tid, r.name = "DLC v" + std::to_string(version);
    r.message = tid + " " + r.name + ": installed, " + std::to_string(here) + " of " + std::to_string(contents.size()) +
                " contents, the ticket has the right to " + std::to_string(owned) + " (" + utf8_path(cia_path.filename()) + ")";
    return r;
}

inline Result install(const fs::path &cia_path, const fs::path &dist) {
    try {
        const Keys keys = Keys::load();
        std::ifstream cia(cia_path, std::ios::binary);
        if (!cia) throw std::runtime_error("it can't be opened");
        uint8_t head[0x200] = {};
        cia.read(reinterpret_cast<char *>(head), sizeof head);
        cia.clear();
        if (std::memcmp(head + 0x100, "NCCH", 4) == 0) { // a loose NCCH: content 0
            const std::string tid = hex64(le64(head + 0x118));
            const fs::path target = dist / "nand" / "title" / tid, partial = target.parent_path() / (tid + ".partial");
            std::error_code ec;
            fs::remove_all(partial, ec);
            fs::create_directories(partial);
            fs::copy_file(cia_path, partial / "content.cxi", fs::copy_options::overwrite_existing);
            std::fstream n(partial / "content.cxi", std::ios::binary | std::ios::in | std::ios::out);
            decrypt_ncch(n, keys);
            n.close();
            return finish(cia_path, partial, target, tid, 0, {"content.cxi"});
        }
        // the CIA: header, certificates, ticket, TMD, contents (each part 64-byte aligned)
        const uint32_t header_size = le32(head), certs = le32(head + 8), ticket_size = le32(head + 0xC), tmd_size = le32(head + 0x10);
        const uint64_t at_ticket = align(header_size) + align(certs), at_tmd = at_ticket + align(ticket_size);
        uint64_t offset = at_tmd + align(tmd_size);
        Bytes ticket(ticket_size), tmd(tmd_size);
        cia.seekg(std::streamoff(at_ticket)), cia.read(reinterpret_cast<char *>(ticket.data()), ticket_size);
        cia.seekg(std::streamoff(at_tmd)), cia.read(reinterpret_cast<char *>(tmd.data()), tmd_size);
        if (!cia || tmd.size() < 4) throw std::runtime_error("not a CIA");
        size_t body;
        switch (be32(tmd.data())) {
        case 0x10003: body = 0x240; break;
        case 0x10004: body = 0x140; break;
        case 0x10005: body = 0x80; break;
        default: throw std::runtime_error("unknown TMD signature");
        }
        if (tmd.size() < body + 0xC4 + 64 * 0x24) throw std::runtime_error("the TMD is too short");
        const uint64_t title_id = be64(&tmd[body + 0x4C]);
        const uint16_t version = be16(&tmd[body + 0x9C]), count = be16(&tmd[body + 0x9E]);
        const size_t chunks = body + 0xC4 + 64 * 0x24;
        Bytes bits(0x2000);
        cia.seekg(0x20), cia.read(reinterpret_cast<char *>(bits.data()), std::streamsize(bits.size()));
        auto in_cia = [&](uint16_t index) { return bool(bits[index / 8u] >> (7 - index % 8u) & 1); };
        std::vector<Content> contents;
        for (uint16_t i = 0; i < count && chunks + (i + 1) * 0x30u <= tmd.size(); i++) {
            const uint8_t *c = &tmd[chunks + i * 0x30u];
            contents.push_back({be32(c), be16(c + 4), bool(be16(c + 6) & 1), be64(c + 8), offset, be16(c + 6)});
            Content &added = contents.back();
            added.here = in_cia(added.index); // a CIA may leave optional contents out (the header's bits)
            if (added.here) offset += align(be64(c + 8), 16);
        }
        std::optional<Key> key;
        if (std::any_of(contents.begin(), contents.end(), [](const Content &c) { return c.encrypted; })) {
            if (keys.empty()) throw std::runtime_error("encrypted CIA: aes_keys.txt is needed");
            key = title_key(ticket, keys);
        }
        if (((title_id >> 32) & 0xFFFF) == 0x000E) { // an update: next to its game
            // (of a game; or of a built-in application, 00040010..., when there is one and no such game: its
            // update waits in nand/title/<application>, for the application stays in system-apps)
            const uint64_t of_game = title_id & ~(0xFFull << 32), built_in = of_game | (0x10ull << 32);
            const bool of_system = !fs::is_regular_file(dist / "nand" / "title" / hex64(of_game) / "content.cxi") &&
                                   fs::is_regular_file(dist / "system-apps" / hex64(built_in) / "ncch.bin");
            const std::string game = hex64(of_system ? built_in : of_game);
            const fs::path folder = dist / "nand" / "title" / game;
            fs::create_directories(folder);
            auto program = std::find_if(contents.begin(), contents.end(), [](const Content &c) { return c.index == 0; });
            if (program == contents.end()) throw std::runtime_error("the update has no content 0");
            const fs::path partial = folder / "update.cxi.partial";
            install_content(cia, *program, key, partial, keys);
            std::error_code ec;
            fs::remove(dist / "system-apps" / game / "native-update", ec);
            fs::remove(folder / "native-update", ec), fs::remove(folder / "update.cxi", ec);
            fs::rename(partial, folder / "update.cxi");
            fs::remove(dist / "titles" / (game + ".dll"), ec); // rebuilt from the update's code
            const bool stale = bool(ec) && fs::exists(dist / "titles" / (game + ".dll"));
            std::ofstream(folder / "update.json") << "{\n  \"title_id\": \"" << hex64(title_id) << "\",\n  \"game\": \"" << game
                                                  << "\",\n  \"version\": " << version << ",\n  \"source\": \""
                                                  << json_escape(utf8_path(cia_path)) << "\"\n}\n";
            Result r;
            r.ok = true, r.title_id = game, r.name = "update v" + std::to_string(version);
            r.message = game + " " + r.name + ": installed" + (stale ? " (its module is in use: rebuild it once the game is closed)" : "") +
                        (of_system || fs::is_regular_file(folder / "content.cxi") ? "" : ": its game is not installed yet");
            return r;
        }
        if (uint32_t(title_id >> 32) == 0x0004008C) // downloadable content
            return install_dlc(cia, cia_path, dist, title_id, version, ticket, contents, head, key, keys);
        const std::string tid = hex64(title_id);
        const fs::path target = dist / "nand" / "title" / tid, partial = target.parent_path() / (tid + ".partial");
        std::error_code ec;
        fs::remove_all(partial, ec);
        fs::create_directories(partial);
        std::vector<std::string> done;
        for (const Content &c : contents) {
            const char *name = c.index == 0 ? "content.cxi" : c.index == 1 ? "manual.cfa" : c.index == 2 ? "dlp_child.cfa" : nullptr;
            if (!name || !c.here) continue; // anything else: not used here
            install_content(cia, c, key, partial / name, keys);
            done.push_back(name);
        }
        return finish(cia_path, partial, target, tid, version, done);
    } catch (const std::exception &e) {
        Result r;
        r.message = utf8_path(cia_path.filename()) + ": " + e.what();
        return r;
    }
}

} // namespace cia_installer
