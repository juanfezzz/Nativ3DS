// ssl:C, the console's TLS over a program's own sockets (3dbrew "SSL Services"; libctru's sslc), through
// Windows (tls_client.h). The console speaks TLS 1.1 at most, which hardly any server takes today: here it is
// whatever Windows and the server agree on. What a program trusts is what it says, as on the console: its own
// authorities (AddTrustedRootCA), or the console's built-in ones (RootCertChainAddDefaultCert), for which
// Windows' stand in; with none, no server is trusted. Only the console's own client certificate exists
// (default certificate 0x40, client_cert.h) besides those a program brings.
// HOME_SSL_LOG=1: every command.
#define SECURITY_WIN32
#include "tls_client.h"

#include "client_cert.h"
#include "wait_outside.h"

#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <bcrypt.h>

#include <map>
#include <memory>
#include <mutex>
#include <set>

namespace hle {

bool soc_socket(int32_t fd, SOCKET &out);              // net.cpp
const client_cert::ClientCertificate *console_certificate(); // http.cpp

void sha256(const void *data, size_t size, uint8_t out[32]) {
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(const_cast<void *>(data)), ULONG(size), out, 32);
}

namespace {

using tls_client::Result;

constexpr uint32_t ERR_FAILED = 0xD8A0B801, ERR_READ_AGAIN = 0xD840B802, ERR_WRITE_AGAIN = 0xD840B803, ERR_CLOSED_HARD = 0xD8A0B805,
                   ERR_END = 0xD8A0B806, ERR_CONNECT_AGAIN = 0xD840B807, ERR_UNTRUSTED = 0xD8A0B814, ERR_NO_CHAIN = 0xD8A0B836;
constexpr uint32_t VERIFY_NAME = 1, VERIFY_ANY = 0x1F, ALWAYS_TRUST = 0x200, DEFAULT_OPTIONS = 0x1B;

struct Chain { // a root certificate chain
    std::map<uint32_t, std::vector<uint8_t>> own;
    std::set<uint32_t> built_in; // the console's, by the handle given
};

struct Connection {
    std::mutex busy; // one call at a time, without the kernel's lock
    int32_t fd = -1;
    uint32_t options = 0, chain = 0, client = 0, errors = 0;
    std::string host;
    std::unique_ptr<tls_client::Client> tls;
};

struct SslC : Service {
    SslC() : Service("ssl:C") {}
    uint32_t next = 1;
    std::map<uint32_t, Chain> chains;
    std::map<uint32_t, std::shared_ptr<client_cert::ClientCertificate>> clients; // null: the console's
    std::map<uint32_t, std::shared_ptr<Connection>> connections;

    static void words(Request &req, uint32_t result, std::initializer_list<uint32_t> list = {}) {
        auto r = req.reply(uint32_t(1 + list.size()), 0, result);
        for (uint32_t w : list) r.push(w);
    }
    // the reply with the request's buffer back
    static void with_buffer(Request &req, uint32_t result, std::initializer_list<uint32_t> list) {
        auto r = req.reply(uint32_t(1 + list.size()), 2, result);
        for (uint32_t w : list) r.push(w);
        r.push(req.arg(int(req.normal_count())));
        r.push(req.arg(int(req.normal_count()) + 1));
    }
    // the mapped buffer after the normal words, no longer than `size`
    static uint8_t *buffer(const Request &req, uint32_t size, uint32_t &n, int which = 0) {
        const int at = int(req.normal_count()) + which * 2;
        const uint32_t desc = req.arg(at), address = req.arg(at + 1);
        n = std::min(size, desc >> 4);
        return n && address ? mem::ptr(address) : nullptr;
    }

    std::shared_ptr<Connection> find(uint32_t id) {
        auto it = connections.find(id);
        return it == connections.end() ? nullptr : it->second;
    }

    static bool nintendo(const std::string &host) {
        static const std::string suffix = ".nintendo.net";
        return host.size() > suffix.size() && !_stricmp(host.c_str() + host.size() - suffix.size(), suffix.c_str());
    }

    uint32_t connect(Request &req, Connection &c) {
        if (!c.tls) {
            SOCKET s;
            if (!soc_socket(c.fd, s)) {
                LOG("ssl: %s: socket %d isn't open", c.host.c_str(), c.fd);
                return ERR_FAILED;
            }
            tls_client::Trust trust;
            trust.verify = (c.options & VERIFY_ANY) && !(c.options & ALWAYS_TRUST);
            trust.name = c.options & VERIFY_NAME;
            if (auto it = chains.find(c.chain); it != chains.end()) {
                trust.windows = !it->second.built_in.empty();
                trust.any_root = trust.windows && nintendo(c.host); // Nintendo's authority, which the console has
                for (const auto &[id, der] : it->second.own) trust.roots.push_back(der);
            }
            PCCERT_CONTEXT own = nullptr;
            if (auto it = clients.find(c.client); it != clients.end()) {
                const auto *cert = it->second ? it->second.get() : console_certificate();
                own = cert ? cert->context : nullptr;
            }
            c.tls = std::make_unique<tls_client::Client>(s, c.host, std::move(trust), own);
        }
        const Result r = wait_outside(req, [&] {
            std::lock_guard one(c.busy);
            return c.tls->handshake();
        });
        c.errors = c.tls->chain_errors;
        if (r == Result::Again) return ERR_CONNECT_AGAIN;
        if (r == Result::Ok) {
            std::string protocol, suite;
            c.tls->cipher(protocol, suite);
            LOG("ssl: %s: open (%s, %s)", c.host.c_str(), protocol.c_str(), suite.c_str());
            return 0;
        }
        LOG("ssl: %s: %s (%08lx, chain %08lx)", c.host.c_str(), r == Result::Untrusted ? "its certificate isn't trusted" : "no secure connection",
            long(c.tls->status), long(c.tls->chain_errors));
        return r == Result::Untrusted ? ERR_UNTRUSTED : ERR_FAILED;
    }

    static std::vector<uint8_t> der_of(const uint8_t *p, uint32_t n) { // a certificate comes in DER, or as text
        std::vector<uint8_t> out(p, p + n);
        DWORD size = 0;
        if (n > 10 && !std::memcmp(p, "-----BEGIN", 10) &&
            CryptStringToBinaryA(reinterpret_cast<const char *>(p), n, CRYPT_STRING_BASE64HEADER, nullptr, &size, nullptr, nullptr)) {
            out.resize(size);
            CryptStringToBinaryA(reinterpret_cast<const char *>(p), n, CRYPT_STRING_BASE64HEADER, out.data(), &size, nullptr, nullptr);
        }
        return out;
    }

    void handle(Request &req) override {
        static const bool every = std::getenv("HOME_SSL_LOG") != nullptr;
        if (every) LOG("ssl: command %#06x (%08x %08x %08x)", req.id(), req.arg(0), req.arg(1), req.arg(2));
        uint32_t n = 0;
        switch (req.id()) {
        case 0x0001: // Initialize(process)
        case 0x0010: // SeedRNG
        case 0x0012: // InitializeConnectionSession(context, process)
            words(req, 0);
            break;
        case 0x0002: { // CreateContext(socket, options, host name's size; host name) -> context
            auto c = std::make_shared<Connection>();
            c->fd = int32_t(req.arg(0)), c->options = req.arg(1) | DEFAULT_OPTIONS;
            if (const uint8_t *p = buffer(req, req.arg(2), n)) c->host.assign(reinterpret_cast<const char *>(p), strnlen(reinterpret_cast<const char *>(p), n));
            const uint32_t id = next++;
            LOG("ssl: context %u: %s, socket %d, options %#x", id, c->host.c_str(), c->fd, req.arg(1));
            connections[id] = std::move(c);
            with_buffer(req, 0, {id});
            break;
        }
        case 0x0003: { // CreateRootCertChain -> chain
            const uint32_t id = next++;
            chains[id];
            words(req, 0, {id});
            break;
        }
        case 0x0004: words(req, chains.erase(req.arg(0)) ? 0 : ERR_NO_CHAIN); break; // DestroyRootCertChain
        case 0x0005: { // AddTrustedRootCA(chain, size; certificate) -> its handle in the chain
            auto it = chains.find(req.arg(0));
            const uint8_t *p = buffer(req, req.arg(1), n);
            const uint32_t id = next++;
            if (it != chains.end() && p) it->second.own[id] = der_of(p, n);
            with_buffer(req, it == chains.end() ? ERR_NO_CHAIN : 0, {id});
            break;
        }
        case 0x0006: { // RootCertChainAddDefaultCert(chain, which) -> its handle
            auto it = chains.find(req.arg(0));
            const uint32_t id = next++;
            if (it != chains.end()) it->second.built_in.insert(id);
            words(req, it == chains.end() ? ERR_NO_CHAIN : 0, {id});
            break;
        }
        case 0x0007: { // RootCertChainRemoveCert(chain, certificate)
            auto it = chains.find(req.arg(0));
            if (it != chains.end()) it->second.own.erase(req.arg(1)), it->second.built_in.erase(req.arg(1));
            words(req, it == chains.end() ? ERR_NO_CHAIN : 0);
            break;
        }
        // lists of revoked certificates: on the console they change nothing either (3dbrew)
        case 0x0008: words(req, 0, {next++}); break;      // CreateCrlStore
        case 0x000A: with_buffer(req, 0, {next++}); break; // AddCrlToCrlStore
        case 0x000B: words(req, 0, {next++}); break;      // AddInternalCrlToCrlStore
        case 0x0009: // DestroyCrlStore
        case 0x000C: // RemoveCrlFromCrlStore
        case 0x001A: // SetCrlStore
            words(req, 0);
            break;
        case 0x000D: { // OpenClientCertContext(certificate's size, key's size; certificate, key) -> client certificate
            uint32_t k = 0;
            const uint8_t *cert = buffer(req, req.arg(0), n), *key = buffer(req, req.arg(1), k, 1);
            auto own = std::make_shared<client_cert::ClientCertificate>();
            const uint32_t id = next++;
            const bool ok = cert && key && own->load(der_of(cert, n), der_of(key, k), L"HomeMenu3DS-Program");
            if (ok) clients[id] = std::move(own);
            auto r = req.reply(2, 4, ok ? 0 : ERR_FAILED);
            r.push(id);
            for (int i = 2; i < 6; i++) r.push(req.arg(i));
            break;
        }
        case 0x000E: // OpenDefaultClientCertContext(which: 0x40, the console's) -> client certificate
            clients[next] = nullptr;
            words(req, 0, {next++});
            break;
        case 0x000F: clients.erase(req.arg(0)), words(req, 0); break; // CloseClientCertContext
        case 0x0011: // GenerateRandomData(size; buffer)
            if (uint8_t *p = buffer(req, req.arg(0), n)) BCryptGenRandom(nullptr, p, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
            with_buffer(req, 0, {});
            break;
        case 0x0013:   // StartConnection(context) -> the library's own result
        case 0x0014: { // StartConnectionGetOut: and a word more
            auto c = find(req.arg(0));
            const uint32_t result = c ? connect(req, *c) : ERR_FAILED;
            if (req.id() == 0x0013) words(req, result, {0});
            else words(req, result, {0, c ? c->errors : 0});
            break;
        }
        case 0x0015:   // Read(context, size; buffer) -> bytes
        case 0x0016: { // ReadPeek
            auto c = find(req.arg(0));
            uint8_t *to = buffer(req, req.arg(1), n);
            size_t got = 0;
            Result r = Result::Failed;
            if (c && c->tls)
                r = wait_outside(req, [&] {
                    std::lock_guard one(c->busy);
                    return n ? c->tls->read(to, n, req.id() == 0x0016, got) : Result::Ok;
                });
            with_buffer(req, r == Result::Ok ? 0 : r == Result::Again ? ERR_READ_AGAIN : r == Result::Closed ? ERR_END : ERR_CLOSED_HARD, {uint32_t(got)});
            break;
        }
        case 0x0017: { // Write(context, size; buffer) -> bytes
            auto c = find(req.arg(0));
            const uint8_t *from = buffer(req, req.arg(1), n);
            Result r = Result::Failed;
            if (c && c->tls)
                r = wait_outside(req, [&] {
                    std::lock_guard one(c->busy);
                    return c->tls->write(from, n);
                });
            with_buffer(req, r == Result::Ok ? 0 : r == Result::Again ? ERR_WRITE_AGAIN : ERR_CLOSED_HARD, {r == Result::Ok ? n : 0});
            break;
        }
        case 0x0018:   // ContextSetRootCertChain(context, chain)
        case 0x0019:   // ContextSetClientCert(context, client certificate)
        case 0x001B: { // ContextClearOpt(context, options)
            auto c = find(req.arg(0));
            if (c) {
                if (req.id() == 0x0018) c->chain = req.arg(1);
                else if (req.id() == 0x0019) c->client = req.arg(1);
                else c->options &= ~req.arg(1);
            }
            words(req, c ? 0 : ERR_FAILED);
            break;
        }
        case 0x001C: { // ContextGetProtocolCipher(context, sizes; protocol, cipher), as text
            auto c = find(req.arg(0));
            std::string text[2];
            const bool ok = c && c->tls && c->tls->cipher(text[0], text[1]);
            for (int i = 0; i < 2; i++)
                if (uint8_t *p = buffer(req, req.arg(1 + i), n, i)) {
                    std::memset(p, 0, n);
                    std::memcpy(p, text[i].data(), std::min<size_t>(text[i].size(), n - 1));
                }
            auto r = req.reply(1, 4, ok ? 0 : ERR_FAILED);
            for (int i = 3; i < 7; i++) r.push(req.arg(i));
            break;
        }
        case 0x001D: { // GetCertVerificationErrors(context)
            auto c = find(req.arg(0));
            words(req, 0, {c ? c->errors : 0});
            break;
        }
        case 0x001E: connections.erase(req.arg(0)), words(req, 0); break; // DestroyContext
        case 0x001F: words(req, 0); break;                                // ContextInitSharedmem
        case 0x0020: with_buffer(req, 0, {}); break;                      // AddEVPolicyID
        default: unimplemented(*this, req);
        }
    }
};

} // namespace

void register_ssl() { register_service({"ssl:C"}, std::make_shared<SslC>()); }

} // namespace hle
