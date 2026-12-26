// The Nintendo Network account server for act (act_server.h).
#include "act_server.h"
#include "places.h"

#include "client_cert.h"
#include "hle/service.h"
#include "log.h"
#include "platform.h"

#include <windows.h>
#include <winhttp.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

namespace hle {
const char *country_letters(uint32_t id); // cfg.cpp (prepare_runtime.py: country_codes)
}

namespace act_server {
namespace {

std::filesystem::path program_directory() {
    const char *base = SDL_GetBasePath(); // ends with a separator: parent_path() would be the folder itself
    std::string dir = base ? base : ".";
    while (dir.size() > 1 && (dir.back() == '\\' ||dir.back() == '/')) dir.pop_back();
    return std::filesystem::u8path(dir);
}

std::map<std::string, std::string> settings() {
    std::map<std::string, std::string> out;
    std::ifstream f(program_directory() / "userdata" / "settings.ini");
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq != std::string::npos) out[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return out;
}

std::vector<uint8_t> read_file(const std::filesystem::path &path) {
    std::ifstream f(path, std::ios::binary);
    return f ? std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()) : std::vector<uint8_t>();
}

std::wstring wide(const std::string &s) { return std::wstring(s.begin(), s.end()); }

struct Identity {
    std::filesystem::path folder;
    uint32_t device_id = 0;
    std::string client_id, client_secret; // the same in every console
    std::string serial, model = "CTR", device_cert, system_version = "0320"; // NVer (000400db00016302) of 11.17: the network version servers check
    client_cert::ClientCertificate client;
    bool client_loaded = false;
};

// What the account module of every console says it is, from the user's own: <dist>/keys/act.txt (prepare_console.py)
// or the module itself in the source tree's dumps.
void read_client(Identity &i) {
    char both[64] = {};
    const std::filesystem::path dist = places::dist();
    if (!std::ifstream(dist / "keys" / "act.txt", std::ios::binary).read(both, 64)) {
        std::ifstream module(dist.parent_path() / "system_dumps/sysmodules/0004013000003802/exefs/code.bin", std::ios::binary);
        module.seekg(96028), module.read(both, 32), module.seekg(96088), module.read(both + 32, 32);
        if (!module) { LOG("act: no account module: Nintendo's account server won't answer"); return; }
    }
    i.client_id.assign(both, 32), i.client_secret.assign(both + 32, 32);
}

const Identity &identity() {
    static Identity *id = [] {
        auto *i = new Identity;
        read_client(*i);
        const auto s = settings();
        auto get = [&](const char *k) { const auto it = s.find(k); return it == s.end() ? std::string() : it->second; };
        i->folder = get("identity_dir").empty() ? places::identity()
                                                : std::filesystem::u8path(get("identity_dir"));
        const auto otp = read_file(i->folder / "otp.bin");
        if (otp.size() >= 8 && otp[0] == 0x0F && otp[1] == 0xB0 && otp[2] == 0xAD && otp[3] == 0xDE)
            std::memcpy(&i->device_id, otp.data() + 4, 4);
        const auto cert = read_file(i->folder / "ctcert.bin");
        if (cert.size() == 0x180) i->device_cert = base64(cert);
        // act sends the whole serial number, as on the sticker (act_serial=); the friends service wants it
        // without the check digit (console_serial=)
        i->serial = get("act_serial").empty() ? get("console_serial") : get("act_serial");
        if (i->serial.empty()) {
            const auto info = read_file(i->folder / "SecureInfo_A");
            if (info.size() >= 0x111) {
                std::string serial(reinterpret_cast<const char *>(info.data()) + 0x102, 15);
                serial.resize(std::strlen(serial.c_str()));
                if (serial.size() > 1) i->serial = serial.substr(0, serial.size() - 1);
            }
        }
        // the model (act's list: CTR, SPR, KTR, FTR, RED, JAN), from the serial's first letter
        // unless console_model= says it: C 3DS, S 3DS XL, A 2DS
        if (!i->serial.empty()) i->model = i->serial[0] == 'S' ? "SPR" : i->serial[0] == 'A' ? "FTR" : "CTR";
        if (!get("console_model").empty()) i->model = get("console_model");
        if (!get("act_system_version").empty()) i->system_version = get("act_system_version");
        i->client_loaded = i->client.load(i->folder);
        LOG("act: identity: device id %s, serial %s, device certificate %s, client certificate %s, model %s, serial of %zu characters",
            i->device_id ? "yes" : "no (otp.bin: tools/decrypt_otp.py)", i->serial.empty() ? "no (console_serial=)" : "yes",
            i->device_cert.empty() ? "no (ctcert.bin: tools/ctcert.py)" : "yes", i->client_loaded ? "yes" : "no", i->model.c_str(), i->serial.size());
        return i;
    }();
    return *id;
}

// the console's country (System Settings: the config block 0x000B0000, byte 3, as saved in
// cfg_blocks.bin); the account server wants it to be the NNID's
std::string country() {
    uint32_t id = hle::console_identity().country;
    std::ifstream f(platform::state_dir() / "cfg_blocks.bin", std::ios::binary);
    uint32_t head[2];
    while (f.read(reinterpret_cast<char *>(head), sizeof head) && head[1] <= 0x10000) {
        std::vector<uint8_t> data(head[1]);
        if (!f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()))) break;
        if (head[0] == 0x000B0000 && data.size() >= 4 && data[3]) id = data[3];
    }
    const char *c = hle::country_letters(id);
    return c ? c : "US";
}

const char *language_code() {
    switch (hle::console_identity().language) {
    case 0: return "ja";
    case 2: return "fr";
    case 3: return "de";
    case 4: return "it";
    case 5: return "es";
    case 7: return "ko";
    case 8: return "nl";
    case 9: return "pt";
    case 10: return "ru";
    default: return "en";
    }
}

} // namespace

std::string console_country() { return country(); }
std::string console_language() { return language_code(); }
std::string console_serial() { return identity().serial; }

bool ready() {
    const Identity &i = identity();
    return i.device_id && !i.serial.empty() && !i.device_cert.empty() && i.client_loaded;
}

std::string base64(const std::vector<uint8_t> &data) {
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t v = uint32_t(data[i]) << 16 | (i + 1 < data.size() ? data[i + 1] << 8 : 0) | (i + 2 < data.size() ? data[i + 2] : 0);
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += i + 1 < data.size() ? t[v >> 6 & 63] : '=';
        out += i + 2 < data.size() ? t[v & 63] : '=';
    }
    return out;
}

std::vector<uint8_t> unbase64(const std::string &text) {
    std::vector<uint8_t> out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : text) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (d < 0) continue;
        v = v << 6 | uint32_t(d), bits += 6;
        if (bits >= 8) out.push_back(uint8_t(v >> (bits - 8))), bits -= 8;
    }
    return out;
}

std::string tag(const std::string &xml, const std::string &name) {
    const std::string open = "<" + name + ">", close = "</" + name + ">";
    const size_t a = xml.find(open);
    if (a == std::string::npos) return {};
    const size_t b = xml.find(close, a + open.size());
    return b == std::string::npos ? std::string() : xml.substr(a + open.size(), b - a - open.size());
}

int Response::code() const {
    const std::string c = tag(tag(body, "error"), "code");
    return c.empty() ? 0 : std::atoi(c.c_str());
}

Response request(const char *method, const std::string &path, const std::string &form, const std::string &authorization,
                 bool device_cert, const std::string &extra_headers) {
    static std::mutex one_at_a_time;
    std::lock_guard<std::mutex> g(one_at_a_time);
    const Identity &id = identity();
    Response out;
    const bool get = !std::strcmp(method, "GET");
    std::string full = "/v1/api/" + path;
    if (get && !form.empty()) full += "?" + form;
    HINTERNET session = WinHttpOpen(L"", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connection = session ? connect_outside(session, L"account.nintendo.net", INTERNET_DEFAULT_HTTPS_PORT) : nullptr;
    HINTERNET r = connection ? WinHttpOpenRequest(connection, wide(method).c_str(), wide(full).c_str(), nullptr, WINHTTP_NO_REFERER,
                                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                             : nullptr;
    if (r) {
        // Nintendo's own CA: Windows doesn't know it
        DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA;
        WinHttpSetOption(r, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof flags);
        if (id.client_loaded)
            WinHttpSetOption(r, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, const_cast<CERT_CONTEXT *>(id.client.context), sizeof(CERT_CONTEXT));
        char device[16];
        std::snprintf(device, sizeof device, "%u", id.device_id);
        std::string h = "X-Nintendo-Platform-ID: 0\r\nX-Nintendo-Device-Type: 2\r\n";
        h += "X-Nintendo-Device-ID: " + std::string(device) + "\r\n";
        h += "X-Nintendo-Serial-Number: " + id.serial + "\r\n";
        h += "X-Nintendo-System-Version: " + id.system_version + "\r\n";
        h += "X-Nintendo-Region: 2\r\nX-Nintendo-Country: " + country() + "\r\n";
        h += "Accept-Language: " + std::string(language_code()) + "\r\n";
        h += "X-Nintendo-Client-ID: " + id.client_id + "\r\nX-Nintendo-Client-Secret: " + id.client_secret + "\r\n";
        h += "Accept: */*\r\nX-Nintendo-API-Version: 0100\r\nX-Nintendo-FPD-Version: 0000\r\nX-Nintendo-Environment: L1\r\n";
        h += "X-Nintendo-Title-ID: 000400100002C000\r\nX-Nintendo-Unique-ID: 0002C\r\nX-Nintendo-Application-Version: 0000\r\n";
        h += "X-Nintendo-Device-Model: " + id.model + "\r\n";
        if (device_cert) h += "X-Nintendo-Device-Cert: " + id.device_cert + "\r\n";
        if (!authorization.empty()) h += "Authorization: " + authorization + "\r\n";
        h += extra_headers;
        if (!get) h += "Content-Type: application/x-www-form-urlencoded\r\n";
        const std::wstring headers = wide(h);
        const std::string body = get ? std::string() : form;
        if (WinHttpSendRequest(r, headers.c_str(), DWORD(-1), body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char *>(body.data()),
                               DWORD(body.size()), DWORD(body.size()), 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD status = 0, size = sizeof status;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
            out.status = int(status);
            for (DWORD avail = 0; WinHttpQueryDataAvailable(r, &avail) && avail;) {
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(r, chunk.data(), avail, &got) || !got) break;
                out.body.append(chunk.data(), got);
            }
        } else {
            out.error = GetLastError();
        }
    } else {
        out.error = GetLastError();
    }
    if (r) WinHttpCloseHandle(r);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    // the address a support/.../pin/ request ends with stays out of the log
    const size_t pin = path.find("/pin/");
    LOG("act: %s %s -> %d (error %u, server code %d, %zu bytes, country %s)", method, (pin == std::string::npos ? path : path.substr(0, pin + 5) + "...").c_str(), out.status, out.error, out.code(),
        out.body.size(), country().c_str());
    // an error says which field (cause) and why (message); no credentials are in it
    if (out.status >= 400) LOG("act: the server says: %s", tag(out.body, "errors").c_str());
    return out;
}

} // namespace act_server
