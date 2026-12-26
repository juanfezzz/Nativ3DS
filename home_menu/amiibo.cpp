// amiibo dumps: see amiibo.h.
//
// The protected part, in the "internal" order (the tag's pages rearranged, 0x208 bytes):
//   0x000 ← tag 0x008 (8)    0x008 ← tag 0x080 (0x20, the data signature)
//   0x028 ← tag 0x010 (0x24) 0x04C ← tag 0x0A0 (0x168)
//   0x1B4 ← tag 0x034 (0x20, the tag signature)  0x1D4 ← tag 0x000 (8, UID)  0x1DC ← tag 0x054 (0x2C)
// Two keys come from each tag: "unfixed infos" (data) and "locked secret" (tag). For each, a seed:
// its type string, the first 16 - n bytes of the base seed, its n magic bytes, the UID twice, and the
// 32-byte salt XOR a pad (the pad: keyslot 0x39 with nfcKeyY, AES-CTR from nfcIv over zeros); the base
// seed is the write counter (internal 0x29, 2 bytes), 14 zeros, the UID twice and the salt (0x1E8).
// HMAC-SHA256 with the key's HMAC key over (u16 counter, big-endian) + seed, counters 0 and 1, gives
// 48 bytes: AES key, AES IV (CTR) and HMAC key. The data key encrypts internal 0x02C-0x1B4; the tag
// HMAC covers internal 0x1D4-0x208 (stored at 0x1B4); the data HMAC covers 0x029-0x208 (at 0x008).
#include "amiibo.h"

#include "aes_keys.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>

#include <SDL3/SDL.h>

#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <random>

#ifdef _WIN32
#pragma comment(lib, "bcrypt.lib")
#endif

namespace amiibo {
namespace {

using Bytes = std::vector<uint8_t>;

struct MasterKey {
    Bytes hmac, type, magic; // HMAC key (16), type string (14, with its zero), magic bytes (14 or 16)
};

struct Keys {
    MasterKey data, tag;
    std::array<uint8_t, 32> pad{};
    bool ready = false;
    std::string why;
};

// the NFC entries of aes_keys.txt, at any length (aes_keys::load only keeps 16-byte keys)
std::map<std::string, Bytes> raw_entries() {
    namespace fs = std::filesystem;
    const std::vector<fs::path> files = places::keys("aes_keys.txt", "HOME_AES_KEYS");
    std::map<std::string, Bytes> out;
    for (const auto &f : files) {
        std::ifstream in(f);
        for (std::string line; std::getline(in, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            const size_t eq = line.find('=');
            if (eq == std::string::npos || line.compare(0, 3, "nfc") != 0) continue;
            Bytes v;
            const std::string hex = line.substr(eq + 1);
            bool ok = hex.size() % 2 == 0;
            for (size_t i = 0; ok && i + 1 < hex.size(); i += 2) {
                auto d = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
                const int hi = d(hex[i]), lo = d(hex[i + 1]);
                if (hi < 0 || lo < 0) ok = false;
                else v.push_back(uint8_t(hi << 4 | lo));
            }
            if (ok) out[line.substr(0, eq)] = v;
        }
        if (!out.empty()) break;
    }
    return out;
}

void aes_ecb(const uint8_t key[16], const uint8_t *in, uint8_t *out, size_t blocks) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE k = nullptr;
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0);
    BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
    BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, (PUCHAR)key, 16, 0);
    ULONG done = 0;
    BCryptEncrypt(k, (PUCHAR)in, ULONG(blocks * 16), nullptr, nullptr, 0, out, ULONG(blocks * 16), &done, 0);
    BCryptDestroyKey(k);
    BCryptCloseAlgorithmProvider(alg, 0);
}

// AES-128-CTR, the counter a 128-bit big-endian number
void aes_ctr(const uint8_t key[16], const uint8_t iv[16], uint8_t *data, size_t size) {
    const size_t blocks = (size + 15) / 16;
    std::vector<uint8_t> counters(blocks * 16), stream(blocks * 16);
    uint8_t c[16];
    std::memcpy(c, iv, 16);
    for (size_t b = 0; b < blocks; b++) {
        std::memcpy(&counters[b * 16], c, 16);
        for (int i = 15; i >= 0 && ++c[i] == 0; i--) {
        }
    }
    aes_ecb(key, counters.data(), stream.data(), blocks);
    for (size_t i = 0; i < size; i++) data[i] ^= stream[i];
}

void hmac_sha256(const Bytes &key, const uint8_t *data, size_t size, uint8_t out[32]) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    BCryptCreateHash(alg, &h, nullptr, 0, (PUCHAR)key.data(), ULONG(key.size()), 0);
    BCryptHashData(h, (PUCHAR)data, ULONG(size), 0);
    BCryptFinishHash(h, out, 32, 0);
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
}

const Keys &keys() {
    static std::once_flag once;
    static Keys k;
    std::call_once(once, [] {
        const auto e = raw_entries();
        auto get = [&](const char *name) -> const Bytes * {
            const auto it = e.find(name);
            return it == e.end() ? nullptr : &it->second;
        };
        MasterKey secrets[2];
        for (int i = 0; i < 2; i++) {
            const std::string n = "nfcSecret" + std::to_string(i);
            const Bytes *phrase = get((n + "Phrase").c_str()), *seed = get((n + "Seed").c_str()), *hmac = get((n + "HmacKey").c_str());
            if (!phrase || !seed || !hmac) {
                k.why = "aes_keys.txt lacks " + n + "Phrase, Seed or HmacKey";
                return;
            }
            secrets[i] = {*hmac, *phrase, *seed};
        }
        // "unfixed infos" has 14 magic bytes, "locked secret" 16
        const bool first_is_data = secrets[0].magic.size() <= secrets[1].magic.size();
        k.data = secrets[first_is_data ? 0 : 1];
        k.tag = secrets[first_is_data ? 1 : 0];
        const Bytes *key_y = get("nfcKeyY"), *iv = get("nfcIv");
        const auto all = aes_keys::load();
        const auto x = all.find("slot0x39KeyX"), c = all.find("generatorConstant");
        if (!key_y || key_y->size() != 16 || !iv || iv->size() != 16 || x == all.end() || c == all.end()) {
            k.why = "aes_keys.txt lacks nfcKeyY, nfcIv, slot0x39KeyX or generatorConstant";
            return;
        }
        aes_keys::Key y{};
        std::memcpy(y.data(), key_y->data(), 16);
        const aes_keys::Key normal = aes_keys::scramble(x->second, y, c->second);
        k.pad.fill(0);
        aes_ctr(normal.data(), iv->data(), k.pad.data(), k.pad.size());
        k.ready = k.data.hmac.size() == 16 && k.tag.hmac.size() == 16 && k.data.magic.size() <= 16 && k.tag.magic.size() <= 16;
        if (!k.ready) k.why = "aes_keys.txt's NFC keys have unexpected sizes";
    });
    return k;
}

using Internal = std::array<uint8_t, SIGNED_SIZE>;

struct Span {
    size_t internal, tag, size;
};
constexpr Span MAP[] = {{0x000, 0x008, 0x008}, {0x008, 0x080, 0x020}, {0x028, 0x010, 0x024}, {0x04C, 0x0A0, 0x168},
                        {0x1B4, 0x034, 0x020}, {0x1D4, 0x000, 0x008}, {0x1DC, 0x054, 0x02C}};

Internal to_internal(const Tag &t) {
    Internal in{};
    for (const Span &s : MAP) std::memcpy(&in[s.internal], &t[s.tag], s.size);
    return in;
}

void to_tag(const Internal &in, Tag &t) {
    for (const Span &s : MAP) std::memcpy(&t[s.tag], &in[s.internal], s.size);
}

struct Derived {
    uint8_t aes[16], iv[16];
    Bytes hmac;
};

Derived derive(const MasterKey &m, const std::array<uint8_t, 32> &pad, const Internal &in) {
    uint8_t base[64] = {};
    std::memcpy(base, &in[0x029], 2);
    std::memcpy(base + 0x10, &in[0x1D4], 8);
    std::memcpy(base + 0x18, &in[0x1D4], 8);
    std::memcpy(base + 0x20, &in[0x1E8], 0x20);
    Bytes seed(2); // room for the counter
    seed.insert(seed.end(), m.type.begin(), m.type.end());
    seed.insert(seed.end(), base, base + (16 - m.magic.size()));
    seed.insert(seed.end(), m.magic.begin(), m.magic.end());
    seed.insert(seed.end(), base + 0x10, base + 0x20);
    for (int i = 0; i < 32; i++) seed.push_back(uint8_t(base[0x20 + i] ^ pad[size_t(i)]));
    uint8_t out[64];
    for (int i = 0; i < 2; i++) {
        seed[0] = 0, seed[1] = uint8_t(i);
        hmac_sha256(m.hmac, seed.data(), seed.size(), out + 32 * i);
    }
    Derived d;
    std::memcpy(d.aes, out, 16);
    std::memcpy(d.iv, out + 16, 16);
    d.hmac.assign(out + 32, out + 48);
    return d;
}

std::filesystem::path base_directory() {
    const char *base = SDL_GetBasePath();
    std::string dir = base ? base : ".";
    while (dir.size() > 1 && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    return std::filesystem::u8path(dir);
}

} // namespace

bool keys_ready(std::string *why) {
    const Keys &k = keys();
    if (!k.ready && why) *why = k.why;
    return k.ready;
}

bool load(const std::filesystem::path &file, Tag &plain, std::string &why) {
    const Keys &k = keys();
    if (!k.ready) return why = k.why, false;
    std::ifstream in(file, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() < SIGNED_SIZE) return why = "not an amiibo dump (" + std::to_string(data.size()) + " bytes)", false;
    plain.fill(0);
    std::memcpy(plain.data(), data.data(), std::min(data.size(), TAG_SIZE));
    Internal i = to_internal(plain);
    const Derived dk = derive(k.data, k.pad, i), tk = derive(k.tag, k.pad, i);
    aes_ctr(dk.aes, dk.iv, &i[0x02C], 0x188);
    uint8_t tag_mac[32], data_mac[32];
    hmac_sha256(tk.hmac, &i[0x1D4], 0x34, tag_mac);
    hmac_sha256(dk.hmac, &i[0x029], 0x1DF, data_mac);
    if (std::memcmp(tag_mac, &i[0x1B4], 32) != 0) return why = "its tag signature doesn't match (another console's keys, or not an amiibo)", false;
    if (std::memcmp(data_mac, &i[0x008], 32) != 0) return why = "its data signature doesn't match (damaged?)", false;
    to_tag(i, plain);
    return true;
}

bool save(const std::filesystem::path &file, const Tag &plain, std::string &why) {
    const Keys &k = keys();
    if (!k.ready) return why = k.why, false;
    Internal i = to_internal(plain);
    const Derived dk = derive(k.data, k.pad, i), tk = derive(k.tag, k.pad, i);
    hmac_sha256(tk.hmac, &i[0x1D4], 0x34, &i[0x1B4]);
    hmac_sha256(dk.hmac, &i[0x029], 0x1DF, &i[0x008]);
    aes_ctr(dk.aes, dk.iv, &i[0x02C], 0x188);
    Tag out = plain;
    to_tag(i, out);
    size_t size = TAG_SIZE;
    {
        std::error_code ec;
        const auto old = std::filesystem::file_size(file, ec);
        if (!ec && old >= SIGNED_SIZE) size = size_t(old);
    }
    std::vector<uint8_t> bytes(out.begin(), out.end());
    bytes.resize(size, 0);
    std::filesystem::create_directories(file.parent_path());
    auto tmp = file;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
        if (!f) return why = "could not write " + utf8(tmp), false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, file, ec);
    if (ec) return why = "could not replace " + utf8(file) + ": " + ec.message(), false;
    return true;
}

Tag blank(uint64_t amiibo_id) {
    Tag t{};
    std::random_device rd;
    uint8_t u[7];
    u[0] = 0x04; // NXP
    for (int i = 1; i < 7; i++) u[i] = uint8_t(rd());
    t[0] = u[0], t[1] = u[1], t[2] = u[2], t[3] = uint8_t(0x88 ^ u[0] ^ u[1] ^ u[2]);
    t[4] = u[3], t[5] = u[4], t[6] = u[5], t[7] = u[6];
    t[8] = uint8_t(u[3] ^ u[4] ^ u[5] ^ u[6]);
    t[9] = 0x48, t[10] = 0x0F, t[11] = 0xE0;                     // internal, static lock bytes
    t[12] = 0xF1, t[13] = 0x10, t[14] = 0xFF, t[15] = 0xEE;      // capability container
    t[0x10] = 0xA5;                                              // amiibo's magic
    for (int i = 0; i < 8; i++) t[0x54 + i] = uint8_t(amiibo_id >> (56 - 8 * i));
    for (int i = 0; i < 0x20; i++) t[0x60 + i] = uint8_t(rd());  // key generation salt
    t[0x208] = 0x01, t[0x209] = 0x00, t[0x20A] = 0x0F, t[0x20B] = 0xBD; // dynamic lock bytes
    t[0x20C] = 0x00, t[0x20D] = 0x00, t[0x20E] = 0x00, t[0x20F] = 0x04; // CFG0
    t[0x210] = 0x5F, t[0x211] = 0x00, t[0x212] = 0x00, t[0x213] = 0x00; // CFG1
    t[0x214] = uint8_t(0xAA ^ u[1] ^ u[3]), t[0x215] = uint8_t(0x55 ^ u[2] ^ u[4]); // password from the UID
    t[0x216] = uint8_t(0xAA ^ u[3] ^ u[5]), t[0x217] = uint8_t(0x55 ^ u[4] ^ u[6]);
    t[0x218] = 0x80, t[0x219] = 0x80;                            // PACK
    return t;
}

uint64_t id(const Tag &t) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | t[0x54 + size_t(i)];
    return v;
}

std::array<uint8_t, 7> uid(const Tag &t) { return {t[0], t[1], t[2], t[4], t[5], t[6], t[7]}; }

std::u16string nickname(const Tag &t) {
    if (!(t[0x14] & 0x10)) return {};
    std::u16string name;
    for (int i = 0; i < 10; i++) {
        const char16_t c = char16_t(t[0x20 + 2 * i] << 8 | t[0x21 + 2 * i]);
        if (!c) break;
        name += c;
    }
    return name;
}

std::filesystem::path folder() {
    if (const char *d = std::getenv("HOME_DATA_DIR"); d && *d) return std::filesystem::u8path(d) / "amiibo";
    return base_directory() / "userdata" / "home-menu" / "amiibo";
}

} // namespace amiibo
