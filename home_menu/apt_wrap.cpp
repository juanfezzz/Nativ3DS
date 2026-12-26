// APT Wrap/Unwrap: see apt_wrap.h. AES-CCM as the console's AES engine does it (nonce of 12 bytes,
// MAC of 16, no associated data, the length rounded up to 16 bytes for the MAC).
#include "apt_wrap.h"
#include "aes_keys.h"

#include "log.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>

namespace apt_wrap {
namespace {

constexpr uint32_t MAC_SIZE = 16, NONCE_SIZE = 12;

const std::optional<aes_keys::Key> &key() {
    static std::once_flag once;
    static std::optional<aes_keys::Key> k;
    std::call_once(once, [] {
        k = aes_keys::normal_key(aes_keys::load(), 0x31);
        if (k) LOG("apt: Wrap/Unwrap with keyslot 0x31");
        else LOG("apt: no key for keyslot 0x31 in aes_keys.txt: Wrap/Unwrap keep the data as it is (another "
                 "window understands it, a real console doesn't)");
    });
    return k;
}

// AES-CCM as the console's AES engine does it: the length in the first MAC block, and the data the
// MAC covers, are rounded up to 16 bytes (zeros after the data). A Mii of 0x58 bytes is MACed as
// 0x60; Windows' CCM (the standard one) gives another MAC. Made from AES-ECB.
struct Ecb {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    explicit Ecb(const aes_keys::Key &k) {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return;
        BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
        if (BCryptGenerateSymmetricKey(alg, &key, nullptr, 0, const_cast<uint8_t *>(k.data()), 16, 0) != 0) key = nullptr;
    }
    ~Ecb() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
    void block(const uint8_t *in, uint8_t *out) const {
        ULONG got = 0;
        uint8_t b[16];
        std::memcpy(b, in, 16);
        BCryptEncrypt(key, b, 16, nullptr, nullptr, 0, out, 16, &got, 0);
    }
};

void counter(const Ecb &aes, const uint8_t (&nonce)[NONCE_SIZE], uint32_t i, uint8_t *out) {
    uint8_t b[16] = {2}; // L - 1: a 3-byte counter after a 12-byte nonce
    std::memcpy(b + 1, nonce, NONCE_SIZE);
    b[13] = uint8_t(i >> 16), b[14] = uint8_t(i >> 8), b[15] = uint8_t(i);
    aes.block(b, out);
}

void ctr(const Ecb &aes, const uint8_t (&nonce)[NONCE_SIZE], std::vector<uint8_t> &data) {
    for (size_t pos = 0; pos < data.size(); pos += 16) {
        uint8_t stream[16];
        counter(aes, nonce, uint32_t(pos / 16 + 1), stream);
        for (size_t k = 0; k < 16 && pos + k < data.size(); k++) data[pos + k] ^= stream[k];
    }
}

void mac(const Ecb &aes, const uint8_t (&nonce)[NONCE_SIZE], const std::vector<uint8_t> &plain, uint8_t *tag) {
    const size_t padded = (plain.size() + 15) & ~size_t(15);
    uint8_t x[16] = {uint8_t((MAC_SIZE - 2) / 2 << 3 | 2)}; // no associated data, a 16-byte MAC, L = 3
    std::memcpy(x + 1, nonce, NONCE_SIZE);
    x[13] = uint8_t(padded >> 16), x[14] = uint8_t(padded >> 8), x[15] = uint8_t(padded);
    aes.block(x, x);
    for (size_t pos = 0; pos < padded; pos += 16) {
        for (size_t k = 0; k < 16; k++) x[k] ^= pos + k < plain.size() ? plain[pos + k] : 0;
        aes.block(x, x);
    }
    uint8_t s0[16];
    counter(aes, nonce, 0, s0);
    for (size_t k = 0; k < MAC_SIZE; k++) tag[k] = x[k] ^ s0[k];
}

// encrypt (the MAC comes out in tag) or decrypt (the MAC is checked against tag)
bool ccm(bool encrypt, const aes_keys::Key &k, const uint8_t (&nonce)[NONCE_SIZE], std::vector<uint8_t> &data,
         uint8_t (&tag)[MAC_SIZE]) {
    const Ecb aes(k);
    if (!aes.key) return false;
    if (encrypt) {
        mac(aes, nonce, data, tag);
        ctr(aes, nonce, data);
        return true;
    }
    ctr(aes, nonce, data);
    uint8_t expected[MAC_SIZE];
    mac(aes, nonce, data, expected);
    return std::memcmp(expected, tag, MAC_SIZE) == 0;
}

} // namespace

bool wrap(const std::vector<uint8_t> &in, uint32_t nonce_offset, uint32_t nonce_size, std::vector<uint8_t> &out) {
    nonce_size = std::min<uint32_t>(nonce_size & ~3u, NONCE_SIZE);
    const uint32_t size = uint32_t(in.size());
    nonce_offset = std::min(nonce_offset, size);
    nonce_size = std::min(nonce_size, size - nonce_offset);
    uint8_t nonce[NONCE_SIZE] = {};
    std::memcpy(nonce, in.data() + nonce_offset, nonce_size);
    // the plain data without the nonce
    std::vector<uint8_t> data(in.begin(), in.begin() + nonce_offset);
    data.insert(data.end(), in.begin() + nonce_offset + nonce_size, in.end());
    uint8_t tag[MAC_SIZE] = {};
    if (const auto &k = key()) ccm(true, *k, nonce, data, tag);
    std::vector<uint8_t> sealed(nonce, nonce + nonce_size);
    sealed.insert(sealed.end(), data.begin(), data.end());
    sealed.insert(sealed.end(), tag, tag + MAC_SIZE);
    std::fill(out.begin(), out.end(), 0);
    std::memcpy(out.data(), sealed.data(), std::min(out.size(), sealed.size()));
    return true;
}

bool unwrap(const std::vector<uint8_t> &in, uint32_t nonce_offset, uint32_t nonce_size, std::vector<uint8_t> &out) {
    nonce_size = std::min<uint32_t>(nonce_size & ~3u, NONCE_SIZE);
    std::fill(out.begin(), out.end(), 0);
    if (in.size() < nonce_size + MAC_SIZE) return false;
    uint8_t nonce[NONCE_SIZE] = {};
    std::memcpy(nonce, in.data(), nonce_size);
    std::vector<uint8_t> data(in.begin() + nonce_size, in.end() - MAC_SIZE);
    uint8_t tag[MAC_SIZE];
    std::memcpy(tag, in.data() + in.size() - MAC_SIZE, MAC_SIZE);
    bool ok = true;
    if (const auto &k = key()) ok = ccm(false, *k, nonce, data, tag);
    else ok = std::all_of(tag, tag + MAC_SIZE, [](uint8_t b) { return b == 0; });
    if (!ok) {
        static int told = 0;
        if (told++ < 5) LOG("apt: Unwrap of %zu bytes: the MAC doesn't match", in.size());
        return false;
    }
    // the nonce back in its place
    nonce_offset = std::min<uint32_t>(nonce_offset, uint32_t(data.size()));
    std::vector<uint8_t> plain(data.begin(), data.begin() + nonce_offset);
    plain.insert(plain.end(), nonce, nonce + nonce_size);
    plain.insert(plain.end(), data.begin() + nonce_offset, data.end());
    std::memcpy(out.data(), plain.data(), std::min(out.size(), plain.size()));
    return true;
}

} // namespace apt_wrap
