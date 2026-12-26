// Checks tls_client.h against openssl's own test server on this PC (test_services.sh): no network.
#define SECURITY_WIN32
#include "tls_client.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

using namespace tls_client;
static int wrong = 0;
static void expect(const char *what, bool ok) { std::printf("%s %s\n", ok ? "ok   " : "WRONG", what), wrong += !ok; }

static SOCKET dial(int port, bool non_blocking) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(u_short(port)), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a)) std::printf("no server on %d\n", port), std::exit(2);
    u_long on = non_blocking;
    ioctlsocket(s, FIONBIO, &on);
    return s;
}
template <typename F> static Result until(F f, int &again) {
    for (;;) {
        const Result r = f();
        if (r != Result::Again) return r;
        again++, Sleep(1);
    }
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    const int port = std::atoi(argv[1]);
    std::ifstream f(argv[2], std::ios::binary);
    const std::vector<uint8_t> root{std::istreambuf_iterator<char>(f), {}};
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    for (bool non_blocking : {false, true}) {
        std::printf("-- %s socket\n", non_blocking ? "non-blocking" : "blocking");
        int again = 0;
        Trust own;
        own.roots = {root};
        SOCKET s = dial(port, non_blocking);
        {
            Client c(s, "console.test", own);
            expect("handshake, trusting the server's authority", until([&] { return c.handshake(); }, again) == Result::Ok);
            const char ask[] = "GET /big.bin HTTP/1.0\r\n\r\n";
            expect("write", until([&] { return c.write(reinterpret_cast<const uint8_t *>(ask), sizeof ask - 1); }, again) == Result::Ok);
            std::vector<uint8_t> all, part(5000);
            size_t got = 0;
            expect("peek", until([&] { return c.read(part.data(), 4, true, got); }, again) == Result::Ok && got == 4 && !std::memcmp(part.data(), "HTTP", 4));
            Result r;
            while ((r = until([&] { return c.read(part.data(), part.size(), false, got); }, again)) == Result::Ok) all.insert(all.end(), part.begin(), part.begin() + ptrdiff_t(got));
            expect("the end is told", r == Result::Closed);
            bool same = all.size() > 300000 && !std::memcmp(all.data(), "HTTP", 4);
            for (size_t i = 0; same && i < 300000; i++) same = all[all.size() - 300000 + i] == uint8_t(33 + (i * 7 + (i >> 8)) % 90);
            expect("300000 bytes arrive whole", same);
            std::string protocol, suite;
            expect("cipher", c.cipher(protocol, suite) && protocol == "TLSv1.2");
            if (non_blocking) expect("it had to wait and went on", again > 0);
        }
        closesocket(s);
        auto refused = [&](const char *what, const char *host, Trust t, Result want) {
            SOCKET s = dial(port, non_blocking);
            {
                Client c(s, host, std::move(t));
                expect(what, until([&] { return c.handshake(); }, again) == want);
            }
            closesocket(s);
        };
        refused("no authorities: not trusted", "console.test", Trust{}, Result::Untrusted);
        Trust windows;
        windows.windows = true;
        refused("Windows' authorities: not trusted", "console.test", windows, Result::Untrusted);
        refused("another name: not trusted", "other.test", own, Result::Untrusted);
        Trust no_name = own;
        no_name.name = false;
        refused("another name, without looking at it", "other.test", no_name, Result::Ok);
        Trust none;
        none.verify = false;
        refused("without checks", "other.test", none, Result::Ok);
    }
    std::printf("%d wrong\n", wrong);
    return wrong != 0;
}
