// The Internet Browser's secure connections, through Windows: see tls_bridge.h.
#define SECURITY_WIN32
#include "tls_bridge.h"

#include "dump.h"
#include "log.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <schannel.h>
#include <security.h>
#include <sspi.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tls_bridge {
namespace {

using Bytes = std::vector<uint8_t>;

std::atomic<bool> on{false}, stopping{false};

Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes &p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

// ---- crypto (CNG) ----

struct Algorithms {
    BCRYPT_ALG_HANDLE sha256 = nullptr, hmac = nullptr, rsa = nullptr, gcm = nullptr;
    Algorithms() {
        BCryptOpenAlgorithmProvider(&sha256, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        BCryptOpenAlgorithmProvider(&hmac, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
        BCryptOpenAlgorithmProvider(&rsa, BCRYPT_RSA_ALGORITHM, nullptr, 0);
        if (BCryptOpenAlgorithmProvider(&gcm, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0)
            BCryptSetProperty(gcm, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0);
    }
};

Algorithms &algs() {
    static Algorithms a;
    return a;
}

Bytes random_bytes(size_t n) {
    Bytes b(n);
    BCryptGenRandom(nullptr, b.data(), ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return b;
}

Bytes digest(BCRYPT_ALG_HANDLE alg, const Bytes &key, const Bytes &data) {
    BCRYPT_HASH_HANDLE h = nullptr;
    Bytes out(32);
    if (BCryptCreateHash(alg, &h, nullptr, 0, key.empty() ? nullptr : const_cast<uint8_t *>(key.data()), ULONG(key.size()),
                         0) != 0)
        return out;
    BCryptHashData(h, const_cast<uint8_t *>(data.data()), ULONG(data.size()), 0);
    BCryptFinishHash(h, out.data(), 32, 0);
    BCryptDestroyHash(h);
    return out;
}

Bytes sha256(const Bytes &data) { return digest(algs().sha256, {}, data); }
Bytes hmac(const Bytes &key, const Bytes &data) { return digest(algs().hmac, key, data); }

// TLS 1.2's PRF (P_SHA256)
Bytes prf(const Bytes &secret, const char *label, const Bytes &seed, size_t n) {
    const Bytes s = cat({Bytes(label, label + std::strlen(label)), seed});
    Bytes out, a = s;
    while (out.size() < n) {
        a = hmac(secret, a);
        const Bytes block = hmac(secret, cat({a, s}));
        out.insert(out.end(), block.begin(), block.end());
    }
    out.resize(n);
    return out;
}

struct RsaKey {
    BCRYPT_KEY_HANDLE handle = nullptr;
    Bytes modulus, exponent; // big-endian
};

bool read_file(const std::filesystem::path &path, Bytes &out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !out.empty();
}

void write_file(const std::filesystem::path &path, const Bytes &data) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
}

// from `file` (BCRYPT_RSAFULLPRIVATE_BLOB), or a new 2048-bit key written there (empty path: kept in
// memory only); `made` says which
bool rsa_key(const std::filesystem::path &file, RsaKey &key, bool &made) {
    Bytes blob;
    made = false;
    if (!file.empty() && read_file(file, blob) &&
        BCryptImportKeyPair(algs().rsa, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, &key.handle, blob.data(), ULONG(blob.size()),
                            0) == 0) {
    } else {
        if (BCryptGenerateKeyPair(algs().rsa, &key.handle, 2048, 0) != 0 || BCryptFinalizeKeyPair(key.handle, 0) != 0)
            return false;
        made = true;
        ULONG size = 0;
        BCryptExportKey(key.handle, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, 0, &size, 0);
        blob.resize(size);
        if (BCryptExportKey(key.handle, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, blob.data(), size, &size, 0) == 0 && !file.empty())
            write_file(file, blob);
    }
    ULONG size = 0;
    BCryptExportKey(key.handle, nullptr, BCRYPT_RSAPUBLIC_BLOB, nullptr, 0, &size, 0);
    Bytes pub(size);
    if (BCryptExportKey(key.handle, nullptr, BCRYPT_RSAPUBLIC_BLOB, pub.data(), size, &size, 0) != 0) return false;
    const auto *h = reinterpret_cast<const BCRYPT_RSAKEY_BLOB *>(pub.data());
    const uint8_t *p = pub.data() + sizeof(BCRYPT_RSAKEY_BLOB);
    key.exponent.assign(p, p + h->cbPublicExp);
    key.modulus.assign(p + h->cbPublicExp, p + h->cbPublicExp + h->cbModulus);
    return true;
}

Bytes rsa_sign(const RsaKey &key, const Bytes &data) {
    Bytes hash = sha256(data);
    BCRYPT_PKCS1_PADDING_INFO pad{BCRYPT_SHA256_ALGORITHM};
    ULONG size = 0;
    BCryptSignHash(key.handle, &pad, hash.data(), 32, nullptr, 0, &size, BCRYPT_PAD_PKCS1);
    Bytes sig(size);
    BCryptSignHash(key.handle, &pad, hash.data(), 32, sig.data(), size, &size, BCRYPT_PAD_PKCS1);
    sig.resize(size);
    return sig;
}

// ---- certificates (DER) ----

Bytes tlv(uint8_t tag, const Bytes &content) {
    Bytes out{tag};
    const size_t n = content.size();
    if (n < 0x80) out.push_back(uint8_t(n));
    else if (n < 0x100) out.insert(out.end(), {0x81, uint8_t(n)});
    else if (n < 0x10000) out.insert(out.end(), {0x82, uint8_t(n >> 8), uint8_t(n)});
    else out.insert(out.end(), {0x83, uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)});
    out.insert(out.end(), content.begin(), content.end());
    return out;
}

Bytes seq(std::initializer_list<Bytes> parts) { return tlv(0x30, cat(parts)); }

Bytes integer(Bytes v) {
    while (v.size() > 1 && v[0] == 0 && !(v[1] & 0x80)) v.erase(v.begin());
    if (v.empty() || (v[0] & 0x80)) v.insert(v.begin(), 0);
    return tlv(0x02, v);
}

Bytes oid(std::initializer_list<uint8_t> encoded) { return tlv(0x06, Bytes(encoded)); }
const Bytes NUL = tlv(0x05, {});

Bytes sha256_rsa() { return seq({oid({0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0B}), NUL}); }

Bytes name(const std::string &organization, const std::string &common) {
    auto part = [](Bytes id, const std::string &v) {
        return tlv(0x31, seq({id, tlv(0x0C, Bytes(v.begin(), v.end()))}));
    };
    return seq({part(oid({0x55, 0x04, 0x0A}), organization), part(oid({0x55, 0x04, 0x03}), common)});
}

Bytes utc_time(std::time_t t) {
    std::tm tm{};
    gmtime_s(&tm, &t);
    char text[16];
    std::strftime(text, sizeof text, "%y%m%d%H%M%SZ", &tm);
    return tlv(0x17, Bytes(text, text + 13));
}

Bytes public_key_info(const RsaKey &key) {
    const Bytes rsa = seq({integer(key.modulus), integer(key.exponent)});
    return seq({seq({oid({0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01}), NUL}), tlv(0x03, cat({Bytes{0}, rsa}))});
}

Bytes key_id(const RsaKey &key) {
    Bytes id = sha256(key.modulus);
    id.resize(20);
    return id;
}

Bytes extension(Bytes id, bool critical, const Bytes &value) {
    return critical ? seq({id, tlv(0x01, {0xFF}), tlv(0x04, value)}) : seq({id, tlv(0x04, value)});
}

Bytes certificate(const Bytes &issuer, const RsaKey &signer, const Bytes &subject, const RsaKey &key, std::time_t from,
                  std::time_t to, const Bytes &extensions) {
    Bytes serial = random_bytes(16);
    serial[0] &= 0x7F;
    const Bytes tbs = seq({tlv(0xA0, integer({2})), integer(serial), sha256_rsa(), issuer, seq({utc_time(from), utc_time(to)}),
                           subject, public_key_info(key), tlv(0xA3, tlv(0x30, extensions))});
    return seq({tbs, sha256_rsa(), tlv(0x03, cat({Bytes{0}, rsa_sign(signer, tbs)}))});
}

std::string pem(const Bytes &der) {
    DWORD size = 0;
    CryptBinaryToStringA(der.data(), DWORD(der.size()), CRYPT_STRING_BASE64HEADER, nullptr, &size);
    std::string text(size, '\0');
    CryptBinaryToStringA(der.data(), DWORD(der.size()), CRYPT_STRING_BASE64HEADER, text.data(), &size);
    text.resize(size);
    return text;
}

// The authority, the key of the certificates it signs, and an untrusted signer (for the sites Windows
// rejects: the Browser then warns)
struct Authority {
    RsaKey ca, leaf, stranger;
    Bytes ca_name, ca_cert, stranger_name;
    std::mutex lock;
    std::map<std::string, Bytes> trusted, untrusted; // by host name
} authority;

Bytes site_certificate(const std::string &host, bool trusted) {
    std::lock_guard lk(authority.lock);
    auto &cache = trusted ? authority.trusted : authority.untrusted;
    if (auto it = cache.find(host); it != cache.end()) return it->second;
    const std::time_t now = std::time(nullptr);
    Bytes san;
    in_addr ip{};
    if (inet_pton(AF_INET, host.c_str(), &ip) == 1)
        san = tlv(0x87, Bytes(reinterpret_cast<uint8_t *>(&ip), reinterpret_cast<uint8_t *>(&ip) + 4));
    else san = tlv(0x82, Bytes(host.begin(), host.end()));
    const Bytes extensions = cat({
        extension(oid({0x55, 0x1D, 0x13}), true, seq({})),                                    // not an authority
        extension(oid({0x55, 0x1D, 0x0F}), true, tlv(0x03, {0x05, 0xA0})),                    // signature, key encipherment
        extension(oid({0x55, 0x1D, 0x25}), false, seq({oid({0x2B, 6, 1, 5, 5, 7, 3, 1})})),    // server
        extension(oid({0x55, 0x1D, 0x11}), false, seq({san})),                                 // its name
        extension(oid({0x55, 0x1D, 0x0E}), false, tlv(0x04, key_id(authority.leaf))),
        extension(oid({0x55, 0x1D, 0x23}), false,
                  seq({tlv(0x80, key_id(trusted ? authority.ca : authority.stranger))})),
    });
    const Bytes cert = certificate(trusted ? authority.ca_name : authority.stranger_name,
                                   trusted ? authority.ca : authority.stranger, name("Nintendo 3DS on this PC", host),
                                   authority.leaf, now - 2 * 86400, now + 397 * 86400, extensions);
    cache[host] = cert;
    return cert;
}

// ---- the Browser's side: a TLS 1.2 server (TLS_RSA_WITH_AES_128_GCM_SHA256) ----

constexpr size_t MAX_PLAIN = 16384;

bool send_all(SOCKET s, const uint8_t *p, size_t n) {
    while (n) {
        const int sent = send(s, reinterpret_cast<const char *>(p), int(std::min<size_t>(n, 1 << 20)), 0);
        if (sent <= 0) return false;
        p += sent, n -= size_t(sent);
    }
    return true;
}

// waits until `s` has something to read (false: stopping, or 60 s without anything)
bool wait_readable(SOCKET s, int seconds = 60) {
    for (int i = 0; i < seconds * 5 && !stopping; i++) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(s, &r);
        timeval tv{0, 200000};
        const int got = select(0, &r, nullptr, nullptr, &tv);
        if (got < 0) return false;
        if (got > 0) return true;
    }
    return false;
}

bool recv_exact(SOCKET s, uint8_t *p, size_t n) {
    while (n) {
        if (!wait_readable(s)) return false;
        const int got = recv(s, reinterpret_cast<char *>(p), int(n), 0);
        if (got <= 0) return false;
        p += got, n -= size_t(got);
    }
    return true;
}

struct Server {
    SOCKET s;
    Bytes transcript, client_random, server_random, master;
    BCRYPT_KEY_HANDLE read_key = nullptr, write_key = nullptr;
    Bytes read_iv, write_iv;
    uint64_t read_seq = 0, write_seq = 0;
    Bytes handshake; // read, not yet taken

    ~Server() {
        if (read_key) BCryptDestroyKey(read_key);
        if (write_key) BCryptDestroyKey(write_key);
    }

    static Bytes seq_bytes(uint64_t n) {
        Bytes b(8);
        for (int i = 7; i >= 0; i--) b[i] = uint8_t(n), n >>= 8;
        return b;
    }

    bool send_record(uint8_t type, const uint8_t *p, size_t n) {
        do {
            const size_t k = std::min(n, MAX_PLAIN);
            Bytes body;
            if (write_key) {
                const Bytes explicit_nonce = seq_bytes(write_seq);
                Bytes nonce = cat({write_iv, explicit_nonce});
                Bytes aad = cat({seq_bytes(write_seq), Bytes{type, 3, 3, uint8_t(k >> 8), uint8_t(k)}});
                Bytes tag(16), out(k);
                BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
                BCRYPT_INIT_AUTH_MODE_INFO(info);
                info.pbNonce = nonce.data(), info.cbNonce = 12;
                info.pbAuthData = aad.data(), info.cbAuthData = ULONG(aad.size());
                info.pbTag = tag.data(), info.cbTag = 16;
                ULONG got = 0;
                if (BCryptEncrypt(write_key, const_cast<uint8_t *>(p), ULONG(k), &info, nullptr, 0, out.data(), ULONG(k), &got, 0))
                    return false;
                body = cat({explicit_nonce, out, tag});
                write_seq++;
            } else {
                body.assign(p, p + k);
            }
            const Bytes head{type, 3, 3, uint8_t(body.size() >> 8), uint8_t(body.size())};
            if (!send_all(s, head.data(), 5) || !send_all(s, body.data(), body.size())) return false;
            p += k, n -= k;
        } while (n);
        return true;
    }

    // the next record, decrypted (false: closed or broken)
    bool read_record(uint8_t &type, Bytes &plain) {
        uint8_t head[5];
        if (!recv_exact(s, head, 5)) return false;
        type = head[0];
        const size_t n = size_t(head[3]) << 8 | head[4];
        if (n > MAX_PLAIN + 2048) return false;
        Bytes body(n);
        if (n && !recv_exact(s, body.data(), n)) return false;
        if (!read_key || type == 20) { // ChangeCipherSpec stays in the clear
            plain = std::move(body);
            return true;
        }
        if (n < 8 + 16) return false;
        const size_t k = n - 8 - 16;
        Bytes nonce = cat({read_iv, Bytes(body.begin(), body.begin() + 8)});
        Bytes aad = cat({seq_bytes(read_seq), Bytes{type, 3, 3, uint8_t(k >> 8), uint8_t(k)}});
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = nonce.data(), info.cbNonce = 12;
        info.pbAuthData = aad.data(), info.cbAuthData = ULONG(aad.size());
        info.pbTag = body.data() + 8 + k, info.cbTag = 16;
        plain.resize(k);
        ULONG got = 0;
        if (BCryptDecrypt(read_key, body.data() + 8, ULONG(k), &info, nullptr, 0, plain.data(), ULONG(k), &got, 0))
            return false;
        read_seq++;
        return true;
    }

    // the next handshake message, whole (type, then its body)
    bool read_handshake(uint8_t &type, Bytes &message) {
        while (handshake.size() < 4 || handshake.size() < 4 + (size_t(handshake[1]) << 16 | size_t(handshake[2]) << 8 | handshake[3])) {
            uint8_t t;
            Bytes plain;
            if (!read_record(t, plain) || t != 22) return false;
            handshake.insert(handshake.end(), plain.begin(), plain.end());
        }
        const size_t n = 4 + (size_t(handshake[1]) << 16 | size_t(handshake[2]) << 8 | handshake[3]);
        type = handshake[0];
        message.assign(handshake.begin(), handshake.begin() + n);
        handshake.erase(handshake.begin(), handshake.begin() + n);
        return true;
    }

    static Bytes message(uint8_t type, const Bytes &body) {
        return cat({Bytes{type, uint8_t(body.size() >> 16), uint8_t(body.size() >> 8), uint8_t(body.size())}, body});
    }

    void alert(uint8_t description) {
        const uint8_t a[2] = {2, description};
        send_record(21, a, 2);
    }

    BCRYPT_KEY_HANDLE aes_key(const uint8_t *k) {
        BCRYPT_KEY_HANDLE h = nullptr;
        BCryptGenerateSymmetricKey(algs().gcm, &h, nullptr, 0, const_cast<uint8_t *>(k), 16, 0);
        return h;
    }

    // after the ClientHello (in `transcript`, `client_random` set): the rest of the handshake
    bool finish(const std::vector<Bytes> &chain) {
        server_random = random_bytes(32);
        const Bytes hello = message(2, cat({Bytes{3, 3}, server_random, Bytes{0, 0x00, 0x9C, 0},
                                             Bytes{0, 5, 0xFF, 0x01, 0, 1, 0}})); // renegotiation_info, empty
        Bytes list;
        for (const Bytes &c : chain) list = cat({list, Bytes{uint8_t(c.size() >> 16), uint8_t(c.size() >> 8), uint8_t(c.size())}, c});
        const Bytes certs = message(11, cat({Bytes{uint8_t(list.size() >> 16), uint8_t(list.size() >> 8), uint8_t(list.size())}, list}));
        const Bytes done = message(14, {});
        const Bytes flight = cat({hello, certs, done});
        transcript = cat({transcript, flight});
        if (!send_record(22, flight.data(), flight.size())) return false;

        uint8_t type;
        Bytes exchange;
        if (!read_handshake(type, exchange) || type != 16 || exchange.size() < 6) return false;
        transcript = cat({transcript, exchange});
        const size_t n = size_t(exchange[4]) << 8 | exchange[5];
        if (6 + n > exchange.size()) return false;
        Bytes premaster(256);
        ULONG got = 0;
        if (BCryptDecrypt(authority.leaf.handle, exchange.data() + 6, ULONG(n), nullptr, nullptr, 0, premaster.data(),
                          ULONG(premaster.size()), &got, BCRYPT_PAD_PKCS1) || got != 48)
            premaster = random_bytes(48), got = 48; // as TLS says: the handshake then fails at Finished
        premaster.resize(got);
        master = prf(premaster, "master secret", cat({client_random, server_random}), 48);
        const Bytes block = prf(master, "key expansion", cat({server_random, client_random}), 40);

        Bytes change;
        if (!read_record(type, change) || type != 20) return false;
        read_key = aes_key(block.data());
        read_iv.assign(block.begin() + 32, block.begin() + 36);
        Bytes finished;
        const Bytes expected = prf(master, "client finished", sha256(transcript), 12);
        if (!read_handshake(type, finished) || type != 20 || finished.size() != 16 ||
            !std::equal(expected.begin(), expected.end(), finished.begin() + 4)) {
            LOG("tls bridge: the Browser's Finished doesn't match");
            return false;
        }
        transcript = cat({transcript, finished});
        const uint8_t ccs = 1;
        if (!send_record(20, &ccs, 1)) return false;
        write_key = aes_key(block.data() + 16);
        write_iv.assign(block.begin() + 36, block.begin() + 40);
        const Bytes mine = message(20, prf(master, "server finished", sha256(transcript), 12));
        return send_record(22, mine.data(), mine.size());
    }
};

// what the ClientHello asks for: the site's name (SNI), and whether it offers our cipher
bool read_hello(const Bytes &m, Bytes &random, std::string &host, bool &has_cipher) {
    size_t at = 4;
    auto need = [&](size_t n) { return at + n <= m.size(); };
    if (!need(2 + 32 + 1)) return false;
    at += 2;
    random.assign(m.begin() + long(at), m.begin() + long(at) + 32);
    at += 32;
    at += 1 + m[at];
    if (!need(2)) return false;
    const size_t cs = size_t(m[at]) << 8 | m[at + 1];
    at += 2;
    if (!need(cs)) return false;
    has_cipher = false;
    for (size_t i = 0; i + 1 < cs; i += 2)
        if (m[at + i] == 0x00 && m[at + i + 1] == 0x9C) has_cipher = true;
    at += cs;
    if (!need(1)) return false;
    at += 1 + m[at];
    if (!need(2)) return true; // no extensions
    const size_t end = std::min(m.size(), at + 2 + (size_t(m[at]) << 8 | m[at + 1]));
    at += 2;
    while (at + 4 <= end) {
        const unsigned type = unsigned(m[at]) << 8 | m[at + 1];
        const size_t n = size_t(m[at + 2]) << 8 | m[at + 3];
        at += 4;
        if (type == 0 && n >= 5 && at + n <= end && m[at + 2] == 0) {
            const size_t len = size_t(m[at + 3]) << 8 | m[at + 4];
            if (5 + len <= n) host.assign(m.begin() + long(at) + 5, m.begin() + long(at) + 5 + long(len));
        }
        at += n;
    }
    return true;
}

// ---- the site's side: Windows' TLS (Schannel client) ----

struct Client {
    SOCKET s = INVALID_SOCKET;
    CredHandle cred{};
    CtxtHandle context{};
    bool has_cred = false, has_context = false;
    SecPkgContext_StreamSizes sizes{};
    Bytes in; // received, not yet decrypted

    void reset() {
        if (has_context) DeleteSecurityContext(&context);
        if (has_cred) FreeCredentialsHandle(&cred);
        has_context = has_cred = false;
        if (s != INVALID_SOCKET) closesocket(s);
        s = INVALID_SOCKET;
        in.clear();
    }
    ~Client() { reset(); }

    bool receive_more() {
        if (!wait_readable(s, 30)) return false;
        uint8_t buffer[16384];
        const int got = recv(s, reinterpret_cast<char *>(buffer), sizeof buffer, 0);
        if (got <= 0) return false;
        in.insert(in.end(), buffer, buffer + got);
        return true;
    }

    bool send_token(SecBuffer &b) {
        bool ok = true;
        if (b.cbBuffer && b.pvBuffer) ok = send_all(s, static_cast<uint8_t *>(b.pvBuffer), b.cbBuffer);
        if (b.pvBuffer) FreeContextBuffer(b.pvBuffer);
        b.pvBuffer = nullptr, b.cbBuffer = 0;
        return ok;
    }

    // connects and shakes hands; `validate`: with Windows' checks of the site's certificate
    bool open(const sockaddr_in &to, const std::wstring &host, bool validate, SECURITY_STATUS &status) {
        reset();
        status = SEC_E_INTERNAL_ERROR;
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET || connect(s, reinterpret_cast<const sockaddr *>(&to), sizeof to) == SOCKET_ERROR) return false;
        const BOOL nodelay = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&nodelay), sizeof nodelay);
        SCHANNEL_CRED sc{};
        sc.dwVersion = SCHANNEL_CRED_VERSION;
        sc.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | (validate ? SCH_CRED_AUTO_CRED_VALIDATION
                                                           : SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_IGNORE_NO_REVOCATION_CHECK |
                                                                 SCH_CRED_IGNORE_REVOCATION_OFFLINE);
        if (AcquireCredentialsHandleW(nullptr, const_cast<wchar_t *>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &sc, nullptr,
                                      nullptr, &cred, nullptr) != SEC_E_OK)
            return false;
        has_cred = true;
        const DWORD flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY |
                            ISC_REQ_STREAM | ISC_REQ_EXTENDED_ERROR | ISC_REQ_USE_SUPPLIED_CREDS;
        auto *target = const_cast<SEC_WCHAR *>(host.c_str());
        SecBuffer out{0, SECBUFFER_TOKEN, nullptr};
        SecBufferDesc out_desc{SECBUFFER_VERSION, 1, &out};
        DWORD attributes = 0;
        status = InitializeSecurityContextW(&cred, nullptr, target, flags, 0, 0, nullptr, 0, &context, &out_desc, &attributes,
                                            nullptr);
        if (status != SEC_I_CONTINUE_NEEDED) return false;
        has_context = true;
        if (!send_token(out)) return false;
        while (status == SEC_I_CONTINUE_NEEDED || status == SEC_E_INCOMPLETE_MESSAGE) {
            if ((in.empty() || status == SEC_E_INCOMPLETE_MESSAGE) && !receive_more()) return false;
            SecBuffer input[2] = {{ULONG(in.size()), SECBUFFER_TOKEN, in.data()}, {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc in_desc{SECBUFFER_VERSION, 2, input};
            out = {0, SECBUFFER_TOKEN, nullptr};
            status = InitializeSecurityContextW(&cred, &context, target, flags, 0, 0, &in_desc, 0, nullptr, &out_desc,
                                                &attributes, nullptr);
            if (status == SEC_E_INCOMPLETE_MESSAGE) continue;
            if (!send_token(out)) return false;
            if (status == SEC_I_INCOMPLETE_CREDENTIALS) { // asked for a client certificate: go on without
                status = SEC_I_CONTINUE_NEEDED;
                continue;
            }
            if (FAILED(status)) return false;
            if (input[1].BufferType == SECBUFFER_EXTRA) in.erase(in.begin(), in.end() - long(input[1].cbBuffer));
            else in.clear();
        }
        if (status != SEC_E_OK) return false;
        return QueryContextAttributesW(&context, SECPKG_ATTR_STREAM_SIZES, &sizes) == SEC_E_OK;
    }

    bool write(const uint8_t *p, size_t n) {
        while (n) {
            const size_t k = std::min<size_t>(n, sizes.cbMaximumMessage);
            Bytes b(sizes.cbHeader + k + sizes.cbTrailer);
            std::memcpy(b.data() + sizes.cbHeader, p, k);
            SecBuffer parts[4] = {{sizes.cbHeader, SECBUFFER_STREAM_HEADER, b.data()},
                                  {ULONG(k), SECBUFFER_DATA, b.data() + sizes.cbHeader},
                                  {sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, b.data() + sizes.cbHeader + k},
                                  {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc desc{SECBUFFER_VERSION, 4, parts};
            if (EncryptMessage(&context, 0, &desc, 0) != SEC_E_OK) return false;
            if (!send_all(s, b.data(), parts[0].cbBuffer + parts[1].cbBuffer + parts[2].cbBuffer)) return false;
            p += k, n -= k;
        }
        return true;
    }

    // decrypts what has come; false once the site has closed
    bool read(Bytes &plain) {
        while (!in.empty()) {
            SecBuffer parts[4] = {{ULONG(in.size()), SECBUFFER_DATA, in.data()},
                                  {0, SECBUFFER_EMPTY, nullptr},
                                  {0, SECBUFFER_EMPTY, nullptr},
                                  {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc desc{SECBUFFER_VERSION, 4, parts};
            const SECURITY_STATUS st = DecryptMessage(&context, &desc, 0, nullptr);
            if (st == SEC_E_INCOMPLETE_MESSAGE) return true;
            if (st != SEC_E_OK && st != SEC_I_RENEGOTIATE) return false; // SEC_I_CONTEXT_EXPIRED: closed
            Bytes extra;
            for (const SecBuffer &b : parts) {
                const auto *d = static_cast<const uint8_t *>(b.pvBuffer);
                if (b.BufferType == SECBUFFER_DATA && b.cbBuffer) plain.insert(plain.end(), d, d + b.cbBuffer);
                if (b.BufferType == SECBUFFER_EXTRA && b.cbBuffer) extra.assign(d, d + b.cbBuffer);
            }
            in = std::move(extra);
        }
        return true;
    }
};

// ---- a bridge: one connection of the Browser's ----

struct Bridge {
    SOCKET listener = INVALID_SOCKET;
    sockaddr_in site{};
    std::thread thread;
    std::atomic<bool> done{false};
};

std::mutex bridges_lock;
std::vector<std::unique_ptr<Bridge>> bridges;

std::string address_text(const sockaddr_in &a) {
    char text[32];
    inet_ntop(AF_INET, &a.sin_addr, text, sizeof text);
    return text;
}

void run(Bridge &b) {
    SOCKET local = INVALID_SOCKET;
    if (wait_readable(b.listener, 30)) local = accept(b.listener, nullptr, nullptr);
    closesocket(b.listener);
    b.listener = INVALID_SOCKET;
    if (local == INVALID_SOCKET) return;
    const BOOL nodelay = TRUE;
    setsockopt(local, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&nodelay), sizeof nodelay);
    Server server{local};
    Client client;
    [&] {
        uint8_t type;
        Bytes hello;
        if (!server.read_handshake(type, hello) || type != 1) return;
        server.transcript = hello;
        std::string host;
        bool has_cipher = false;
        if (!read_hello(hello, server.client_random, host, has_cipher)) return;
        if (host.empty()) host = address_text(b.site);
        if (!has_cipher) {
            LOG("tls bridge: %s: the Browser didn't offer TLS_RSA_WITH_AES_128_GCM_SHA256", host.c_str());
            server.alert(40);
            return;
        }
        const std::wstring wide(host.begin(), host.end());
        SECURITY_STATUS status;
        bool trusted = client.open(b.site, wide, true, status);
        if (!trusted) {
            const SECURITY_STATUS first = status;
            if (!client.open(b.site, wide, false, status)) {
                LOG("tls bridge: %s (%s): no secure connection (%08lx, %08lx)", host.c_str(), address_text(b.site).c_str(),
                    long(first), long(status));
                server.alert(40);
                return;
            }
            LOG("tls bridge: %s: Windows rejects its certificate (%08lx): the Browser will warn", host.c_str(), long(first));
        }
        const std::vector<Bytes> chain =
            trusted ? std::vector<Bytes>{site_certificate(host, true), authority.ca_cert} : std::vector<Bytes>{site_certificate(host, false)};
        if (!server.finish(chain)) {
            LOG("tls bridge: %s: the Browser left the handshake%s", host.c_str(), trusted ? "" : " (its certificate refused)");
            return;
        }
        LOG("tls bridge: %s: open", host.c_str());
        // the data, both ways, until either side closes
        Bytes plain;
        if (!client.read(plain)) return;
        if (!plain.empty() && !server.send_record(23, plain.data(), plain.size())) return;
        while (!stopping) {
            fd_set r;
            FD_ZERO(&r);
            FD_SET(local, &r);
            FD_SET(client.s, &r);
            timeval tv{0, 200000};
            const int ready = select(0, &r, nullptr, nullptr, &tv);
            if (ready < 0) return;
            if (FD_ISSET(local, &r)) {
                Bytes data;
                if (!server.read_record(type, data)) return;
                if (type == 21) return; // an alert: close_notify or worse
                if (type == 23 && !client.write(data.data(), data.size())) return;
            }
            if (FD_ISSET(client.s, &r)) {
                uint8_t buffer[16384];
                const int got = recv(client.s, reinterpret_cast<char *>(buffer), sizeof buffer, 0);
                if (got <= 0) break;
                client.in.insert(client.in.end(), buffer, buffer + got);
                plain.clear();
                const bool open = client.read(plain);
                if (!plain.empty() && !server.send_record(23, plain.data(), plain.size())) return;
                if (!open) break;
            }
        }
        const uint8_t close_notify[2] = {1, 0};
        server.send_record(21, close_notify, 2);
    }();
    shutdown(local, SD_SEND);
    closesocket(local);
}

} // namespace

void enable(Dump &dump, const std::filesystem::path &data_directory) {
    const auto folder = data_directory / "browser-ca";
    bool made_ca = false, made_leaf = false, made_stranger = false;
    if (!rsa_key(folder / "authority.key", authority.ca, made_ca) || !rsa_key(folder / "site.key", authority.leaf, made_leaf) ||
        !rsa_key({}, authority.stranger, made_stranger)) {
        LOG("tls bridge: no keys: the Browser uses its own TLS");
        return;
    }
    authority.ca_name = name("Nintendo 3DS on this PC", "Internet Browser bridge (this PC only)");
    authority.stranger_name = name("Nintendo 3DS on this PC", "A site Windows does not trust");
    if (made_ca || !read_file(folder / "authority.der", authority.ca_cert)) {
        std::tm from{};
        from.tm_year = 2024 - 1900, from.tm_mon = 0, from.tm_mday = 1;
        std::tm to{};
        to.tm_year = 2049 - 1900, to.tm_mon = 11, to.tm_mday = 31;
        const Bytes extensions = cat({
            extension(oid({0x55, 0x1D, 0x13}), true, seq({tlv(0x01, {0xFF})})), // an authority
            extension(oid({0x55, 0x1D, 0x0F}), true, tlv(0x03, {0x01, 0x06})),   // signs certificates and CRLs
            extension(oid({0x55, 0x1D, 0x0E}), false, tlv(0x04, key_id(authority.ca))),
        });
        authority.ca_cert = certificate(authority.ca_name, authority.ca, authority.ca_name, authority.ca, _mkgmtime(&from),
                                        _mkgmtime(&to), extensions);
        write_file(folder / "authority.der", authority.ca_cert);
        write_file(folder / "authority.pem", [&] {
            const std::string p = pem(authority.ca_cert);
            return Bytes(p.begin(), p.end());
        }());
    }
    // the Browser's roots, and this one
    const auto file = dump.romfs_file("browser/rootca.pem");
    if (!file) {
        LOG("tls bridge: the Browser has no browser/rootca.pem: it uses its own TLS");
        return;
    }
    const std::string added = "\r\n#\r\n# Issuer: the Internet Browser bridge of this PC (home_menu/tls_bridge.cpp)\r\n#\r\n" +
                              pem(authority.ca_cert) + "\r\n";
    // the original file (its offsets are within it), then the authority
    std::vector<level5::Piece> pieces;
    pieces.push_back({file->size, {}, 0, {}});
    pieces.push_back({added.size(), Bytes(added.begin(), added.end()), ~0ull, {}});
    if (!dump.replace_romfs_file("browser/rootca.pem", std::move(pieces))) {
        LOG("tls bridge: could not add the authority to the Browser's roots: it uses its own TLS");
        return;
    }
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    stopping = false;
    on = true;
    LOG("tls bridge: on (authority %s)", made_ca ? "made now" : "from before");
}

bool enabled() { return on; }

bool redirect(sockaddr_in &to) {
    if (!on || ntohs(to.sin_port) != 443) return false;
    std::lock_guard lk(bridges_lock);
    for (auto it = bridges.begin(); it != bridges.end();) // the ended ones
        if ((*it)->done) {
            (*it)->thread.join();
            it = bridges.erase(it);
        } else {
            ++it;
        }
    auto b = std::make_unique<Bridge>();
    b->site = to;
    b->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof local;
    if (b->listener == INVALID_SOCKET || bind(b->listener, reinterpret_cast<sockaddr *>(&local), sizeof local) ||
        listen(b->listener, 1) || getsockname(b->listener, reinterpret_cast<sockaddr *>(&local), &length)) {
        if (b->listener != INVALID_SOCKET) closesocket(b->listener);
        return false;
    }
    Bridge &bridge = *b;
    b->thread = std::thread([&bridge] {
        run(bridge);
        bridge.done = true;
    });
    bridges.push_back(std::move(b));
    to = local;
    return true;
}

void stop_all() {
    stopping = true;
    std::lock_guard lk(bridges_lock);
    for (auto &b : bridges)
        if (b->thread.joinable()) b->thread.join();
    bridges.clear();
    on = false;
}

} // namespace tls_bridge
