// boss:U / boss:P: SpotPass (3dbrew: BOSS Services, SpotPass). Replaces the runtime's stub.
//
// What a console's BOSS module does, with the programs' own tasks:
// - a program registers its storage (an extdata), sends the task's properties (SendProperty: 0x07 is
//   the URL, 0x03 the interval in seconds, 0x04 how many times) and registers the task
// - a task runs when it is started or, in the background, when its interval has passed: an HTTPS GET
//   of its URL with the console's client certificate and BOSS's user agent
//   (PBOS-8.0/<LFCS>-<friend code>/<system version>/62452/<model>)
// - what arrives is a BOSS container: header «boss» (big-endian), AES-CTR with keyslot 0x38 (IV: the
//   header's 12 bytes + 1), a content header and payloads (program, data type, size, NsDataId,
//   version, SHA-256 + RSA). The hashes are checked (the RSA signatures can't be: Nintendo's key);
//   each payload is written to the program's extdata, /boss/<NsDataId, version, data type in
//   BOSS's Ascii85><new>, after an extdata header of 0x18 bytes and the payload header's 0x1C bytes
// - the programs list and read what arrived (GetNsDataIdList, GetNsDataHeaderInfo, ReadNsData...)
// - on connecting, the policy list https://nppl.c.app.nintendowifi.net/p01/policylist/3/<country>
//   (kept in <data>/boss/policylist.xml)
// - StreetPass's relay (sprelay): only with NetPass's patches installed (<sd>/luma/sysmodules, put
//   there by the program itself) and after the user registered in it: every 15 minutes the messages in
//   the outboxes go to its server and what it has for this console comes back (relay())
// Nintendo ended SpotPass in April 2024: the requests get what the servers answer today, as a
// console's do. The state is kept in <data>/boss/<program id>.txt.
#include "hle/service.h"
#include "kernel/kernel.h"
#include "aes_keys.h"
#include "client_cert.h"
#include "console_model.h"
#include "dump.h"
#include "log.h"
#include "memory.h"
#include "platform.h"
#include "streetpass.h"

#include <SDL3/SDL_properties.h>

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

namespace hle {

std::filesystem::path identity_folder();                         // http.cpp
uint64_t boss_user_id();                                         // cecd.cpp
const client_cert::ClientCertificate *console_certificate();     // http.cpp

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

constexpr uint32_t ERR_NOT_FOUND = 0xC8804478;
constexpr uint8_t TASK_SUCCESS = 0, TASK_RUNNING = 2, TASK_NOT_STARTED = 5, TASK_FAILED = 7;
constexpr uint16_t PROP_INTERVAL = 0x03, PROP_COUNT = 0x04, PROP_URL = 0x07, PROP_TASK_IDS = 0x35;

int64_t now_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string hex(const Bytes &b) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (uint8_t c : b) s += d[c >> 4], s += d[c & 15];
    return s;
}
Bytes unhex(const std::string &s) {
    Bytes b;
    for (size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(uint8_t(std::stoul(s.substr(i, 2), nullptr, 16)));
    return b;
}
uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t be64(const uint8_t *p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
uint32_t le32(const uint8_t *p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

Bytes sha256(const uint8_t *data, size_t size) {
    Bytes out(32);
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data), ULONG(size), out.data(), 32);
    return out;
}

void aes_ctr(const aes_keys::Key &key, std::array<uint8_t, 16> counter, uint8_t *data, size_t size) {
    BCRYPT_KEY_HANDLE k = nullptr;
    if (BCryptGenerateSymmetricKey(BCRYPT_AES_ECB_ALG_HANDLE, &k, nullptr, 0, const_cast<PUCHAR>(key.data()), 16, 0))
        return;
    for (size_t at = 0; at < size; at += 16) {
        uint8_t stream[16];
        ULONG got = 0;
        BCryptEncrypt(k, counter.data(), 16, nullptr, nullptr, 0, stream, 16, &got, 0);
        for (size_t i = 0; i < 16 && at + i < size; i++) data[at + i] ^= stream[i];
        for (int i = 15; i >= 0 && ++counter[size_t(i)] == 0; i--) {
        }
    }
    BCryptDestroyKey(k);
}

// BOSS's file names: each field in Ascii85 with its own alphabet, the most significant digit first
std::string ascii85(uint32_t v) {
    static const char alphabet[] = "!#?%&'()+,-.0123456789;=@ABCDEFGHIJKLMNOPQRSTUVWXYZ[]^_`abcdefghijklmnopqrstuvwxyz{}~";
    char out[6] = {};
    for (int i = 4; i >= 0; i--) out[i] = alphabet[v % 85], v /= 85;
    return out;
}

// where an extdata id is kept (as the runtime's fs:USER)
fs::path extdata_dir(uint64_t id) {
    const uint32_t low = uint32_t(id), high = uint32_t(id >> 32);
    char name[24];
    if (high == 0x00048000) {
        std::snprintf(name, sizeof name, "%08x", low);
        return platform::state_dir() / "extdata" / "shared" / name;
    }
    std::snprintf(name, sizeof name, "%08x%08x", high, low);
    return platform::state_dir() / "extdata" / name;
}

struct Task {
    std::map<uint16_t, Bytes> properties;
    uint8_t state = TASK_NOT_STARTED;
    int64_t last_run = 0;
    uint32_t result = 0, comm_error = 0; // the last run's result and HTTP status
    bool queued = false;
    uint32_t interval() const {
        auto it = properties.find(PROP_INTERVAL);
        return it != properties.end() && it->second.size() >= 4 ? le32(it->second.data()) : 0;
    }
    std::string url() const {
        auto it = properties.find(PROP_URL);
        if (it == properties.end()) return {};
        return std::string(it->second.begin(), std::find(it->second.begin(), it->second.end(), 0));
    }
};

struct NsData {
    fs::path file;
    uint64_t program = 0;
    uint32_t type = 0, size = 0, id = 0, version = 0, additional = 0;
    uint64_t last_update = 0;
    bool fresh = false;
};

struct Program {
    uint64_t id = 0;
    bool optout = false, new_arrival = false;
    uint64_t storage = 0;
    uint32_t storage_size = 0, storage_type = 0;
    std::map<std::string, Task> tasks;
    bool loaded = false;

    fs::path file() const {
        char name[32];
        std::snprintf(name, sizeof name, "%016llx.txt", (unsigned long long)id);
        return platform::state_dir() / "boss" / name;
    }
    void load() {
        if (loaded) return;
        loaded = true;
        std::ifstream f(file());
        for (std::string line; std::getline(f, line);) {
            std::istringstream in(line);
            std::string key;
            in >> key;
            if (key == "optout") in >> optout;
            else if (key == "new") in >> new_arrival;
            else if (key == "storage") in >> std::hex >> storage >> std::dec >> storage_size >> storage_type;
            else if (key == "task") {
                std::string name;
                unsigned state = 0;
                Task t;
                in >> name >> state >> t.last_run >> t.result >> t.comm_error;
                t.state = uint8_t(state == TASK_RUNNING ? TASK_NOT_STARTED : state);
                tasks[name] = std::move(t);
            } else if (key == "prop") {
                std::string name, data;
                unsigned id = 0;
                in >> name >> std::hex >> id >> data;
                tasks[name].properties[uint16_t(id)] = unhex(data);
            }
        }
    }
    void save() const {
        fs::create_directories(file().parent_path());
        std::ofstream f(file());
        f << "optout " << optout << "\nnew " << new_arrival << "\n";
        if (storage) f << "storage " << std::hex << storage << std::dec << " " << storage_size << " " << storage_type << "\n";
        for (auto &[name, t] : tasks) {
            f << "task " << name << " " << unsigned(t.state == TASK_RUNNING ? TASK_NOT_STARTED : t.state) << " "
              << t.last_run << " " << t.result << " " << t.comm_error << "\n";
            for (auto &[id, data] : t.properties) f << "prop " << name << " " << std::hex << id << std::dec << " " << hex(data) << "\n";
        }
    }
    fs::path boss_dir() const { return extdata_dir(storage) / "boss"; }

    // what arrived, from the extdata
    std::vector<NsData> ns_data() const {
        std::vector<NsData> out;
        if (!storage) return out;
        std::error_code ec;
        for (auto &e : fs::directory_iterator(boss_dir(), ec)) {
            if (!e.is_regular_file()) continue;
            std::ifstream f(e.path(), std::ios::binary);
            uint8_t h[0x18 + 0x1C] = {};
            if (!f.read(reinterpret_cast<char *>(h), sizeof h) || h[0] != 0x18) continue;
            NsData d;
            d.file = e.path();
            d.additional = le32(h + 4);
            std::memcpy(&d.last_update, h + 0xC, 8);
            d.program = be64(h + 0x18), d.type = be32(h + 0x18 + 0xC), d.size = be32(h + 0x18 + 0x10);
            d.id = be32(h + 0x18 + 0x14), d.version = be32(h + 0x18 + 0x18);
            d.fresh = e.path().filename().string().size() > 15;
            out.push_back(d);
        }
        std::sort(out.begin(), out.end(), [](const NsData &a, const NsData &b) { return a.id < b.id; });
        return out;
    }
};

struct Buffer {
    uint32_t desc, addr;
    uint32_t size() const { return desc >> 4; }
};

std::vector<Buffer> buffers(const Request &req) {
    std::vector<Buffer> out;
    const uint32_t normals = req.normal_count(), translates = req.header() & 0x3F;
    for (uint32_t i = 1 + normals; i < 1 + normals + translates && i + 1 < 64;) {
        const uint32_t d = req.in[i];
        if (d & 8) out.push_back({d, req.in[i + 1]}), i += 2;
        else if ((d & 0xE) == 0) i += 2 + ((d & 0x20) ? 0 : (d >> 26));
        else i += 2;
    }
    return out;
}

// ---- the network side, in BOSS's own thread ----

std::string user_agent() {
    uint64_t lfcs = 0;
    {
        std::ifstream f(identity_folder() / "LocalFriendCodeSeed_B", std::ios::binary);
        Bytes b{std::istreambuf_iterator<char>(f), {}};
        if (b.size() >= 0x110) std::memcpy(&lfcs, b.data() + 0x108, 8);
    }
    uint64_t friend_code = 0;
    {
        std::ifstream f(platform::state_dir() / "friends" / "nasc.nintendowifi.net.ini");
        for (std::string line; std::getline(f, line);)
            if (line.rfind("pid=", 0) == 0) {
                const uint32_t pid = uint32_t(std::stoul(line.substr(4)));
                const Bytes digest = [&] {
                    Bytes d(20);
                    BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<uint32_t *>(&pid)),
                               4, d.data(), 20);
                    return d;
                }();
                friend_code = uint64_t(digest[0] >> 1) << 32 | pid;
            }
    }
    const char region = "JUEACKT"[std::min<int>(console_identity().region, 6)];
    char ua[160];
    std::snprintf(ua, sizeof ua, "PBOS-8.0/%016llX-%016llX/11.17.0-50%c/62452/%d", (unsigned long long)lfcs,
                  (unsigned long long)friend_code, region, console_model::model());
    return ua;
}

struct Response {
    uint32_t status = 0; // 0: no answer
    Bytes body;
    std::wstring headers; // as they came
};

constexpr const char *NETPASS = "https://api.netpass.cafe";

// where a request goes with NetPass's change to the module: Nintendo's closed SpotPass servers
// (npXX.cdn.nintendowifi.net), their policy list and the relay are NetPass's
std::string rewritten(const std::string &url) {
    const size_t host = url.find("//") == std::string::npos ? 0 : url.find("//") + 2;
    const size_t slash = std::min(url.find('/', host), url.size()), dot = std::min(url.find('.', host), slash);
    const std::string first = url.substr(host, dot - host), rest = url.substr(dot, slash - dot);
    if (first.rfind("np", 0) != 0) return url;
    if (rest == ".cdn.nintendowifi.net" && streetpass::netpass_patch(0x3402))
        return std::string(NETPASS) + "/" + first + url.substr(slash);
    if (first == "nppl" && rest == ".c.app.nintendowifi.net" && streetpass::netpass_patch(0x3402))
        return std::string(NETPASS) + "/nppl" + url.substr(slash);
    return url;
}

// one request; `next`: where the server sends it on to, if it does
Response request_once(const std::string &url, const std::wstring &headers, const Bytes *post, std::string &next) {
    Response out;
    static const std::wstring agent = [] {
        const std::string a = user_agent();
        return std::wstring(a.begin(), a.end());
    }();
    HINTERNET session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return out;
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
    const std::wstring wurl(url.begin(), url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof parts;
    wchar_t host[256] = {}, path[4096] = {}, extra[4096] = {};
    parts.lpszHostName = host, parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path, parts.dwUrlPathLength = 4096;
    parts.lpszExtraInfo = extra, parts.dwExtraInfoLength = 4096;
    HINTERNET connection = nullptr, request = nullptr;
    if (WinHttpCrackUrl(wurl.c_str(), 0, 0, &parts) && (connection = connect_outside(session, host, parts.nPort))) {
        const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
        const std::wstring object = std::wstring(path) + extra;
        request = WinHttpOpenRequest(connection, post ? L"POST" : L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
        if (request && secure) {
            // the console's certificate is for Nintendo's servers, and only they have their own CA
            const std::wstring server(host), theirs = L".nintendowifi.net", theirs2 = L".nintendo.net";
            const bool nintendo = (server.size() > theirs.size() && server.ends_with(theirs)) ||
                                  (server.size() > theirs2.size() && server.ends_with(theirs2));
            if (const auto *cert = nintendo ? console_certificate() : nullptr)
                WinHttpSetOption(request, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, const_cast<PCERT_CONTEXT>(cert->context),
                                 sizeof(CERT_CONTEXT));
            // Nintendo's servers are signed by Nintendo's own CA, which the console trusts and Windows
            // doesn't: only that is let through, the name and the dates are still checked
            DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA;
            if (pretend_port() > 1) flags |= SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
            if (nintendo || pretend_port() > 1) WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof flags);
        }
        DWORD by_hand = WINHTTP_DISABLE_REDIRECTS; // get() follows them
        if (request) WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &by_hand, sizeof by_hand);
        if (request && WinHttpSendRequest(request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                          headers.empty() ? 0 : DWORD(-1),
                                          post ? const_cast<uint8_t *>(post->data()) : WINHTTP_NO_REQUEST_DATA,
                                          post ? DWORD(post->size()) : 0, post ? DWORD(post->size()) : 0, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD status = 0, size = sizeof status;
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size,
                                nullptr);
            out.status = status;
            DWORD room = 0;
            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                wchar_t to[4096] = {}, whole[4096] = {};
                DWORD bytes = sizeof to - sizeof(wchar_t), length = 4095;
                if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, nullptr, to, &bytes, nullptr)) {
                    // it may be relative to this one
                    if (std::wcsstr(to, L"://")) std::wcscpy(whole, to);
                    else if (to[0] == L'/') std::swprintf(whole, length, L"%ls://%ls:%u%ls", secure ? L"https" : L"http", host, unsigned(parts.nPort), to);
                    for (const wchar_t *c = whole; *c; c++) next += char(*c);
                }
            }
            WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, nullptr, &room, nullptr);
            out.headers.resize(room / sizeof(wchar_t));
            if (!room || !WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, out.headers.data(), &room, nullptr))
                out.headers.clear();
            for (DWORD available = 0; WinHttpQueryDataAvailable(request, &available) && available;) {
                const size_t at = out.body.size();
                out.body.resize(at + available);
                DWORD got = 0;
                if (!WinHttpReadData(request, out.body.data() + at, available, &got)) break;
                out.body.resize(at + got);
                if (out.body.size() > (64u << 20)) break;
            }
        } else {
            out.status = 0;
            LOG("boss: %s: no answer (WinHTTP %lu)", url.c_str(), GetLastError());
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return out;
}

// Redirections are followed here and not by WinHTTP: each server gets what is meant for it (Nintendo's own
// CA is let through, and the console's certificate given, only on Nintendo's). NetPass sends what it
// doesn't keep on to Nintendo's, and WinHTTP refused those (12175)
Response get(const std::string &asked, const std::wstring &headers = {}, const Bytes *post = nullptr) {
    std::string url = rewritten(asked);
    for (int hops = 0;; hops++) {
        std::string next;
        Response out = request_once(url, headers, post, next);
        if (next.empty() || hops == 5) return out;
        if (url.rfind("https://", 0) == 0 && next.rfind("https://", 0) != 0) {
            LOG("boss: %s: sent on to %s, which isn't secure: not followed", url.c_str(), next.c_str());
            return out;
        }
        LOG("boss: %s: sent on (%u) to %s", url.c_str(), out.status, next.c_str());
        if (out.status != 307 && out.status != 308) post = nullptr;
        url = next;
    }
}

// opens a BOSS container and writes its payloads to the program's extdata; false if it isn't one
// a download that isn't a BOSS container, saved as it came under the task's file name (property 0x0A):
// in the program's storage, or with none (the HOME Menu's version list, task mmVerDl), in the shared
// extdata f000000e, where the menu reads versionList.dat. Without it the menu took every system title
// for out of date once the task said it had finished, and asked for a system update before the Browser
void save_plain(const Program &p, const Task &task, const std::string &name, const Bytes &body) {
    auto it = task.properties.find(0x0A);
    if (it == task.properties.end() || it->second.empty() || !it->second[0] || body.empty()) return;
    std::string file(reinterpret_cast<const char *>(it->second.data()), strnlen(reinterpret_cast<const char *>(it->second.data()), it->second.size()));
    if (file.find_first_of("/\\:") != std::string::npos || file == "." || file == "..") return;
    const fs::path dir = extdata_dir(p.storage ? p.storage : 0x00048000f000000eull);
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path to = dir / file, temporary = dir / (file + ".tmp");
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(body.data()), std::streamsize(body.size()));
        if (!out) return;
    }
    fs::rename(temporary, to, ec);
    LOG("boss: task %s saved %s (%zu bytes)", name.c_str(), to.string().c_str(), body.size());
}

bool unpack(const Program &p, Bytes data, bool privileged, bool &arrived) {
    if (data.size() < 0x28 + 0x132 || std::memcmp(data.data(), "boss", 4) != 0 || be32(&data[4]) != 0x10001) return false;
    const auto keys = aes_keys::load();
    const auto key = aes_keys::normal_key(keys, 0x38);
    if (!key) {
        LOG("boss: the content can't be opened without the key of slot 0x38 (aes_keys.txt)");
        return false;
    }
    std::array<uint8_t, 16> iv{};
    std::memcpy(iv.data(), &data[0x1C], 12);
    iv[15] = 1;
    aes_ctr(*key, iv, data.data() + 0x28, data.size() - 0x28);
    const uint8_t *content = data.data() + 0x28;
    const size_t left = data.size() - 0x28;
    {
        uint8_t hashed[0x14] = {};
        std::memcpy(hashed, content, 0x12);
        if (sha256(hashed, sizeof hashed) != Bytes(content + 0x12, content + 0x32)) {
            LOG("boss: the content header's hash doesn't match");
            return false;
        }
    }
    const bool always_arrived = content[0] & 0x80;
    const uint16_t count = uint16_t(content[0x10] << 8 | content[0x11]);
    size_t at = 0x132;
    for (uint16_t i = 0; i < count && at + 0x13C <= left; i++) {
        const uint8_t *h = content + at;
        const uint32_t size = be32(h + 0x10);
        if (at + 0x13C + size > left) break;
        Bytes hashed(h, h + 0x1C);
        hashed.push_back(0), hashed.push_back(0);
        hashed.insert(hashed.end(), h + 0x13C, h + 0x13C + size);
        if (sha256(hashed.data(), hashed.size()) != Bytes(h + 0x1C, h + 0x3C)) {
            LOG("boss: payload %u: its hash doesn't match", i);
            break;
        }
        const uint32_t ns_id = be32(h + 0x14), version = be32(h + 0x18), type = be32(h + 0xC);
        Bytes file(0x18, 0);
        file[0] = 0x18;
        const uint64_t since_2000 = uint64_t(now_s() - 946684800ll);
        std::memcpy(&file[0xC], &since_2000, 8);
        file.insert(file.end(), h, h + 0x1C);
        file.insert(file.end(), h + 0x13C, h + 0x13C + size);
        fs::create_directories(p.boss_dir());
        std::error_code ec;
        for (auto &e : fs::directory_iterator(p.boss_dir(), ec)) // the earlier version of this NsData
            if (e.path().filename().string().substr(0, 5) == ascii85(ns_id)) fs::remove(e.path(), ec);
        const fs::path out = p.boss_dir() / (ascii85(ns_id) + ascii85(version) + ascii85(type) + "#");
        std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char *>(file.data()), std::streamsize(file.size()));
        LOG("boss: %016llx: NsData %08x (type %08x, version %u, %u bytes) arrived", (unsigned long long)p.id, ns_id,
            type, version, size);
        if (always_arrived || privileged) arrived = true;
        at += 0x13C + size;
    }
    return true;
}

// ---- StreetPass's relay ----

// The request: multipart/form-data with a part spr-meta ("slotsize: <n>", then "spr-slot<nn>: <method>,
// <title>,<size>" for each) and a part spr-slot<nn> with each slot that has something to send. The
// answer: a header X-Spr-Slot<nn>-Result ("<title>,<method>,<size>") for each, and the slots that came,
// one after another. At most 12 at a time, the others the next time.
bool relay_wanted() {
    // never from a test, unless it is to a pretend server
    static const bool test = (std::getenv("HOME_CONTROL") || std::getenv("HOME_DATA_DIR") || pretend_port()) && pretend_port() < 2;
    return !test && dump().program_id() == 0x0004003000008F02ull && streetpass::netpass_patch(0x3402) &&
           fs::exists(platform::state_dir() / "nand_rw" / "netpass" / "nid_pwd.bin");
}

void add_text(Bytes &b, const std::string &s) { b.insert(b.end(), s.begin(), s.end()); }

void relay() {
    static size_t turn = 0;
    std::unique_ptr<streetpass::Exchange> e;
    std::vector<streetpass::Metadata> asked;
    std::vector<Bytes> slots;
    {
        streetpass::Lock files;
        streetpass::ensure_list();
        e = std::make_unique<streetpass::Exchange>(streetpass::netpass_patch(0x2602));
        e->initialise();
        const auto &all = e->to_send();
        for (size_t i = 0; i < std::min<size_t>(all.size(), 12); i++) {
            asked.push_back(all[(turn + i) % all.size()]);
            slots.emplace_back();
            e->slot(asked.back().title, slots.back());
        }
        turn += asked.size();
    }
    if (asked.empty()) return;
    const std::string boundary = "--------BOUNDARY--------" + std::to_string(GetTickCount64());
    auto part = [&](Bytes &body, const std::string &name) {
        add_text(body, "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n");
    };
    Bytes body;
    part(body, "spr-meta");
    char line[64];
    std::snprintf(line, sizeof line, "slotsize: %d\r\n", int(asked.size()));
    add_text(body, line);
    for (size_t i = 0; i < asked.size(); i++) {
        std::snprintf(line, sizeof line, "spr-slot%02d: %d,%08X,%d\r\n", int(i + 1), asked[i].method, asked[i].title,
                      int(asked[i].size));
        add_text(body, line);
    }
    add_text(body, "\r\n");
    for (size_t i = 0; i < asked.size(); i++) {
        if (slots[i].empty()) continue;
        std::snprintf(line, sizeof line, "spr-slot%02d", int(i + 1));
        part(body, line);
        body.insert(body.end(), slots[i].begin(), slots[i].end());
        add_text(body, "\r\n");
    }
    add_text(body, "--" + boundary + "--\r\n");
    char headers[256];
    std::snprintf(headers, sizeof headers,
                  "Content-Type: multipart/form-data; boundary=%s\r\nX-Boss-Userid: %016llX\r\n", boundary.c_str(),
                  (unsigned long long)boss_user_id());
    const std::string h = headers;
    const Response r = get(std::string(NETPASS) + "/spr", std::wstring(h.begin(), h.end()), &body);
    LOG("boss: relay: %zu titles, %zu bytes sent -> HTTP %u, %zu bytes", asked.size(), body.size(), r.status, r.body.size());
    if (r.status != 200) return;
    streetpass::Lock files;
    for (auto &m : asked) e->set_sent(m.title, true);
    e->finish_send(), e->start_receive();
    std::vector<streetpass::Metadata> came;
    std::wstring lower = r.headers;
    for (wchar_t &c : lower) c = wchar_t(towlower(c));
    for (size_t i = 0; i < asked.size(); i++) {
        wchar_t name[32];
        std::swprintf(name, 32, L"x-spr-slot%02d-result:", int(i + 1));
        const size_t at = lower.find(name);
        if (at == std::wstring::npos) continue;
        unsigned title = 0, method = 0, size = 0;
        if (std::swscanf(lower.c_str() + at + std::wcslen(name), L" %x,%u,%u", &title, &method, &size) == 3)
            came.push_back({uint8_t(method), title, size});
    }
    e->set_received(came);
    size_t at = 0;
    for (auto &m : came) {
        if (!m.size) continue;
        if (m.size > r.body.size() - at) break;
        const uint32_t result = e->add_slot(m.title, Bytes(r.body.begin() + ptrdiff_t(at), r.body.begin() + ptrdiff_t(at + m.size)));
        if (result) LOG("boss: relay: %08x: what came can't be kept (%08x)", m.title, result);
        at += m.size;
    }
    e->finish_receive(), e->done(true);
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    if (!e->arrivals().empty()) {
        const auto &last = e->arrivals().back();
        Sint64 id = 0;
        std::memcpy(&id, last.id.data(), 8);
        LOG("boss: relay: %zu StreetPass messages arrived", e->arrivals().size());
        SDL_SetNumberProperty(g, "home.streetpass_box", last.box);
        SDL_SetNumberProperty(g, "home.streetpass_message", id);
        SDL_SetNumberProperty(g, "home.streetpass_count", SDL_GetNumberProperty(g, "home.streetpass_count", 0) + 1);
    }
}

// ---- the service ----

struct Session {
    uint64_t program = 0;
    bool privileged = false;
    std::map<uint16_t, Bytes> properties; // sent, for the next task registered or reconfigured
};

struct Boss : Service {
    std::mutex m;
    std::map<uint64_t, Program> programs;
    std::map<const void *, Session> sessions;
    std::map<uint64_t, std::shared_ptr<kernel::Event>> arrival_events;
    std::shared_ptr<kernel::Event> finish = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "BOSS task finish");
    std::string policy_env = "p01", policy_url;

    std::chrono::steady_clock::time_point relay_next{};
    std::thread worker;
    std::condition_variable wake;
    bool stopping = false, policy_done = false;

    Boss() : Service("boss") {}
    ~Boss() override { stop(); }

    void stop() {
        {
            std::lock_guard lk(m);
            stopping = true;
        }
        wake.notify_all();
        if (worker.joinable()) worker.join();
    }

    Program &program(uint64_t id) {
        Program &p = programs[id];
        p.id = id;
        p.load();
        return p;
    }
    Session &session() { return sessions[current_session]; }

    // the background: the policy list once, then the tasks that are due (started, or whose interval
    // has passed; at most once an hour in the background, as the servers ask)
    void run() {
        std::unique_lock lk(m);
        while (!stopping) {
            if (!policy_done) {
                policy_done = true;
                const std::string url = policy_url.empty()
                                            ? "https://nppl.c.app.nintendowifi.net/" + policy_env + "/policylist/3/" +
                                                  std::to_string(console_identity().country)
                                            : policy_url;
                lk.unlock();
                const Response r = get(url);
                LOG("boss: policy list %s: HTTP %u, %zu bytes", url.c_str(), r.status, r.body.size());
                if (r.status == 200 && !r.body.empty()) {
                    fs::create_directories(platform::state_dir() / "boss");
                    std::ofstream(platform::state_dir() / "boss" / "policylist.xml", std::ios::binary)
                        .write(reinterpret_cast<const char *>(r.body.data()), std::streamsize(r.body.size()));
                }
                lk.lock();
                continue;
            }
            Program *due_program = nullptr;
            std::string due_task;
            for (auto &[id, p] : programs)
                for (auto &[name, t] : p.tasks) {
                    // (one the server never answered, no HTTP status: again in ten minutes)
                    const int64_t every = t.last_run && !t.comm_error ? 600 : std::max<int64_t>(t.interval(), 3600);
                    if (!due_program && !p.optout && !t.url().empty() &&
                        (t.queued || (t.last_run && now_s() - t.last_run >= every)))
                        due_program = &p, due_task = name;
                }
            if (!due_program) {
                // the module's own relay task, the first time a minute after starting
                if (relay_next == std::chrono::steady_clock::time_point{}) {
                    relay_next = std::chrono::steady_clock::now() + std::chrono::seconds(pretend_port() > 1 ? 5 : 50);
                } else if (std::chrono::steady_clock::now() >= relay_next) {
                    relay_next = std::chrono::steady_clock::now() + std::chrono::minutes(15);
                    lk.unlock();
                    if (relay_wanted()) relay();
                    lk.lock();
                    if (stopping) break;
                }
                wake.wait_for(lk, std::chrono::seconds(pretend_port() > 1 ? 2 : 60));
                continue;
            }
            Task &t = due_program->tasks[due_task];
            t.queued = false, t.state = TASK_RUNNING, t.last_run = now_s();
            const std::string url = t.url();
            const uint64_t id = due_program->id;
            const bool privileged = true;
            lk.unlock();
            const Response r = get(url);
            lk.lock();
            Program &p = program(id);
            Task &done = p.tasks[due_task];
            bool arrived = false;
            done.comm_error = r.status;
            if (r.status == 200 && unpack(p, r.body, privileged, arrived)) {
                done.state = TASK_SUCCESS, done.result = 0;
            } else if (r.status == 200 || r.status == 304) {
                done.state = TASK_SUCCESS, done.result = 0; // nothing new
                if (r.status == 200) save_plain(p, done, due_task, r.body);
            } else {
                done.state = TASK_FAILED, done.result = r.status ? r.status : 1;
            }
            LOG("boss: %016llx task %s: %s -> HTTP %u", (unsigned long long)id, due_task.c_str(), url.c_str(), r.status);
            if (arrived) p.new_arrival = true;
            p.save();
            auto event = arrived && arrival_events.count(id) ? arrival_events[id] : nullptr;
            lk.unlock();
            {
                std::lock_guard klk(kernel::k().lock);
                finish->signal();
                if (event) event->signal();
            }
            lk.lock();
        }
    }

    void start_worker() {
        if (!worker.joinable()) worker = std::thread([this] { run(); });
    }

    static std::string task_name(const std::vector<Buffer> &bufs, uint32_t size) {
        if (bufs.empty()) return {};
        size = std::min(size, bufs[0].size());
        const char *p = reinterpret_cast<const char *>(mem::ptr(bufs[0].addr));
        return std::string(p, strnlen(p, size));
    }

    void list_ns_data(Request &req, const Program &p, uint32_t filter, uint32_t max, uint32_t start, const Buffer *out) {
        uint32_t total = 0, written = 0;
        for (const NsData &d : p.ns_data()) {
            const uint16_t hi = uint16_t(filter >> 16), lo = uint16_t(filter);
            if ((hi != 0xFFFF && hi != uint16_t(d.type >> 16)) || (lo != 0xFFFF && lo != uint16_t(d.type))) continue;
            if (d.id < start) continue;
            total++;
            if (out && written < max && (written + 1) * 4 <= out->size()) mem::write32(out->addr + written * 4, d.id), written++;
        }
        auto r = req.reply(3, out ? 2 : 0);
        r.push(total), r.push(written);
        if (out) r.push(out->desc), r.push(out->addr);
    }

    const NsData *find(const std::vector<NsData> &all, uint32_t id) {
        for (auto &d : all)
            if (d.id == id) return &d;
        return nullptr;
    }

    void handle(Request &req) override {
        std::lock_guard lk(m);
        start_worker();
        const auto bufs = buffers(req);
        const uint16_t id = req.id();
        // the privileged commands name the program first (u64); the user ones use the session's
        const bool named = id >= 0x0400 && id != 0x0413 && id != 0x0414 && !(id >= 0x0425 && id <= 0x0428);
        const uint64_t named_program = uint64_t(req.arg(1)) << 32 | req.arg(0);
        Session &s = session();
        const int o = named ? 2 : 0; // where the command's own arguments start
        Program &p = program(named ? named_program : s.program);
        auto give_back = [&](Request::Response &r) {
            for (auto &b : bufs) r.push(b.desc), r.push(b.addr);
        };
        auto ok = [&](uint32_t words = 0, uint32_t result = kernel::RESULT_OK) {
            auto r = req.reply(1 + words, uint32_t(bufs.size() * 2), result);
            for (uint32_t i = 0; i < words; i++) r.push(0);
            give_back(r);
        };
        auto value = [&](uint32_t v) {
            auto r = req.reply(2, uint32_t(bufs.size() * 2));
            r.push(v);
            give_back(r);
        };
        const std::string task = task_name(bufs, req.arg(o));
        switch (id) {
        case 0x0001: // InitializeSession(program id; process id): 0 = the caller
        case 0x0401: { // InitializeSessionPrivileged
            const uint64_t program_id = uint64_t(req.arg(1)) << 32 | req.arg(0);
            s.program = program_id ? program_id : dump().program_id();
            s.privileged = id == 0x0401;
            program(s.program);
            return ok();
        }
        case 0x0002: // SetStorageInfo(extdata id, size, type)
        case 0x044A: // SetStorageInfoPrivileged(program, extdata id, size, type)
            p.storage = uint64_t(req.arg(o + 1)) << 32 | req.arg(o), p.storage_size = req.arg(o + 2),
            p.storage_type = req.arg(o + 3) & 0xFF;
            p.save();
            return ok();
        case 0x0003: // UnregisterStorage
        case 0x044C:
            p.storage = 0, p.save();
            return ok();
        case 0x0004: // GetStorageInfo
        case 0x044D:
            return value(p.storage_size);
        case 0x0007: return value(p.new_arrival); // GetNewArrivalFlag
        case 0x0404: return value(p.new_arrival); // GetAppNewFlag(program)
        case 0x0405: p.new_arrival = req.arg(2) & 0xFF, p.save(); return ok(); // SetAppNewFlag(program, flag)
        case 0x0008:   // RegisterNewArrivalEvent(event)
        case 0x0447: { // RegisterNewArrivalEventPrivileged
            if (auto e = kernel::get<kernel::Event>(req.arg(1))) arrival_events[s.program] = e;
            return ok();
        }
        case 0x0009: p.optout = req.arg(0) & 0xFF, p.save(); return ok(); // SetOptoutFlag
        case 0x0406: p.optout = req.arg(2) & 0xFF, p.save(); return ok(); // SetOptoutFlagPrivileged
        case 0x000A:                                                         // GetOptoutFlag
        case 0x0407: return value(p.optout);                                 // GetOptoutFlagPrivileged
        case 0x0014:   // SendProperty(id, size; buffer)
        case 0x0413: { // SendPropertyPrivileged
            if (!bufs.empty()) {
                const uint32_t n = std::min(req.arg(1), bufs[0].size());
                s.properties[uint16_t(req.arg(0))] = Bytes(mem::ptr(bufs[0].addr), mem::ptr(bufs[0].addr) + n);
            }
            return ok();
        }
        case 0x0015: return ok(); // SendPropertyHandle
        case 0x0016:   // ReceiveProperty(id, size; buffer) -> size
        case 0x0414: { // ReceivePropertyPrivileged
            uint32_t n = 0;
            if (auto it = s.properties.find(uint16_t(req.arg(0))); it != s.properties.end() && !bufs.empty()) {
                n = std::min({req.arg(1), bufs[0].size(), uint32_t(it->second.size())});
                std::memcpy(mem::ptr(bufs[0].addr), it->second.data(), n);
            }
            return value(n);
        }
        case 0x000B:   // RegisterTask(size, retry, ?; task id)
        case 0x0035:   // RegisterImmediateTask
        case 0x0449: { // RegisterTaskPrivileged(program, size, ?, ?; task id)
            Task &t = p.tasks[task];
            for (auto &[pid, data] : s.properties) t.properties[pid] = data;
            if (id == 0x0035) t.queued = true;
            p.save();
            LOG("boss: %016llx registers the task %s (%s)", (unsigned long long)p.id, task.c_str(), t.url().c_str());
            wake.notify_all();
            return ok();
        }
        case 0x000D: { // ReconfigureTask(size, ?; task id)
            if (auto it = p.tasks.find(task); it != p.tasks.end())
                for (auto &[pid, data] : s.properties) it->second.properties[pid] = data;
            p.save();
            return ok();
        }
        case 0x000C:   // UnregisterTask(size, ?; task id)
        case 0x0409: { // UnregisterTaskPrivileged
            p.tasks.erase(task), p.save();
            return ok();
        }
        case 0x000E:   // GetTaskIdList: into property 0x35 (u16 count, then 8-byte ids)
        case 0x040B: { // GetTaskIdListPrivileged
            Bytes list(2 + 8 * p.tasks.size(), 0);
            list[0] = uint8_t(p.tasks.size()), list[1] = uint8_t(p.tasks.size() >> 8);
            size_t at = 2;
            for (auto &[name, t] : p.tasks) std::memcpy(&list[at], name.data(), std::min<size_t>(name.size(), 8)), at += 8;
            list.resize(std::max<size_t>(list.size(), 0x102));
            s.properties[PROP_TASK_IDS] = list;
            return ok();
        }
        case 0x001C: // StartTask(size; task id)
        case 0x001D: // StartTaskImmediate
        case 0x0033: // StartBgImmediate
        case 0x042E: // StartTaskPrivileged(program, size; task id)
        case 0x042F: // StartTaskImmediatePrivileged
        case 0x0434: { // StartBgImmediatePrivileged
            if (auto it = p.tasks.find(task); it != p.tasks.end()) {
                it->second.queued = true;
                wake.notify_all();
                return ok();
            }
            return ok(0, ERR_NOT_FOUND);
        }
        case 0x001E: // CancelTask
        case 0x0430: {
            if (auto it = p.tasks.find(task); it != p.tasks.end()) it->second.queued = false;
            return ok();
        }
        case 0x001F: { // GetTaskFinishHandle
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(finish)});
            return;
        }
        case 0x0020:   // GetTaskState(size, ?; task id) -> state, count, ?
        case 0x0454:   // GetTaskStatePrivileged
        case 0x0021:   // GetTaskResult -> result, ?, ?
        case 0x0455:   // GetTaskResultPrivileged
        case 0x0022:   // GetTaskCommErrorCode -> HTTP status, ?, ?
        case 0x0456: { // GetTaskCommErrorCodePrivileged
            auto it = p.tasks.find(task);
            auto r = req.reply(4, uint32_t(bufs.size() * 2), it == p.tasks.end() ? ERR_NOT_FOUND : kernel::RESULT_OK);
            if (it == p.tasks.end()) r.push(0), r.push(0), r.push(0);
            else if (id == 0x0020 || id == 0x0454) r.push(it->second.state), r.push(0), r.push(0);
            else if (id == 0x0021 || id == 0x0455) r.push(it->second.result ? 1 : 0), r.push(it->second.result), r.push(0);
            else r.push(it->second.comm_error), r.push(0), r.push(0);
            give_back(r);
            return;
        }
        case 0x0023:   // GetTaskStatus -> status
        case 0x0457:   // GetTaskStatusPrivileged
        case 0x0410: { // GetTaskStatusPrivileged1
            auto it = p.tasks.find(task);
            return value(it == p.tasks.end() ? TASK_NOT_STARTED : it->second.state);
        }
        case 0x0024: // GetTaskError
        case 0x0411: {
            auto it = p.tasks.find(task);
            return value(it == p.tasks.end() || it->second.state != TASK_FAILED ? 0 : 1);
        }
        case 0x0019:   // GetTaskInterval
        case 0x0451: { // GetTaskIntervalPrivileged
            auto it = p.tasks.find(task);
            return value(it == p.tasks.end() ? 0 : it->second.interval());
        }
        case 0x001A:   // GetTaskCount
        case 0x0452: { // GetTaskCountPrivileged
            auto it = p.tasks.find(task);
            uint32_t count = 0;
            if (it != p.tasks.end())
                if (auto c = it->second.properties.find(PROP_COUNT); c != it->second.properties.end() && c->second.size() >= 4)
                    count = le32(c->second.data());
            return value(count);
        }
        case 0x0017:   // UpdateTaskInterval(size, interval; task id)
        case 0x044F:   // UpdateTaskIntervalPrivileged
        case 0x0018:   // UpdateTaskCount(size, count; task id)
        case 0x0450: { // UpdateTaskCountPrivileged
            if (auto it = p.tasks.find(task); it != p.tasks.end()) {
                Bytes v(4);
                const uint32_t n = req.arg(o + 1);
                std::memcpy(v.data(), &n, 4);
                it->second.properties[(id == 0x0017 || id == 0x044F) ? PROP_INTERVAL : PROP_COUNT] = v;
                p.save();
            }
            return ok();
        }
        case 0x001B: // GetTaskServiceStatus: in service
        case 0x0453:
        case 0x0034: // GetTaskPriority
        case 0x0437:
            return value(0);
        case 0x0010: // GetNsDataIdList(filter, max, start word, start id; buffer) -> total, written
        case 0x0011:
        case 0x0012:
        case 0x0013:
            return list_ns_data(req, p, req.arg(0), req.arg(1), req.arg(3), bufs.empty() ? nullptr : &bufs[0]);
        case 0x040D: // GetNsDataIdListPrivileged(program, filter, max, start word, start id; buffer)
        case 0x040E:
            return list_ns_data(req, p, req.arg(2), req.arg(3), req.arg(5), bufs.empty() ? nullptr : &bufs[0]);
        case 0x0027:   // GetNsDataHeaderInfo(id, type, size; buffer)
        case 0x0416: { // GetNsDataHeaderInfoPrivileged(program, id, type, size; buffer)
            const auto all = p.ns_data();
            const NsData *d = find(all, req.arg(o));
            if (!d || bufs.empty()) return ok(0, ERR_NOT_FOUND);
            uint8_t info[0x20] = {};
            uint32_t n = 4;
            switch (req.arg(o + 1)) {
            case 0: std::memcpy(info, &d->program, 8), n = 8; break;
            case 2: std::memcpy(info, &d->type, 4); break;
            case 3: std::memcpy(info, &d->size, 4); break;
            case 4: std::memcpy(info, &d->id, 4); break;
            case 5: std::memcpy(info, &d->version, 4); break;
            case 6:
                std::memcpy(info, &d->program, 8), std::memcpy(info + 0xC, &d->type, 4), std::memcpy(info + 0x10, &d->size, 4),
                    std::memcpy(info + 0x14, &d->id, 4), std::memcpy(info + 0x18, &d->version, 4), n = 0x20;
                break;
            }
            std::memcpy(mem::ptr(bufs[0].addr), info, std::min({n, req.arg(o + 2), bufs[0].size()}));
            return ok();
        }
        case 0x0028:   // ReadNsData(id, offset u64, size; buffer) -> read, ?
        case 0x0417: { // ReadNsDataPrivileged(program, id, offset u64, size; buffer)
            const auto all = p.ns_data();
            const NsData *d = find(all, req.arg(o));
            if (!d || bufs.empty()) return ok(2, ERR_NOT_FOUND);
            const uint64_t offset = uint64_t(req.arg(o + 2)) << 32 | req.arg(o + 1);
            std::ifstream f(d->file, std::ios::binary);
            f.seekg(std::streamoff(0x18 + 0x1C + offset));
            const uint32_t want = std::min(req.arg(o + 3), bufs[0].size());
            f.read(reinterpret_cast<char *>(mem::ptr(bufs[0].addr)), want);
            auto r = req.reply(3, 2);
            r.push(uint32_t(f.gcount())), r.push(0);
            give_back(r);
            return;
        }
        case 0x0026:   // DeleteNsData(id)
        case 0x0415: { // DeleteNsDataPrivileged
            const auto all = p.ns_data();
            if (const NsData *d = find(all, req.arg(o))) {
                std::error_code ec;
                fs::remove(d->file, ec);
            }
            return ok();
        }
        case 0x0029: // SetNsDataAdditionalInfo(id, value)
        case 0x0418: {
            const auto all = p.ns_data();
            if (const NsData *d = find(all, req.arg(o))) {
                std::fstream f(d->file, std::ios::binary | std::ios::in | std::ios::out);
                const uint32_t v = req.arg(o + 1);
                f.seekp(4), f.write(reinterpret_cast<const char *>(&v), 4);
            }
            return ok();
        }
        case 0x002A: // GetNsDataAdditionalInfo(id)
        case 0x0419: {
            const auto all = p.ns_data();
            const NsData *d = find(all, req.arg(o));
            return d ? value(d->additional) : ok(1, ERR_NOT_FOUND);
        }
        case 0x002B: // SetNsDataNewFlag(id, flag): the file name ends with it
        case 0x041A: {
            const auto all = p.ns_data();
            if (const NsData *d = find(all, req.arg(o))) {
                std::string name = d->file.filename().string().substr(0, 15);
                if (req.arg(o + 1) & 0xFF) name += "#";
                std::error_code ec;
                fs::rename(d->file, d->file.parent_path() / name, ec);
            }
            return ok();
        }
        case 0x002C: // GetNsDataNewFlag(id)
        case 0x041B: {
            const auto all = p.ns_data();
            const NsData *d = find(all, req.arg(o));
            return d ? value(d->fresh) : ok(1, ERR_NOT_FOUND);
        }
        case 0x002D: // GetNsDataLastUpdate(id) -> u64
        case 0x041C: {
            const auto all = p.ns_data();
            const NsData *d = find(all, req.arg(o));
            auto r = req.reply(3, 0, d ? kernel::RESULT_OK : ERR_NOT_FOUND);
            r.push64(d ? d->last_update : 0);
            return;
        }
        case 0x002E: return value(0); // GetErrorCode
        case 0x0425: // SetPolicyListEnvId(size; buffer)
            if (!bufs.empty()) policy_env = task_name(bufs, req.arg(0));
            return ok();
        case 0x0426: // GetPolicyListEnvId(size; buffer)
            if (!bufs.empty()) {
                const uint32_t n = std::min<uint32_t>(bufs[0].size(), uint32_t(policy_env.size() + 1));
                std::memcpy(mem::ptr(bufs[0].addr), policy_env.c_str(), n);
            }
            return ok();
        case 0x0427: // SetPolicyListUrl(size; buffer)
            if (!bufs.empty()) policy_url = task_name(bufs, req.arg(0));
            return ok();
        case 0x0428: // GetPolicyListUrl(size; buffer)
            if (!bufs.empty()) {
                const uint32_t n = std::min<uint32_t>(bufs[0].size(), uint32_t(policy_url.size() + 1));
                std::memcpy(mem::ptr(bufs[0].addr), policy_url.c_str(), n);
            }
            return ok();
        case 0x040A: // GetAppIdList: the programs with tasks, into property 0x35
            return ok(1);
        case 0x0420: // GetTestModeAvailability: no
        case 0x041E:
        case 0x042B:
        case 0x042D:
        case 0x0432:
        case 0x0446:
            return value(0);
        case 0x0441: { // GetSprelayInterval -> interval, ?
            auto r = req.reply(3, 0);
            r.push(0), r.push(0);
            return;
        }
        case 0x0030: // GetStorageEntryInfo -> ?, ?
        case 0x044E: {
            auto r = req.reply(3, uint32_t(bufs.size() * 2));
            r.push(0), r.push(0);
            give_back(r);
            return;
        }
        case 0x0032: // GetStorageOption
        case 0x0433: {
            auto r = req.reply(4, 0);
            r.push(0), r.push(0), r.push(0);
            return;
        }
        case 0x0005: // RegisterPrivateRootCa
        case 0x0006: // RegisterPrivateClientCert
        case 0x000F: // GetStepIdList
        case 0x0025: // GetTaskInfo
        case 0x040F: // GetTaskInfoPrivileged
        case 0x002F: // RegisterStorageEntry
        case 0x044B:
        case 0x0031: // SetStorageOption
        case 0x0036: // SetTaskQuery
        case 0x0037: // GetTaskQuery
        case 0x0439: // GetTaskQueryPrivileged
        case 0x0458: // SetTaskQueryPrivileged
        case 0x0408: // the optout flag of every program
        case 0x041D:
        case 0x041F: // SetTestModeAvailability
        case 0x0429:
        case 0x042A:
        case 0x042C:
        case 0x0431:
        case 0x043C:
        case 0x043D:
        case 0x043E: // SetSprelayUrl
        case 0x043F: // GetSprelayUrl
        case 0x0440: // SetSprelayInterval
        case 0x0443:
        case 0x0444:
        case 0x0445:
            return ok();
        default: {
            static std::set<uint16_t> told;
            if (told.insert(id).second)
                LOG("[missing] boss command %#06x (header %08x): success, nothing to report", id, req.header());
            return ok();
        }
        }
    }
};

std::shared_ptr<Boss> &instance() {
    static std::shared_ptr<Boss> boss;
    return boss;
}

} // namespace

void register_boss_service() {
    instance() = std::make_shared<Boss>();
    register_service({"boss:U", "boss:P"}, instance());
}

// before the kernel stops (module.cpp): the network thread ends
void boss_stop() {
    if (instance()) instance()->stop();
}

} // namespace hle
