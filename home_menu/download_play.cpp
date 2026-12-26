// Download play (dlp:SRVR, dlp:FKCL, dlp:CLNT) on the console's wireless module (local_play.h).
// What the dlp system module does, from the protocol (3dbrew; the packets as consoles send them):
//   - a server hosts a UDS network with local communication id 0x2810 and, every 500 ms,
//     broadcasts 5 packets on data channel 1: the child program's id, sizes and names, and its
//     48x48 icon in four parts
//   - a client scans: it joins each such network as a spectator, takes the 5 packets and leaves
//     (dlp:FKCL is the "fake client" games with local play use to list groups; dlp:CLNT is the
//     Download Play application's, which also downloads)
//   - joining: the server authenticates the client (channel 2), the game starts the distribution:
//     a client that needs the child program gets it as the child's .cia in fragments of 1440 bytes,
//     in blocks of 182 fragments (each block asked for), then the server sends the passphrase of
//     the network the game will use next
// Each packet has a 16-byte header with a checksum keyed by the server's MAC: a value made with the
// console's download-play key (keyslot 0x39 with its key Y, the user's own aes_keys.txt) and an IV
// kept in the dlp system module's code (the user's dump; read here, never written down). Without
// them packets are still sent and accepted (another of these windows doesn't check), but a real
// console would refuse them.
// The child is the game's download-play content (content 2 of its .cia: dlp_child.cfa, written by
// tools/install_cia.py), whose RomFS holds <child id>.cia.
#include "local_play.h"
#include "native_build.h"
#include "room_client.h"
#include "titles.h"

#include "dump.h"
#include "log.h"
#include "memory.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <cstdlib>
#include <thread>

namespace hle {
bool console_username(char16_t name[11]); // hle/cfg.cpp
}

namespace hle::dlp {
namespace {

using air::Air;
using air::Clock;
using air::Mac;
using air::NodeInfo;
namespace fs = std::filesystem;

constexpr uint16_t WLAN_COMM_ID = 0x2810;
constexpr uint8_t BROADCAST_CHANNEL = 1, CLIENT_CHANNEL = 2;
constexpr uint32_t FRAGMENT = 1440, BLOCK = 182;
constexpr uint32_t BIND_SCAN = 0x7001, BIND_SERVER = 0x7002, BIND_CLIENT = 0x7003; // the module's own
constexpr uint32_t BIND_CAPACITY = 8u << 20; // inside the module: never drops
constexpr uint64_t CHILD_HIGH = 0x0004000100000000ull;
constexpr uint32_t TITLE_INFO_SIZE = 5032, SERVER_INFO_SIZE = 0x298;
constexpr uint32_t ERR_NO_DATA = 0xC880AFEF, ERR_TIMEOUT = 0xC920AFFE, ERR_STATE = 0xE0A0AC01, ERR_GENERIC = 0xFFFFFFFF;
constexpr uint8_t T_BROADCAST = 1, T_AUTH = 2, T_START_DIST = 3, T_DISTRIBUTE = 4, T_FINISH_DIST = 5, T_START_GAME = 6;

enum ClientStatus : uint32_t { C_INITIALIZED = 1, C_SCANNING = 2, C_JOINED = 5, C_DOWNLOADING = 6, C_WAIT_SERVER = 7, C_COMPLETE = 9, C_WAIT_ACCEPT = 64 };
enum ServerStatus : uint8_t { S_NONE = 0, S_INITIALIZED = 1, S_ACCEPTING = 2, S_WAIT_DIST = 6, S_DISTRIBUTING = 7, S_NEED_PASSPHRASE = 8, S_COMPLETE = 9 };

int ms_since(Clock::time_point t) {
    return int(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count());
}
uint16_t be16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint32_t le32(const uint8_t *p) { return uint32_t(p[0]) | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
void set16be(uint8_t *p, uint16_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
void set32be(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v); }
void set64be(uint8_t *p, uint64_t v) { set32be(p, uint32_t(v >> 32)), set32be(p + 4, uint32_t(v)); }
void set32le(uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4); }
uint32_t swap32(uint32_t v) { return _byteswap_ulong(v); }

std::string mac_text(const Mac &m) {
    char buf[18];
    std::snprintf(buf, sizeof buf, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    return buf;
}

Mac mac_from_args(const Request &req, int first) {
    Mac m;
    const uint32_t w0 = req.arg(first), w1 = req.arg(first + 1);
    std::memcpy(m.data(), &w0, 4);
    std::memcpy(m.data() + 4, &w1, 2);
    return m;
}

// ---- the checksum key ----

struct ChecksumKey {
    bool loaded = false, have = false;
    uint8_t key[16]{}, iv[16]{};

    static std::optional<std::array<uint8_t, 16>> hex16(const std::string &s) {
        if (s.size() < 32) return std::nullopt;
        std::array<uint8_t, 16> out{};
        for (int i = 0; i < 16; i++) {
            const int v = std::stoi(s.substr(size_t(i) * 2, 2), nullptr, 16);
            out[size_t(i)] = uint8_t(v);
        }
        return out;
    }

    void load() {
        if (loaded) return;
        loaded = true;
        // the user's keys
        const std::vector<fs::path> files = places::keys("aes_keys.txt", "HOME_AES_KEYS");
        std::map<std::string, std::array<uint8_t, 16>> keys;
        for (const fs::path &f : files) {
            std::ifstream in(f);
            for (std::string line; std::getline(in, line);) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                const size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                try {
                    if (auto v = hex16(line.substr(eq + 1))) keys[line.substr(0, eq)] = *v;
                } catch (...) {
                }
            }
            if (!keys.empty()) break;
        }
        // the IV, in the dlp module's code (rodata at 0x112046: the file starts at 0x100000)
        bool have_iv = false;
        for (const fs::path &code : {places::source_tree(native_build::dist()) / "system_dumps" / "sysmodules" / "0004013000002802" / "exefs" / "code.bin",
                                     native_build::dist() / "sysmodules" / "0004013000002802" / "code.bin"}) {
            std::ifstream in(code, std::ios::binary);
            in.seekg(0x12046);
            if (in.read(reinterpret_cast<char *>(iv), 16)) {
                have_iv = true;
                break;
            }
        }
        const auto x = keys.find("slot0x39KeyX"), y = keys.find("dlpKeyY"), c = keys.find("generatorConstant");
        if (x == keys.end() || y == keys.end() || c == keys.end() || !have_iv) {
            LOG("dlp: no download-play key (%s%s): packets go without a valid checksum; another window "
                "accepts them, a real console doesn't",
                have_iv ? "" : "no dlp module dump in system_dumps/sysmodules/0004013000002802; ",
                x == keys.end() || y == keys.end() || c == keys.end() ? "aes_keys.txt lacks slot0x39KeyX, dlpKeyY or generatorConstant" : "");
            return;
        }
        // the key scrambler: rotl128((rotl128(X, 2) ^ Y) + C, 87)
        using u128 = unsigned __int128;
        auto big = [](const std::array<uint8_t, 16> &b) {
            u128 v = 0;
            for (uint8_t byte : b) v = v << 8 | byte;
            return v;
        };
        auto rotl = [](u128 v, int n) { return v << n | v >> (128 - n); };
        const u128 normal = rotl((rotl(big(x->second), 2) ^ big(y->second)) + big(c->second), 87);
        for (int i = 0; i < 16; i++) key[i] = uint8_t(normal >> (8 * (15 - i)));
        have = true;
        LOG("dlp: download-play checksum key ready");
    }

    // the value a server's MAC gives: the first word of AES-CTR(key, IV ^ MAC) over zeros
    uint32_t value(const Mac &mac) {
        load();
        if (!have) return 0;
        uint8_t counter[16], out[16]{};
        for (int i = 0; i < 16; i++) counter[i] = uint8_t(iv[i] ^ mac[size_t(i % 6)]);
        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_KEY_HANDLE k = nullptr;
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0) {
            BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
            if (BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, key, 16, 0) == 0) {
                ULONG got = 0;
                BCryptEncrypt(k, counter, 16, nullptr, nullptr, 0, out, 16, &got, 0);
                BCryptDestroyKey(k);
            }
            BCryptCloseAlgorithmProvider(alg, 0);
        }
        return le32(out);
    }
};

ChecksumKey &checksum_key() {
    static ChecksumKey k;
    return k;
}

uint32_t checksum(uint32_t aes, const uint8_t *p, size_t size) {
    uint32_t sum = 0;
    for (size_t i = 0; i + 4 <= size; i += 4) sum += be32(p + i);
    if (const size_t rest = size & 3) {
        uint8_t last[4] = {};
        std::memcpy(last, p + size - rest, rest);
        sum += be32(last);
    }
    const int rounds = ((aes >> 24) & 7) + 2, shift = ((aes >> 16) & 15) + 4;
    const uint32_t mix = swap32(aes);
    for (int i = 0; i < rounds; i++) sum = (sum >> shift | sum << (32 - shift)) ^ mix;
    return swap32(sum);
}

// a packet: its 16-byte header (type, 0x02, size, 2, checksum, index, response id) and its body
std::vector<uint8_t> packet(uint8_t type, uint8_t index, std::array<uint8_t, 3> resp, size_t size) {
    std::vector<uint8_t> p(size, 0);
    p[0] = type, p[1] = 0x02;
    set16be(p.data() + 4, uint16_t(size));
    p[6] = 2;
    p[0xC] = index;
    std::memcpy(p.data() + 0xD, resp.data(), 3);
    return p;
}

void seal(uint32_t aes, std::vector<uint8_t> &p) {
    std::memset(p.data() + 8, 0, 4);
    const uint32_t sum = checksum(aes, p.data(), p.size());
    std::memcpy(p.data() + 8, &sum, 4);
}

bool valid(uint32_t aes, const std::vector<uint8_t> &p) {
    if (p.size() < 0x10 || be16(p.data() + 4) != p.size()) return false;
    if (!checksum_key().have) return true;
    std::vector<uint8_t> copy = p;
    seal(aes, copy);
    static int warned = 0;
    if (std::memcmp(copy.data() + 8, p.data() + 8, 4) != 0 && warned++ < 3)
        LOG("dlp: a packet with another checksum (type %u): accepted all the same", p[0]);
    return true;
}

// ---- RomFS (level 3) and CIA ----

std::vector<uint8_t> romfs_file(const std::vector<uint8_t> &romfs, const std::u16string &name) {
    if (romfs.size() < 0x28) return {};
    const uint32_t meta = le32(romfs.data() + 0x1C), meta_size = le32(romfs.data() + 0x20), data = le32(romfs.data() + 0x24);
    for (uint32_t at = 0; at + 0x20 <= meta_size && meta + at + 0x20 <= romfs.size();) {
        const uint8_t *e = romfs.data() + meta + at;
        const uint32_t length = le32(e + 0x1C);
        uint64_t offset, size;
        std::memcpy(&offset, e + 8, 8);
        std::memcpy(&size, e + 0x10, 8);
        if (length == name.size() * 2 && meta + at + 0x20 + length <= romfs.size() &&
            std::memcmp(e + 0x20, name.data(), length) == 0 && data + offset + size <= romfs.size())
            return {romfs.begin() + long(data + offset), romfs.begin() + long(data + offset + size)};
        at += 0x20 + ((length + 3) & ~3u);
    }
    return {};
}

uint64_t align64(uint64_t n) { return (n + 63) & ~63ull; }

// what a server announces about its child
struct Child {
    bool ok = false;
    uint64_t id = 0;
    std::vector<uint8_t> cia;
    uint32_t transfer_size = 0; // the .cia up to its meta (what is sent)
    std::array<uint16_t, 0x40> short_title{};
    std::array<uint16_t, 0x80> long_title{};
    std::array<uint16_t, 0x900> icon{};
};

Child load_child(uint64_t program) {
    Child c;
    const titles::Title *t = titles::find(program);
    if (!t || t->content.empty()) {
        LOG("dlp: %016llx isn't installed here: nothing to send to consoles without the game", (unsigned long long)program);
        return c;
    }
    const fs::path cfa = t->content.parent_path() / "dlp_child.cfa";
    std::error_code ec;
    if (!fs::exists(cfa, ec)) {
        LOG("dlp: no dlp_child.cfa next to the game (install its .cia again): consoles without the game can't download it");
        return c;
    }
    c.id = (program & 0xFFFFFFFF) | CHILD_HIGH;
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.cia", (unsigned long long)c.id);
    std::u16string wide(name, name + std::strlen(name));
    c.cia = romfs_file(titles::romfs_of(cfa), wide);
    if (c.cia.size() < 0x2020) {
        LOG("dlp: %s isn't in dlp_child.cfa", name);
        return c;
    }
    const uint8_t *h = c.cia.data();
    uint64_t content_size;
    std::memcpy(&content_size, h + 0x18, 8);
    const uint64_t meta = align64(le32(h)) + align64(le32(h + 8)) + align64(le32(h + 0xC)) + align64(le32(h + 0x10)) + align64(content_size);
    const uint32_t meta_size = le32(h + 0x14);
    if (meta + 0x400 + 0x36C0 > c.cia.size() || meta_size < 0x400 + 0x36C0) {
        LOG("dlp: the child .cia has no SMDH");
        return c;
    }
    c.transfer_size = uint32_t(meta);
    const uint8_t *smdh = c.cia.data() + meta + 0x400;
    uint8_t language = console_identity().language;
    if (language > 11) language = 1;
    auto title_of = [&](int lang, size_t at, size_t chars, uint16_t *out) {
        std::memcpy(out, smdh + 8 + lang * 0x200 + at, chars * 2);
    };
    title_of(language, 0, 0x40, c.short_title.data());
    if (!c.short_title[0]) title_of(1, 0, 0x40, c.short_title.data());
    title_of(language, 0x80, 0x80, c.long_title.data());
    if (!c.long_title[0]) title_of(1, 0x80, 0x80, c.long_title.data());
    std::memcpy(c.icon.data(), smdh + 0x24C0, 0x1200);
    c.ok = true;
    LOG("dlp: child %s, %u bytes to send (%u fragments)", name, c.transfer_size, (c.transfer_size + FRAGMENT - 1) / FRAGMENT);
    return c;
}

NodeInfo node_info_with_name(const Request &req, int first) {
    NodeInfo info{};
    for (int i = 0; i < 5; i++) {
        const uint32_t w = req.arg(first + i);
        std::memcpy(info.data() + 8 + i * 4, &w, 4);
    }
    return info;
}

// the console's name (cfg's, hle/cfg.cpp) as the node's user name, as the console's dlp module does
NodeInfo default_node_info() {
    NodeInfo info{};
    char16_t name[11] = {};
    if (!console_username(name)) name[0] = u'3', name[1] = u'D', name[2] = u'S';
    for (int i = 0; i < 10 && name[i]; i++) info[8 + i * 2] = uint8_t(name[i]), info[9 + i * 2] = uint8_t(name[i] >> 8);
    return info;
}

// a UDS node info as download play gives it (3dbrew: dlp NodeInfo, 0x28 bytes)
std::array<uint8_t, 0x28> dlp_node(const NodeInfo &n) {
    std::array<uint8_t, 0x28> out{};
    std::memcpy(out.data(), n.data(), 8);           // friend code seed
    std::memcpy(out.data() + 0xC, n.data() + 8, 20); // user name
    out[0x24] = n[0x20], out[0x25] = n[0x21];       // node id
    return out;
}

void reply_node(Request &req, const NodeInfo *n, uint32_t result) {
    std::array<uint8_t, 0x28> d{};
    if (n) d = dlp_node(*n);
    auto r = req.reply(11, 0, n ? result : ERR_NO_DATA);
    for (int i = 0; i < 10; i++) r.push(le32(d.data() + i * 4));
}

std::shared_ptr<kernel::Event> event_of(const Request &req) {
    for (kernel::Handle h : air::request_handles(req))
        if (auto e = kernel::get<kernel::Event>(h)) return e;
    return nullptr;
}

void reply_event_description(Request &req) {
    auto r = req.reply(8, 0);
    for (int i = 0; i < 7; i++) r.push(0);
}

bool is_dlp_network(const std::vector<uint8_t> &info) {
    return info.size() >= 0x14 && be16(info.data() + 0x12) == WLAN_COMM_ID && info[0x10] == 0 && info[0x11] == 0;
}

// ---- clients: dlp:FKCL and dlp:CLNT ----

struct Found {
    Mac mac{};
    std::vector<uint8_t> network; // its network info, to join it
    std::array<uint8_t, TITLE_INFO_SIZE> title{};
    std::array<uint8_t, SERVER_INFO_SIZE> server{};
    uint64_t child = 0;
    uint32_t transfer_size = 0;
};

struct Client : Service {
    const bool fake; // FKCL: never downloads
    std::shared_ptr<kernel::Event> event;
    uint32_t state = 0;
    uint32_t max_found = 16;
    uint64_t filter_id = 0;
    std::vector<Found> found;
    uint32_t in_order = 0;
    // scanning
    bool scanning = false;
    enum class Scan { Idle, Joining, Listening } phase = Scan::Idle;
    Mac target{};
    Clock::time_point phase_since, next_round;
    std::map<Mac, Clock::time_point> skip; // servers that gave nothing lately
    std::map<uint8_t, std::vector<uint8_t>> parts;
    // the session
    bool connected = false;
    Mac server{};
    uint32_t units_total = 0, units_done = 0, block = 0;
    bool downloading = false;
    std::map<uint32_t, std::vector<uint8_t>> fragments;
    uint32_t download_size = 0;
    uint64_t child = 0;
    std::array<uint8_t, 9> passphrase{};
    bool ticking = false;

    Client(const char *name, bool fake_client) : Service(name), fake(fake_client) {}

    int index_of(const Mac &m) const {
        for (size_t i = 0; i < found.size(); i++)
            if (found[i].mac == m) return int(i);
        return -1;
    }

    uint32_t status_word() const {
        Air &a = air::air();
        return state << 24 | uint32_t(connected) << 16 | (connected ? a.node_id : 0);
    }

    void start_ticking() {
        if (ticking) return;
        ticking = true;
        air::air().tickers.push_back([this] { tick(); });
    }

    void stop_scan_join() {
        Air &a = air::air();
        if (phase != Scan::Idle) {
            a.unbind(BIND_SCAN);
            if (a.status != air::NOT_CONNECTED || a.join_state == air::Join::Joining) a.leave();
            phase = Scan::Idle;
        }
        parts.clear();
    }

    void disconnect() {
        if (!connected) return;
        Air &a = air::air();
        a.unbind(BIND_CLIENT);
        a.leave();
        connected = false;
        downloading = false;
        fragments.clear();
    }

    void scan_tick() {
        Air &a = air::air();
        switch (phase) {
        case Scan::Idle: {
            if (Clock::now() < next_round) return;
            for (const air::Beacon *b : a.beacons(3000)) {
                if (!is_dlp_network(b->info)) continue;
                if (const int i = index_of(b->mac); i >= 0) { // known: how many are in now
                    found[size_t(i)].server[9] = b->info[0x1C];
                    continue;
                }
                if (found.size() >= max_found) break;
                if (auto s = skip.find(b->mac); s != skip.end() && Clock::now() < s->second) continue;
                target = b->mac;
                a.join(b->info, air::SPECTATOR);
                phase = Scan::Joining, phase_since = Clock::now();
                parts.clear();
                return;
            }
            next_round = Clock::now() + std::chrono::milliseconds(1000);
            break;
        }
        case Scan::Joining:
            if (a.join_state == air::Join::Joined) {
                a.bind(BIND_SCAN, BIND_CAPACITY, BROADCAST_CHANNEL, air::HOST_NODE, nullptr);
                phase = Scan::Listening, phase_since = Clock::now();
            } else if (a.join_state != air::Join::Joining) {
                LOG("dlp: couldn't listen to %s", mac_text(target).c_str());
                skip[target] = Clock::now() + std::chrono::seconds(5);
                a.join_state = air::Join::None;
                phase = Scan::Idle;
            }
            break;
        case Scan::Listening: {
            const uint32_t aes = checksum_key().value(target);
            air::Packet p;
            while (a.pull(BIND_SCAN, p))
                if (valid(aes, p.data) && p.data[0] == T_BROADCAST && p.data[0xC] < 5) parts[p.data[0xC]] = p.data;
            const bool all = parts.size() == 5;
            if (!all && ms_since(phase_since) < 1000 && a.status == air::CONNECTED_AS_SPECTATOR) return;
            if (all) take_broadcast(a);
            else {
                LOG("dlp: %s sent %zu of its 5 packets", mac_text(target).c_str(), parts.size());
                skip[target] = Clock::now() + std::chrono::seconds(5);
            }
            stop_scan_join();
            break;
        }
        }
    }

    // the 5 packets of a server: what the program is shown about it
    void take_broadcast(Air &a) {
        const auto &p1 = parts[0];
        if (p1.size() < 768) return;
        for (int i = 1; i < 4; i++)
            if (parts[uint8_t(i)].size() < 0x10 + 0x2CC * 2) return;
        Found f;
        f.mac = target;
        f.child = uint64_t(be32(p1.data() + 0x10)) << 32 | be32(p1.data() + 0x14);
        f.transfer_size = be32(p1.data() + 0x38);
        if (filter_id && f.child != filter_id) return;
        uint8_t *t = f.title.data();
        set32le(t, uint32_t(f.child & 0xFFFFFFFF) >> 8); // unique id
        std::memcpy(t + 8, target.data(), 6);
        auto copy_be = [](const uint8_t *from, uint8_t *to, size_t chars) {
            for (size_t i = 0; i < chars; i++) to[i * 2] = from[i * 2 + 1], to[i * 2 + 1] = from[i * 2];
        };
        copy_be(p1.data() + 0x40, t + 0x20, 0x40);
        copy_be(p1.data() + 0xC0, t + 0xA0, 0x80);
        copy_be(p1.data() + 0x1C0, t + 0x1A0, 0x9C);
        for (int i = 1; i < 4; i++) copy_be(parts[uint8_t(i)].data() + 0x10, t + 0x1A0 + 0x9C * 2 + size_t(i - 1) * 0x2CC * 2, 0x2CC);
        set32le(t + 0x13A0, f.transfer_size);
        uint8_t *s = f.server.data();
        std::memcpy(s, target.data(), 6);
        s[7] = 3; // signal: strong
        for (const air::Beacon *b : a.beacons(5000))
            if (b->mac == target) {
                f.network = b->info;
                s[8] = b->info[0x1D], s[9] = b->info[0x1C];
                for (size_t i = 0; i < b->nodes.size() && i < 16; i++) {
                    const auto n = dlp_node(b->nodes[i]);
                    std::memcpy(s + 0x10 + i * 0x28, n.data(), 0x28);
                }
            }
        if (const air::NodeInfo *host = a.node(air::HOST_NODE)) {
            const auto n = dlp_node(*host);
            std::memcpy(s + 0x10, n.data(), 0x28);
        }
        set32le(s + 0x294, 6);
        if (f.network.empty()) return;
        LOG("dlp: found %s: child %016llx, %u bytes", mac_text(target).c_str(), (unsigned long long)f.child, f.transfer_size);
        found.push_back(std::move(f));
        if (event) event->signal();
    }

    void send(std::vector<uint8_t> p) {
        seal(checksum_key().value(server), p);
        air::air().send_to(air::HOST_NODE, CLIENT_CHANNEL, p.data(), p.size(), 0);
    }

    // the Download Play application takes the child, as on the console; one already here (installed
    // and native) isn't asked for: a console's host through 3DS Link never sends it (it ejects a guest
    // that asks), and the progress still reads as complete so the application goes on to its jump
    bool child_here() const {
        std::error_code ec;
        return child && native_build::has_program(child) &&
               fs::exists(native_build::nand() / "title" / native_build::hex(child) / "content.cxi", ec);
    }
    bool needs_child() const {
        static const bool force = [] { const char *v = std::getenv("HOME_DLP_DOWNLOAD"); return v && *v == '1'; }();
        return !fake && (force || !child_here());
    }

    bool block_done() const { return units_done % BLOCK == 0 || units_done == units_total; }

    void session_tick() {
        Air &a = air::air();
        if (a.status != air::CONNECTED_AS_CLIENT) {
            a.unbind(BIND_CLIENT);
            connected = false;
            // after BeginGame the host closes this network to go to the game's: the session is
            // complete (with no download that comes before the application looks at it)
            if (state == C_COMPLETE) return;
            LOG("dlp: the server is gone");
            state = C_INITIALIZED;
            if (event) event->signal();
            return;
        }
        const uint32_t aes = checksum_key().value(server);
        air::Packet in;
        while (a.pull(BIND_CLIENT, in)) {
            const auto &p = in.data;
            if (!valid(aes, p)) continue;
            std::array<uint8_t, 3> resp{p[0xD], p[0xE], p[0xF]};
            switch (p[0]) {
            case T_AUTH: {
                auto out = packet(T_AUTH, 0, resp, 0x18);
                out[0x10] = 1;
                out[0x16] = 1, out[0x17] = 2;
                send(std::move(out));
                if (state == C_WAIT_ACCEPT) state = C_JOINED;
                break;
            }
            case T_START_DIST: {
                if (!needs_child()) {
                    auto out = packet(T_START_DIST, 0, resp, 0x18);
                    out[0x10] = 1;
                    send(std::move(out));
                    downloading = false;
                    state = C_WAIT_SERVER;
                    if (!fake) {
                        units_total = units_done = (download_size + FRAGMENT - 1) / FRAGMENT;
                        LOG("dlp: %016llx is already here: not downloaded", (unsigned long long)child);
                    }
                } else {
                    auto out = packet(T_START_DIST, 0, resp, 0x38);
                    out[0x10] = 1;
                    set16be(out.data() + 0x14, 0x20);
                    out[0x18] = 1;
                    send(std::move(out));
                    downloading = true;
                    state = C_DOWNLOADING;
                    units_done = 0, block = 0;
                    units_total = (download_size + FRAGMENT - 1) / FRAGMENT;
                    fragments.clear();
                    LOG("dlp: downloading %016llx (%u fragments)", (unsigned long long)child, units_total);
                }
                break;
            }
            case T_DISTRIBUTE: {
                if (!downloading || p.size() < 0x1C) break;
                const uint16_t size = be16(p.data() + 0x1A);
                if (size > p.size() - 0x1C) break;
                const uint32_t index = be16(p.data() + 0x18) + BLOCK * be32(p.data() + 0x14);
                if (fragments.emplace(index, std::vector<uint8_t>(p.begin() + 0x1C, p.begin() + 0x1C + size)).second) units_done++;
                if (units_done == units_total) {
                    downloading = false;
                    state = C_WAIT_SERVER;
                    save_child();
                } else if (block_done()) {
                    block++;
                }
                break;
            }
            case T_FINISH_DIST: {
                if (p[0xC] != 1) break;
                auto out = packet(T_FINISH_DIST, 0, resp, 0x1C);
                out[0x10] = 1;
                out[0x14] = block_done();
                out[0x15] = downloading;
                set32be(out.data() + 0x16, block);
                send(std::move(out));
                break;
            }
            case T_START_GAME:
                if (p[0xC] == 0) {
                    auto out = packet(T_START_GAME, 0, resp, 0x18);
                    set32le(out.data() + 0x10, 1);
                    set32le(out.data() + 0x14, 9);
                    send(std::move(out));
                } else if (p[0xC] == 1 && p.size() >= 0x1D) {
                    std::memcpy(passphrase.data(), p.data() + 0x14, 9);
                    state = C_COMPLETE;
                    LOG("dlp: the server starts the game");
                    if (event) event->signal();
                }
                break;
            }
        }
    }

    // the child, downloaded: installed (tools/install_cia.py) and built in the background
    void save_child() {
        const fs::path path = native_build::import_dir() / ("dlp-" + native_build::hex(child) + ".cia");
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        for (auto &[i, data] : fragments) out.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
        out.close();
        fragments.clear();
        LOG("dlp: downloaded %s", native_build::utf8(path).c_str());
        if (native_build::has_program(child) && fs::exists(native_build::nand() / "title" / native_build::hex(child) / "content.cxi", ec)) {
            LOG("dlp: %016llx is already installed and native here", (unsigned long long)child);
            fs::remove(path, ec);
            return;
        }
        // one process outside the module installs and then builds it: a thread here would outlive the
        // module (the application ends while it runs) and run code of an unloaded DLL
        const uint64_t id = child;
        const fs::path dist = native_build::dist(), root = places::source_tree(dist);
        // InstallCia.exe comes with the program (cia_installer.h); building needs the source tree
        const fs::path installer = dist / "InstallCia.exe", build = root / "home_menu" / "install_title.ps1";
        std::error_code e;
        if (!fs::exists(installer, e)) {
            LOG("dlp: no InstallCia.exe next to the program: the child can't be installed");
            return;
        }
        const bool can_build = fs::exists(build, e);
        if (!can_build) LOG("dlp: no source tree around the program: the child is installed, not built");
        const fs::path log = native_build::import_dir() / ("dlp-" + native_build::hex(id) + ".install.log");
        const fs::path build_log = native_build::import_dir() / (native_build::hex(id) + ".build.log");
        const fs::path marker = native_build::import_dir() / (native_build::hex(id) + ".building");
        std::ofstream(marker) << "download play: InstallCia.exe + install_title.ps1 " << native_build::hex(id) << "\n";
        std::wstring command = L"cmd.exe /s /c \"(\"" + installer.wstring() + L"\" \"" + path.wstring() + L"\" --dist \"" +
                               dist.wstring() + L"\" > \"" + log.wstring() + L"\" 2>&1" +
                               (can_build ? L" && powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + build.wstring() + L"\" " +
                                                fs::path(native_build::hex(id)).wstring() + L" -SkipInstall > \"" + build_log.wstring() + L"\" 2>&1"
                                          : std::wstring()) +
                               L") & del \"" + marker.wstring() + L"\"\"";
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        const std::wstring dir = root.wstring();
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_BREAKAWAY_FROM_JOB, nullptr, dir.c_str(), &si, &pi) &&
            !CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr,
                            dir.c_str(), &si, &pi)) {
            fs::remove(marker, e);
            LOG("dlp: couldn't start the installation of the child");
            return;
        }
        CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
        LOG("dlp: installing and building the child in the background: %s", native_build::utf8(build_log).c_str());
    }

    void tick() {
        if (scanning) scan_tick();
        if (connected) session_tick();
    }

    void handle(Request &req) override {
        Air &a = air::air();
        const uint32_t id = req.id();
        if (std::getenv("HOME_DLP_LOG") && id != 0x000C && id != 0x000E) {
            static uint32_t last = 0, repeats = 0;
            if (id != last || repeats++ < 3) LOG("%s: %#06x (%zu found, scanning %d, phase %d)", name.c_str(), id, found.size(), scanning, int(phase));
            if (id != last) repeats = 0;
            last = id;
        }
        // CLNT numbers its session commands after its download ones
        auto is = [&](uint32_t fkcl, uint32_t clnt) { return id == (fake ? fkcl : clnt); };
        if (id == 0x0001 || (fake && id == 0x0011)) { // Initialize / InitializeWithName
            max_found = std::max<uint32_t>(1, req.arg(1));
            const NodeInfo info = fake && id == 0x0011 ? node_info_with_name(req, 2) : default_node_info();
            event = event_of(req);
            a.init(info, &req, 2000);
            start_ticking();
            state = C_INITIALIZED;
            found.clear();
            LOG("%s: Initialize (up to %u servers)", name.c_str(), max_found);
            req.reply(1, 0);
        } else if (id == 0x0002) { // Finalize
            scanning = false;
            stop_scan_join();
            disconnect();
            state = 0;
            req.reply(1, 0);
        } else if (id == 0x0003) {
            reply_event_description(req);
        } else if (id == 0x0004) { // GetChannels
            auto r = req.reply(2, 0);
            r.push(0x0421);
        } else if (id == 0x0005) { // StartScan(handle, child id filter, MAC filter, ?)
            if (scanning || connected) {
                req.reply(1, 0, ERR_STATE);
                return;
            }
            filter_id = uint64_t(req.arg(1)) | uint64_t(req.arg(2)) << 32;
            found.clear(), skip.clear();
            in_order = 0;
            scanning = true, phase = Scan::Idle, next_round = {};
            state = C_SCANNING;
            LOG("%s: StartScan (child %016llx)", name.c_str(), (unsigned long long)filter_id);
            req.reply(1, 0);
        } else if (id == 0x0006) { // StopScan
            scanning = false;
            stop_scan_join();
            state = C_INITIALIZED;
            req.reply(1, 0);
        } else if (id == 0x0007 || id == 0x0008) { // GetServerInfo(MAC) / GetTitleInfo(MAC, child id)
            const int i = index_of(mac_from_args(req, 0));
            if (i < 0) {
                req.reply(1, 0, ERR_NO_DATA);
                return;
            }
            auto r = req.reply(1, 2);
            if (id == 0x0007) req.push_static_buffer(r, 0, found[size_t(i)].server.data(), SERVER_INFO_SIZE);
            else req.push_static_buffer(r, 0, found[size_t(i)].title.data(), TITLE_INFO_SIZE);
        } else if (id == 0x0009) { // GetTitleInfoInOrder(restart)
            if (req.arg(0) & 0xFF) in_order = 0;
            if (in_order >= found.size()) {
                req.reply(1, 0, ERR_NO_DATA);
                return;
            }
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, found[in_order++].title.data(), TITLE_INFO_SIZE);
        } else if (id == 0x000A) { // DeleteScanInfo(MAC)
            const int i = index_of(mac_from_args(req, 0));
            if (i < 0) {
                req.reply(1, 0, ERR_NO_DATA);
                return;
            }
            found.erase(found.begin() + i);
            req.reply(1, 0);
        } else if (is(0x000B, 0x000D)) { // StartFakeSession / StartTitleDownload(MAC, child id)
            start_session(req);
        } else if (is(0x000C, 0x000E)) { // GetMyStatus
            auto r = req.reply(6, 0);
            r.push(status_word());
            r.push(units_total);
            r.push(units_done);
            r.push(0), r.push(0);
        } else if (is(0x000D, 0x000F)) { // GetConnectingNodes(count) -> number, static buffer of node ids
            const uint32_t max = req.arg(0) & 0xFFFF;
            std::vector<uint16_t> ids;
            for (uint32_t i = 0; i < air::MAX_NODES; i++)
                if (a.nodes[i].here && ids.size() < max) ids.push_back(uint16_t(i + 1));
            std::vector<uint16_t> out(max, 0);
            std::copy(ids.begin(), ids.end(), out.begin());
            auto r = req.reply(2, 2);
            r.push(a.total_nodes());
            req.push_static_buffer(r, 0, out.data(), uint32_t(out.size() * 2));
        } else if (is(0x000E, 0x0010)) { // GetNodeInfo(node id)
            reply_node(req, a.node(uint16_t(req.arg(0))), kernel::RESULT_OK);
        } else if (is(0x000F, 0x0011)) { // GetWirelessRebootPassphrase
            auto r = req.reply(4, 0);
            uint8_t words[12] = {};
            std::memcpy(words, passphrase.data(), 9);
            for (int i = 0; i < 3; i++) r.push(le32(words + i * 4));
        } else if (is(0x0010, 0x0012)) { // StopSession
            disconnect();
            state = C_INITIALIZED;
            req.reply(1, 0);
        } else if (!fake && id == 0x000B) { // PrepareForSystemDownload: no system update needed
            auto r = req.reply(2, 0);
            r.push(0);
        } else if (!fake && id == 0x000C) { // StartSystemDownload
            req.reply(1, 0, 0xD960AC02);
        } else if (!fake && id == 0x0013) { // GetCupVersion -> u64
            auto r = req.reply(3, 0);
            r.push(0), r.push(0);
        } else if (!fake && id == 0x0014) { // GetDupAvailability
            auto r = req.reply(2, 0);
            r.push(0);
        } else {
            LOG("%s: unknown command %#06x", name.c_str(), id);
            req.reply(1, 0);
        }
    }

    void start_session(Request &req) {
        Air &a = air::air();
        const Mac mac = mac_from_args(req, 0);
        if (scanning || connected) {
            req.reply(1, 0, ERR_STATE);
            return;
        }
        const int i = index_of(mac);
        if (i < 0) {
            req.reply(1, 0, ERR_NO_DATA);
            return;
        }
        child = uint64_t(req.arg(2)) | uint64_t(req.arg(3)) << 32;
        if (!child) child = found[size_t(i)].child;
        download_size = found[size_t(i)].transfer_size;
        server = mac;
        state = C_JOINED;
        LOG("%s: joining %s", name.c_str(), mac_text(mac).c_str());
        a.join(found[size_t(i)].network, air::CLIENT);
        air::wait_unlocked(req, 12000, [&a] { return a.join_state != air::Join::Joining; }); // a console, through the room: seconds
        if (a.join_state != air::Join::Joined || a.status != air::CONNECTED_AS_CLIENT) {
            LOG("%s: %s didn't let us in", name.c_str(), mac_text(mac).c_str());
            if (a.join_state == air::Join::Joining) a.leave();
            a.join_state = air::Join::None;
            state = C_INITIALIZED;
            req.reply(1, 0, ERR_TIMEOUT);
            return;
        }
        a.bind(BIND_CLIENT, BIND_CAPACITY, CLIENT_CHANNEL, air::HOST_NODE, nullptr);
        connected = true;
        units_total = units_done = 0;
        state = C_WAIT_ACCEPT;
        req.reply(1, 0);
    }
};

// ---- the server: dlp:SRVR ----

struct Server : Service {
    enum class Cl : uint8_t { None, NeedsAuth, NeedsAuthAck, Accepted, NeedsDistributeAck, NeedsContent, NoContent, DistributeDone, SentPassphrase };
    struct Peer {
        Cl state = Cl::None;
        uint8_t node = 0, seq = 0;
        std::array<uint8_t, 2> resp{};
        uint32_t units_total = 0, block = 0;
        uint32_t next_ack = 0;
        bool can_send_block = false, asked_block = false;
        Clock::time_point last;
        std::array<uint8_t, 3> resp_id() const { return {seq, resp[0], resp[1]}; }
        bool every(int ms) {
            if (ms_since(last) < ms) return false;
            last = Clock::now();
            return true;
        }
    };

    std::shared_ptr<kernel::Event> event;
    uint8_t state = S_NONE, max_clients = 0;
    bool manual_accept = false, hosting = false, broadcasting = false, distributing = false, waiting_passphrase = false;
    std::vector<Peer> peers;
    Child child;
    Mac me{};
    Clock::time_point last_broadcast, last_round;
    bool ticking = false;

    Server() : Service("dlp:SRVR") {}

    uint32_t aes() { return checksum_key().value(me); }

    Peer *peer(uint32_t node) {
        if (node < 2 || node - 2 >= peers.size()) return nullptr;
        return &peers[node - 2];
    }

    void send(Peer &p, std::vector<uint8_t> pk) {
        seal(aes(), pk);
        air::air().send_to(p.node, CLIENT_CHANNEL, pk.data(), pk.size(), 0);
    }

    uint32_t client_status(const Peer &p) const {
        uint32_t s = C_INITIALIZED;
        switch (p.state) {
        case Cl::None: s = C_INITIALIZED; break;
        case Cl::NeedsAuth:
        case Cl::NeedsAuthAck: s = C_WAIT_ACCEPT; break;
        case Cl::Accepted: s = C_JOINED; break;
        case Cl::NeedsDistributeAck:
        case Cl::NeedsContent:
        case Cl::NoContent: s = C_DOWNLOADING; break;
        case Cl::DistributeDone: s = C_WAIT_SERVER; break;
        case Cl::SentPassphrase: s = C_COMPLETE; break;
        }
        const bool joined = p.state != Cl::None && p.state != Cl::NeedsAuth && p.state != Cl::NeedsAuthAck;
        return s << 24 | uint32_t(joined) << 16 | p.node;
    }

    void send_auth(Peer &p) {
        auto pk = packet(T_AUTH, 1, {0, 0, 0}, 0x14);
        send(p, std::move(pk));
        if (p.state == Cl::NeedsAuth) p.state = Cl::NeedsAuthAck;
    }

    void broadcast() {
        Air &a = air::air();
        const uint32_t key = aes();
        const std::array<uint8_t, 3> resp{5, 0, 0};
        auto p1 = packet(T_BROADCAST, 0, resp, 768);
        set64be(p1.data() + 0x10, child.id);
        p1[0x19] = 0x10;
        p1[0x1A] = 1, p1[0x1B] = 1;
        set32be(p1.data() + 0x1C, FRAGMENT * BLOCK);
        p1[0x20] = uint8_t(max_clients + 1);
        set32be(p1.data() + 0x38, child.transfer_size);
        set32be(p1.data() + 0x3C, child.transfer_size);
        for (int i = 0; i < 0x40; i++) set16be(p1.data() + 0x40 + i * 2, child.short_title[size_t(i)]);
        for (int i = 0; i < 0x80; i++) set16be(p1.data() + 0xC0 + i * 2, child.long_title[size_t(i)]);
        size_t icon = 0;
        for (int i = 0; i < 0x9C; i++) set16be(p1.data() + 0x1C0 + i * 2, child.icon[icon++]);
        seal(key, p1);
        a.send_to(air::BROADCAST, BROADCAST_CHANNEL, p1.data(), p1.size(), 2);
        for (uint8_t n = 1; n < 4; n++) {
            auto p = packet(T_BROADCAST, n, resp, 0x10 + 0x2CC * 2);
            for (int i = 0; i < 0x2CC; i++) set16be(p.data() + 0x10 + i * 2, child.icon[icon++]);
            seal(key, p);
            a.send_to(air::BROADCAST, BROADCAST_CHANNEL, p.data(), p.size(), 2);
        }
        auto p5 = packet(T_BROADCAST, 4, resp, 1464);
        seal(key, p5);
        a.send_to(air::BROADCAST, BROADCAST_CHANNEL, p5.data(), p5.size(), 2);
    }

    void send_fragment(Peer &p, uint32_t index_in_block) {
        const uint64_t offset = uint64_t(FRAGMENT) * (p.block * BLOCK + index_in_block);
        if (offset >= child.transfer_size) return;
        const uint16_t size = uint16_t(std::min<uint64_t>(FRAGMENT, child.transfer_size - offset));
        auto pk = packet(T_DISTRIBUTE, 1, {0, 0, 0}, 0x1C + size);
        pk[0x10] = 1;
        pk[0x11] = 0x8A, pk[0x12] = 0x4A, pk[0x13] = 0xE3;
        set32be(pk.data() + 0x14, p.block);
        set16be(pk.data() + 0x18, uint16_t(index_in_block));
        set16be(pk.data() + 0x1A, size);
        std::memcpy(pk.data() + 0x1C, child.cia.data() + offset, size);
        send(p, std::move(pk));
    }

    void tick() {
        if (!hosting) return;
        Air &a = air::air();
        if (a.status != air::CONNECTED_AS_HOST) return;
        if (broadcasting && child.ok && ms_since(last_broadcast) >= 500) {
            last_broadcast = Clock::now();
            broadcast();
        }
        if (!distributing && ms_since(last_round) < 100) return;
        last_round = Clock::now();
        for (Peer &p : peers) {
            const bool here = a.node(p.node) != nullptr;
            if (p.state != Cl::None && !here) {
                LOG("dlp:SRVR: node %u left", p.node);
                p.state = Cl::None;
                if (event) event->signal();
            }
            switch (p.state) {
            case Cl::None:
                if (!here) break;
                p.state = Cl::NeedsAuth, p.seq = 0;
                LOG("dlp:SRVR: node %u joined", p.node);
                if (event) event->signal();
                [[fallthrough]];
            case Cl::NeedsAuth:
                if (manual_accept) break;
                [[fallthrough]];
            case Cl::NeedsAuthAck: send_auth(p); break;
            case Cl::NeedsContent:
                if (!p.can_send_block) {
                    if (p.asked_block) break;
                    auto pk = packet(T_FINISH_DIST, 1, p.resp_id(), 0x18);
                    pk[0x10] = 1;
                    set32be(pk.data() + 0x14, p.next_ack);
                    send(p, std::move(pk));
                    p.asked_block = true;
                    break;
                }
                for (uint32_t i = 0; i < BLOCK && p.block * BLOCK + i < p.units_total; i++) send_fragment(p, i);
                p.can_send_block = false, p.asked_block = false;
                p.block++;
                break;
            case Cl::NoContent:
                if (!p.every(100)) break;
                {
                    auto pk = packet(T_FINISH_DIST, 1, p.resp_id(), 0x18);
                    pk[0x10] = 1;
                    send(p, std::move(pk));
                }
                break;
            case Cl::DistributeDone:
            case Cl::SentPassphrase:
                if (!p.every(100)) break;
                {
                    auto pk = packet(T_START_GAME, 0, p.resp_id(), 0x18);
                    set32le(pk.data() + 0x10, 1);
                    set32le(pk.data() + 0x14, 9);
                    send(p, std::move(pk));
                }
                break;
            default: break;
            }
        }
        air::Packet in;
        const uint32_t key = aes();
        while (a.pull(BIND_SERVER, in)) {
            Peer *p = peer(in.from);
            const auto &d = in.data;
            if (!p || !valid(key, d)) continue;
            switch (d[0]) {
            case T_AUTH:
                if (p->state != Cl::NeedsAuthAck || d.size() < 0x18) break;
                p->state = Cl::Accepted;
                p->resp = {d[0x16], d[0x17]};
                p->seq++;
                LOG("dlp:SRVR: node %u accepted", p->node);
                if (event) event->signal();
                break;
            case T_START_DIST:
                if (p->state != Cl::NeedsDistributeAck || d.size() < 0x18) break;
                if (be16(d.data() + 0x14) == 0x20) {
                    p->state = Cl::NeedsContent;
                    state = S_DISTRIBUTING;
                    p->block = 0, p->next_ack = 0;
                    p->can_send_block = true, p->asked_block = false;
                    p->units_total = (child.transfer_size + FRAGMENT - 1) / FRAGMENT;
                    LOG("dlp:SRVR: node %u downloads the child (%u fragments)", p->node, p->units_total);
                    if (!child.ok) LOG("dlp:SRVR: ... but there's no child to send");
                } else {
                    p->state = Cl::NoContent;
                    p->can_send_block = p->asked_block = false;
                }
                p->seq++;
                break;
            case T_FINISH_DIST: {
                if ((p->state != Cl::NeedsContent && p->state != Cl::NoContent) || p->can_send_block || d.size() < 0x1A) break;
                const bool needs = d[0x15] != 0;
                if (!needs) {
                    LOG("dlp:SRVR: node %u has everything", p->node);
                    p->state = Cl::DistributeDone;
                    p->asked_block = false;
                } else if (p->block != be32(d.data() + 0x16)) {
                    p->asked_block = false;
                    p->seq++;
                    break;
                }
                p->can_send_block = needs;
                p->next_ack++;
                p->seq++;
                break;
            }
            case T_START_GAME:
                if ((p->state == Cl::DistributeDone || p->state == Cl::SentPassphrase) && d.size() >= 0x18 && le32(d.data() + 0x14) == 9) p->seq++;
                break;
            }
        }
        auto any = [&](auto pred) {
            for (Peer &p : peers)
                if (p.state != Cl::None && pred(p)) return true;
            return false;
        };
        if (distributing && !any([](Peer &p) { return p.state == Cl::NeedsContent || p.state == Cl::NoContent || p.state == Cl::NeedsDistributeAck; })) {
            distributing = false;
            state = S_NEED_PASSPHRASE;
            waiting_passphrase = true;
            LOG("dlp:SRVR: distribution done");
            if (event) event->signal();
        } else if (waiting_passphrase && !any([](Peer &p) { return p.state != Cl::SentPassphrase; }) &&
                   any([](Peer &p) { return p.state == Cl::SentPassphrase; })) {
            waiting_passphrase = false;
            state = S_COMPLETE;
            hosting = false;
            for (Peer &p : peers) p.state = Cl::None;
            a.unbind(BIND_SERVER);
            a.leave();
            LOG("dlp:SRVR: everyone has the passphrase: complete");
            if (event) event->signal();
        }
    }

    void handle(Request &req) override {
        Air &a = air::air();
        switch (req.id()) {
        case 0x0001:   // Initialize(shared memory size, max clients, process id, ?, ?, ?)
        case 0x000F: { // InitializeWithName(..., user name)
            max_clients = uint8_t(std::min<uint32_t>(req.arg(1) & 0xFF, air::MAX_NODES - 1));
            const NodeInfo info = req.id() == 0x000F ? node_info_with_name(req, 6) : default_node_info();
            event = event_of(req);
            a.init(info, &req, 2000);
            if (!ticking) {
                ticking = true;
                a.tickers.push_back([this] { tick(); });
            }
            room::client_joined(&me);
            peers.assign(max_clients, {});
            for (size_t i = 0; i < peers.size(); i++) peers[i].node = uint8_t(i + 2);
            child = load_child(dump().program_id());
            state = S_INITIALIZED;
            LOG("dlp:SRVR: Initialize (%u clients)", max_clients);
            req.reply(1, 0);
            break;
        }
        case 0x0002: // Finalize
            if (hosting) a.leave();
            a.unbind(BIND_SERVER);
            hosting = broadcasting = distributing = waiting_passphrase = false;
            child = {};
            state = S_NONE;
            req.reply(1, 0);
            break;
        case 0x0003: { // GetServerState
            auto r = req.reply(2, 0);
            r.push(state);
            break;
        }
        case 0x0004: reply_event_description(req); break;
        case 0x0005: { // StartHosting(manual accept, channel)
            manual_accept = req.arg(0) & 0xFF;
            const uint8_t channel = uint8_t(req.arg(1));
            if (channel != 0 && channel != 1 && channel != 6 && channel != 11) {
                req.reply(1, 0, 0xE0E0AFFD);
                break;
            }
            std::vector<uint8_t> info(air::NETWORK_INFO_SIZE, 0);
            info[6] = channel;
            set32be(info.data() + 0x10, WLAN_COMM_ID);
            const uint32_t network = uint32_t(Clock::now().time_since_epoch().count()) ^ 0x5A17C0DE;
            set32be(info.data() + 0x18, network);
            info[0x1D] = uint8_t(max_clients + 1);
            a.host_network(info);
            me = a.me;
            a.bind(BIND_SERVER, BIND_CAPACITY, CLIENT_CHANNEL, air::BROADCAST, nullptr);
            for (Peer &p : peers) p.state = Cl::None;
            hosting = broadcasting = true;
            distributing = waiting_passphrase = false;
            last_broadcast = {};
            state = S_ACCEPTING;
            LOG("dlp:SRVR: hosting (manual accept %d, channel %u)", manual_accept, a.channel());
            req.reply(1, 0);
            break;
        }
        case 0x0006: // EndHosting: no longer announced; the clients stay
            broadcasting = false;
            state = S_INITIALIZED;
            req.reply(1, 0);
            break;
        case 0x0007: { // StartDistribution
            broadcasting = false;
            distributing = true;
            waiting_passphrase = false;
            state = S_WAIT_DIST;
            for (Peer &p : peers) {
                if (p.state == Cl::None) continue;
                p.state = Cl::NeedsDistributeAck;
                auto pk = packet(T_START_DIST, 1, p.resp_id(), 0x14);
                pk[0x10] = 1;
                send(p, std::move(pk));
            }
            LOG("dlp:SRVR: StartDistribution");
            req.reply(1, 0);
            break;
        }
        case 0x0008: { // BeginGame(passphrase, 9 bytes)
            uint8_t words[12];
            for (int i = 0; i < 3; i++) set32le(words + i * 4, req.arg(i));
            for (Peer &p : peers) {
                if (p.state == Cl::None) continue;
                if (p.state != Cl::DistributeDone) {
                    req.reply(1, 0, ERR_GENERIC);
                    return;
                }
            }
            for (Peer &p : peers) {
                if (p.state == Cl::None) continue;
                auto pk = packet(T_START_GAME, 1, p.resp_id(), 0x20);
                set32le(pk.data() + 0x10, 1);
                std::memcpy(pk.data() + 0x14, words, 9);
                pk[0x1D] = 9;
                send(p, std::move(pk));
                p.state = Cl::SentPassphrase;
            }
            waiting_passphrase = true;
            LOG("dlp:SRVR: BeginGame");
            req.reply(1, 0);
            break;
        }
        case 0x0009: { // AcceptClient(node)
            Peer *p = peer(req.arg(0) & 0xFFFF);
            if (!p) {
                req.reply(1, 0, ERR_GENERIC);
                break;
            }
            send_auth(*p);
            req.reply(1, 0);
            break;
        }
        case 0x000A: { // DisconnectClient(node)
            Peer *p = peer(req.arg(0) & 0xFFFF);
            if (!p) {
                req.reply(1, 0, ERR_GENERIC);
                break;
            }
            a.eject(p->node);
            req.reply(1, 0);
            break;
        }
        case 0x000B: { // GetConnectingClients(count, mapped buffer) -> number
            uint32_t addr = 0, size = 0;
            air::request_mapped(req, addr, size);
            std::vector<uint16_t> ids;
            for (Peer &p : peers)
                if (p.state != Cl::None) ids.push_back(p.node);
            const uint32_t n = std::min<uint32_t>(uint32_t(ids.size()), std::min(req.arg(0), size / 2));
            if (addr && n) std::memcpy(mem::ptr(addr), ids.data(), n * 2);
            auto r = req.reply(2, 2);
            r.push(uint32_t(ids.size()));
            r.push((size << 4) | 0xC);
            r.push(addr);
            break;
        }
        case 0x000C: { // GetClientInfo(node)
            const uint16_t node = uint16_t(req.arg(0));
            reply_node(req, a.node(node), node == air::HOST_NODE ? ERR_NO_DATA : kernel::RESULT_OK);
            break;
        }
        case 0x000D: { // GetClientState(node)
            Peer *p = peer(req.arg(0) & 0xFFFF);
            if (!p) {
                req.reply(1, 0, ERR_NO_DATA);
                break;
            }
            auto r = req.reply(6, 0);
            r.push(client_status(*p));
            r.push(p->units_total);
            r.push(std::min(p->units_total, p->block * BLOCK));
            r.push(0), r.push(0);
            break;
        }
        case 0x000E: { // IsChild(process id)
            const uint64_t program = dump().program_id();
            const uint32_t high = uint32_t(program >> 32);
            auto r = req.reply(2, 0);
            r.push((high & 0xFFFFC000) == 0x40000 && (high & 0xFFFF) == 1);
            break;
        }
        case 0x0010: { // GetDupNoticeNeed
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        default:
            LOG("dlp:SRVR: unknown command %#06x", req.id());
            req.reply(1, 0);
        }
    }
};

} // namespace
} // namespace hle::dlp

namespace hle {
void register_download_play() {
    register_service({"dlp:FKCL"}, std::make_shared<dlp::Client>("dlp:FKCL", true));
    register_service({"dlp:CLNT"}, std::make_shared<dlp::Client>("dlp:CLNT", false));
    register_service({"dlp:SRVR"}, std::make_shared<dlp::Server>());
}
} // namespace hle
