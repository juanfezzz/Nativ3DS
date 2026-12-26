// Checks service commands as a program sends them (their words and buffers), without a game: ssl:C against
// openssl's test server on this PC, and am:app's downloadable content on a made-up title in a folder of the
// test's own. Built and run by test_services.sh; not in dist.
#include "dlc.h"
#include "hle/service.h"
#include "memory.h"
#include "titles.h"

#include <winsock2.h>
#include <windows.h>
#include "client_cert.h"

#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>

// the rest of the runtime, as little as these services need
namespace {
std::map<std::string, std::shared_ptr<hle::Service>> services;
titles::Title dlc_title;
SOCKET guest_socket = INVALID_SOCKET;
}
namespace hle {
void register_service(std::initializer_list<const char *> names, std::shared_ptr<Service> s) { for (auto n : names) services[n] = s; }
void unimplemented(const Service &s, const Request &req) { std::printf("WRONG %s: %#x isn't there\n", s.name.c_str(), req.id()); }
bool soc_socket(int32_t fd, SOCKET &out) { return fd == 3 && (out = guest_socket, true); }
const client_cert::ClientCertificate *console_certificate() { return nullptr; }
void register_ssl();
void register_dlc();
}
namespace titles { const Title *find(uint64_t id) { return id == dlc_title.id ? &dlc_title : nullptr; } }
namespace kernel {
Thread *current_thread() { return nullptr; }
void release_cpu() {}
uint64_t ticks() { return 0; }
void preempt_from_guest() {}
void end_guest_thread() {}
std::atomic<bool> guest_stop{false};
void reacquire_cpu(std::unique_lock<std::mutex> &, Thread *) {}
}
uint64_t running = 0x0004000000137e00ULL;
uint64_t test_program_id() { return running; }

static int wrong = 0, checks = 0;
static void expect(const char *what, bool ok) { std::printf("%s %s\n", ok ? "ok   " : "WRONG", what), wrong += !ok, checks++; }

constexpr uint32_t FROM = mem::VRAM_BASE, INTO = mem::VRAM_BASE + 0x80000;
static std::mutex guest;
// a command: header, then its words; the reply's words come back
static std::vector<uint32_t> call(const char *service, std::vector<uint32_t> words) {
    static uint32_t cmd[64];
    std::memset(cmd, 0xCC, sizeof cmd);
    std::copy(words.begin(), words.end(), cmd);
    std::unique_lock lock(guest);
    hle::Request r{cmd, nullptr, &lock, {}};
    std::memcpy(r.in, cmd, sizeof cmd);
    services.at(service)->handle(r);
    const uint32_t size = 1 + ((cmd[0] >> 6) & 0x3F) + (cmd[0] & 0x3F);
    return {cmd + 1, cmd + size};
}
static uint32_t R(uint32_t size) { return size << 4 | 0xA; }
static uint32_t W(uint32_t size) { return size << 4 | 0xC; }
static uint32_t put(uint32_t at, const void *p, size_t n) { std::memcpy(mem::ptr(at), p, n); return at; }

static void ssl(int port, const std::vector<uint8_t> &root) {
    const char host[] = "console.test";
    auto dial = [&](bool wait) {
        guest_socket = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_port = htons(u_short(port)), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(guest_socket, reinterpret_cast<sockaddr *>(&a), sizeof a)) std::printf("no server\n"), std::exit(2);
        u_long on = !wait;
        ioctlsocket(guest_socket, FIONBIO, &on);
    };
    auto context = [&](uint32_t options) {
        return call("ssl:C", {0x000200C2, 3, options, sizeof host, R(sizeof host), put(FROM, host, sizeof host)});
    };
    expect("ssl: Initialize", call("ssl:C", {0x00010002, 0x20, 0})[0] == 0);
    auto random = call("ssl:C", {0x00110042, 32, W(32), INTO});
    expect("ssl: GenerateRandomData", random.size() == 3 && random[0] == 0 && random[2] == INTO && std::memcmp(mem::ptr(INTO), std::vector<uint8_t>(32).data(), 32));

    dial(true);
    auto none = context(0);
    expect("ssl: CreateContext gives its buffer back", none.size() == 4 && none[0] == 0 && none[2] == R(sizeof host) && none[3] == FROM);
    expect("ssl: without authorities, 0xD8A0B814", call("ssl:C", {0x00130040, none[1]})[0] == 0xD8A0B814);
    expect("ssl: DestroyContext", call("ssl:C", {0x001E0040, none[1]})[0] == 0);
    closesocket(guest_socket);

    dial(true);
    auto free_ = context(0x200);
    expect("ssl: told not to check, it opens", call("ssl:C", {0x00130040, free_[1]})[0] == 0);
    call("ssl:C", {0x001E0040, free_[1]});
    closesocket(guest_socket);

    dial(false); // non-blocking
    const uint32_t chain = call("ssl:C", {0x00030000})[1];
    auto added = call("ssl:C", {0x00050082, chain, uint32_t(root.size()), R(uint32_t(root.size())), put(FROM + 0x1000, root.data(), root.size())});
    expect("ssl: AddTrustedRootCA", added[0] == 0 && added[1]);
    const uint32_t c = context(0)[1];
    expect("ssl: ContextSetRootCertChain", call("ssl:C", {0x00180080, c, chain})[0] == 0);
    uint32_t r, again = 0;
    while ((r = call("ssl:C", {0x00140040, c})[0]) == 0xD840B807) again++, Sleep(1);
    expect("ssl: a non-blocking connection waits (0xD840B807), then opens", r == 0 && again);
    const char ask[] = "GET /big.bin HTTP/1.0\r\n\r\n";
    expect("ssl: Write", call("ssl:C", {0x00170082, c, sizeof ask - 1, R(sizeof ask - 1), put(FROM, ask, sizeof ask)})[1] == sizeof ask - 1);
    size_t all = 0;
    std::vector<uint32_t> got;
    for (;;) {
        got = call("ssl:C", {0x00150082, c, 0x4000, W(0x4000), INTO});
        if (got[0] == 0xD840B802) { Sleep(1); continue; }
        if (got[0]) break;
        if (!all) expect("ssl: Read", !std::memcmp(mem::ptr(INTO), "HTTP", 4));
        all += got[1];
    }
    expect("ssl: all of it, then the end (0xD8A0B806)", all > 300000 && got[0] == 0xD8A0B806);
    call("ssl:C", {0x001C00C4, c, 16, 32, W(16), INTO, W(32), INTO + 64});
    expect("ssl: ContextGetProtocolCipher", !std::strcmp(reinterpret_cast<char *>(mem::ptr(INTO)), "TLSv1.2") && *mem::ptr(INTO + 64));
    expect("ssl: DestroyRootCertChain, once", call("ssl:C", {0x00040040, chain})[0] == 0 && call("ssl:C", {0x00040040, chain})[0] == 0xD8A0B836);
    call("ssl:C", {0x001E0040, c});
    expect("ssl: a closed context reads nothing", call("ssl:C", {0x00150082, c, 16, W(16), INTO})[0] != 0);
}

static void downloadable(const std::filesystem::path &folder) {
    namespace fs = std::filesystem;
    fs::remove_all(folder);
    fs::create_directories(folder);
    const std::string head = "version 1040 ticket 4db3a\n", line0 = "0 1a 1 4096 1 1\n", line2 = "2 1c 4001 8192 0 0\n";
    std::ofstream(folder / "contents.txt", std::ios::binary) << head << line0 << "1 1b 4001 4096 1 1\n" << line2;
    std::ofstream(folder / "0.cfa") << "a";
    std::ofstream(folder / "1.cfa") << "b";
    dlc_title.id = 0x0004008C00137e00ULL, dlc_title.folder = folder;
    const uint32_t low = 0x00137e00, high = 0x0004008C;
    auto remove = [&](std::vector<uint16_t> which) {
        const uint32_t n = uint32_t(which.size());
        return call("am:app", {0x10040102, 1, low, high, n, R(n * 2), put(FROM, which.data(), n * 2)});
    };
    running = 0x0004000000030800ULL;
    expect("dlc: another game may not delete it", remove({1})[0] != 0 && fs::exists(folder / "1.cfa"));
    running = 0x0004000000137e00ULL;
    auto r = remove({1});
    expect("dlc: DeleteDLCContents", r.size() == 3 && r[0] == 0 && r[2] == FROM && !fs::exists(folder / "1.cfa") && fs::exists(folder / "0.cfa"));
    std::ifstream f(folder / "contents.txt", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(f), {}};
    expect("dlc: only that one is marked as gone", text == head + line0 + "1 1b 4001 4096 0 1\n" + line2);
    const uint16_t one = 1;
    call("am:app", {0x10020104, 1, low, high, 1, R(2), put(FROM, &one, 2), W(0x18), INTO});
    expect("dlc: the game sees it bought but not here", mem::ptr(INTO)[0x10] == 2);
    expect("dlc: one that doesn't exist", remove({9})[0] != 0);
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    mem::init();
    mem::commit(mem::VRAM_BASE, mem::VRAM_SIZE);
    hle::register_ssl(), hle::register_dlc();
    std::ifstream f(argv[2], std::ios::binary);
    ssl(std::atoi(argv[1]), {std::istreambuf_iterator<char>(f), {}});
    downloadable(argv[3]);
    std::printf("%d checks, %d wrong\n", checks, wrong);
    std::fflush(stdout);
    std::_Exit(wrong != 0);
}
