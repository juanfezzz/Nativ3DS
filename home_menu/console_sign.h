#pragma once
// The signature a console puts on its requests to the shop's identity server (PS:SignEcdsa/am's
// GetDeviceCert, 3dbrew): ECDSA over sect233r1 and SHA-256. A certificate for the module that asks
// ("AP<title id>", with a key made on the spot) signed with the console's private key (OTP), and the
// message signed with that key. test_console_sign.py checks both with tools/ctcert.py's verifier.
#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace console_sign {

using Number = std::array<uint64_t, 4>; // little endian words

inline bool zero(const Number &a) { return !(a[0] | a[1] | a[2] | a[3]); }
inline bool bit(const Number &a, int i) { return a[i >> 6] >> (i & 63) & 1; }
inline bool less(const Number &a, const Number &b) {
    for (int i = 3; i >= 0; i--)
        if (a[i] != b[i]) return a[i] < b[i];
    return false;
}
inline Number twice(const Number &a) {
    return {a[0] << 1, a[1] << 1 | a[0] >> 63, a[2] << 1 | a[1] >> 63, a[3] << 1 | a[2] >> 63};
}
inline Number exclusive(const Number &a, const Number &b) { return {a[0] ^ b[0], a[1] ^ b[1], a[2] ^ b[2], a[3] ^ b[3]}; }

inline Number from_bytes(const uint8_t *p, size_t n) { // big endian
    Number a{};
    for (size_t i = 0; i < n && i < 32; i++) a[i >> 3] |= uint64_t(p[n - 1 - i]) << (i & 7) * 8;
    return a;
}
inline void to_bytes(const Number &a, uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) p[n - 1 - i] = i < 32 ? uint8_t(a[i >> 3] >> (i & 7) * 8) : 0;
}

// GF(2^233), x^233 + x^74 + 1
inline Number field_multiply(Number a, const Number &b) {
    Number r{};
    for (int i = 0; i < 233; i++) {
        if (bit(b, i)) r = exclusive(r, a);
        a = twice(a);
        if (bit(a, 233)) a[3] ^= uint64_t(1) << (233 - 192), a[1] ^= uint64_t(1) << (74 - 64), a[0] ^= 1;
    }
    return r;
}
inline Number field_inverse(const Number &a) { // a^(2^233 - 2)
    Number r{1, 0, 0, 0}, s = a;
    for (int i = 1; i < 233; i++) s = field_multiply(s, s), r = field_multiply(r, s);
    return r;
}

struct Point {
    Number x{}, y{};
    bool infinite = true;
};
inline Point add(const Point &p, const Point &q) { // y^2 + xy = x^3 + x^2 + b
    if (p.infinite) return q;
    if (q.infinite) return p;
    const Number one{1, 0, 0, 0};
    Point r;
    if (p.x == q.x) {
        if (p.y != q.y || zero(p.x)) return r;
        const Number l = exclusive(p.x, field_multiply(p.y, field_inverse(p.x)));
        r.x = exclusive(exclusive(field_multiply(l, l), l), one);
        r.y = exclusive(field_multiply(p.x, p.x), field_multiply(exclusive(l, one), r.x));
    } else {
        const Number l = field_multiply(exclusive(p.y, q.y), field_inverse(exclusive(p.x, q.x)));
        r.x = exclusive(exclusive(exclusive(field_multiply(l, l), l), exclusive(p.x, q.x)), one);
        r.y = exclusive(exclusive(field_multiply(l, exclusive(p.x, r.x)), r.x), p.y);
    }
    r.infinite = false;
    return r;
}
inline Point multiply(const Number &k, Point p) {
    Point r;
    for (int i = 0; i < 256; i++) {
        if (bit(k, i)) r = add(r, p);
        p = add(p, p);
    }
    return r;
}

inline Number hex_number(const char *text) {
    Number a{};
    for (; *text; text++) {
        for (int i = 0; i < 4; i++) a = twice(a);
        a[0] |= uint64_t(*text <= '9' ? *text - '0' : (*text | 32) - 'a' + 10);
    }
    return a;
}
inline Point base_point() {
    return {hex_number("0FAC9DFCBAC8313BB2139F1BB755FEF65BC391F8B36F8F8EB7371FD558B"),
            hex_number("1006A08A41903350678E58528BEBF8A0BEFF867A7CA36716F7E01F81052"), false};
}
inline Number order() { return hex_number("1000000000000000000000000000013E974E72F8A6922031D2603CFE0D7"); }

// modulo the order (233 bits: a doubled value still fits)
inline Number subtract(const Number &a, const Number &b) {
    Number r{};
    uint64_t borrow = 0;
    for (int i = 0; i < 4; i++) {
        const uint64_t t = a[i] - b[i], u = t - borrow;
        borrow = (a[i] < b[i]) | (t < borrow);
        r[i] = u;
    }
    return r;
}
inline Number reduce(Number a, const Number &n) { // any a; n has 233 bits
    for (int shift = 23; shift >= 0 && !less(a, n); shift--) {
        Number m = n;
        for (int i = 0; i < shift; i++) m = twice(m);
        if (!less(a, m)) a = subtract(a, m);
    }
    return a;
}
inline Number add_modulo(const Number &a, const Number &b, const Number &n) {
    Number r{};
    uint64_t carry = 0;
    for (int i = 0; i < 4; i++) {
        const uint64_t t = a[i] + b[i], u = t + carry;
        carry = (t < a[i]) | (u < t);
        r[i] = u;
    }
    return reduce(r, n);
}
inline Number multiply_modulo(const Number &a, const Number &b, const Number &n) {
    Number r{};
    for (int i = 232; i >= 0; i--) {
        r = reduce(twice(r), n);
        if (bit(b, i)) r = add_modulo(r, a, n);
    }
    return r;
}
inline Number inverse_modulo(const Number &a, const Number &n) { // n is prime
    const Number e = subtract(n, {2, 0, 0, 0});
    Number r{1, 0, 0, 0}, s = a;
    for (int i = 0; i < 233; i++) {
        if (bit(e, i)) r = multiply_modulo(r, s, n);
        s = multiply_modulo(s, s, n);
    }
    return r;
}

inline Number random_below(const Number &n) {
    for (;;) {
        uint8_t b[30];
        if (BCryptGenRandom(nullptr, b, sizeof b, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
        b[0] &= 1; // 233 bits
        const Number a = from_bytes(b, sizeof b);
        if (!zero(a) && less(a, n)) return a;
    }
}

// r and s, 30 bytes each; empty if the system gives no random numbers
inline std::vector<uint8_t> sign(const Number &key, const void *data, size_t size) {
    const Number n = order();
    uint8_t digest[32];
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(const_cast<void *>(data)), ULONG(size), digest, 32);
    Number e = from_bytes(digest, 32); // its top 233 bits
    for (int i = 0; i < 4; i++) e[i] = e[i] >> 23 | (i < 3 ? e[i + 1] << 41 : 0);
    e = reduce(e, n);
    for (;;) {
        const Number k = random_below(n);
        if (zero(k)) return {};
        const Number r = reduce(multiply(k, base_point()).x, n);
        const Number s = multiply_modulo(inverse_modulo(k, n), add_modulo(e, multiply_modulo(r, key, n), n), n);
        if (zero(r) || zero(s)) continue;
        std::vector<uint8_t> out(60);
        to_bytes(r, out.data(), 30);
        to_bytes(s, out.data() + 30, 30);
        return out;
    }
}

struct Signed {
    std::vector<uint8_t> certificate; // 0x180 bytes
    std::vector<uint8_t> signature;   // 60 bytes
};

// otp: the console's, decrypted (0x24: its private key); device: its certificate (ctcert.bin)
inline std::optional<Signed> sign_as(uint64_t title, const std::vector<uint8_t> &otp, const std::vector<uint8_t> &device,
                                     const std::string &message) {
    if (otp.size() < 0x44 || device.size() != 0x180) return std::nullopt;
    // the key in the OTP can be above the order (32 bytes of it)
    const Number console = reduce(from_bytes(&otp[0x24], 0x20), order()), key = random_below(order());
    if (zero(console) || zero(key)) return std::nullopt;
    const Point pub = multiply(key, base_point());
    Signed out;
    auto &c = out.certificate;
    c.assign(0x180, 0);
    c[1] = 1, c[3] = 5; // 0x00010005: ECDSA with SHA-256
    const std::string issuer = std::string(reinterpret_cast<const char *>(&device[0x80]), strnlen(reinterpret_cast<const char *>(&device[0x80]), 0x40)) +
                               "-" + std::string(reinterpret_cast<const char *>(&device[0xC4]), strnlen(reinterpret_cast<const char *>(&device[0xC4]), 0x40));
    if (issuer.size() > 0x3F) return std::nullopt;
    std::memcpy(&c[0x80], issuer.data(), issuer.size());
    c[0xC3] = 2; // ECC
    char name[24];
    std::snprintf(name, sizeof name, "AP%016llx", static_cast<unsigned long long>(title));
    std::memcpy(&c[0xC4], name, std::strlen(name));
    to_bytes(pub.x, &c[0x108], 30);
    to_bytes(pub.y, &c[0x126], 30);
    const auto by_console = sign(console, &c[0x80], 0x100);
    out.signature = sign(key, message.data(), message.size());
    if (by_console.empty() || out.signature.empty()) return std::nullopt;
    std::memcpy(&c[4], by_console.data(), 60);
    return out;
}

} // namespace console_sign
