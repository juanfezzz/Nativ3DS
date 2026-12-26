// The console's online friends, for real: frd:u / frd:a backed by a client of the friends server.
//
//   1. NASC (https://<nasc_host>/ac, the console's TLS client certificate): LOGIN with the friends
//      module's title (0004013000003202, game server 00003200), the LocalFriendCodeSeed_B
//      certificate (fcdcert), serial number and MAC. The first time, with a new password and no
//      user id: the account is made, and its principal id (PID) comes from step 2. It answers the
//      friends server's address (locator) and a token.
//   2. NEX over PRUDP V0 (UDP, with an access key): the authentication server gives a Kerberos
//      ticket (key: the password hashed with MD5 65000 + pid % 1024 times) for the secure server.
//      A new account logs in as the guest and calls AccountManagement::NintendoCreateAccount with
//      the token: PID and pid HMAC, kept in <data>/friends/<host>.ini with the password.
//   3. Secure server: SecureConnection::RegisterEx (AccountExtraInfo: seed, token), then the 3DS
//      friends protocol (101): profile, Mii, presence, SyncFriend, presence of the friends, add and
//      remove. Notifications (protocol 100) keep the friends' presence up to date.
//
// Nothing of the console's identity is in the program: settings.ini (userdata) names the server,
// the serial number and the MAC; the files are read from the identity folder (the repository's
// system_dumps/identity, or identity_dir=): LocalFriendCodeSeed_B and the client certificate
// (tools/extract_clcert.py). Without them, or with friends_online=0, frd stays offline as before.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <winhttp.h>

#include "aes_keys.h"
#include "client_cert.h"
#include "places.h"
#include "friends.h"
#include "friends_api.h"
#include "my_card.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#define LOG(...) (std::fprintf(stderr, __VA_ARGS__), std::fputc('\n', stderr), std::fflush(stderr))

namespace friends {
namespace {

using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

// ---- settings and files ----

std::filesystem::path program_directory() {
    const char *base = SDL_GetBasePath();
    std::string dir = base ? base : ".";
    while (dir.size() > 1 && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    return std::filesystem::u8path(dir);
}

std::filesystem::path data_directory() {
    const char *data = std::getenv("HOME_DATA_DIR");
    return data && *data ? std::filesystem::u8path(data) : program_directory() / "userdata" / "home-menu";
}

std::map<std::string, std::string> read_ini(const std::filesystem::path &path) {
    std::map<std::string, std::string> values;
    std::ifstream f(path);
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq != std::string::npos && line[0] != '#' && line[0] != ';') values[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return values;
}

Bytes read_file(const std::filesystem::path &path) {
    std::ifstream f(path, std::ios::binary);
    return f ? Bytes{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()} : Bytes{};
}

struct Settings {
    bool enabled = true;
    std::string nasc_host = "nasc.nintendowifi.net";
    std::string serial, mac;
    std::filesystem::path identity;
    std::string nickname;
};

Settings read_settings() {
    Settings s;
    const auto ini = read_ini(program_directory() / "userdata" / "settings.ini");
    auto get = [&](const char *key) {
        const auto it = ini.find(key);
        return it == ini.end() ? std::string() : it->second;
    };
    if (get("friends_online") == "0") s.enabled = false;
    if (const char *off = std::getenv("HOME_FRIENDS_OFFLINE"); off && *off == '1') s.enabled = false; // tests (2: the login fails)
    if (!get("nasc_host").empty()) s.nasc_host = get("nasc_host");
    s.serial = get("console_serial");
    s.mac = get("console_mac");
    s.mac.erase(std::remove_if(s.mac.begin(), s.mac.end(), [](char c) { return c == ':' || c == '-'; }), s.mac.end());
    std::transform(s.mac.begin(), s.mac.end(), s.mac.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (!get("identity_dir").empty()) s.identity = std::filesystem::u8path(get("identity_dir"));
    else s.identity = places::identity();
    // SecureInfo_A, if it was dumped: the serial number (0x102, 15 characters), less the check digit
    if (s.serial.empty()) {
        const Bytes info = read_file(s.identity / "SecureInfo_A");
        if (info.size() >= 0x111) {
            std::string serial(reinterpret_cast<const char *>(info.data()) + 0x102, 15);
            serial.resize(std::strlen(serial.c_str()));
            if (serial.size() > 1) s.serial = serial.substr(0, serial.size() - 1);
        }
    }
    return s;
}

// ---- crypto (CNG) ----

Bytes hash(LPCWSTR algorithm, const Bytes &data, const Bytes *key = nullptr) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    Bytes out;
    if (BCryptOpenAlgorithmProvider(&alg, algorithm, nullptr, key ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0) < 0) return out;
    DWORD length = 0, got = 0;
    BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&length), sizeof length, &got, 0);
    out.resize(length);
    if (BCryptCreateHash(alg, &h, nullptr, 0, key ? const_cast<PUCHAR>(key->data()) : nullptr,
                         key ? ULONG(key->size()) : 0, 0) >= 0) {
        BCryptHashData(h, const_cast<PUCHAR>(data.data()), ULONG(data.size()), 0);
        BCryptFinishHash(h, out.data(), ULONG(out.size()), 0);
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}
Bytes md5(const Bytes &d) { return hash(BCRYPT_MD5_ALGORITHM, d); }

// The friends server keeps each Mii (0x60 bytes, with its CRC) as the Mii QR codes do (0x70 bytes):
// the Mii ID (bytes 0xC-0x14) in the clear as the nonce, the other 0x58 bytes in AES-CCM with the QR
// key (12-byte nonce: those 8 and 4 zeros), then the 16-byte MAC, which covers those 0x58 bytes
// followed by 8 zeros. Other consoles read our Mii that way, and theirs come so.
namespace mii_qr {
struct Aes {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    Aes() {
        static const auto of_the_user = aes_keys::normal_key(aes_keys::load(), 0x31); // aes_keys.txt; without it, no friend's face
        if (!of_the_user) return;
        auto KEY = *of_the_user;
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) return;
        BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t *>(BCRYPT_CHAIN_MODE_ECB)),
                          sizeof BCRYPT_CHAIN_MODE_ECB, 0);
        BCryptGenerateSymmetricKey(alg, &key, nullptr, 0, KEY.data(), ULONG(KEY.size()), 0);
    }
    ~Aes() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
    void block(const uint8_t in[16], uint8_t out[16]) const {
        ULONG done = 0;
        BCryptEncrypt(key, const_cast<PUCHAR>(in), 16, nullptr, nullptr, 0, out, 16, &done, 0);
    }
    // CCM's counter block i
    void counter(const uint8_t nonce[8], uint32_t i, uint8_t out[16]) const {
        uint8_t b[16] = {0x02};
        std::memcpy(b + 1, nonce, 8);
        b[13] = uint8_t(i >> 16), b[14] = uint8_t(i >> 8), b[15] = uint8_t(i);
        block(b, out);
    }
    void ctr(const uint8_t nonce[8], uint8_t *data, size_t size) const {
        for (size_t pos = 0; pos < size; pos += 16) {
            uint8_t stream[16];
            counter(nonce, uint32_t(pos / 16 + 1), stream);
            for (size_t k = 0; k < 16 && pos + k < size; k++) data[pos + k] ^= stream[k];
        }
    }
    // the MAC of 0x58 bytes and 8 zeros
    void mac(const uint8_t nonce[8], const uint8_t *plain, uint8_t out[16]) const {
        uint8_t x[16] = {0x3A};
        std::memcpy(x + 1, nonce, 8);
        x[15] = 0x60;
        block(x, x);
        uint8_t data[0x60] = {};
        std::memcpy(data, plain, 0x58);
        for (size_t pos = 0; pos < sizeof data; pos += 16) {
            for (int k = 0; k < 16; k++) x[k] ^= data[pos + k];
            block(x, x);
        }
        uint8_t s0[16];
        counter(nonce, 0, s0);
        for (int k = 0; k < 16; k++) out[k] = x[k] ^ s0[k];
    }
};
} // namespace mii_qr

// our Mii (0x60 bytes) as the server keeps it (0x70)
Bytes mii_encrypt(const Bytes &mii) {
    if (mii.size() != 0x60) return mii;
    const mii_qr::Aes aes;
    if (!aes.key) return mii;
    const uint8_t *nonce = mii.data() + 0xC;
    uint8_t plain[0x58];
    std::memcpy(plain, mii.data(), 0xC);
    std::memcpy(plain + 0xC, mii.data() + 0x14, 0x4C);
    uint8_t tag[16];
    aes.mac(nonce, plain, tag);
    Bytes out(nonce, nonce + 8);
    aes.ctr(nonce, plain, sizeof plain);
    out.insert(out.end(), plain, plain + sizeof plain);
    out.insert(out.end(), tag, tag + 16);
    return out;
}

// a friend's Mii as the server gives it: decrypted and checked; one in the clear (as this client
// sent it before) as it is
Bytes friend_mii(const Bytes &in) {
    if (in.size() >= 0x60 && in[0] == 3) return Bytes(in.begin(), in.begin() + 0x60);
    if (in.size() != 0x70) return {};
    const mii_qr::Aes aes;
    if (!aes.key) return {};
    uint8_t plain[0x58], tag[16];
    std::memcpy(plain, in.data() + 8, 0x58);
    aes.ctr(in.data(), plain, sizeof plain);
    aes.mac(in.data(), plain, tag);
    if (std::memcmp(tag, in.data() + 0x60, 16) != 0) {
        LOG("friends: a friend's Mii with a wrong MAC");
        return {};
    }
    Bytes out(plain, plain + 0xC);
    out.insert(out.end(), in.begin(), in.begin() + 8);
    out.insert(out.end(), plain + 0xC, plain + 0x58);
    return out;
}
Bytes hmac_md5(const Bytes &key, const Bytes &d) { return hash(BCRYPT_MD5_ALGORITHM, d, &key); }
Bytes sha1(const Bytes &d) { return hash(BCRYPT_SHA1_ALGORITHM, d); }
Bytes bytes_of(const std::string &s) { return Bytes(s.begin(), s.end()); }

struct Rc4 {
    uint8_t s[256];
    uint8_t i = 0, j = 0;
    void key(const Bytes &k) {
        for (int n = 0; n < 256; n++) s[n] = uint8_t(n);
        uint8_t jj = 0;
        for (int n = 0; n < 256; n++) {
            jj = uint8_t(jj + s[n] + k[n % k.size()]);
            std::swap(s[n], s[jj]);
        }
        i = j = 0;
    }
    void apply(uint8_t *data, size_t size) {
        for (size_t n = 0; n < size; n++) {
            i = uint8_t(i + 1);
            j = uint8_t(j + s[i]);
            std::swap(s[i], s[j]);
            data[n] ^= s[uint8_t(s[i] + s[j])];
        }
    }
};

Bytes rc4(const Bytes &key, Bytes data) {
    Rc4 r;
    r.key(key);
    r.apply(data.data(), data.size());
    return data;
}

// Kerberos: RC4, then HMAC-MD5 of the encrypted data appended
bool kerberos_decrypt(const Bytes &key, const Bytes &in, Bytes &out) {
    if (in.size() < 16) return false;
    const Bytes body(in.begin(), in.end() - 16);
    const Bytes mac = hmac_md5(key, body);
    if (!std::equal(mac.begin(), mac.end(), in.end() - 16)) return false;
    out = rc4(key, body);
    return true;
}
Bytes kerberos_encrypt(const Bytes &key, const Bytes &plain) {
    Bytes out = rc4(key, plain);
    const Bytes mac = hmac_md5(key, out);
    out.insert(out.end(), mac.begin(), mac.end());
    return out;
}

// the 3DS friends server's key derivation: MD5 of the password, 65000 + pid % 1024 times
Bytes derive_key(const std::string &password, uint32_t pid) {
    Bytes key = bytes_of(password);
    for (uint32_t i = 0; i < 65000 + pid % 1024; i++) key = md5(key);
    return key;
}

} // namespace

uint64_t friend_code(uint32_t pid) {
    const Bytes digest = sha1(Bytes{uint8_t(pid), uint8_t(pid >> 8), uint8_t(pid >> 16), uint8_t(pid >> 24)});
    return uint64_t(digest.empty() ? 0 : digest[0] >> 1) << 32 | pid;
}

namespace {

// ---- Nintendo's base64 (+ / = are . - *) ----

std::string b64encode(const Bytes &data) {
    static const char *table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        uint32_t v = uint32_t(data[i]) << 16;
        if (i + 1 < data.size()) v |= uint32_t(data[i + 1]) << 8;
        if (i + 2 < data.size()) v |= data[i + 2];
        out += table[v >> 18 & 63];
        out += table[v >> 12 & 63];
        out += i + 1 < data.size() ? table[v >> 6 & 63] : '*';
        out += i + 2 < data.size() ? table[v & 63] : '*';
    }
    return out;
}
std::string b64encode(const std::string &s) { return b64encode(bytes_of(s)); }

Bytes b64decode(const std::string &text) {
    Bytes out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : text) {
        int d;
        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '.' || c == '+') d = 62;
        else if (c == '-' || c == '/') d = 63;
        else continue; // '*' / '=' padding
        v = v << 6 | uint32_t(d);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(uint8_t(v >> bits));
        }
    }
    return out;
}

// ---- NASC ----

std::wstring widen(const std::string &s) { return std::wstring(s.begin(), s.end()); }

using client_cert::ClientCertificate; // client_cert.h

// POST https://host/ac: fields Nintendo-base64 encoded; the answer decoded the same way
bool nasc_post(const std::string &host, const ClientCertificate &cert, const std::vector<std::pair<std::string, Bytes>> &fields,
               std::map<std::string, std::string> &answer, std::string &error, uint32_t game_id = 0x3200) {
    std::string body;
    for (const auto &[k, v] : fields) {
        if (!body.empty()) body += '&';
        body += k + "=" + b64encode(v);
    }
    HINTERNET session = WinHttpOpen(L"CTR FPD/0010", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return error = "WinHttpOpen", false;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1;
    WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 15000);
    HINTERNET connection = connect_outside(session, widen(host).c_str(), INTERNET_DEFAULT_HTTPS_PORT);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"POST", L"/ac", nullptr, WINHTTP_NO_REFERER,
                                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                   : nullptr;
    bool ok = false;
    if (request) {
        // the servers' certificates are Nintendo's own CA (or Pretendo's): not in Windows' store
        DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                      SECURITY_FLAG_IGNORE_CERT_DATE_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof flags);
        if (cert.context)
            WinHttpSetOption(request, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, const_cast<PCERT_CONTEXT>(cert.context),
                             sizeof(CERT_CONTEXT));
        else
            WinHttpSetOption(request, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, WINHTTP_NO_CLIENT_CERT_CONTEXT, 0);
        wchar_t id[9];
        std::swprintf(id, 9, L"%08X", game_id);
        const std::wstring headers = std::wstring(L"Content-Type: application/x-www-form-urlencoded\r\nX-GameId: ") + id + L"\r\n";
        if (!WinHttpSendRequest(request, headers.c_str(), DWORD(headers.size()), body.data(), DWORD(body.size()),
                                DWORD(body.size()), 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            error = "HTTPS request failed (" + std::to_string(GetLastError()) + ")";
        } else {
            std::string text;
            for (DWORD n = 0; WinHttpQueryDataAvailable(request, &n) && n;) {
                std::string chunk(n, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(request, chunk.data(), n, &got) || !got) break;
                text.append(chunk.data(), got);
            }
            size_t at = 0;
            while (at < text.size()) {
                size_t end = text.find('&', at);
                if (end == std::string::npos) end = text.size();
                const std::string pair = text.substr(at, end - at);
                const size_t eq = pair.find('=');
                if (eq != std::string::npos) {
                    std::string value = pair.substr(eq + 1);
                    while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.pop_back();
                    const Bytes decoded = b64decode(value);
                    // the token stays as sent (it goes back to the friends server as it is)
                    answer[pair.substr(0, eq)] = pair.substr(0, eq) == "token" ? value : std::string(decoded.begin(), decoded.end());
                }
                at = end + 1;
            }
            ok = true;
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

// ---- NEX data streams (friends: no structure headers, 4-byte PIDs) ----

struct Out {
    Bytes b;
    Out &u8(uint8_t v) { return b.push_back(v), *this; }
    Out &u16(uint16_t v) { return u8(uint8_t(v)).u8(uint8_t(v >> 8)); }
    Out &u32(uint32_t v) { return u16(uint16_t(v)).u16(uint16_t(v >> 16)); }
    Out &u64(uint64_t v) { return u32(uint32_t(v)).u32(uint32_t(v >> 32)); }
    Out &boolean(bool v) { return u8(v ? 1 : 0); }
    Out &raw(const Bytes &d) { return b.insert(b.end(), d.begin(), d.end()), *this; }
    Out &string(const std::string &s) {
        u16(uint16_t(s.size() + 1));
        b.insert(b.end(), s.begin(), s.end());
        return u8(0);
    }
    Out &buffer(const Bytes &d) { return u32(uint32_t(d.size())).raw(d); }
    // DataHolder: the structure's name, then its data in a buffer, with its size + 4 before
    Out &holder(const std::string &name, const Bytes &data) { return string(name).u32(uint32_t(data.size() + 4)).buffer(data); }
};

struct In {
    const Bytes &b;
    size_t at = 0;
    bool bad = false;
    explicit In(const Bytes &d) : b(d) {}
    bool need(size_t n) {
        if (at + n > b.size()) bad = true;
        return !bad;
    }
    uint8_t u8() { return need(1) ? b[at++] : 0; }
    uint16_t u16() { const uint16_t lo = u8(); return uint16_t(lo | u8() << 8); }
    uint32_t u32() { const uint32_t lo = u16(); return lo | uint32_t(u16()) << 16; }
    uint64_t u64() { const uint64_t lo = u32(); return lo | uint64_t(u32()) << 32; }
    Bytes raw(size_t n) {
        if (!need(n)) return {};
        Bytes out(b.begin() + long(at), b.begin() + long(at + n));
        at += n;
        return out;
    }
    std::string string() {
        const uint16_t n = u16();
        const Bytes s = raw(n);
        return s.empty() ? std::string() : std::string(s.begin(), s.end() - 1);
    }
    Bytes buffer() { return raw(u32()); }
    bool eof() const { return at >= b.size(); }
};

// prudps:/address=1.2.3.4;port=60001;CID=1;PID=2;sid=1;stream=10;type=2
std::map<std::string, std::string> station(const std::string &url) {
    std::map<std::string, std::string> out;
    const size_t start = url.find(":/");
    size_t at = start == std::string::npos ? 0 : start + 2;
    while (at < url.size()) {
        size_t end = url.find(';', at);
        if (end == std::string::npos) end = url.size();
        const std::string pair = url.substr(at, end - at);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos) out[pair.substr(0, eq)] = pair.substr(eq + 1);
        at = end + 1;
    }
    return out;
}

// ---- PRUDP V0 (flags in 12 bits, 1-byte checksum, data signed with HMAC-MD5(MD5(access key))) ----

// What the friends module of every console says to that server, from the user's own: <dist>/keys/friends.txt
// (prepare_console.py) or the module itself in the source tree's dumps.
struct FriendsModule {
    std::string guest, access; // the guest's password, the server's access key
    FriendsModule() {
        char both[20] = {};
        const std::filesystem::path dist = places::dist();
        if (!std::ifstream(dist / "keys" / "friends.txt", std::ios::binary).read(both, 20)) {
            std::ifstream module(dist.parent_path() / "system_dumps/sysmodules/0004013000003202/exefs/code.bin", std::ios::binary);
            module.seekg(2708), module.read(both, 12), module.seekg(2724), module.read(both + 12, 8);
            if (!module) return;
        }
        guest.assign(both, 12), access.assign(both + 12, 8);
    }
};
const FriendsModule &friends_module() {
    static const FriendsModule m;
    return m;
}
constexpr uint8_t SYN = 0, CONNECT = 1, DATA = 2, DISCONNECT = 3, PING = 4;
constexpr uint16_t ACK = 1, RELIABLE = 2, NEED_ACK = 4, HAS_SIZE = 8;
constexpr size_t FRAGMENT = 962;

struct Packet {
    uint8_t source = 0, dest = 0, type = 0, session = 0, fragment = 0;
    uint16_t flags = 0, id = 0;
    uint32_t signature = 0, connection_signature = 0;
    Bytes payload;
};

uint8_t checksum(const uint8_t *data, size_t size) {
    uint32_t sum = 0;
    for (const char c : friends_module().access) sum += uint8_t(c);
    uint32_t words = 0;
    size_t i = 0;
    for (; i + 4 <= size; i += 4) {
        uint32_t w;
        std::memcpy(&w, data + i, 4);
        words += w;
    }
    for (; i < size; i++) sum += data[i];
    for (int k = 0; k < 4; k++) sum += (words >> (8 * k)) & 0xFF;
    return uint8_t(sum);
}

uint32_t data_signature(const Bytes &payload) {
    if (payload.empty()) return 0x12345678;
    const Bytes mac = hmac_md5(md5(bytes_of(friends_module().access)), payload);
    uint32_t v;
    std::memcpy(&v, mac.data(), 4);
    return v;
}

Bytes encode(const Packet &p) {
    Out o;
    o.u8(p.source).u8(p.dest).u16(uint16_t(p.type | p.flags << 4)).u8(p.session).u32(p.signature).u16(p.id);
    if (p.type == SYN || p.type == CONNECT) o.u32(p.connection_signature);
    if (p.type == DATA) o.u8(p.fragment);
    if (p.flags & HAS_SIZE) o.u16(uint16_t(p.payload.size()));
    o.raw(p.payload);
    o.u8(checksum(o.b.data(), o.b.size()));
    return o.b;
}

std::vector<Packet> decode(const Bytes &data) {
    std::vector<Packet> out;
    In in(data);
    while (!in.eof() && !in.bad) {
        const size_t start = in.at;
        Packet p;
        p.source = in.u8();
        p.dest = in.u8();
        const uint16_t tf = in.u16();
        p.type = uint8_t(tf & 0xF);
        p.flags = uint16_t(tf >> 4);
        p.session = in.u8();
        p.signature = in.u32();
        p.id = in.u16();
        if (p.type == SYN || p.type == CONNECT) p.connection_signature = in.u32();
        if (p.type == DATA) p.fragment = in.u8();
        size_t size = (p.flags & HAS_SIZE) ? in.u16() : (data.size() > in.at ? data.size() - in.at - 1 : 0);
        p.payload = in.raw(size);
        if (in.bad || !in.need(1)) break;
        if (checksum(data.data() + start, in.at - start) != data[in.at]) {
            LOG("friends: packet with a bad checksum dropped");
            break;
        }
        in.at++;
        out.push_back(std::move(p));
    }
    return out;
}

class Connection {
public:
    explicit Connection(std::atomic<bool> &stopping) : stopping_(stopping) {}
    ~Connection() { close(); }

    // SYN, then CONNECT with `request` (empty for the authentication server); the secure server
    // answers check + 1
    bool open(const std::string &host, uint16_t port, uint8_t stream_id, const Bytes &key, const Bytes &request,
              uint32_t check, std::string &error) {
        addrinfo hints{}, *found = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) || !found)
            return error = "can't resolve " + host, false;
        std::memcpy(&remote_, found->ai_addr, sizeof remote_);
        freeaddrinfo(found);
        socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socket_ == INVALID_SOCKET || ::connect(socket_, reinterpret_cast<sockaddr *>(&remote_), sizeof remote_))
            return error = "UDP socket", false;
        remote_port_ = uint8_t(0xA0 | (stream_id & 0xF)); // stream type 10 (RVSecure)
        session_ = uint8_t(std::random_device{}() & 0xFF);
        send_rc4_.key(key);
        recv_rc4_.key(key);

        Packet syn;
        syn.type = SYN;
        syn.flags = NEED_ACK;
        syn.session = 0;
        if (!handshake(syn, SYN)) return error = "no answer from " + host + ":" + std::to_string(port), false;
        remote_signature_ = got_.connection_signature;

        Packet connect;
        connect.type = CONNECT;
        connect.flags = RELIABLE | NEED_ACK | HAS_SIZE;
        connect.id = next_reliable_++;
        connect.session = session_;
        connect.connection_signature = own_signature();
        connect.payload = request;
        if (!handshake(connect, CONNECT)) return error = "the server didn't accept the connection", false;
        remote_session_ = got_.session;
        if (!request.empty()) {
            In in(got_.payload);
            const uint32_t size = in.u32(), value = in.u32();
            if (in.bad || size != 4 || value != check + 1) return error = "the secure server's answer didn't check", false;
        }
        connected_ = true;
        last_ping_ = Clock::now();
        return true;
    }

    void close() {
        if (socket_ == INVALID_SOCKET) return;
        if (connected_) {
            Packet bye;
            bye.type = DISCONNECT;
            for (int i = 0; i < 3; i++) send_packet(bye);
        }
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
        connected_ = false;
    }

    bool connected() const { return connected_; }

    void send(const Bytes &message) {
        for (size_t at = 0; at < message.size() || at == 0; at += FRAGMENT) {
            const size_t n = std::min(FRAGMENT, message.size() - at);
            Packet p;
            p.type = DATA;
            p.flags = RELIABLE | NEED_ACK | HAS_SIZE;
            p.id = next_reliable_++;
            p.fragment = at + n >= message.size() ? 0 : uint8_t(at / FRAGMENT + 1);
            p.payload.assign(message.begin() + long(at), message.begin() + long(at + n));
            send_rc4_.apply(p.payload.data(), p.payload.size());
            send_reliable(p);
            if (message.empty()) break;
        }
    }

    // waits up to `ms` for one whole message (reassembled, decrypted), keeping the connection alive
    bool receive(Bytes &message, int ms) {
        const auto until = Clock::now() + std::chrono::milliseconds(ms);
        while (connected_ && !stopping_) {
            if (!messages_.empty()) {
                message = std::move(messages_.front());
                messages_.pop_front();
                return true;
            }
            const auto now = Clock::now();
            if (now >= until) return false;
            service(int(std::min<long long>(100, std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count())));
        }
        return false;
    }

    sockaddr_in local() const {
        sockaddr_in a{};
        int size = sizeof a;
        getsockname(socket_, reinterpret_cast<sockaddr *>(&a), &size);
        return a;
    }

private:
    struct Unacked {
        Packet packet;
        Clock::time_point sent;
        int tries = 0;
    };

    std::atomic<bool> &stopping_;
    SOCKET socket_ = INVALID_SOCKET;
    sockaddr_in remote_{};
    uint8_t local_port_ = 0xAF, remote_port_ = 0xA1, session_ = 0, remote_session_ = 0;
    uint32_t remote_signature_ = 0;
    uint16_t next_reliable_ = 1, next_ping_ = 1, expected_ = 1;
    Rc4 send_rc4_, recv_rc4_;
    bool connected_ = false;
    Packet got_;
    std::map<uint16_t, Unacked> unacked_;
    std::map<uint16_t, Packet> early_;
    Bytes fragments_;
    std::deque<Bytes> messages_;
    Clock::time_point last_ping_;

    uint32_t own_signature() const {
        Bytes addr(6);
        std::memcpy(addr.data(), &remote_.sin_addr, 4);
        std::memcpy(addr.data() + 4, &remote_.sin_port, 2); // network order: big endian
        const Bytes digest = md5(addr);
        return uint32_t(digest[3]) | uint32_t(digest[2]) << 8 | uint32_t(digest[1]) << 16 | uint32_t(digest[0]) << 24;
    }

    void send_packet(Packet p) {
        p.source = local_port_;
        p.dest = remote_port_;
        if (p.type != SYN) p.session = session_;
        if (p.type == DATA) p.signature = data_signature(p.payload);
        else if (p.type != SYN) p.signature = remote_signature_;
        const Bytes wire = encode(p);
        ::send(socket_, reinterpret_cast<const char *>(wire.data()), int(wire.size()), 0);
    }

    void send_reliable(const Packet &p) {
        send_packet(p);
        unacked_[p.id] = {p, Clock::now(), 0};
    }

    bool handshake(Packet p, uint8_t type) {
        for (int tries = 0; tries < 5 && !stopping_; tries++) {
            send_packet(p);
            const auto until = Clock::now() + std::chrono::milliseconds(1500);
            while (Clock::now() < until && !stopping_) {
                Bytes data;
                if (!read(data, 200)) continue;
                for (Packet &r : decode(data))
                    if (r.type == type && (r.flags & ACK)) {
                        got_ = std::move(r);
                        if (type == CONNECT) unacked_.erase(p.id);
                        return true;
                    }
            }
        }
        return false;
    }

    bool read(Bytes &data, int ms) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(socket_, &set);
        timeval tv{ms / 1000, (ms % 1000) * 1000};
        if (select(0, &set, nullptr, nullptr, &tv) <= 0) return false;
        data.resize(2048);
        const int n = recv(socket_, reinterpret_cast<char *>(data.data()), int(data.size()), 0);
        if (n <= 0) return false;
        data.resize(size_t(n));
        return true;
    }

    void ack(const Packet &p) {
        Packet a;
        a.type = p.type;
        a.flags = ACK;
        a.id = p.id;
        a.fragment = p.fragment;
        send_packet(a);
    }

    void service(int ms) {
        Bytes data;
        if (read(data, ms))
            for (Packet &p : decode(data)) handle(std::move(p));
        const auto now = Clock::now();
        for (auto it = unacked_.begin(); it != unacked_.end();) {
            if (now - it->second.sent > std::chrono::seconds(1)) {
                if (++it->second.tries > 8) {
                    LOG("friends: the server stopped answering");
                    connected_ = false;
                    return;
                }
                send_packet(it->second.packet);
                it->second.sent = now;
            }
            ++it;
        }
        if (now - last_ping_ > std::chrono::seconds(5)) {
            Packet ping;
            ping.type = PING;
            ping.flags = NEED_ACK;
            ping.id = next_ping_++;
            send_packet(ping);
            last_ping_ = now;
        }
    }

    void handle(Packet p) {
        if (p.flags & ACK) {
            if (p.type == DATA) unacked_.erase(p.id);
            return;
        }
        if (p.flags & NEED_ACK) ack(p);
        if (p.type == DISCONNECT) {
            LOG("friends: the server closed the connection");
            connected_ = false;
            return;
        }
        if (p.type != DATA || !(p.flags & RELIABLE)) return;
        if (int16_t(p.id - expected_) < 0 || early_.count(p.id)) return; // already seen
        early_[p.id] = std::move(p);
        // RC4 is one stream: decrypt in order
        while (early_.count(expected_)) {
            Packet q = std::move(early_[expected_]);
            early_.erase(expected_++);
            recv_rc4_.apply(q.payload.data(), q.payload.size());
            fragments_.insert(fragments_.end(), q.payload.begin(), q.payload.end());
            if (q.fragment == 0) {
                messages_.push_back(std::move(fragments_));
                fragments_.clear();
            }
        }
    }
};

// ---- RMC over a connection ----

struct Result {
    bool ok = false;
    uint32_t error = 0; // the server's error code; 0 when it didn't answer
    Bytes body;
};

class Rmc {
public:
    explicit Rmc(Connection &c) : c_(c) {}
    // a request answered while waiting for the response goes to `on_request`
    std::function<void(uint16_t protocol, uint32_t method, const Bytes &body)> on_request;

    Result call(uint16_t protocol, uint32_t method, const Bytes &body, int ms = 10000) {
        const uint32_t id = ++call_id_;
        Out o;
        if (protocol < 0x80) o.u8(uint8_t(protocol | 0x80));
        else o.u8(0xFF).u16(protocol);
        o.u32(id).u32(method).raw(body);
        Out m;
        m.u32(uint32_t(o.b.size())).raw(o.b);
        c_.send(m.b);
        Result r;
        const auto until = Clock::now() + std::chrono::milliseconds(ms);
        while (Clock::now() < until) {
            Bytes message;
            if (!c_.receive(message, 200)) {
                if (!c_.connected()) return r;
                continue;
            }
            Result got;
            uint32_t got_id = 0;
            if (dispatch(message, got, got_id) && got_id == id) return got;
        }
        return r;
    }

    // notifications and the like, between calls
    void poll(int ms) {
        Bytes message;
        if (c_.receive(message, ms)) {
            Result ignored;
            uint32_t id;
            dispatch(message, ignored, id);
        }
    }

private:
    Connection &c_;
    uint32_t call_id_ = 0;

    // a response fills `out`; a request from the server is answered (success, nothing in it)
    bool dispatch(const Bytes &message, Result &out, uint32_t &id) {
        In in(message);
        in.u32();
        const uint8_t first = in.u8();
        uint16_t protocol = first & 0x7F;
        if (protocol == 0x7F) protocol = in.u16();
        if (first & 0x80) {
            const uint32_t call = in.u32(), method = in.u32();
            const Bytes body(message.begin() + long(in.at), message.end());
            if (on_request) on_request(protocol, method, body);
            Out o;
            if (protocol < 0x80) o.u8(uint8_t(protocol));
            else o.u8(0x7F).u16(protocol);
            o.boolean(true).u32(call).u32(method | 0x8000);
            Out m;
            m.u32(uint32_t(o.b.size())).raw(o.b);
            c_.send(m.b);
            return false;
        }
        if (in.u8()) {
            id = in.u32();
            in.u32();
            out.ok = true;
            out.body.assign(message.begin() + long(in.at), message.end());
        } else {
            out.error = in.u32();
            id = in.u32();
        }
        return !in.bad;
    }
};

// ---- the client ----

constexpr uint16_t TICKET_GRANTING = 10, SECURE_CONNECTION = 11, ACCOUNT_MANAGEMENT = 25, NOTIFICATIONS = 100,
                   FRIENDS = 101;

class Client {
public:
    ~Client() { stop(); }

    // the first time, and again a minute after a failed attempt (the login server limits how often
    // a console may try)
    void start(const HomeFriendsIdentity &id) {
        std::lock_guard lk(m_);
        identity_ = id;
        if (thread_.joinable()) {
            if (!finished_ || state_ != State::Failed || Clock::now() - finished_at_ < std::chrono::seconds(60)) return;
            thread_.join();
        }
        stopping_ = false;
        finished_ = false;
        thread_ = std::thread([this] {
            run();
            std::lock_guard lk(m_);
            finished_ = true;
            finished_at_ = Clock::now();
        });
    }

    void stop() {
        stopping_ = true;
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    State state() {
        std::lock_guard lk(m_);
        return state_;
    }
    uint32_t pid() {
        std::lock_guard lk(m_);
        return account_.pid;
    }
    uint32_t last_error() {
        std::lock_guard lk(m_);
        return last_error_;
    }
    std::vector<Friend> list() {
        std::lock_guard lk(m_);
        return friends_;
    }
    uint32_t subscribe(HomeFriendsCallback f, void *user) {
        std::lock_guard lk(callbacks_lock_);
        callbacks_.push_back({++next_callback_, f, user});
        return next_callback_;
    }
    // waits for the callbacks being called: none of it runs after this returns. The callbacks are
    // called without the lock (they take the module's kernel lock, which a guest thread may hold
    // while it subscribes)
    void unsubscribe(uint32_t id) {
        std::unique_lock lk(callbacks_lock_);
        callbacks_.erase(std::remove_if(callbacks_.begin(), callbacks_.end(), [&](const Callback &c) { return c.id == id; }),
                         callbacks_.end());
        callbacks_idle_.wait(lk, [&] { return calling_ == 0; });
    }
    // AddFriendByPrincipalID on the client's thread; add_result tells how it went (frd's
    // AddFriendOnline signals its event only then)
    void add(uint32_t pid) {
        {
            std::lock_guard lk(m_);
            if (state_ != State::Online) {
                adds_[pid] = ADD_OFFLINE;
            } else {
                adds_[pid] = HOME_FRIENDS_ADD_PENDING;
                tasks_.push_back([this, pid] { do_add(pid); });
                cv_.notify_all();
            }
        }
        // no changed() here: the caller is a guest thread with its module's kernel lock, which
        // the callbacks take; frd reads add_result right after
    }
    uint32_t add_result(uint32_t pid) {
        std::lock_guard lk(m_);
        const auto it = adds_.find(pid);
        return it == adds_.end() ? HOME_FRIENDS_ADD_PENDING : it->second;
    }
    void remove(uint32_t pid) { queue([this, pid] { do_remove(pid); }); }
    std::string password() {
        std::lock_guard lk(m_);
        return account_.pid ? account_.password : "";
    }
    // the real login server is asked once each time a game goes online, and the game shows what it says
    void game_login(const HomeFriendsGame &game) {
        uint32_t number;
        {
            std::lock_guard lk(m_);
            number = ++game_number_;
            game_answered_ = false;
        }
        std::thread([this, game, number] {
            const HomeFriendsGameAnswer answer = ask_for_game(game);
            {
                std::lock_guard lk(m_);
                if (number != game_number_) return; // another was asked for meanwhile
                game_answer_ = answer;
                game_answered_ = true;
            }
            changed();
        }).detach(); // this DLL is never unloaded
    }
    bool game_answer(HomeFriendsGameAnswer &out) {
        std::lock_guard lk(m_);
        if (game_answered_) out = game_answer_;
        return game_answered_;
    }

private:
    struct Account {
        uint32_t pid = 0;
        std::string hmac, password;
    };

    std::mutex m_;
    std::condition_variable cv_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    State state_ = State::Offline;
    uint32_t last_error_ = 0;
    Settings settings_;
    Account account_;
    std::vector<Friend> friends_;
    std::deque<std::function<void()>> tasks_;
    uint32_t game_number_ = 0;
    bool game_answered_ = false;
    HomeFriendsGameAnswer game_answer_{};
    std::map<uint32_t, uint32_t> adds_; // pid -> how its AddFriendByPrincipalID went
    // frd's results: not online (as GetLastResponseResult gives it), and the server refused
    static constexpr uint32_t ADD_OFFLINE = 0xC8A0F000u, ADD_REFUSED = 0xC8A0F001u;
    struct Callback {
        uint32_t id;
        HomeFriendsCallback f;
        void *user;
    };
    std::mutex callbacks_lock_;
    std::condition_variable callbacks_idle_;
    int calling_ = 0;
    std::vector<Callback> callbacks_;
    uint32_t next_callback_ = 0;
    HomeFriendsIdentity identity_{};
    bool finished_ = false;
    Clock::time_point finished_at_;

    HomeFriendsIdentity identity() {
        std::lock_guard lk(m_);
        return identity_;
    }
    Bytes lfcs_;
    ClientCertificate cert_;
    std::string token_;
    Rmc *rmc_ = nullptr;

    void queue(std::function<void()> f) {
        std::lock_guard lk(m_);
        tasks_.push_back(std::move(f));
        cv_.notify_all();
    }

    void set_state(State s, uint32_t error = 0) {
        {
            std::lock_guard lk(m_);
            state_ = s;
            if (error) last_error_ = error;
        }
        if (s == State::Failed) note_failure();
        changed();
    }

    // The login server limits how often a console tries: after a failure the next try waits a
    // minute, also when the program starts again (<data>/friends/<host>.failed: when it failed)
    std::filesystem::path failure_file() const {
        return data_directory() / "friends" / (settings_.nasc_host + ".failed");
    }
    void note_failure() {
        std::error_code ec;
        std::filesystem::create_directories(failure_file().parent_path(), ec);
        std::ofstream(failure_file(), std::ios::trunc) << time(nullptr) << '\n';
    }
    // false if it stopped while waiting
    bool wait_after_failure() {
        long long failed = 0;
        std::ifstream(failure_file()) >> failed;
        const long long left = failed + 60 - (long long)time(nullptr);
        if (failed <= 0 || left <= 0) return true;
        LOG("friends: the last login failed %lld s ago: waiting %lld s before trying again", 60 - left, left);
        for (long long i = 0; i < left * 10 && !stopping_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return !stopping_;
    }

    void changed() {
        std::vector<Callback> callbacks;
        {
            std::lock_guard lk(callbacks_lock_);
            callbacks = callbacks_;
            calling_++;
        }
        for (const Callback &c : callbacks) c.f(c.user);
        std::lock_guard lk(callbacks_lock_);
        if (--calling_ == 0) callbacks_idle_.notify_all();
    }

    std::filesystem::path account_file() const { return data_directory() / "friends" / (settings_.nasc_host + ".ini"); }

    void load_account() {
        const auto ini = read_ini(account_file());
        auto get = [&](const char *k) {
            const auto it = ini.find(k);
            return it == ini.end() ? std::string() : it->second;
        };
        account_.pid = uint32_t(std::strtoul(get("pid").c_str(), nullptr, 10));
        account_.hmac = get("pid_hmac");
        account_.password = get("password");
        friends_.clear();
        for (const auto &[k, v] : ini)
            if (k.rfind("friend", 0) == 0) {
                Friend f;
                f.pid = uint32_t(std::strtoul(v.c_str(), nullptr, 10));
                if (f.pid) friends_.push_back(f);
            }
    }

    void save_account() {
        std::error_code ec;
        std::filesystem::create_directories(account_file().parent_path(), ec);
        std::ofstream f(account_file(), std::ios::trunc);
        f << "# the friends account of this PC on " << settings_.nasc_host << "\n";
        f << "pid=" << account_.pid << "\npid_hmac=" << account_.hmac << "\npassword=" << account_.password << "\n";
        std::lock_guard lk(m_);
        for (size_t i = 0; i < friends_.size(); i++) f << "friend" << i << "=" << friends_[i].pid << "\n";
    }

    bool nasc(std::map<std::string, std::string> &answer, const HomeFriendsGame *game = nullptr) {
        char now[16];
        const time_t t = time(nullptr);
        tm local{};
        localtime_s(&local, &t);
        std::strftime(now, sizeof now, "%y%m%d%H%M%S", &local);
        const HomeFriendsIdentity id = identity();
        char lang[3], region[3];
        std::snprintf(lang, sizeof lang, "%02X", id.language);
        std::snprintf(region, sizeof region, "%02X", id.region);
        const char16_t *nickname = id.name;
        Bytes devname;
        for (int i = 0; i < 10 && nickname[i]; i++) devname.push_back(uint8_t(nickname[i])), devname.push_back(uint8_t(nickname[i] >> 8));
        std::mt19937 random{std::random_device{}()};
        char bssid[13];
        std::snprintf(bssid, sizeof bssid, "%06x%06x", unsigned(random() & 0xFFFFFF), unsigned(random() & 0xFFFFFF));
        std::vector<std::pair<std::string, Bytes>> fields = {
            {"gameid", bytes_of("00003200")}, {"sdkver", bytes_of("000000")}, {"titleid", bytes_of("0004013000003202")},
            {"gamecd", bytes_of("----")}, {"gamever", bytes_of("5400")}, {"mediatype", bytes_of("0")},
            {"makercd", bytes_of("00")}, {"unitcd", bytes_of("2")}, {"macadr", bytes_of(settings_.mac)},
            {"bssid", bytes_of(bssid)}, {"apinfo", bytes_of("01:0000000000")}, {"fcdcert", lfcs_},
            {"devname", devname}, {"servertype", bytes_of("L1")}, {"fpdver", bytes_of("0010")},
            {"devtime", bytes_of(now)}, {"lang", bytes_of(lang)}, {"region", bytes_of(region)},
            {"csnum", bytes_of(settings_.serial)}};
        if (account_.pid) {
            fields.push_back({"uidhmac", bytes_of(account_.hmac)});
            fields.push_back({"userid", bytes_of(std::to_string(account_.pid))});
        } else {
            fields.push_back({"passwd", bytes_of(account_.password)});
        }
        fields.push_back({"action", bytes_of(game && game->locator ? "SVCLOC" : "LOGIN")});
        Bytes ingame;
        for (int i = 0; game && i < 11 && game->name[i]; i++) ingame.push_back(uint8_t(game->name[i])), ingame.push_back(uint8_t(game->name[i] >> 8));
        if (game && game->locator) {
            fields.push_back({"keyhash", bytes_of(game->keyhash)});
            fields.push_back({"svc", bytes_of(game->svc)});
        } else {
            fields.push_back({"ingamesn", ingame});
        }
        if (game) {
            char gameid[9], sdk[8], title[17], version[5];
            std::snprintf(gameid, sizeof gameid, "%08X", game->server);
            std::snprintf(sdk, sizeof sdk, "%03u%03u", game->sdk_major, game->sdk_minor);
            std::snprintf(title, sizeof title, "%016llX", (unsigned long long)game->title);
            std::snprintf(version, sizeof version, "%04X", game->version);
            for (auto &[k, v] : fields) {
                if (k == "gameid") v = bytes_of(gameid);
                else if (k == "sdkver") v = bytes_of(sdk);
                else if (k == "titleid") v = bytes_of(title);
                else if (k == "gamecd") v = bytes_of(game->code);
                else if (k == "gamever") v = bytes_of(version);
                else if (k == "mediatype") v = bytes_of(std::to_string(game->media));
            }
        }
        std::string error;
        if (!nasc_post(settings_.nasc_host, cert_, fields, answer, error, game ? game->server : 0x3200)) {
            LOG("friends: NASC %s: %s", settings_.nasc_host.c_str(), error.c_str());
            return false;
        }
        LOG("friends: NASC %s answered returncd=%s retry=%s locator=%s", settings_.nasc_host.c_str(),
            answer["returncd"].c_str(), answer["retry"].c_str(), answer["locator"].c_str());
        return answer["returncd"] == "001";
    }

    HomeFriendsGameAnswer ask_for_game(const HomeFriendsGame &game) {
        HomeFriendsGameAnswer out{};
        const char *off = std::getenv("HOME_FRIENDS_OFFLINE");
        if (off && *off == '3') { // tests: what the closed servers answer, without asking them
            LOG("friends: HOME_FRIENDS_OFFLINE=3: game server %08x: returncd=110", game.server);
            out.result = 110, out.http = 200;
            return out;
        }
        if (state() != State::Online) return out;
        std::map<std::string, std::string> answer;
        LOG("friends: game %016llx (%s) asks for server %08x", (unsigned long long)game.title, game.code, game.server);
        nasc(answer, &game);
        if (answer.empty()) return out;
        out.http = 200;
        out.result = uint32_t(std::atoi(answer["returncd"].c_str()));
        if (game.locator) {
            std::snprintf(out.host, sizeof out.host, "%s", answer["svchost"].c_str());
            std::snprintf(out.token, sizeof out.token, "%s", answer["servicetoken"].c_str());
            out.statusdata = uint8_t(std::atoi(answer["statusdata"].c_str()));
        } else {
            const std::string locator = answer["locator"];
            const size_t colon = locator.rfind(':');
            std::snprintf(out.host, sizeof out.host, "%s", locator.substr(0, colon).c_str());
            if (colon != std::string::npos) out.port = uint16_t(std::atoi(locator.c_str() + colon + 1));
            std::snprintf(out.token, sizeof out.token, "%s", answer["token"].c_str());
        }
        // yyyymmddhhmmss as NEX packs it: second, minute << 6, hour << 12, day << 17, month << 22, year << 26
        unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
        if (std::sscanf(answer["datetime"].c_str(), "%4u%2u%2u%2u%2u%2u", &y, &mo, &d, &h, &mi, &s) == 6)
            out.time = uint64_t(s) | uint64_t(mi) << 6 | uint64_t(h) << 12 | uint64_t(d) << 17 | uint64_t(mo) << 22 | uint64_t(y) << 26;
        return out;
    }

    struct Session {
        uint32_t pid = 0, cid = 0;
        Bytes session_key, ticket;
        std::string host;
        uint16_t port = 0;
        uint8_t sid = 1;
    };

    // the authentication server: Login(username) and, if the ticket isn't for the secure server,
    // RequestTicket
    bool authenticate(const std::string &host, uint16_t port, const std::string &username, const std::string &password,
                      uint32_t pid_hint, Session &s) {
        Connection auth(stopping_);
        std::string error;
        if (!auth.open(host, port, 1, bytes_of("CD&ML"), {}, 0, error)) {
            LOG("friends: authentication server %s:%u: %s", host.c_str(), port, error.c_str());
            return false;
        }
        Rmc rmc(auth);
        Out req;
        req.string(username);
        Result r = rmc.call(TICKET_GRANTING, 1, req.b);
        if (!r.ok) {
            LOG("friends: Login(%s) failed: %08x", username.c_str(), r.error);
            return false;
        }
        In in(r.body);
        const uint32_t result = in.u32();
        s.pid = in.u32();
        const Bytes ticket = in.buffer();
        const std::string url = in.string();
        in.u32(); // special protocols
        in.string();
        if (result & 0x80000000) {
            LOG("friends: Login(%s): error %08x", username.c_str(), result);
            return false;
        }
        const auto st = station(url);
        const Bytes key = derive_key(password, s.pid ? s.pid : pid_hint);
        Bytes plain;
        if (!kerberos_decrypt(key, ticket, plain)) {
            LOG("friends: the ticket didn't decrypt (wrong password?)");
            return false;
        }
        In t(plain);
        s.session_key = t.raw(16);
        uint32_t target = t.u32();
        s.ticket = t.buffer();
        const uint32_t secure_pid = st.count("PID") ? uint32_t(std::stoul(st.at("PID"))) : 2;
        if (target != secure_pid) {
            Out rt;
            rt.u32(s.pid).u32(secure_pid);
            Result r2 = rmc.call(TICKET_GRANTING, 3, rt.b);
            In in2(r2.body);
            if (!r2.ok || (in2.u32() & 0x80000000) || !kerberos_decrypt(key, in2.buffer(), plain)) {
                LOG("friends: RequestTicket failed");
                return false;
            }
            In t2(plain);
            s.session_key = t2.raw(16);
            target = t2.u32();
            s.ticket = t2.buffer();
        }
        s.host = st.count("address") ? st.at("address") : host;
        s.port = st.count("port") ? uint16_t(std::stoul(st.at("port"))) : port;
        if (s.host == "0.0.0.1") s.host = host, s.port = port;
        s.sid = st.count("sid") ? uint8_t(std::stoul(st.at("sid"))) : 1;
        s.cid = st.count("CID") ? uint32_t(std::stoul(st.at("CID"))) : 1;
        return true;
    }

    bool open_secure(Connection &c, const Session &s) {
        const uint32_t check = std::random_device{}();
        Out inner;
        inner.u32(s.pid).u32(s.cid).u32(check);
        Out request;
        request.buffer(s.ticket).buffer(kerberos_encrypt(s.session_key, inner.b));
        std::string error;
        if (!c.open(s.host, s.port, s.sid, s.session_key, request.b, check, error)) {
            LOG("friends: secure server %s:%u: %s", s.host.c_str(), s.port, error.c_str());
            return false;
        }
        return true;
    }

    Bytes extra_info() const {
        Out data;
        uint64_t seed = 0;
        std::memcpy(&seed, lfcs_.data() + 0x108, 8);
        data.u64(seed).u32(0).string(token_);
        Out holder;
        holder.holder("AccountExtraInfo", data.b);
        return holder.b;
    }

    // a new account: the guest calls NintendoCreateAccount with the NASC token
    bool create_account(const std::string &host, uint16_t port) {
        Session s;
        if (!authenticate(host, port, "guest", friends_module().guest, 100, s)) return false;
        Connection secure(stopping_);
        if (!open_secure(secure, s)) return false;
        Rmc rmc(secure);
        Out req;
        req.string(std::to_string(0)).string(account_.password).u32(0).string("").raw(extra_info());
        Result r = rmc.call(ACCOUNT_MANAGEMENT, 0x1B, req.b);
        if (!r.ok) {
            LOG("friends: NintendoCreateAccount failed: %08x", r.error);
            return false;
        }
        In in(r.body);
        account_.pid = in.u32();
        account_.hmac = in.string();
        LOG("friends: new account, PID %u", account_.pid);
        save_account();
        return account_.pid != 0;
    }

    Bytes my_profile() {
        const HomeFriendsIdentity id = identity();
        uint64_t seed = 0;
        std::memcpy(&seed, lfcs_.data() + 0x108, 8);
        Out o;
        o.u8(id.region).u8(id.country).u8(0).u8(id.language).u8(2).u64(seed).string(settings_.mac).string(settings_.serial);
        return o.b;
    }

    Bytes my_mii() {
        const HomeFriendsIdentity id = identity();
        const uint8_t *mii = id.mii;
        const char16_t *name = id.name;
        std::string utf8;
        if (id.has_mii)
            for (int i = 0; i < 10 && name[i]; i++) {
                const char16_t c = name[i];
                if (c < 0x80) utf8 += char(c);
                else if (c < 0x800) utf8 += char(0xC0 | c >> 6), utf8 += char(0x80 | (c & 0x3F));
                else utf8 += char(0xE0 | c >> 12), utf8 += char(0x80 | (c >> 6 & 0x3F)), utf8 += char(0x80 | (c & 0x3F));
            }
        Out o;
        o.string(utf8).boolean(false).u8(0).buffer(mii_encrypt(Bytes(mii, mii + 0x60)));
        return o.b;
    }

    static Bytes presence(bool online) {
        Out o;
        o.u32(online ? 0x1FF : 0).u64(0).u16(0).string("").u32(0).u8(0).u32(0).u32(0).u32(0).u32(0).buffer({});
        return o.b;
    }

    void read_presences(In &in, bool online) {
        const uint32_t n = in.u32();
        std::lock_guard lk(m_);
        for (uint32_t i = 0; i < n && !in.bad; i++) {
            const uint32_t pid = in.u32();
            in.u32(); // changed flags
            const uint64_t title = in.u64();
            in.u16();
            in.string();
            in.u32();
            in.u8();
            in.u32();
            in.u32();
            in.u32();
            in.u32();
            in.buffer();
            for (Friend &f : friends_)
                if (f.pid == pid) f.online = online, f.playing = title;
        }
    }

    void refresh(Rmc &rmc) {
        std::vector<uint32_t> pids;
        {
            std::lock_guard lk(m_);
            for (const Friend &f : friends_) pids.push_back(f.pid);
        }
        uint64_t seed = 0;
        std::memcpy(&seed, lfcs_.data() + 0x108, 8);
        Out sync;
        sync.u64(seed).u32(uint32_t(pids.size()));
        for (uint32_t p : pids) sync.u32(p);
        sync.u32(uint32_t(pids.size()));
        for (size_t i = 0; i < pids.size(); i++) sync.u64(0);
        Result r = rmc.call(FRIENDS, 17, sync.b);
        if (r.ok) {
            In in(r.body);
            const uint32_t n = in.u32();
            std::lock_guard lk(m_);
            for (uint32_t i = 0; i < n && !in.bad; i++) {
                const uint32_t pid = in.u32();
                const uint64_t lfc = in.u64();
                const uint8_t type = in.u8();
                auto it = std::find_if(friends_.begin(), friends_.end(), [&](const Friend &f) { return f.pid == pid; });
                if (it == friends_.end()) {
                    friends_.push_back({});
                    it = friends_.end() - 1;
                    it->pid = pid;
                }
                it->local_friend_code = lfc;
                it->relationship = type;
            }
        } else {
            LOG("friends: SyncFriend failed: %08x", r.error);
        }
        Out p;
        {
            std::lock_guard lk(m_);
            p.u32(uint32_t(friends_.size()));
            for (const Friend &f : friends_) p.u32(f.pid);
        }
        r = rmc.call(FRIENDS, 22, p.b);
        if (r.ok) {
            In in(r.body);
            read_presences(in, true);
        }
        // their Miis and names (FriendInfo: pid, a date)
        Out m;
        {
            std::lock_guard lk(m_);
            m.u32(uint32_t(friends_.size()));
            for (const Friend &f : friends_) m.u32(f.pid).u64(0);
        }
        r = rmc.call(FRIENDS, 6, m.b);
        if (r.ok) {
            In in(r.body);
            const uint32_t n = in.u32();
            std::lock_guard lk(m_);
            for (uint32_t i = 0; i < n && !in.bad; i++) {
                const uint32_t pid = in.u32();
                const std::string name = in.string();
                in.u8();
                in.u8();
                const Bytes mii = friend_mii(in.buffer());
                in.u64();
                for (Friend &f : friends_)
                    if (f.pid == pid) {
                        f.name = name;
                        f.mii = mii;
                    }
            }
        }
        // what they show on their card (FriendPersistentInfo: pid, region, country, area, language,
        // platform, favorite GameKey {title, version}, comment, its date, friends since, last online)
        Out pi;
        {
            std::lock_guard lk(m_);
            pi.u32(uint32_t(friends_.size()));
            for (const Friend &f : friends_) pi.u32(f.pid);
        }
        r = rmc.call(FRIENDS, 25, pi.b);
        if (r.ok) {
            In in(r.body);
            const uint32_t n = in.u32();
            std::lock_guard lk(m_);
            for (uint32_t i = 0; i < n && !in.bad; i++) {
                const uint32_t pid = in.u32();
                const uint8_t region = in.u8(), country = in.u8(), area = in.u8(), language = in.u8(), platform = in.u8();
                const uint64_t favorite = in.u64();
                const uint16_t version = in.u16();
                const std::string comment = in.string();
                in.u64();
                in.u64();
                in.u64();
                if (in.bad) break;
                LOG("friends: %u: favorite %016llx v%u, region %u country %u language %u", pid,
                    (unsigned long long)favorite, version, region, country, language);
                for (Friend &f : friends_)
                    if (f.pid == pid) {
                        f.region = region, f.country = country, f.area = area, f.language = language;
                        f.platform = platform, f.favorite = favorite, f.favorite_version = version;
                        f.comment = comment;
                    }
            }
        } else {
            LOG("friends: GetFriendPersistentInfo failed: %08x", r.error);
        }
        save_account();
        changed();
    }

    void finish_add(uint32_t pid, uint32_t result) {
        {
            std::lock_guard lk(m_);
            adds_[pid] = result;
        }
        changed();
    }

    void do_add(uint32_t pid) {
        if (!rmc_) return finish_add(pid, ADD_OFFLINE);
        Out o;
        o.u64(0).u32(pid);
        Result r = rmc_->call(FRIENDS, 11, o.b);
        if (!r.ok) {
            LOG("friends: AddFriendByPrincipalID(%u) failed: %08x", pid, r.error);
            return finish_add(pid, ADD_REFUSED);
        }
        In in(r.body);
        Friend f;
        f.pid = in.u32();
        f.local_friend_code = in.u64();
        f.relationship = in.u8();
        LOG("friends: added %u (relationship %u)", f.pid, f.relationship);
        {
            std::lock_guard lk(m_);
            if (std::none_of(friends_.begin(), friends_.end(), [&](const Friend &x) { return x.pid == pid; }))
                friends_.push_back(f);
        }
        refresh(*rmc_);
        finish_add(pid, 0);
    }

    void do_remove(uint32_t pid) {
        if (rmc_) {
            Out o;
            o.u32(pid);
            const Result r = rmc_->call(FRIENDS, 14, o.b);
            if (!r.ok) LOG("friends: RemoveFriendByPrincipalID(%u) failed: %08x", pid, r.error);
        }
        {
            std::lock_guard lk(m_);
            friends_.erase(std::remove_if(friends_.begin(), friends_.end(), [&](const Friend &f) { return f.pid == pid; }),
                           friends_.end());
        }
        save_account();
        changed();
    }

    // protocol 100: a friend's presence, going offline, a new friendship...
    void notification(uint32_t, const Bytes &body) {
        In in(body);
        const uint32_t type = in.u32(), sender = in.u32();
        const std::string name = in.string();
        in.u32();
        const Bytes data = in.buffer();
        LOG("friends: notification %u from %u (%s)", type, sender, name.c_str());
        {
            std::lock_guard lk(m_);
            for (Friend &f : friends_)
                if (f.pid == sender) {
                    if (type == 1) f.online = true;
                    if (type == 10) f.online = false;
                    if (type == 7) f.relationship = 1;
                }
        }
        if (type == 7 || type == 5) queue([this] {
            if (rmc_) refresh(*rmc_);
        });
        changed();
    }

    void run() {
        settings_ = read_settings();
        lfcs_ = read_file(settings_.identity / "LocalFriendCodeSeed_B");
        if (const char *off = std::getenv("HOME_FRIENDS_OFFLINE"); off && *off == '2') {
            LOG("friends: HOME_FRIENDS_OFFLINE=2: the login fails (tests)");
            return set_state(State::Failed, 0xC8A0F000);
        }
        if (const char *off = std::getenv("HOME_FRIENDS_OFFLINE"); off && *off == '3') {
            LOG("friends: HOME_FRIENDS_OFFLINE=3: online without a server (tests)");
            return set_state(State::Online);
        }
        if (!settings_.enabled) {
            LOG("friends: friends_online=0: offline");
            return;
        }
        if (friends_module().access.empty()) {
            LOG("friends: no friends module of the console's: offline");
            return set_state(State::Failed);
        }
        if (lfcs_.size() != 0x110) {
            LOG("friends: no LocalFriendCodeSeed_B in %s", settings_.identity.string().c_str());
            return set_state(State::Failed);
        }
        if (settings_.serial.empty() || settings_.mac.size() != 12) {
            LOG("friends: console_serial= and console_mac= (12 hex digits) are needed in userdata/settings.ini");
            return set_state(State::Failed);
        }
        if (!cert_.load(settings_.identity)) LOG("friends: no client certificate (tools/extract_clcert.py): trying without it");
        set_state(State::Connecting);
        if (!wait_after_failure()) return set_state(State::Offline);
        load_account();
        if (!account_.pid && account_.password.empty()) {
            static const char *chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
            std::mt19937 random{std::random_device{}()};
            for (int i = 0; i < 16; i++) account_.password += chars[random() % 62];
            save_account();
        }
        std::map<std::string, std::string> answer;
        if (!nasc(answer)) return set_state(State::Failed, 0xC8A0F000 | uint32_t(std::atoi(answer["returncd"].c_str())));
        token_ = answer["token"];
        const std::string locator = answer["locator"];
        const size_t colon = locator.rfind(':');
        const std::string host = locator.substr(0, colon);
        const uint16_t port = uint16_t(std::atoi(locator.c_str() + colon + 1));
        if (!account_.pid) {
            if (!create_account(host, port)) return set_state(State::Failed);
            answer.clear();
            if (!nasc(answer)) return set_state(State::Failed);
            token_ = answer["token"];
        }
        Session s;
        if (!authenticate(host, port, std::to_string(account_.pid), account_.password, account_.pid, s))
            return set_state(State::Failed);
        Connection secure(stopping_);
        if (!open_secure(secure, s)) return set_state(State::Failed);
        Rmc rmc(secure);
        rmc.on_request = [this](uint16_t protocol, uint32_t method, const Bytes &body) {
            if (protocol == NOTIFICATIONS) notification(method, body);
        };
        const sockaddr_in local = secure.local();
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &local.sin_addr, ip, sizeof ip);
        Out reg;
        reg.u32(1).string(std::string("prudp:/address=") + ip + ";port=" + std::to_string(ntohs(local.sin_port)) +
                          ";natf=0;natm=0;pmp=0;sid=15;type=2;upnp=0");
        reg.raw(extra_info());
        Result r = rmc.call(SECURE_CONNECTION, 4, reg.b);
        if (!r.ok || (In(r.body).u32() & 0x80000000)) {
            LOG("friends: RegisterEx failed: %08x", r.error);
            return set_state(State::Failed);
        }
        rmc.call(FRIENDS, 1, my_profile());
        rmc.call(FRIENDS, 2, my_mii());
        // the card the Friend List made (my_card.h): preference, favorite game, comment
        const my_card::Card card = my_card::load(data_directory());
        rmc.call(FRIENDS, 5, Out().boolean(card.is_public).boolean(card.show_game).boolean(card.show_history).b);
        if (card.saved) {
            rmc.call(FRIENDS, 19, Out().u64(card.favorite.title).u16(uint16_t(card.favorite.version)).b); // UpdateFavoriteGameKey
            std::string comment;
            for (int i = 0; i < 16 && card.comment[i]; i++) {
                const char16_t c = card.comment[i];
                if (c < 0x80) comment += char(c);
                else if (c < 0x800) comment += char(0xC0 | c >> 6), comment += char(0x80 | (c & 0x3F));
                else comment += char(0xE0 | c >> 12), comment += char(0x80 | (c >> 6 & 0x3F)), comment += char(0x80 | (c & 0x3F));
            }
            rmc.call(FRIENDS, 20, Out().string(comment).b); // UpdateComment
        }
        Out p;
        p.raw(presence(true)).boolean(true);
        rmc.call(FRIENDS, 18, p.b);
        rmc_ = &rmc;
        LOG("friends: online as PID %u, friend code %012llu", account_.pid, (unsigned long long)friend_code(account_.pid) % 1000000000000ull);
        set_state(State::Online);
        refresh(rmc);
        auto next_refresh = Clock::now() + std::chrono::seconds(60);
        while (!stopping_ && secure.connected()) {
            std::function<void()> task;
            {
                std::lock_guard lk(m_);
                if (!tasks_.empty()) task = std::move(tasks_.front()), tasks_.pop_front();
            }
            if (task) task();
            rmc.poll(200);
            if (Clock::now() > next_refresh) refresh(rmc), next_refresh = Clock::now() + std::chrono::seconds(60);
        }
        rmc_ = nullptr;
        secure.close();
        set_state(stopping_ ? State::Offline : State::Failed);
    }
};

Client &client() {
    static Client c;
    return c;
}

struct Winsock {
    Winsock() {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
    }
};

} // namespace

} // namespace friends

extern "C" __declspec(dllexport) const HomeFriendsApi *home_friends_api() {
    using namespace friends;
    static Winsock winsock;
    static const HomeFriendsApi api = {
        HOME_FRIENDS_VERSION,
        [](const HomeFriendsIdentity *id) { client().start(*id); },
        [] { return int(client().state()); },
        [] { return client().pid(); },
        [] { return client().last_error(); },
        [](HomeFriendsEntry *out, uint32_t max) {
            const std::vector<Friend> list = client().list();
            for (uint32_t i = 0; i < max && i < list.size(); i++) {
                HomeFriendsEntry &e = out[i];
                e = {};
                e.pid = list[i].pid;
                e.relationship = list[i].relationship;
                e.online = list[i].online;
                e.local_friend_code = list[i].local_friend_code;
                e.playing = list[i].playing;
                std::snprintf(e.name, sizeof e.name, "%s", list[i].name.c_str());
                e.mii_size = uint32_t(std::min<size_t>(list[i].mii.size(), sizeof e.mii));
                std::memcpy(e.mii, list[i].mii.data(), e.mii_size);
                e.region = list[i].region, e.country = list[i].country, e.area = list[i].area;
                e.language = list[i].language, e.platform = list[i].platform;
                e.favorite = list[i].favorite, e.favorite_version = list[i].favorite_version;
                std::snprintf(e.comment, sizeof e.comment, "%s", list[i].comment.c_str());
            }
            return uint32_t(list.size());
        },
        [](uint32_t pid) { client().add(pid); },
        [](uint32_t pid) { client().remove(pid); },
        [](HomeFriendsCallback f, void *user) { return client().subscribe(f, user); },
        [](uint32_t id) { client().unsubscribe(id); },
        [](uint32_t pid) { return friend_code(pid); },
        [](uint32_t pid) { return client().add_result(pid); },
        [](char *out, uint32_t size) { std::snprintf(out, size, "%s", client().password().c_str()); },
        [](const HomeFriendsGame *game) { client().game_login(*game); },
        [](HomeFriendsGameAnswer *out) { return client().game_answer(*out); },
    };
    return &api;
}
