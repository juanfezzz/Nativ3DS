// http:C, the console's HTTP(S) client, over WinHTTP (Windows only), as libctru's httpc uses it:
// the main session creates contexts (an id per URL and method); each context then opens its own
// session (InitializeConnectionSession) where it adds headers and POST data, begins the request
// and reads the body. The body streams from WinHTTP as the program reads it, so big downloads
// (FBI's "Install CIA from URL") never sit whole in memory. WinHTTP follows redirects and checks
// certificates with Windows' own store, unless the program turns verification off (SetSSLOpt).
// Calls that wait on the network let the other guest threads run. Root certificate chains and
// client certificate contexts are handles the program keeps; the only client certificate there is
// to send is the console's own (ClCertA, default certificate 0x40: client_cert.h), which the eShop
// asks for: it is read from the identity folder (identity_dir= in userdata/settings.ini, or
// system_dumps/identity next to dist).
#include "hle/service.h"
#include "places.h"

#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <windows.h>
#include <winhttp.h>

#include "client_cert.h"

#include <SDL3/SDL.h>
#include <fstream>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace hle {
namespace {

constexpr uint32_t DOWNLOAD_PENDING = 0xD840A02B; // more data to read
constexpr uint32_t REQUEST_FAILED = 0xD8A0A03C;   // connection or protocol failure
constexpr uint32_t NOT_FOUND = 0xD8A0A028;        // no such context, or no such header
constexpr uint32_t SSL_DISABLE_VERIFY = 1u << 9;  // SSLCOPT_DisableVerify

// buffers passed with a request, static or mapped, in the order they come
std::vector<std::pair<uint32_t, uint32_t>> buffers(const Request &req) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    uint32_t at = 1 + req.normal_count();
    const uint32_t end = std::min<uint32_t>(at + (req.header() & 0x3F), 64);
    while (at + 1 < end + 1 && at < 64) {
        const uint32_t d = req.in[at];
        if ((d & 0xF) == 2) out.push_back({req.in[at + 1], d >> 14}), at += 2; // static
        else if (d & 0x8) out.push_back({req.in[at + 1], d >> 4}), at += 2;   // mapped
        else if ((d & 0xF) == 0) at += 2 + (d >> 26);                         // handles, process id
        else at += 2;
    }
    return out;
}

std::string text(uint32_t address, uint32_t size) {
    if (!address || !size) return {};
    const char *p = reinterpret_cast<const char *>(mem::ptr(address));
    return std::string(p, strnlen(p, size));
}

std::wstring wide(const std::string &s) {
    std::wstring w(s.size() + 1, L'\0');
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), int(w.size()));
    w.resize(std::max(n, 0));
    return w;
}

std::string narrow(const std::wstring &w) {
    std::string s(w.size() * 3 + 1, '\0');
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    s.resize(std::max(n, 0));
    return s;
}

struct Handle {
    HINTERNET h = nullptr;
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
};

struct Context {
    std::string url;
    uint32_t method = 1; // 1 GET, 2 POST, 3 HEAD, 4 PUT, 5 DELETE
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<uint8_t> post;
    // AddPostDataAscii/Binary pairs: url-encoded, or multipart with SetPostDataType 1
    std::vector<std::pair<std::string, std::string>> fields;
    uint32_t post_type = 0; // 0 url-encoded, 1 multipart, 2 raw
    bool waiting = false;   // BeginRequestAsync: sent once the POST data is complete or something is asked
    uint32_t ssl_options = 0;
    bool client_cert = false; // the console's own (ClCertA)
    bool started = false, failed = false, finished = false;
    uint32_t status = 0;
    uint64_t received = 0, length = 0;
    Handle connection, request;
};

// Calls that wait on the network let the other guest threads run
template <typename F> auto unlocked(Request &req, F f) {
    req.lock->unlock();
    auto result = f();
    req.lock->lock();
    return result;
}

} // namespace (identity_folder and console_certificate are also boss.cpp's)

// the folder with the console's identity: identity_dir= in userdata/settings.ini, or
// system_dumps/identity next to the program's folder (as friends.cpp)
std::filesystem::path identity_folder() {
    const char *base = SDL_GetBasePath();
    const auto program = std::filesystem::u8path(base ? base : ".");
    std::ifstream f(program / "userdata" / "settings.ini");
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("identity_dir=", 0) == 0 && line.size() > 13) return std::filesystem::u8path(line.substr(13));
    }
    return places::identity();
}

const client_cert::ClientCertificate *console_certificate() {
    static client_cert::ClientCertificate cert;
    static const bool loaded = [] {
        const bool ok = cert.load(identity_folder());
        LOG("http: the console's client certificate %s", ok ? "is loaded" : "isn't there (tools/extract_clcert.py)");
        return ok;
    }();
    return loaded ? &cert : nullptr;
}

namespace {

constexpr uint32_t DEFAULT_CLIENT_CERT = 0x40; // ClCertA

struct Http : Service {
    std::map<uint32_t, std::shared_ptr<Context>> contexts;
    uint32_t next_id = 1;
    Handle session;
    // root certificate chains and client certificate contexts: ids the program keeps
    uint32_t next_chain = 1, next_cert = 1, next_client = 1;
    std::map<uint32_t, bool> clients; // client certificate context -> it is the console's own

    Http() : Service("http:C") {}

    std::shared_ptr<Context> find(uint32_t id) {
        auto it = contexts.find(id);
        return it == contexts.end() ? nullptr : it->second;
    }

    void reply_words(Request &req, std::initializer_list<uint32_t> words) {
        auto r = req.reply(uint32_t(1 + words.size()), 0);
        for (uint32_t w : words) r.push(w);
    }

    static std::string encode(const std::string &s) {
        static const char digits[] = "0123456789ABCDEF";
        std::string out;
        for (unsigned char c : s)
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
            else out += '%', out += digits[c >> 4], out += digits[c & 15];
        return out;
    }

    static bool nintendo_host(const std::wstring &host) {
        static const std::wstring suffix = L".nintendo.net";
        return host.size() > suffix.size() && host.compare(host.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    // sends the request and waits for the response headers; false on failure
    bool begin(Context &c) {
        if (!session.h)
            session.h = WinHttpOpen(L"Mozilla/5.0 (Nintendo 3DS; Mobile; rv:10.0) HomeMenu3DS", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session.h) return false;
        std::wstring url = wide(c.url);
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof parts;
        wchar_t host[256] = {}, path[4096] = {}, extra[4096] = {};
        parts.lpszHostName = host, parts.dwHostNameLength = 256;
        parts.lpszUrlPath = path, parts.dwUrlPathLength = 4096;
        parts.lpszExtraInfo = extra, parts.dwExtraInfoLength = 4096;
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) return false;
        const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
        c.connection.h = connect_outside(session.h, host, parts.nPort);
        if (!c.connection.h) return false;
        static const wchar_t *methods[] = {L"GET", L"GET", L"POST", L"HEAD", L"PUT", L"DELETE"};
        const std::wstring object = std::wstring(path) + extra;
        c.request.h = WinHttpOpenRequest(c.connection.h, methods[c.method < 6 ? c.method : 1], object.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
        if (!c.request.h) return false;
        if (secure && c.client_cert)
            if (const auto *cert = console_certificate())
                WinHttpSetOption(c.request.h, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, const_cast<PCERT_CONTEXT>(cert->context),
                                 sizeof(CERT_CONTEXT));
        if (secure && (c.ssl_options & SSL_DISABLE_VERIFY)) {
            DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                          SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
            WinHttpSetOption(c.request.h, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof flags);
        } else if (secure && nintendo_host(host)) {
            // Nintendo's servers (the icon server idbe-ctr.cdn.nintendo.net...) are signed by
            // Nintendo's own CA, which the console trusts and Windows doesn't: only that is let
            // through, the name and the dates are still checked
            DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA;
            WinHttpSetOption(c.request.h, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof flags);
        }
        std::wstring headers;
        for (const auto &[name, value] : c.headers) headers += wide(name) + L": " + wide(value) + L"\r\n";
        std::vector<uint8_t> body = c.post;
        if (!c.fields.empty() && c.post_type == 1) {
            const std::string boundary = "----HomeMenu3DSBoundary7d93b1c4";
            std::string m;
            for (const auto &[name, value] : c.fields)
                m += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + value + "\r\n";
            m += "--" + boundary + "--\r\n";
            body.insert(body.end(), m.begin(), m.end());
            headers += L"Content-Type: multipart/form-data; boundary=" + wide(boundary) + L"\r\n";
        } else if (!c.fields.empty()) {
            std::string form;
            for (const auto &[name, value] : c.fields) form += (form.empty() ? "" : "&") + encode(name) + "=" + encode(value);
            body.assign(form.begin(), form.end());
            headers += L"Content-Type: application/x-www-form-urlencoded\r\n";
        }
        if (!WinHttpSendRequest(c.request.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                headers.empty() ? 0 : DWORD(-1), body.empty() ? WINHTTP_NO_REQUEST_DATA : body.data(),
                                DWORD(body.size()), DWORD(body.size()), 0) ||
            !WinHttpReceiveResponse(c.request.h, nullptr))
            return false;
        DWORD status = 0, size = sizeof status;
        WinHttpQueryHeaders(c.request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX);
        c.status = status;
        wchar_t length[32] = {};
        DWORD bytes = sizeof length;
        if (WinHttpQueryHeaders(c.request.h, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, length, &bytes,
                                WINHTTP_NO_HEADER_INDEX))
            c.length = _wcstoui64(length, nullptr, 10);
        return true;
    }

    // sends the request if it wasn't yet
    void ensure(Request &req, Context &c) {
        c.waiting = false;
        if (c.started) return;
        c.started = true;
        const bool ok = unlocked(req, [&] { return begin(c); });
        c.failed = !ok;
        LOG("http: %s -> %s %u (%llu bytes)", c.url.c_str(), ok ? "status" : "failed, error", ok ? c.status : uint32_t(GetLastError()),
            (unsigned long long)c.length);
    }

    // fills `out` from the body; the bytes read (less than asked only at the end)
    static uint32_t read(Context &c, uint8_t *out, uint32_t size) {
        uint32_t got = 0;
        while (got < size && !c.finished) {
            DWORD n = 0;
            if (!WinHttpReadData(c.request.h, out + got, size - got, &n)) {
                c.failed = true;
                break;
            }
            if (!n) c.finished = true;
            got += n;
        }
        c.received += got;
        // all of a known length: done, as the console says it (the caller doesn't ask again)
        if (c.length && c.received >= c.length) c.finished = true;
        return got;
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001: // Initialize(shared memory size, process id, shared memory)
        case 0x0004: // CancelConnection
        case 0x0039: // Finalize (the Internet Browser, after its version check)
        case 0x0008: // InitializeConnectionSession(context, process id)
        case 0x000D: // SetProxy
        case 0x000E: // SetProxyDefault(context): WinHTTP uses Windows' own
        case 0x0024: // AddTrustedRootCA
        case 0x0025: // AddDefaultCert
        case 0x0026: // SelectRootCertChain
        case 0x0027: // SetClientCert
        case 0x0037: // SetKeepAlive
        case 0x0038: // SetPostDataTypeSize
            req.reply(1, 0);
            break;
        case 0x0028: // SetClientCertDefault(context, certificate id)
            if (auto c = find(req.arg(0))) c->client_cert = req.arg(1) == DEFAULT_CLIENT_CERT;
            req.reply(1, 0);
            break;
        case 0x0029: // SetClientCertContext(context, client certificate context)
            if (auto c = find(req.arg(0))) c->client_cert = clients[req.arg(1)];
            req.reply(1, 0);
            break;
        case 0x002D: // CreateRootCertChain -> chain
            reply_words(req, {next_chain++});
            break;
        case 0x002E: // DestroyRootCertChain(chain)
        case 0x0031: // RootCertChainRemoveCert(chain, certificate)
        case 0x0034: // CloseClientCertContext(context)
            req.reply(1, 0);
            break;
        case 0x002F: // RootCertChainAddCert(chain, size; certificate) -> certificate
        case 0x0030: // RootCertChainAddDefaultCert(chain, default certificate id) -> certificate
            reply_words(req, {next_cert++});
            break;
        case 0x0032: { // OpenClientCertContext(certificate size, key size; certificate, key) -> context
            const uint32_t id = next_client++;
            clients[id] = false;
            reply_words(req, {id});
            break;
        }
        case 0x0033: { // OpenDefaultClientCertContext(default certificate id) -> context
            const uint32_t id = next_client++;
            clients[id] = req.arg(0) == DEFAULT_CLIENT_CERT;
            LOG("http: client certificate context %u: default certificate %#x", id, req.arg(0));
            reply_words(req, {id});
            break;
        }
        case 0x0002: { // CreateContext(url length, method; url) -> context
            const auto b = buffers(req);
            auto c = std::make_shared<Context>();
            c->url = b.empty() ? std::string() : text(b[0].first, std::min(req.arg(0), b[0].second));
            c->method = req.arg(1);
            const uint32_t id = next_id++;
            contexts[id] = c;
            LOG("http: context %u: %s %s", id, c->method == 2 ? "POST" : c->method == 3 ? "HEAD" : "GET", c->url.c_str());
            reply_words(req, {id});
            break;
        }
        case 0x0003: // CloseContext(context)
        case 0x0007: // CancelConnection(context)
            contexts.erase(req.arg(0));
            req.reply(1, 0);
            break;
        case 0x0011:   // AddRequestHeader(context, name length, value length; name, value)
        case 0x0012: { // AddPostDataAscii(context, name length, value length; name, value)
            auto c = find(req.arg(0));
            const auto b = buffers(req);
            if (!c || b.size() < 2) {
                req.reply(1, 0, NOT_FOUND);
                break;
            }
            const std::string name = text(b[0].first, req.arg(1)), value = text(b[1].first, req.arg(2));
            if (req.id() == 0x0011) c->headers.push_back({name, value});
            else c->fields.push_back({name, value});
            req.reply(1, 0);
            break;
        }
        case 0x0013:   // AddPostDataBinary(context, name length, value length; name, value)
        case 0x0016:   // SendPostDataAscii(context, name length, value length; name, value)
        case 0x0017:   // SendPostDataAsciiTimeout(..., timeout)
        case 0x0018:   // SendPostDataBinary
        case 0x0019: { // SendPostDataBinaryTimeout
            auto c = find(req.arg(0));
            const auto b = buffers(req);
            if (!c || b.size() < 2 || !b[0].first) {
                req.reply(1, 0, NOT_FOUND);
                break;
            }
            const std::string name = text(b[0].first, req.arg(1));
            const uint8_t *v = mem::ptr(b[1].first);
            const uint32_t length = std::min(req.arg(2), b[1].second);
            std::string value = v ? std::string(reinterpret_cast<const char *>(v), length) : std::string();
            if (req.id() == 0x0016 || req.id() == 0x0017) value.resize(strnlen(value.c_str(), value.size()));
            if (c->started) LOG("http: POST data after the request was sent (context %u): dropped", req.arg(0));
            else c->fields.push_back({name, value});
            req.reply(1, 0);
            break;
        }
        case 0x001A:   // SendPostDataRaw(context, length; data)
        case 0x001B: { // SendPostDataRawTimeout(context, length, timeout; data)
            auto c = find(req.arg(0));
            const auto b = buffers(req);
            if (c && !c->started && !b.empty() && b[0].first) {
                const uint8_t *p = mem::ptr(b[0].first);
                c->post.insert(c->post.end(), p, p + std::min(req.arg(1), b[0].second));
            }
            req.reply(1, 0, c ? kernel::RESULT_OK : NOT_FOUND);
            break;
        }
        case 0x0015: // SetPostDataType(context, type)
            if (auto c = find(req.arg(0))) c->post_type = req.arg(1) & 0xFF;
            req.reply(1, 0);
            break;
        case 0x001D: // NotifyFinishSendPostData(context): now the request goes out
            if (auto c = find(req.arg(0))) ensure(req, *c);
            req.reply(1, 0);
            break;
        case 0x000F: { // SetBasicAuthorization(context, user length, password length; user, password)
            auto c = find(req.arg(0));
            const auto b = buffers(req);
            if (c && b.size() >= 2) {
                const std::string pair = text(b[0].first, req.arg(1)) + ":" + text(b[1].first, req.arg(2));
                static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                std::string b64;
                for (size_t i = 0; i < pair.size(); i += 3) {
                    const uint32_t n = uint32_t(uint8_t(pair[i])) << 16 |
                                       (i + 1 < pair.size() ? uint32_t(uint8_t(pair[i + 1])) << 8 : 0) |
                                       (i + 2 < pair.size() ? uint32_t(uint8_t(pair[i + 2])) : 0);
                    b64 += abc[n >> 18 & 63], b64 += abc[n >> 12 & 63];
                    b64 += i + 1 < pair.size() ? abc[n >> 6 & 63] : '=';
                    b64 += i + 2 < pair.size() ? abc[n & 63] : '=';
                }
                c->headers.push_back({"Authorization", "Basic " + b64}); // never logged
            }
            req.reply(1, 0, c ? kernel::RESULT_OK : NOT_FOUND);
            break;
        }
        case 0x0020:   // GetResponseData(context, size; buffer): every response header
        case 0x0021: { // GetResponseDataTimeout(context, size, timeout; buffer)
            auto c = find(req.arg(0));
            const auto b = buffers(req);
            if (c) ensure(req, *c);
            if (!c || !c->request.h || b.empty() || !b[0].first) {
                req.reply(1, 0, c ? REQUEST_FAILED : NOT_FOUND);
                break;
            }
            DWORD bytes = 0;
            WinHttpQueryHeaders(c->request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &bytes,
                                WINHTTP_NO_HEADER_INDEX);
            std::wstring all(bytes / sizeof(wchar_t) + 1, L'\0');
            WinHttpQueryHeaders(c->request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, all.data(), &bytes,
                                WINHTTP_NO_HEADER_INDEX);
            const std::string v = narrow(all.c_str());
            const uint32_t room = std::min(req.arg(1), b[0].second);
            if (room) {
                const uint32_t n = std::min<uint32_t>(uint32_t(v.size()), room - 1);
                std::memcpy(mem::ptr(b[0].first), v.data(), n);
                mem::ptr(b[0].first)[n] = 0;
            }
            req.reply(1, 0);
            break;
        }
        case 0x002A: reply_words(req, {0}); break; // GetSSLError: none
        case 0x0010: // SetSocketBufferSize
        case 0x001C: // SetPostDataEncoding
        case 0x0035: // SetDefaultProxy: WinHTTP uses Windows' own
        case 0x0036: // ClearDNSCache
        case 0x003A: // SetKeepAlive (8.0.0)
        case 0x003B: // SetCrl
        case 0x003C: // SetInternalCrl
        case 0x003D: // SetCrlStore
        case 0x003F: // DestroyCrlStore
        case 0x0042: // RemoveCrlFromCrlStore
            req.reply(1, 0);
            break;
        case 0x003E: // CreateCrlStore -> store
        case 0x0040: // AddCrlToCrlStore -> CRL
        case 0x0041: // AddInternalCrl -> CRL
            reply_words(req, {next_cert++});
            break;
        case 0x0014: { // AddPostDataRaw(context, length; data)
            auto c = find(req.arg(0));
            const auto b = buffers(req);
            if (c && !b.empty() && b[0].first) {
                const uint8_t *p = mem::ptr(b[0].first);
                c->post.insert(c->post.end(), p, p + std::min(req.arg(1), b[0].second));
            }
            req.reply(1, 0, c ? kernel::RESULT_OK : NOT_FOUND);
            break;
        }
        case 0x002B: // SetSSLOpt(context, options)
        case 0x002C: { // SetSSLClearOpt(context, options)
            if (auto c = find(req.arg(0)))
                c->ssl_options = req.id() == 0x002B ? c->ssl_options | req.arg(1) : c->ssl_options & ~req.arg(1);
            req.reply(1, 0);
            break;
        }
        case 0x0009:   // BeginRequest(context)
        case 0x000A: { // BeginRequestAsync(context): sent when its POST data is complete or something is asked
            auto c = find(req.arg(0));
            if (!c) {
                req.reply(1, 0, NOT_FOUND);
                break;
            }
            if (req.id() == 0x000A && !c->started) {
                c->waiting = true;
                req.reply(1, 0);
                break;
            }
            ensure(req, *c);
            req.reply(1, 0, c->failed ? REQUEST_FAILED : kernel::RESULT_OK);
            break;
        }
        case 0x000B:   // ReceiveData(context, size; buffer)
        case 0x000C: { // ReceiveDataTimeout(context, size, timeout; buffer)
            auto c = find(req.arg(0));
            if (c && c->waiting) ensure(req, *c);
            const auto b = buffers(req);
            if (!c || !c->started || c->failed || b.empty()) {
                req.reply(1, 0, c ? REQUEST_FAILED : NOT_FOUND);
                break;
            }
            const uint32_t size = std::min(req.arg(1), b[0].second);
            std::vector<uint8_t> data(size);
            const uint32_t got = unlocked(req, [&] { return read(*c, data.data(), size); });
            if (got) std::memcpy(mem::ptr(b[0].first), data.data(), got);
            if (got && c->status >= 400) // the server's own words: an error code and a message
                LOG("http: the server says: %s", std::string(data.begin(), data.begin() + std::min<uint32_t>(got, 300)).c_str());
            const uint32_t result = c->failed ? REQUEST_FAILED : c->finished ? kernel::RESULT_OK : DOWNLOAD_PENDING;
            req.reply(1, 0, result);
            break;
        }
        case 0x0005: { // GetRequestState(context): 5 in progress, 7 ready to download
            auto c = find(req.arg(0));
            if (c && c->waiting) ensure(req, *c);
            reply_words(req, {c && c->started ? 7u : 5u});
            break;
        }
        case 0x0006: { // GetDownloadSizeState(context) -> received, content length
            auto c = find(req.arg(0));
            if (c && c->waiting) ensure(req, *c);
            reply_words(req, {c ? uint32_t(c->received) : 0, c ? uint32_t(c->length) : 0});
            break;
        }
        case 0x0022:   // GetResponseStatusCode(context)
        case 0x0023: { // GetResponseStatusCodeTimeout(context, timeout)
            auto c = find(req.arg(0));
            if (c) ensure(req, *c);
            reply_words(req, {c ? c->status : 0});
            break;
        }
        case 0x001E:   // GetResponseHeader(context, name length, value room; name, value)
        case 0x001F: { // GetResponseHeaderTimeout
            auto c = find(req.arg(0));
            if (c && c->waiting) ensure(req, *c);
            const auto b = buffers(req);
            if (!c || !c->request.h || b.size() < 2) {
                req.reply(1, 0, NOT_FOUND);
                break;
            }
            const std::wstring name = wide(text(b[0].first, req.arg(1)));
            wchar_t value[2048] = {};
            DWORD bytes = sizeof value;
            const bool found = WinHttpQueryHeaders(c->request.h, WINHTTP_QUERY_CUSTOM, name.c_str(), value, &bytes,
                                                   WINHTTP_NO_HEADER_INDEX);
            const std::string v = found ? narrow(value) : std::string();
            const uint32_t room = std::min(req.arg(2), b[1].second);
            uint32_t n = 0;
            if (room && b[1].first) {
                n = std::min<uint32_t>(uint32_t(v.size()), room - 1);
                std::memcpy(mem::ptr(b[1].first), v.data(), n);
                mem::ptr(b[1].first)[n] = 0;
            }
            // then the value's size with its terminator (the Friend List wants it, 0x156ee8), and
            // the buffer back
            auto r = req.reply(2, 2, found ? kernel::RESULT_OK : NOT_FOUND);
            r.push(found ? n + 1 : 0);
            r.push(b[1].second << 4 | 0xC);
            r.push(b[1].first);
            break;
        }
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace

void register_http() { register_service({"http:C"}, std::make_shared<Http>()); }

} // namespace hle
