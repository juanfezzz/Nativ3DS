// The network as the system's programs see it, from this PC's (Windows only):
// - ac:u: connected when Windows says it reaches the Internet (GetNetworkConnectivityHint); the
//   shared page's link level (the bars in the HOME Menu's status bar) follows it
// - soc:U: the console's BSD sockets over Winsock2 (IPv4, as on the console)
// - http:C: in http.cpp, over WinHTTP
// Registered after the runtime's offline stand-ins (hle/offline.cpp), which they replace.
#include "hle/service.h"

#include "dump.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"
#include "platform.h"
#include "tls_bridge.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace hle {
namespace {

// ---- buffers passed with a request ----

struct Buffer {
    uint32_t address = 0, size = 0;
    uint8_t *data() const { return address ? mem::ptr(address) : nullptr; }
};

// the translated parameters after the normal words: static buffers by id, mapped buffers in order,
// handles in order (not the caller's process id)
struct Passed {
    Buffer statics[16];
    std::vector<Buffer> mapped;
    std::vector<uint32_t> handles;

    explicit Passed(const Request &req) {
        uint32_t at = 1 + req.normal_count();
        const uint32_t end = std::min<uint32_t>(at + (req.header() & 0x3F), 64);
        while (at < end) {
            const uint32_t d = req.in[at];
            if ((d & 0xF) == 2) { // static buffer
                if (at + 1 < 64) statics[(d >> 10) & 0xF] = {req.in[at + 1], d >> 14};
                at += 2;
            } else if (d & 0x8) { // mapped buffer
                if (at + 1 < 64) mapped.push_back({req.in[at + 1], d >> 4});
                at += 2;
            } else if ((d & 0xF) == 0) { // handles, or the process id
                const uint32_t count = (d >> 26) + 1;
                for (uint32_t i = 0; i < count && at + 1 + i < 64; i++)
                    if (!(d & 0x20)) handles.push_back(req.in[at + 1 + i]);
                at += 1 + count;
            } else {
                at += 2;
            }
        }
    }

    // the one input buffer of a command, whatever id the SDK gives it
    Buffer input() const {
        for (const Buffer &b : statics)
            if (b.address) return b;
        return {};
    }
};

// ---- the PC's connection ----

#ifdef _WIN32
// NL_NETWORK_CONNECTIVITY_HINT, from iphlpapi.dll when there (Windows 10 2004 and later)
struct ConnectivityHint {
    int level; // 0 unknown, 1 none, 2 local, 3 Internet, 4 constrained Internet, 5 hidden
    int cost;
    BOOLEAN approaching_limit, over_limit, roaming;
};

bool online() {
    if (const Sint64 mode = SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.wifi", 0)) return mode == 2; // Rosalina: 1 off, 2 forced on
    using Function = DWORD(WINAPI *)(ConnectivityHint *);
    static const Function hint = [] {
        HMODULE dll = LoadLibraryW(L"iphlpapi.dll");
        return dll ? reinterpret_cast<Function>(GetProcAddress(dll, "GetNetworkConnectivityHint")) : nullptr;
    }();
    static std::chrono::steady_clock::time_point checked{};
    static bool connected = true; // without the function: as if connected
    const auto now = std::chrono::steady_clock::now();
    if (hint && now - checked > std::chrono::seconds(2)) {
        checked = now;
        ConnectivityHint h{};
        const bool was = connected;
        connected = hint(&h) == NO_ERROR && (h.level == 3 || h.level == 4);
        if (connected != was) LOG("ac: the PC is %s", connected ? "online" : "offline");
    }
    return connected;
}
#else
bool online() { return SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.wifi", 0) != 1; } // Rosalina: 1 off
#endif

// the status bar's signal bars: WIFI_LINK_LEVEL (0 to 3) and the network state in the shared page
void show_connection(bool connected) {
    mem::ptr(mem::SHARED_PAGE + 0x66)[0] = connected ? 3 : 0;
    mem::ptr(mem::SHARED_PAGE + 0x67)[0] = connected ? 2 : 0; // 2: Internet
}

} // namespace
// a program that never asks ac:u (Notifications) has the signal bars too
void connection_at_start() { show_connection(online() && dump().program_id() != 0x0004001000021000ull); }
namespace {

struct Ac : Service {
    Ac() : Service("ac:u") {}
    bool closed = false; // CloseAsync since the last ConnectAsync (0x17)
    // System Settings leaves the network when it opens, and only joins it while one of its options needs the
    // Internet (the update, the connection test...): its status bar has no "Internet" until then
    bool joined = false;
    bool in_use() const { return joined || dump().program_id() != 0x0004001000021000ull; }

    void reply_word(Request &req, uint32_t v) {
        auto r = req.reply(2, 0);
        r.push(v);
    }

    void signal(const Request &req) {
        const Passed passed(req);
        for (uint32_t h : passed.handles)
            if (auto e = kernel::get<kernel::Event>(h)) e->signal();
    }

    // ac:i, Configuración's connections (3dbrew, AC Services): a working copy of one of the three slots
    // (0x0401 loads it, 0x0402 keeps it) whose fields have a getter (odd) followed by its setter
    // (even): a word, or bytes in a static buffer. In <data>/network_settings.bin as records of slot,
    // setter, size, bytes. The PC's own connection is what is really used
    using Fields = std::map<uint16_t, std::vector<uint8_t>>;
    std::map<uint32_t, Fields> slots;
    Fields working;
    bool slots_read = false;

    static std::filesystem::path slots_file() { return platform::state_dir() / "network_settings.bin"; }
    void read_slots() {
        if (slots_read) return;
        slots_read = true;
        std::ifstream f(slots_file(), std::ios::binary);
        for (uint32_t h[3]; f.read(reinterpret_cast<char *>(h), sizeof h) && h[2] <= 0x1000;) {
            std::vector<uint8_t> data(h[2]);
            if (!f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()))) break;
            slots[h[0]][uint16_t(h[1])] = std::move(data);
        }
        if (std::filesystem::exists(slots_file())) return;
        // the PC's connection, as the first one: used, "PC", no key, address and DNS by themselves
        const std::vector<uint8_t> yes = {1, 0, 0, 0};
        Fields &pc = slots[0];
        pc[0x040C] = yes, pc[0x040E] = yes, pc[0x0412] = {2, 0, 0, 0};
        pc[0x0410] = std::vector<uint8_t>(0x20, 0), pc[0x0410][0] = 'P', pc[0x0410][1] = 'C';
        pc[0x0448] = yes, pc[0x044A] = yes, pc[0x0456] = yes, pc[0x046E] = {0x78, 5, 0, 0}; // MTU 1400
    }
    void write_slots() {
        const auto path = slots_file(), next = std::filesystem::path(path).concat(".tmp");
        {
            std::ofstream f(next, std::ios::binary | std::ios::trunc);
            for (const auto &[slot, fields] : slots)
                for (const auto &[id, data] : fields) {
                    const uint32_t h[3] = {slot, id, uint32_t(data.size())};
                    f.write(reinterpret_cast<const char *>(h), sizeof h);
                    f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
                }
        }
        std::error_code ec;
        std::filesystem::rename(next, path, ec);
    }
    // the fields that are bytes (their setters are xxxx0002)
    static bool is_bytes(uint16_t setter) {
        for (uint16_t id : {0x410, 0x416, 0x418, 0x420, 0x426, 0x428, 0x42A, 0x430, 0x432, 0x434, 0x43A, 0x43C, 0x43E, 0x444, 0x446,
                            0x44C, 0x44E, 0x450, 0x452, 0x454, 0x466, 0x468, 0x46A})
            if (id == setter) return true;
        return false;
    }
    void network_setting(Request &req) {
        read_slots();
        const uint16_t id = req.id();
        if (id < 0x0407) LOG("ac: network settings %#06x, slot %u", id, req.arg(0));
        switch (id) {
        case 0x0401: working = slots[req.arg(0)]; break;                 // LoadNetworkSetting(slot)
        case 0x0402: slots[req.arg(0)] = working; break;                 // UpdateNetworkSetting(slot)
        case 0x0403: slots.erase(req.arg(0)); write_slots(); break;      // RemoveNetworkSetting(slot)
        case 0x0404: write_slots(); break;                               // FlushNetworkSetting
        case 0x0406: working.clear(); break;                             // InitializeNetworkSetting(slot)
        default:
            if (id < 0x0407) return unimplemented(*this, req);
            if (id & 1) { // a getter
                const auto it = working.find(uint16_t(id + 1));
                if (is_bytes(uint16_t(id + 1))) {
                    static const std::vector<uint8_t> none(0x40, 0);
                    const std::vector<uint8_t> &v = it == working.end() ? none : it->second;
                    // only as much as the program has room for (TLS + 0x180: size << 14 | 2, address)
                    const uint32_t room = mem::read32(req.ctx->tls + 0x184) ? mem::read32(req.ctx->tls + 0x180) >> 14 : 0;
                    auto r = req.reply(1, 2);
                    req.push_static_buffer(r, 0, v.data(), std::min<uint32_t>(room, uint32_t(v.size())));
                    return;
                }
                uint32_t v = 0;
                if (it != working.end()) std::memcpy(&v, it->second.data(), std::min<size_t>(4, it->second.size()));
                return reply_word(req, v);
            }
            if (is_bytes(id)) {
                const Buffer in = Passed(req).input();
                if (in.data()) working[id].assign(in.data(), in.data() + std::min<uint32_t>(in.size, 0x1000));
            } else {
                const uint32_t v = req.arg(0);
                working[id].assign(reinterpret_cast<const uint8_t *>(&v), reinterpret_cast<const uint8_t *>(&v) + 4);
            }
        }
        req.reply(1, 0);
    }

    void handle(Request &req) override {
        if (req.id() == 0x0004) joined = true;
        else if (req.id() == 0x0008 || req.id() == 0x0019) joined = false;
        const bool connected = online();
        show_connection(connected && in_use());
        switch (req.id()) {
        case 0x0001: { // CreateDefaultConfig -> 0x200-byte config, static buffer
            static const uint8_t config[0x200] = {};
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, config, sizeof config);
            break;
        }
        case 0x0004: // ConnectAsync(config, event): done at once
        case 0x0008: // CloseAsync(event)
            closed = req.id() == 0x0008;
            signal(req);
            req.reply(1, 0);
            break;
        case 0x0017: // (process, event): signalled once disconnected. After the connection test's
            // CloseAsync a thread waits on it for ever (0x155e8c of 0004001000021000); before
            // that (a connection in use) it isn't
            if (closed) signal(req);
            req.reply(1, 0);
            break;
        // ac:i, Configuración's connection test (wrappers at 0x156300-0x156a00 of 0004001000021000):
        // 0x15 and 0x19 hand over an event it waits for before going on: signalled at once
        case 0x0015:
        case 0x0019: // CloseAllAsync: from here on nothing is connected (0x17: the search of access points)
            if (req.id() == 0x0019) closed = true;
            signal(req);
            req.reply(1, 0);
            break;
        // setters: the 0x200-byte config comes in static buffer 0 and goes back changed in the
        // caller's receive buffer 0 (only these set one up: answering others with it wrote through
        // a stale pointer). The config is kept as it came: nothing here reads it.
        case 0x0022: // SetRequestEulaVersion (word)
        case 0x0024: // (word)
        case 0x0025: // (byte)
        case 0x0026: // (byte)
        case 0x0023: // AddAllowApType (byte)
        case 0x0028: // SetPowerSaveMode (byte)
        case 0x002A: // SetBssidFilter (the address)
        case 0x002B: // SetApNumFilter (number)
        case 0x0032: // SetAuthServerType (byte)
        case 0x002C: // SetFromApplication (word)
        case 0x002D: { // (byte, byte)
            const Passed passed(req);
            const Buffer in = passed.input();
            uint8_t config[0x200] = {};
            if (in.data()) std::memcpy(config, in.data(), std::min<uint32_t>(in.size, sizeof config));
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, config, sizeof config);
            break;
        }
        // getters from a config (static buffer 1): a byte in [2]
        case 0x0029: // GetPowerSaveMode
        case 0x0027:
            reply_word(req, 0);
            break;
        case 0x0031: { // (process) -> an event signalled when the status changes (wrapper 0x1568c0)
            // Configuración waits on it after ConnectAsync, then reads the status with 0x0C: the
            // connection is made at once, so it is signalled from the start (a sticky event)
            auto event = std::make_shared<kernel::Event>(kernel::ResetType::Sticky, "ac status");
            event->signal();
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(event)});
            break;
        }
        case 0x0005: // GetConnectResult
            req.reply(1, 0, connected ? kernel::RESULT_OK : 0xC8A12402);
            break;
        case 0x0009: req.reply(1, 0); break;           // GetCloseResult
        case 0x0016: // GetExclusiveResult
        case 0x0018: // GetUnExclusiveResult
        case 0x001A: // GetCloseAllResult
            req.reply(1, 0);
            break;
        case 0x001D: { // ScanAPs(size) -> how many, and 0x34 bytes of each in the static buffer
            // Configuración's «Buscar punto de acceso», which searched for ever without one: the PC's
            // connection, open, with the best signal (read at 0x207ecc of 0004001000021000: name length,
            // name, BSSID, signal, bars, and at +0x30 the security, 0 to 5)
            uint8_t ap[0x34] = {2, 0, 0, 0, 'P', 'C'};
            const uint8_t bssid[6] = {0x02, 0, 0, 0, 0, 1};
            std::memcpy(ap + 0x24, bssid, sizeof bssid);
            ap[0x2E] = 3;
            const uint32_t room = mem::read32(req.ctx->tls + 0x184) ? mem::read32(req.ctx->tls + 0x180) >> 14 : 0;
            const bool there = connected && room >= sizeof ap;
            auto r = req.reply(2, 2);
            r.push(there ? 1 : 0);
            req.push_static_buffer(r, 0, ap, there ? sizeof ap : 0);
            break;
        }
        case 0x000C: reply_word(req, connected && in_use() ? 3 : 0); break; // GetStatus: 3, with the Internet
        case 0x000D: reply_word(req, connected && in_use() ? 1 : 0); break; // GetWifiStatus: 1, connected
        case 0x003E: reply_word(req, connected && in_use()); break;  // IsConnected
        case 0x000F: reply_word(req, connected && in_use() ? 0 : 2); break; // GetConnectingInfraPriority: 0, the first; 2, none
        case 0x0040: req.reply(1, 0); break;           // SetClientVersion
        case 0x000A: reply_word(req, 0); break;        // GetLastErrorCode: none
        case 0x0011:                                   // GetNZoneApNumService: not in a Nintendo Zone
        case 0x0012:                                   // GetConnectingHotspot: none
        case 0x0014:                                   // GetConnectingLocation: no known place
            reply_word(req, 0);
            break;
        case 0x000E: { // GetCurrentAPInfo(size; buffer): name length, name, address..., as ScanAPs gives it
            const Passed passed(req);
            const Buffer out = passed.mapped.empty() ? Buffer{} : passed.mapped[0];
            uint8_t ap[0x34] = {2, 0, 0, 0, 'P', 'C'};
            ap[0x24] = 0x02, ap[0x29] = 1, ap[0x2E] = 3;
            if (out.data() && connected) std::memcpy(out.data(), ap, std::min<size_t>({out.size, req.arg(0), sizeof ap}));
            auto r = req.reply(1, 2, connected ? kernel::RESULT_OK : 0xC8A12402);
            r.push((out.size << 4) | 0xC);
            r.push(out.address);
            break;
        }
        case 0x0034: { // GetConnectingSsid
            static const uint8_t name[0x20] = {'P', 'C'};
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, name, sizeof name);
            break;
        }
        case 0x0035: reply_word(req, connected ? 2 : 0); break; // GetConnectingSsidLength
        case 0x0007:                                   // CancelConnectAsync: it was done at once
        case 0x002F:                                   // GetNZoneBeaconNotFoundEvent(event): not a Nintendo Zone
        case 0x0030:                                   // RegisterDisconnectEvent(event): never signalled
            req.reply(1, 0);
            break;
        // the proxy of the connection in use: none. Answering only the result left the words the
        // Internet Browser reads uninitialised: it took a proxy as set, looked up a garbage host name
        // and said «012-1018: could not connect to the proxy server»
        case 0x0036: reply_word(req, 0); break; // GetProxyEnable
        case 0x0038: reply_word(req, 0); break; // GetProxyPort
        case 0x0037:                            // GetProxyHost
        case 0x0039:                            // GetProxyUserName
        case 0x003A:                            // GetProxyPassword
        case 0x003B: {                          // GetConnectingProxyPassword: empty strings
            static const uint8_t empty[1] = {};
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, empty, sizeof empty);
            break;
        }
        default:
            if (req.id() >= 0x0401 && req.id() <= 0x046E) network_setting(req);
            else unimplemented(*this, req);
        }
    }
};

// ---- sockets ----

// the console's errno numbers (as its SDK reads them) for Winsock's
int32_t console_errno(int wsa) {
    switch (wsa) {
    case WSAEACCES: return 2;
    case WSAEADDRINUSE: return 3;
    case WSAEADDRNOTAVAIL: return 4;
    case WSAEAFNOSUPPORT: return 5;
    case WSAEWOULDBLOCK: return 6;
    case WSAEALREADY: return 7;
    case WSAEBADF: case WSAENOTSOCK: return 8;
    case WSAECONNABORTED: return 13;
    case WSAECONNREFUSED: return 14;
    case WSAECONNRESET: return 15;
    case WSAEDESTADDRREQ: return 17;
    case WSAEFAULT: return 21;
    case WSAEHOSTUNREACH: return 23;
    case WSAEINPROGRESS: return 26;
    case WSAEINTR: return 27;
    case WSAEINVAL: return 28;
    case WSAEISCONN: return 30;
    case WSAEMFILE: return 33;
    case WSAEMSGSIZE: return 35;
    case WSAENAMETOOLONG: return 37;
    case WSAENETDOWN: return 38;
    case WSAENETRESET: return 39;
    case WSAENETUNREACH: return 40;
    case WSAENOBUFS: return 42;
    case WSAENOPROTOOPT: return 51;
    case WSAENOTCONN: return 56;
    case WSAEOPNOTSUPP: return 63;
    case WSAEPROTONOSUPPORT: return 68;
    case WSAEPROTOTYPE: return 69;
    case WSAETIMEDOUT: return 76;
    default: return 29; // EIO
    }
}

constexpr int32_t ERR_BADF = -8, ERR_INVAL = -28;

int32_t failed() { return -console_errno(WSAGetLastError()); }

// HOME_SOC_LOG=1: connections and polls
bool soc_log() {
    static const bool on = std::getenv("HOME_SOC_LOG") != nullptr;
    return on;
}

// the console's sockaddr: length, family, port and address in network order
bool to_host(const Buffer &b, sockaddr_in &out) {
    std::memset(&out, 0, sizeof out);
    const uint8_t *p = b.data();
    if (!p || b.size < 8 || p[1] != 2) return false; // AF_INET
    out.sin_family = AF_INET;
    std::memcpy(&out.sin_port, p + 2, 2);
    std::memcpy(&out.sin_addr, p + 4, 4);
    return true;
}

std::vector<uint8_t> to_console(const sockaddr *a, size_t room) {
    std::vector<uint8_t> out(std::min<size_t>(room, 8), 0);
    if (a && a->sa_family == AF_INET && out.size() >= 8) {
        const auto *in = reinterpret_cast<const sockaddr_in *>(a);
        out[0] = 8, out[1] = 2;
        std::memcpy(&out[2], &in->sin_port, 2);
        std::memcpy(&out[4], &in->sin_addr, 4);
    }
    return out;
}

// HOME_NO_SERVERS=1 (tests): the programs' own sockets don't leave the PC either.
// A port instead of 1: every name and address is that port of this PC (a pretend server)
int no_servers() {
    static const char *value = std::getenv("HOME_NO_SERVERS");
    static const int port = value ? std::max(1, std::atoi(value)) : 0;
    return port;
}

// A name without a dot ("wikipedia") is not found at once, as the console's DNS answers: Windows also
// looks for it on the local network (LLMNR, NetBIOS) and took 7 s to give up, the Browser frozen meanwhile
int lookup(const char *node, const char *service, const addrinfo *hints, addrinfo **found) {
    *found = nullptr;
    if (node && *node && !std::strchr(node, '.') && !std::strchr(node, ':') && _stricmp(node, "localhost") != 0)
        return EAI_NONAME;
    if (no_servers() && node && *node && std::strncmp(node, "127.", 4) && _stricmp(node, "localhost")) {
        if (no_servers() == 1) return EAI_NONAME;
        node = "127.0.0.1";
    }
    return getaddrinfo(node, service, hints, found);
}

struct Socket {
    SOCKET s = INVALID_SOCKET;
    bool non_blocking = false;
    bool stream = false;
};

// Blocking calls let the other threads run meanwhile, as the console's sockets do
template <typename F> auto unlocked(Request &req, F f) {
    req.lock->unlock();
    auto result = f();
    req.lock->lock();
    return result;
}

struct Soc : Service {
    std::map<int32_t, Socket> sockets;
    int32_t next_fd = 3;
    bool started = false;

    Soc() : Service("soc:U") {}

    // of the network card the router is behind: a VPN's route comes first, but nothing in the house
    // reaches a program (ftpd) through it. 0: no such card
    static uint32_t card_address() {
#ifdef _WIN32
        const HMODULE ip = LoadLibraryW(L"iphlpapi.dll");
        using Get = ULONG(WINAPI *)(ULONG, ULONG, void *, IP_ADAPTER_ADDRESSES *, ULONG *);
        const auto get = ip ? reinterpret_cast<Get>(reinterpret_cast<void *>(GetProcAddress(ip, "GetAdaptersAddresses"))) : nullptr;
        using Row = DWORD(WINAPI *)(MIB_IF_ROW2 *);
        const auto entry = ip ? reinterpret_cast<Row>(reinterpret_cast<void *>(GetProcAddress(ip, "GetIfEntry2"))) : nullptr;
        if (!get || !entry) return 0;
        ULONG size = 64 * 1024;
        std::vector<uint64_t> memory(size / 8);
        auto *list = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(memory.data());
        if (get(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, list, &size)) return 0;
        for (auto *a = list; a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress || !a->FirstGatewayAddress) continue;
            MIB_IF_ROW2 row{};
            row.InterfaceLuid = a->Luid;
            if (entry(&row) == NO_ERROR && row.InterfaceAndOperStatusFlags.HardwareInterface)
                return reinterpret_cast<const sockaddr_in *>(a->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr;
        }
#endif
        return 0;
    }

    // this PC's address on its way out (no packet is sent)
    static uint32_t own_address() {
        if (const uint32_t card = card_address()) return card;
        uint32_t address = htonl(INADDR_LOOPBACK);
        const SOCKET probe = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in to{};
        to.sin_family = AF_INET, to.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
        if (probe != INVALID_SOCKET && connect(probe, reinterpret_cast<sockaddr *>(&to), sizeof to) == 0) {
            sockaddr_in self{};
            int length = sizeof self;
            if (getsockname(probe, reinterpret_cast<sockaddr *>(&self), &length) == 0) address = self.sin_addr.s_addr;
        }
        if (probe != INVALID_SOCKET) closesocket(probe);
        return address;
    }

    void reply_value(Request &req, int32_t v) {
        auto r = req.reply(2, 0);
        r.push(uint32_t(v));
    }

    Socket *find(int32_t fd) {
        auto it = sockets.find(fd);
        return it == sockets.end() ? nullptr : &it->second;
    }

    static int option_level(uint32_t level) { return level == 0xFFFF ? SOL_SOCKET : int(level); }
    static int option_name(uint32_t level, uint32_t name) {
        if (level == 0xFFFF && name == 0x1009) return SO_ERROR; // the console numbers it apart
        if (level == IPPROTO_TCP && name == 0x2001) return TCP_NODELAY;
        return int(name);
    }

    // recv/send flags: MSG_OOB 1, MSG_PEEK 2 as Winsock; MSG_DONTWAIT 4 is done by polling first
    template <typename F> int32_t transfer(Request &req, Socket &s, uint32_t flags, bool reading, F f) {
        const bool dont_wait = (flags & 4) || s.non_blocking;
        if (dont_wait) {
            WSAPOLLFD p{s.s, short(reading ? POLLRDNORM : POLLWRNORM), 0};
            if (WSAPoll(&p, 1, 0) == 0) return -6; // EAGAIN
        }
        const int got = unlocked(req, [&] { return f(int(flags & 3)); });
        return got == SOCKET_ERROR ? failed() : got;
    }

    void handle(Request &req) override {
        if (!started) {
            WSADATA data;
            started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        }
        const Passed passed(req);
        switch (req.id()) {
        case 0x0001: // InitializeSockets(memory size, process, shared memory)
            LOG("soc: InitializeSockets");
            req.reply(1, 0);
            break;
        case 0x0019: // ShutdownSockets
        case 0x0021: // CloseSockets (3dbrew; 0x23 is AddGlobalSocket)
            for (auto &[fd, s] : sockets) closesocket(s.s);
            sockets.clear();
            req.reply(1, 0);
            break;
        case 0x0002: { // Socket(domain, type, protocol)
            const uint32_t domain = req.arg(0), type = req.arg(1), protocol = req.arg(2);
            if (domain != 2 || (type != 1 && type != 2)) {
                reply_value(req, -5); // EAFNOSUPPORT
                break;
            }
            const SOCKET s = socket(AF_INET, type == 1 ? SOCK_STREAM : SOCK_DGRAM, int(protocol));
            if (s == INVALID_SOCKET) {
                reply_value(req, failed());
                break;
            }
            const int32_t fd = next_fd++;
            sockets[fd] = {s, false, type == 1};
            LOG("soc: socket %d (%s)", fd, type == 1 ? "TCP" : "UDP");
            reply_value(req, fd);
            break;
        }
        case 0x000B: { // Close(fd)
            Socket *s = find(int32_t(req.arg(0)));
            if (!s) {
                reply_value(req, ERR_BADF);
                break;
            }
            const int r = closesocket(s->s);
            sockets.erase(int32_t(req.arg(0)));
            reply_value(req, r == SOCKET_ERROR ? failed() : 0);
            break;
        }
        case 0x0003: { // Listen(fd, backlog)
            Socket *s = find(int32_t(req.arg(0)));
            reply_value(req, !s ? ERR_BADF : listen(s->s, int(req.arg(1))) == SOCKET_ERROR ? failed() : 0);
            break;
        }
        case 0x0005:   // Bind(fd, address length; address)
        case 0x0006: { // Connect(fd, address length; address)
            Socket *s = find(int32_t(req.arg(0)));
            sockaddr_in a;
            if (!s || !to_host(passed.input(), a)) {
                reply_value(req, !s ? ERR_BADF : ERR_INVAL);
                break;
            }
            int r;
            if (req.id() == 0x0005) r = bind(s->s, reinterpret_cast<sockaddr *>(&a), sizeof a);
            else {
                // the Internet Browser's secure connections: to a bridge through Windows' TLS (tls_bridge.h)
                tls_bridge::redirect(a);
                if (no_servers() > 1 || (no_servers() && reinterpret_cast<const uint8_t *>(&a.sin_addr)[1 - 1] != 127))
                    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), a.sin_port = htons(u_short(no_servers() > 1 ? no_servers() : 9));
                const SOCKET h = s->s;
                r = unlocked(req, [&] { return connect(h, reinterpret_cast<sockaddr *>(&a), sizeof a); });
            }
            int32_t result = r == SOCKET_ERROR ? failed() : 0;
            // a non-blocking connect under way: Windows says WSAEWOULDBLOCK, the console EINPROGRESS (the
            // Internet Browser took EAGAIN for a failure and closed the socket)
            if (req.id() == 0x0006 && result == -6 && s->non_blocking) result = -26;
            if (soc_log())
                LOG("soc: %s(%d, %u.%u.%u.%u:%u) -> %d", req.id() == 0x0005 ? "bind" : "connect", int32_t(req.arg(0)),
                    reinterpret_cast<const uint8_t *>(&a.sin_addr)[1 - 1], reinterpret_cast<const uint8_t *>(&a.sin_addr)[2 - 1], reinterpret_cast<const uint8_t *>(&a.sin_addr)[3 - 1],
                    reinterpret_cast<const uint8_t *>(&a.sin_addr)[4 - 1], ntohs(a.sin_port), result);
            reply_value(req, result);
            break;
        }
        case 0x0004: { // Accept(fd, address room) -> fd; address
            Socket *s = find(int32_t(req.arg(0)));
            sockaddr_storage a{};
            int length = sizeof a;
            int32_t result = ERR_BADF;
            if (s) {
                const SOCKET h = s->s;
                if (s->non_blocking) {
                    WSAPOLLFD p{h, POLLRDNORM, 0};
                    if (WSAPoll(&p, 1, 0) == 0) result = -6;
                }
                if (result == ERR_BADF) {
                    const SOCKET got =
                        unlocked(req, [&] { return accept(h, reinterpret_cast<sockaddr *>(&a), &length); });
                    if (got == INVALID_SOCKET) result = failed();
                    else result = next_fd++, sockets[result] = {got, false, true};
                }
            }
            const auto address = to_console(reinterpret_cast<sockaddr *>(&a), req.arg(1));
            auto r = req.reply(2, 2);
            r.push(uint32_t(result));
            req.push_static_buffer(r, 0, address.data(), uint32_t(address.size()));
            break;
        }
        case 0x0007:   // RecvFromOther(fd, length, flags, address room; mapped output)
        case 0x0008: { // RecvFrom(fd, length, flags, address room) -> data, address (static)
            Socket *s = find(int32_t(req.arg(0)));
            const uint32_t length = req.arg(1), flags = req.arg(2), room = req.arg(3);
            std::vector<uint8_t> data(length);
            sockaddr_storage a{};
            int alength = sizeof a;
            int32_t got = ERR_BADF;
            if (s)
                got = transfer(req, *s, flags, true, [&](int f) {
                    return recvfrom(s->s, reinterpret_cast<char *>(data.data()), int(length), f,
                                    reinterpret_cast<sockaddr *>(&a), &alength);
                });
            const auto address = to_console(got >= 0 ? reinterpret_cast<sockaddr *>(&a) : nullptr, room);
            if (soc_log())
                LOG("soc: recv%s(%d, %u, flags %#x) -> %d: %02x %02x %02x %02x %02x %02x %02x", req.id() == 7 ? "other" : "",
                    int32_t(req.arg(0)), length, flags, got, got > 0 ? data[0] : 0, got > 1 ? data[1] : 0,
                    got > 2 ? data[2] : 0, got > 3 ? data[3] : 0, got > 4 ? data[4] : 0, got > 5 ? data[5] : 0,
                    got > 6 ? data[6] : 0);
            if (req.id() == 0x0007) {
                if (got > 0 && !passed.mapped.empty() && passed.mapped[0].data())
                    std::memcpy(passed.mapped[0].data(), data.data(), std::min<size_t>(got, passed.mapped[0].size));
                auto r = req.reply(2, 4);
                r.push(uint32_t(got));
                req.push_static_buffer(r, 0, address.data(), uint32_t(address.size()));
                const Buffer out = passed.mapped.empty() ? Buffer{} : passed.mapped[0];
                r.push((out.size << 4) | 0xC);
                r.push(out.address);
            } else {
                auto r = req.reply(3, 4);
                r.push(uint32_t(got));
                r.push(uint32_t(std::max(got, 0)));
                req.push_static_buffer(r, 0, data.data(), uint32_t(std::max(got, 0)));
                req.push_static_buffer(r, 1, address.data(), uint32_t(address.size()));
            }
            break;
        }
        case 0x0009:   // SendToOther(fd, length, flags, address length; address, mapped input)
        case 0x000A: { // SendTo(fd, length, flags, address length; data, address)
            Socket *s = find(int32_t(req.arg(0)));
            const uint32_t length = req.arg(1), flags = req.arg(2), alength = req.arg(3);
            const Buffer data = req.id() == 0x0009 ? (passed.mapped.empty() ? Buffer{} : passed.mapped[0])
                                                   : passed.statics[2];
            sockaddr_in a;
            const bool to = alength && to_host(passed.statics[1], a);
            int32_t sent = ERR_BADF;
            if (s && data.data())
                sent = transfer(req, *s, flags, false, [&](int f) {
                    return sendto(s->s, reinterpret_cast<const char *>(data.data()),
                                  int(std::min(length, data.size)), f,
                                  to ? reinterpret_cast<sockaddr *>(&a) : nullptr, to ? sizeof a : 0);
                });
            if (soc_log()) {
                const uint8_t *d = data.data();
                LOG("soc: send%s(%d, %u, flags %#x) -> %d: %02x %02x %02x %02x %02x %02x", req.id() == 9 ? "other" : "",
                    int32_t(req.arg(0)), length, flags, sent, d && data.size > 0 ? d[0] : 0, d && data.size > 1 ? d[1] : 0,
                    d && data.size > 2 ? d[2] : 0, d && data.size > 3 ? d[3] : 0, d && data.size > 4 ? d[4] : 0,
                    d && data.size > 5 ? d[5] : 0);
                // HOME_SOC_LOG=2: whole (TLS greetings and the like)
                if (std::getenv("HOME_SOC_LOG")[0] == '2' && d && sent > 0) {
                    std::string hex;
                    char byte[4];
                    for (int32_t i = 0; i < std::min<int32_t>(sent, 1024); i++) std::snprintf(byte, sizeof byte, "%02x", d[i]), hex += byte;
                    LOG("soc:   %s", hex.c_str());
                }
            }
            if (req.id() == 0x0009) {
                auto r = req.reply(2, 2);
                r.push(uint32_t(sent));
                r.push((data.size << 4) | 0xA);
                r.push(data.address);
            } else {
                reply_value(req, sent);
            }
            break;
        }
        case 0x000C: { // Shutdown(fd, how): 0 read, 1 write, 2 both, as Winsock
            Socket *s = find(int32_t(req.arg(0)));
            reply_value(req, !s ? ERR_BADF : shutdown(s->s, int(req.arg(1))) == SOCKET_ERROR ? failed() : 0);
            break;
        }
        case 0x0011: { // GetSockOpt(fd, level, name, length) -> length; value
            Socket *s = find(int32_t(req.arg(0)));
            std::vector<uint8_t> value(std::max<uint32_t>(req.arg(3), 4));
            int length = int(value.size()), result = ERR_BADF;
            if (s) {
                result = getsockopt(s->s, option_level(req.arg(1)), option_name(req.arg(1), req.arg(2)),
                                    reinterpret_cast<char *>(value.data()), &length) == SOCKET_ERROR ? failed() : 0;
                if (!result && option_name(req.arg(1), req.arg(2)) == SO_ERROR) { // to the console's numbers
                    int32_t e;
                    std::memcpy(&e, value.data(), 4);
                    e = e ? console_errno(e) : 0;
                    std::memcpy(value.data(), &e, 4);
                }
            }
            auto r = req.reply(3, 2);
            r.push(uint32_t(result));
            r.push(uint32_t(length));
            req.push_static_buffer(r, 0, value.data(), uint32_t(std::min<size_t>(length, req.arg(3))));
            break;
        }
        case 0x0012: { // SetSockOpt(fd, level, name, length; value)
            Socket *s = find(int32_t(req.arg(0)));
            const Buffer v = passed.input();
            reply_value(req, !s ? ERR_BADF
                             : setsockopt(s->s, option_level(req.arg(1)), option_name(req.arg(1), req.arg(2)),
                                          reinterpret_cast<const char *>(v.data()),
                                          int(std::min(req.arg(3), v.size))) == SOCKET_ERROR ? failed() : 0);
            break;
        }
        case 0x0013: { // Fcntl(fd, command, argument): F_GETFL 3, F_SETFL 4; O_NONBLOCK 4
            Socket *s = find(int32_t(req.arg(0)));
            if (!s) {
                reply_value(req, ERR_BADF);
                break;
            }
            if (req.arg(1) == 3) {
                reply_value(req, s->non_blocking ? 4 : 0);
            } else if (req.arg(1) == 4) {
                u_long on = (req.arg(2) & 4) != 0;
                s->non_blocking = on;
                reply_value(req, ioctlsocket(s->s, FIONBIO, &on) == SOCKET_ERROR ? failed() : 0);
            } else {
                reply_value(req, ERR_INVAL);
            }
            break;
        }
        case 0x0014: { // Poll(count, timeout ms; fds) -> how many; fds. The console's pollfd: fd, events, revents
            const uint32_t count = std::min<uint32_t>(req.arg(0), 64);
            const int timeout = int32_t(req.arg(1));
            const Buffer in = passed.input();
            std::vector<int32_t> fds(count * 3, 0);
            if (in.data()) std::memcpy(fds.data(), in.data(), std::min<size_t>(in.size, fds.size() * 4));
            std::vector<WSAPOLLFD> host(count);
            for (uint32_t i = 0; i < count; i++) {
                const Socket *s = find(fds[i * 3]);
                const int32_t e = fds[i * 3 + 1];
                // the console's bits (3dbrew SOCU:poll): 0x01 readable, 0x02 urgent, 0x08 writable
                // (POLLWRNORM: the Internet Browser waits for a connection with it), 0x10 POLLWRBAND
                // (libctru's POLLOUT), 0x20 invalid; no HUP nor ERR
                host[i] = {s ? s->s : INVALID_SOCKET,
                           short(((e & 0x01) ? POLLRDNORM : 0) | ((e & 0x02) ? POLLRDBAND : 0) |
                                 ((e & 0x18) ? POLLWRNORM : 0)),
                           0};
            }
            int ready = count ? unlocked(req, [&] { return WSAPoll(host.data(), ULONG(count), timeout); }) : 0;
            if (ready == SOCKET_ERROR) ready = failed();
            for (uint32_t i = 0; i < count; i++) {
                const short r = host[i].fd == INVALID_SOCKET ? POLLNVAL : host[i].revents;
                const int32_t e = fds[i * 3 + 1];
                // a closed or failed socket shows as what was asked for (reading or writing it then
                // says why), as Windows' POLLHUP and POLLERR have no bit of their own here
                const bool broken = (r & (POLLHUP | POLLERR)) != 0;
                fds[i * 3 + 2] = (((r & POLLRDNORM) || broken) ? (e & 0x01) : 0) | ((r & POLLRDBAND) ? (e & 0x02) : 0) |
                                 (((r & POLLWRNORM) || broken) ? (e & 0x18) : 0) | ((r & POLLNVAL) ? 0x20 : 0);
            }
            if (soc_log())
                for (uint32_t i = 0; i < count; i++)
                    LOG("soc: poll(%d, events %#x, %d ms) -> %d, revents %#x", fds[i * 3], fds[i * 3 + 1], timeout, ready,
                        fds[i * 3 + 2]);
            auto r = req.reply(2, 2);
            r.push(uint32_t(ready));
            req.push_static_buffer(r, 0, fds.data(), count * 12);
            break;
        }
        case 0x0016: { // GetHostId -> this PC's address on its way out (no packet is sent)
            auto r = req.reply(2, 0);
            r.push(own_address());
            break;
        }
        case 0x000E: { // GetHostByAddr(address length, type, room; address) -> hostent
            const Buffer *in = nullptr;
            for (const Buffer &b : passed.statics)
                if (b.data() && b.size >= 4) { in = &b; break; }
            sockaddr_in a{};
            a.sin_family = AF_INET;
            if (in) std::memcpy(&a.sin_addr, in->data(), 4);
            char name[256] = {};
            const int e = in ? unlocked(req, [&] {
                return getnameinfo(reinterpret_cast<sockaddr *>(&a), sizeof a, name, sizeof name, nullptr, 0, NI_NAMEREQD);
            }) : -1;
            std::vector<uint8_t> out(8 + 256 + 24 * 256 + 24 * 16, 0);
            const uint16_t head[4] = {2, 4, uint16_t(e ? 0 : 1), 0};
            std::memcpy(out.data(), head, sizeof head);
            std::memcpy(&out[8], name, std::strlen(name));
            if (!e) std::memcpy(&out[8 + 256 + 24 * 256], &a.sin_addr, 4);
            auto r = req.reply(2, 2);
            r.push(e ? uint32_t(-1) : 0);
            req.push_static_buffer(r, 0, out.data(), uint32_t(std::min<size_t>(out.size(), req.arg(2))));
            break;
        }
        case 0x0015: reply_value(req, 0); break; // SockAtMark: no urgent data here
        case 0x001A: { // GetNetworkOpt(level, name, length) -> value (libctru: SOL_CONFIG 0xFFFE)
            const uint32_t name = req.arg(1), room = req.arg(2);
            std::vector<uint8_t> value(room, 0);
            auto put = [&](uint32_t at, uint32_t v) {
                if (at + 4 <= value.size()) std::memcpy(&value[at], &v, 4);
            };
            uint32_t length = room;
            switch (name) {
            case 0x1004: length = std::min<uint32_t>(room, 6); break; // MAC address: none of its own
            case 0x4003: { // IP info: address, netmask, broadcast
                const uint32_t ip = own_address(), mask = htonl(0xFFFFFF00);
                put(0, ip), put(4, mask), put(8, (ip & mask) | ~mask);
                length = std::min<uint32_t>(room, 12);
                break;
            }
            case 0x4004: put(0, 1500), length = std::min<uint32_t>(room, 4); break; // MTU
            case 0x8002: case 0x9002: { // UDP and TCP socket counts
                uint32_t n = 0;
                for (auto &[fd, k] : sockets) n += (name == 0x9002) == k.stream;
                put(0, n), length = std::min<uint32_t>(room, 4);
                break;
            }
            case 0xC001: put(0, 86400), length = std::min<uint32_t>(room, 4); break; // DHCP lease time
            default: length = 0; break; // tables: empty
            }
            auto r = req.reply(3, 2);
            r.push(0);
            r.push(length);
            req.push_static_buffer(r, 0, value.data(), length);
            break;
        }
        case 0x001F: { // GetResolverInfo -> nothing to tell
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x001B: reply_value(req, -68); break; // ICMPSocket: EPROTONOSUPPORT (no raw sockets on Windows)
        case 0x001C: case 0x001D: case 0x001E: reply_value(req, ERR_BADF); break; // ICMPPing/Cancel/Close
        case 0x0020: reply_value(req, -63); break; // SendToMultiple: EOPNOTSUPP
        case 0x0022: case 0x0023: req.reply(1, 0); break; // AddGlobalSocket and its inverse
        case 0x0017:   // GetSockName(fd, room) -> address
        case 0x0018: { // GetPeerName
            Socket *s = find(int32_t(req.arg(0)));
            sockaddr_storage a{};
            int length = sizeof a, result = ERR_BADF;
            if (s) {
                const int r = req.id() == 0x0017 ? getsockname(s->s, reinterpret_cast<sockaddr *>(&a), &length)
                                                 : getpeername(s->s, reinterpret_cast<sockaddr *>(&a), &length);
                result = r == SOCKET_ERROR ? failed() : 0;
            }
            const auto address = to_console(result ? nullptr : reinterpret_cast<sockaddr *>(&a), req.arg(1));
            auto r = req.reply(2, 2);
            r.push(uint32_t(result));
            req.push_static_buffer(r, 0, address.data(), uint32_t(address.size()));
            break;
        }
        case 0x000D: { // GetHostByName(name length, room; name) -> hostent
            // the name comes in static buffer 3 (libctru, the Internet Browser): reading a mapped buffer
            // gave garbage
            const Buffer name = passed.statics[3].data() ? passed.statics[3] : passed.input();
            const std::string host(reinterpret_cast<const char *>(name.data()),
                                   strnlen(reinterpret_cast<const char *>(name.data()), name.size));
            addrinfo hints{}, *found = nullptr;
            hints.ai_family = AF_INET;
            const int e = unlocked(req, [&] { return lookup(host.c_str(), nullptr, &hints, &found); });
            LOG("soc: GetHostByName(%s)%s", host.c_str(), e ? ": not found" : "");
            // type, length, address count, alias count, name[256], aliases[24][256], addresses[24][16]
            std::vector<uint8_t> out(8 + 256 + 24 * 256 + 24 * 16, 0);
            uint16_t count = 0;
            for (addrinfo *a = found; a && count < 24; a = a->ai_next, count++)
                std::memcpy(&out[8 + 256 + 24 * 256 + count * 16],
                            &reinterpret_cast<sockaddr_in *>(a->ai_addr)->sin_addr, 4);
            const uint16_t head[4] = {2, 4, count, 0};
            std::memcpy(out.data(), head, sizeof head);
            std::memcpy(&out[8], host.data(), std::min<size_t>(host.size(), 255));
            if (found) freeaddrinfo(found);
            auto r = req.reply(2, 2);
            r.push(e ? uint32_t(-1) : 0);
            req.push_static_buffer(r, 0, out.data(), uint32_t(std::min<size_t>(out.size(), req.arg(1))));
            break;
        }
        case 0x000F: { // GetAddrInfo(node, service, hints lengths, room) -> results (0x130 bytes each)
            auto text = [](const Buffer &b) {
                return b.data() ? std::string(reinterpret_cast<const char *>(b.data()),
                                              strnlen(reinterpret_cast<const char *>(b.data()), b.size))
                                : std::string();
            };
            const std::string node = text(passed.statics[5]), service = text(passed.statics[6]);
            addrinfo hints{}, *found = nullptr;
            hints.ai_family = AF_INET;
            if (const uint8_t *h = passed.statics[7].data(); h && passed.statics[7].size >= 16) {
                int32_t w[4];
                std::memcpy(w, h, sizeof w);
                hints.ai_flags = w[0] & (AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST);
                hints.ai_socktype = w[2] == 1 ? SOCK_STREAM : w[2] == 2 ? SOCK_DGRAM : 0;
                hints.ai_protocol = w[3];
            }
            const int e = unlocked(req, [&] {
                return lookup(node.empty() ? nullptr : node.c_str(), service.empty() ? nullptr : service.c_str(),
                                   &hints, &found);
            });
            LOG("soc: GetAddrInfo(%s, %s)%s", node.c_str(), service.c_str(), e ? ": not found" : "");
            const uint32_t room = req.arg(3);
            std::vector<uint8_t> out;
            uint32_t count = 0;
            for (addrinfo *a = found; a && (count + 1) * 0x130 <= room; a = a->ai_next) {
                if (a->ai_family != AF_INET) continue;
                std::vector<uint8_t> entry(0x130, 0);
                const int32_t w[5] = {a->ai_flags, 2, a->ai_socktype == SOCK_STREAM ? 1 : 2, a->ai_protocol, 8};
                std::memcpy(entry.data(), w, sizeof w);
                if (a->ai_canonname) std::strncpy(reinterpret_cast<char *>(&entry[20]), a->ai_canonname, 255);
                const auto address = to_console(a->ai_addr, 8);
                std::memcpy(&entry[20 + 256], address.data(), address.size());
                out.insert(out.end(), entry.begin(), entry.end());
                count++;
            }
            if (found) freeaddrinfo(found);
            auto r = req.reply(3, 2);
            r.push(e ? uint32_t(-1) : 0); // EAI failures read as -1 here
            r.push(count);
            req.push_static_buffer(r, 0, out.data(), uint32_t(out.size()));
            break;
        }
        case 0x0010: { // GetNameInfo(address length, host room, service room, flags; address)
            sockaddr_in a;
            char host[256] = {}, service[32] = {};
            int e = -1;
            if (to_host(passed.input(), a))
                e = unlocked(req, [&] {
                    return getnameinfo(reinterpret_cast<sockaddr *>(&a), sizeof a, host, sizeof host, service,
                                       sizeof service, int(req.arg(3)) & (NI_NUMERICHOST | NI_NUMERICSERV));
                });
            auto r = req.reply(2, 4);
            r.push(e ? uint32_t(-1) : 0);
            req.push_static_buffer(r, 0, host, uint32_t(std::min<size_t>(std::strlen(host) + 1, req.arg(1))));
            req.push_static_buffer(r, 1, service, uint32_t(std::min<size_t>(std::strlen(service) + 1, req.arg(2))));
            break;
        }
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace

void register_http();    // home_menu/http.cpp
void register_friends(); // home_menu/friends_service.cpp
void register_lcd();     // home_menu/lcd.cpp
void register_camera();  // home_menu/camera.cpp
void register_local_play(); // home_menu/local_play.cpp
void register_ir_rst();     // home_menu/ir_rst.cpp
void register_ldr_ro();     // home_menu/ldr_ro.cpp
void register_act();        // home_menu/act.cpp
void register_nfc();        // home_menu/nfc.cpp
void register_system_services(); // home_menu/system_services.cpp

void register_dlc(); // dlc.cpp: am:app
void register_ssl(); // ssl.cpp

namespace {
std::shared_ptr<Soc> &soc() {
    static auto s = std::make_shared<Soc>();
    return s;
}
}
// ssl:C works over a program's socket
bool soc_socket(int32_t fd, SOCKET &out) {
    const Socket *s = soc()->find(fd);
    if (s) out = s->s;
    return s != nullptr;
}
void register_homebrew(); // hbldr.cpp
void register_nim_u();    // nim_u.cpp

void register_network() {
    register_http();
    register_dlc();
    register_homebrew();
    register_friends();
    register_lcd();
    register_camera();
    register_local_play();
    register_ir_rst();
    register_ldr_ro();
    register_act();
    register_nfc();
    register_system_services();
    register_service({"ac:u", "ac:i"}, std::make_shared<Ac>());
    register_service({"soc:U"}, soc());
    register_ssl();
    register_nim_u();
}

} // namespace hle
