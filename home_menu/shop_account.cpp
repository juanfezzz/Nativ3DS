// The console's shop account (shop_account.h). The requests are nim's: EC 4.6.0 over SOAP, with the
// console's client certificate, device id, serial number, region, country and language.
#include <cstdlib>
#include "shop_account.h"

#include "act_server.h"
#include "client_cert.h"
#include "console_sign.h"
#include "log.h"
#include "platform.h"

#include <windows.h>
#include <winhttp.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

namespace hle {
std::filesystem::path identity_folder();                       // http.cpp
const client_cert::ClientCertificate *console_certificate();   // http.cpp
uint32_t console_device_id();                                  // act.cpp
} // namespace hle

namespace shop_account {
namespace {

constexpr uint64_t NIM = 0x0004013000002c02;

std::string escape(const std::string &s) {
    std::string out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += c;
    }
    return out;
}

// the text of the first <name> or <prefix:name>, whatever its attributes
std::string field(const std::string &xml, const std::string &name) {
    for (size_t at = 0; (at = xml.find('<', at)) != std::string::npos; at++) {
        const size_t end = xml.find_first_of(" />", at + 1);
        if (end == std::string::npos) break;
        const size_t colon = xml.find(':', at);
        const size_t begin = colon != std::string::npos && colon < end ? colon + 1 : at + 1;
        if (xml.compare(begin, end - begin, name) || end - begin != name.size()) continue;
        const size_t close = xml.find('>', end);
        if (close == std::string::npos || xml[close - 1] == '/') return {};
        const size_t stop = xml.find('<', close);
        return stop == std::string::npos ? std::string() : xml.substr(close + 1, stop - close - 1);
    }
    return {};
}

struct Answer {
    int status = 0, code = -1; // HTTP's, and the shop's (0: done)
    std::string body;
};

Answer ask(const char *service, const wchar_t *host, const wchar_t *path, const char *action, const Account &account, const std::string &more) {
    const std::string s = service, device = std::to_string(account.device_id);
    auto tag = [&](const char *name, const std::string &value) {
        return "<" + s + ":" + name + ">" + escape(value) + "</" + s + ":" + name + ">\n";
    };
    std::string body = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                       "<SOAP-ENV:Envelope xmlns:SOAP-ENV=\"http://schemas.xmlsoap.org/soap/envelope/\"\n"
                       "                   xmlns:SOAP-ENC=\"http://schemas.xmlsoap.org/soap/encoding/\"\n"
                       "                   xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"\n"
                       "                   xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\"\n"
                       "                   xmlns:" + s + "=\"urn:" + s + ".wsapi.broadon.com\">\n<SOAP-ENV:Body>\n"
                       "<" + s + ":" + action + " xsi:type=\"" + s + ":" + action + "RequestType\">\n";
    body += tag("Version", "2.0") + tag("MessageId", "EC-" + device + "-" + std::to_string(GetTickCount64() * 1000)) + tag("DeviceId", device);
    if (!account.device_token.empty()) body += tag("DeviceToken", "ST-" + account.device_token);
    if (!account.id.empty()) body += tag("AccountId", account.id);
    body += tag("Region", "USA") + tag("Country", act_server::console_country()) + tag("Language", act_server::console_language());
    if (s == "ecs") body += tag("SerialNo", act_server::console_serial());
    body += more + "</" + s + ":" + action + ">\n</SOAP-ENV:Body>\n</SOAP-ENV:Envelope>\n";

    Answer out;
    HINTERNET session = WinHttpOpen(L"CTR EC 040600 Mar 14 2012 13:32:39", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (session) WinHttpSetTimeouts(session, 10000, 10000, 15000, 15000);
    HINTERNET connection = session ? connect_outside(session, host, INTERNET_DEFAULT_HTTPS_PORT) : nullptr;
    HINTERNET r = connection ? WinHttpOpenRequest(connection, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                  WINHTTP_FLAG_SECURE)
                             : nullptr;
    DWORD error = 0;
    if (r) {
        DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA; // Nintendo's own CA: Windows doesn't know it
        WinHttpSetOption(r, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof flags);
        if (const auto *cert = hle::console_certificate())
            WinHttpSetOption(r, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, const_cast<CERT_CONTEXT *>(cert->context), sizeof(CERT_CONTEXT));
        std::string h = "Accept-Charset: UTF-8\r\nContent-type: text/xml; charset=utf-8\r\nSOAPAction: urn:" + s + ".wsapi.broadon.com/" + action + "\r\n";
        const std::wstring headers(h.begin(), h.end());
        if (WinHttpSendRequest(r, headers.c_str(), DWORD(-1), body.data(), DWORD(body.size()), DWORD(body.size()), 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD status = 0, size = sizeof status;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
            out.status = int(status);
            for (DWORD avail = 0; WinHttpQueryDataAvailable(r, &avail) && avail && out.body.size() < 0x100000;) {
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(r, chunk.data(), avail, &got) || !got) break;
                out.body.append(chunk.data(), got);
            }
        } else error = GetLastError();
    } else error = GetLastError();
    if (r) WinHttpCloseHandle(r);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    const std::string code = field(out.body, "ErrorCode");
    if (!code.empty()) out.code = std::atoi(code.c_str());
    // the server's own words on an error; no account data is in them
    LOG("shop: %s %s -> %d (error %lu, code %d) %s", service, action, out.status, error, out.code,
        out.code ? (field(out.body, "ErrorMessage") + field(out.body, "faultstring")).c_str() : "");
    return out;
}

std::vector<uint8_t> read(const char *name) {
    std::ifstream f(hle::identity_folder() / name, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

Answer identity(const char *action, const Account &a, const std::string &more) {
    return ask("ias", L"ias.c.shop.nintendowifi.net", L"/ias/services/IdentityAuthenticationSOAP", action, a, more);
}

// A question only the console can ask: it signs a number the server gives (once for each). Register's
// signature also covers what is registered, in nim's order (0x1299ee).
Answer signed_request(const char *action, const Account &a, const std::vector<uint8_t> &otp, const std::vector<uint8_t> &certificate, bool registers) {
    const Answer challenge = identity("GetChallenge", a, "");
    const std::string number = field(challenge.body, "Challenge");
    if (challenge.status != 200 || challenge.code || number.empty() || number.find_first_not_of("0123456789") != std::string::npos) return {};
    auto plain = [](const char *name, const std::string &v) { return std::string("<") + name + ">" + v + "</" + name + ">"; };
    std::string message = plain("Challenge", number);
    if (registers)
        message += plain("SerialNumber", act_server::console_serial()) + plain("Country", act_server::console_country()) +
                   plain("RegisterRegion", "USA") + plain("Language", act_server::console_language());
    const auto s = console_sign::sign_as(NIM, otp, certificate, message);
    if (!s) {
        LOG("shop: the console's key could not sign");
        return {};
    }
    auto tag = [](const char *name, const std::string &v) { return std::string("<ias:") + name + ">" + escape(v) + "</ias:" + name + ">"; };
    std::string more = tag("DeviceCert", act_server::base64(certificate));
    if (registers) more += tag("SerialNumber", act_server::console_serial()) + tag("RegisterRegion", "USA");
    more += tag("Signature", act_server::base64(s->signature)) + tag("CertChain", act_server::base64(s->certificate)) + tag("Challenge", number) + "\n";
    return identity(action, a, more);
}

std::filesystem::path registration_file() { return platform::state_dir() / "act" / "shop_registration.txt"; }

// Registering makes an account on Nintendo's server, so it is tried once (delete the file to try again)
// and never by an automatic test or on a copy of the data
bool may_register() {
    for (const char *name : {"HOME_CONTROL", "HOME_DATA_DIR"})
        if (const char *v = std::getenv(name); v && *v) {
            LOG("shop: the console has no account; not registered in a test (%s)", name);
            return false;
        }
    std::error_code e;
    if (std::filesystem::exists(registration_file(), e)) {
        LOG("shop: the console has no account, and registering it was already tried (%s)", registration_file().string().c_str());
        return false;
    }
    std::filesystem::create_directories(registration_file().parent_path(), e);
    std::ofstream(registration_file()) << "Register was sent; no answer yet\n";
    return std::filesystem::exists(registration_file(), e); // no record, no request
}

void remember_registration(const Answer &r) {
    std::ofstream f(registration_file());
    if (r.status == 200 && r.code == 0) f << "The console was registered in the shop\n";
    else f << "Register failed: HTTP " << r.status << ", code " << r.code << " " << field(r.body, "ErrorMessage") << "\n";
}

Account query() {
    Account a;
    const uint32_t device = hle::console_device_id();
    const auto otp = read("otp.bin"), certificate = read("ctcert.bin");
    if (!device || act_server::console_serial().empty() || certificate.size() != 0x180) {
        LOG("shop: the console's identity is not complete (otp.bin, ctcert.bin, console_serial=): its account is not asked for");
        return a;
    }
    a.device_id = uint64_t(4) << 32 | device;
    Answer info = signed_request("GetRegistrationInfo", a, otp, certificate, false);
    if (info.status == 200 && info.code == 901) { // the console has no account: it gets one the first time
        if (may_register()) {
            info = signed_request("Register", a, otp, certificate, true);
            remember_registration(info);
        }
        if (info.code == 901) {
            a.known = true, a.id = "0", a.status = "U", a.country = act_server::console_country();
            return a;
        }
    }
    if (info.status != 200 || info.code) return a;
    a.id = field(info.body, "AccountId");
    a.device_token = field(info.body, "DeviceToken");
    a.country = field(info.body, "Country");
    LOG("shop: the console has an account (country %s, token %s%s)", a.country.c_str(), a.device_token.empty() ? "missing" : "given",
        field(info.body, "DeviceTokenExpired") == "true" ? ", expired" : "");
    const Answer state = ask("ecs", L"ecs.c.shop.nintendowifi.net", L"/ecs/services/ECommerceSOAP", "GetAccountStatus", a,
                             "<ecs:ECVersion>EC 4.6.0 Mar 14 2012 13:32:39</ecs:ECVersion><ecs:Locale>" + act_server::console_language() + "_" +
                                 act_server::console_country() + "</ecs:Locale><ecs:ServiceLevel>SHOP</ecs:ServiceLevel>\n");
    a.status = field(state.body, "AccountStatus");
    if (const std::string c = field(state.body, "Country"); !c.empty()) a.country = c;
    a.known = state.status == 200 && !a.status.empty() && !a.id.empty();
    LOG("shop: account status %s", a.status.empty() ? "not given" : a.status.c_str());
    return a;
}

} // namespace

Account get() {
    static std::mutex one;
    static Account account;
    std::lock_guard<std::mutex> g(one);
    if (!account.known) account = query();
    return account;
}

} // namespace shop_account
