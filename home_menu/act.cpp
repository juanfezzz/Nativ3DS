// act:u / act:a: the console's Nintendo Network ID accounts (3dbrew, ACT Services). One console account
// (slot 1, the default and the one loaded), with the console's own Mii, and no server account (NNID)
// until one is linked: NNID Settings then offers to link or create one instead of asking for the
// password of an empty account. Its state is kept in <data>/act/account.bin.
//
// Data blocks: GetCommonInfo (0x0005: size, block, mapped buffer) and GetAccountDataBlock (0x0006: slot,
// size, block, mapped buffer); slot 0xFE is the account loaded. The commands that go to the account
// server take an event, and are done with the account server as the console's act does
// (act_server.cpp): InquireBindingToExistentServerAccount (0x0417) and BindToExistentServerAccount
// (0x0416: slot, NNID and password of 17 bytes each, event, 0x101-byte buffer) look up its PID, hash the
// password (3dbrew, Password Hashing Algorithm) and ask for the NNID's device with HashedBasic; binding
// then gets an access token and the profile, and the account keeps them. The rest are logged.
#include "act_server.h"
#include "places.h"
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"
#include "platform.h"
#include "wait_outside.h"

#include <windows.h>
#include <bcrypt.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace hle {

bool own_mii(uint8_t *checksummed);
bool own_mii_name(char16_t name[11]);

namespace {

std::vector<uint8_t> sha256(const void *data, size_t size) {
    std::vector<uint8_t> out(32);
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(const_cast<void *>(data)), ULONG(size),
               out.data(), 32);
    return out;
}

// the device id (AM:GetDeviceId) from the console's OTP (tools/decrypt_otp.py), 0 without it
uint32_t device_id() {
    static const uint32_t id = [] {
        const char *base = SDL_GetBasePath();
        const auto program = std::filesystem::u8path(base ? base : ".");
        auto folder = places::identity();
        std::ifstream ini(program / "userdata" / "settings.ini");
        for (std::string line; std::getline(ini, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.rfind("identity_dir=", 0) == 0 && line.size() > 13) folder = std::filesystem::u8path(line.substr(13));
        }
        std::ifstream f(folder / "otp.bin", std::ios::binary);
        uint32_t magic = 0, id = 0;
        f.read(reinterpret_cast<char *>(&magic), 4);
        f.read(reinterpret_cast<char *>(&id), 4);
        return f && magic == 0xDEADB00F ? id : 0u;
    }();
    return id;
}

// one console account, as act keeps it
struct Account {
    uint32_t version = 1;
    uint32_t persistent_id = 0x80000001;
    uint64_t transferable_id_base = 0;
    char account_id[17] = {};       // the NNID (username), empty: none linked
    uint32_t principal_id = 0;
    uint8_t password_hash[32] = {}; // one iteration (3dbrew, Password Hashing Algorithm)
    uint8_t password_cache[32] = {};
    uint8_t password_cache_enabled = 0;
    uint8_t committed = 1;
    uint8_t gender = 0;
    uint8_t mii_updated = 0;
    uint16_t birth_year = 0;
    uint8_t birth_month = 0, birth_day = 0;
    char country[3] = {};
    char nfs_password[17] = {};
    char mail[257] = {};
    char time_zone[65] = {};
    int64_t utc_offset = 0;
};

std::filesystem::path account_path() { return platform::state_dir() / "act" / "account.bin"; }

Account load_account() {
    Account a;
    std::ifstream f(account_path(), std::ios::binary);
    Account read;
    if (f.read(reinterpret_cast<char *>(&read), sizeof read) && read.version == 1) a = read;
    if (!a.transferable_id_base) a.transferable_id_base = (uint64_t(device_id()) << 32 | 0x1000) ^ platform::console_id() << 16;
    return a;
}

struct Buffer {
    uint32_t addr = 0, size = 0, descriptor = 0;
};

// the mapped buffers and handles a request passes
struct Passed {
    std::vector<Buffer> mapped;
    std::vector<uint32_t> handles;
    explicit Passed(const Request &req) {
        uint32_t at = 1 + req.normal_count();
        const uint32_t end = std::min<uint32_t>(at + (req.header() & 0x3F), 64);
        while (at < end) {
            const uint32_t d = req.in[at];
            if ((d & 0xF) == 2) at += 2;
            else if (d & 0x8) {
                if (at + 1 < 64) mapped.push_back({req.in[at + 1], d >> 4, d});
                at += 2;
            } else if ((d & 0xF) == 0) {
                const uint32_t count = (d >> 26) + 1;
                for (uint32_t i = 0; i < count && at + 1 + i < 64; i++)
                    if (!(d & 0x20)) handles.push_back(req.in[at + 1 + i]);
                at += 1 + count;
            } else at += 2;
        }
    }
};

// the password hash: SHA-256 of the PID, 02 65 43 46 and the password (once)
std::vector<uint8_t> password_hash(uint32_t pid, const std::string &password, bool big_endian) {
    std::string data(8, '\0');
    const uint32_t p = big_endian ? _byteswap_ulong(pid) : pid;
    std::memcpy(data.data(), &p, 4);
    data[4] = 0x02, data[5] = 0x65, data[6] = 0x43, data[7] = 0x46;
    data += password;
    return sha256(data.data(), data.size());
}

std::string hex(const std::vector<uint8_t> &b) {
    std::string out;
    char t[3];
    for (uint8_t v : b) std::snprintf(t, sizeof t, "%02x", v), out += t;
    return out;
}

std::string form_escape(const std::string &s) {
    std::string out;
    char t[4];
    for (unsigned char c : s)
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else std::snprintf(t, sizeof t, "%%%02X", c), out += t;
    return out;
}

constexpr uint32_t ERR_NOT_FOUND = 0xC8A12402;   // a block that isn't there
constexpr uint32_t ERR_NO_CONNECTION = 0xC8A12436; // a request to the server that couldn't be made

struct Act : Service {
    std::mutex lock, token_lock; // token_lock: one service token at a time
    Account account = load_account();
    uint32_t last_result = 0;
    int last_server_code = 0;
    std::vector<uint8_t> async_result; // GetAsyncResult
    std::string access_token;
    std::string independent_token; // of the last AcquireIndependentServiceToken
    std::set<uint16_t> logged;

    Act() : Service("act:u") {}

    void save() {
        std::error_code ec;
        std::filesystem::create_directories(account_path().parent_path(), ec);
        std::ofstream f(account_path(), std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(&account), sizeof account);
    }

    // a data block into `out`; false if there is no such block
    bool block(uint32_t id, std::vector<uint8_t> &out) {
        auto put = [&](const void *p, size_t n) { out.assign(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n); };
        auto u8 = [&](uint8_t v) { put(&v, 1); };
        auto u32 = [&](uint32_t v) { put(&v, 4); };
        const bool linked = account.account_id[0] != 0;
        switch (id) {
        case 0x01: u8(1); return true;               // number of accounts
        case 0x02: case 0x03: u8(1); return true;    // current and default slot
        case 0x04: { int64_t v = 0; put(&v, 8); return true; } // network time difference
        case 0x05: u32(account.persistent_id); return true;
        case 0x06: put(&account.transferable_id_base, 8); return true;
        case 0x07: { uint8_t mii[0x60] = {}; own_mii(mii); put(mii, 0x60); return true; }
        case 0x08: case 0x15: put(account.account_id, 0x11); return true;
        case 0x09: put(account.mail, 0x101); return true;
        case 0x0A: { uint8_t b[4] = {uint8_t(account.birth_year), uint8_t(account.birth_year >> 8), account.birth_month, account.birth_day}; put(b, 4); return true; }
        case 0x0B: put(account.country, 3); return true;
        case 0x0C: case 0x26: u32(account.principal_id); return true;
        case 0x0E: u8(account.password_cache_enabled); return true;
        case 0x0F: out.clear(); return true;
        case 0x11: {
            std::vector<uint8_t> b(0xA0);
            std::memcpy(&b[0], &account.persistent_id, 4);
            std::memcpy(&b[8], &account.transferable_id_base, 8);
            own_mii(&b[0x10]);
            char16_t name[11];
            own_mii_name(name);
            std::memcpy(&b[0x70], name, 22);
            std::memcpy(&b[0x86], account.account_id, 0x11);
            uint8_t birth[4] = {uint8_t(account.birth_year), uint8_t(account.birth_year >> 8), account.birth_month, account.birth_day};
            std::memcpy(&b[0x98], birth, 4);
            std::memcpy(&b[0x9C], &account.principal_id, 4);
            out = b;
            return true;
        }
        case 0x12: case 0x23: u32(0); return true; // server types: production
        case 0x13: u8(account.gender); return true;
        case 0x14: u8(0); return true;
        case 0x16: u8(0); return true;
        case 0x17: case 0x2F: u32(0); return true;
        case 0x19: put(&account.utc_offset, 8); return true;
        case 0x1A: u8(account.committed); return true;
        case 0x1B: { char16_t name[11]; own_mii_name(name); put(name, 22); return true; }
        case 0x1C: put(account.nfs_password, 0x11); return true;
        case 0x1D: u8(0); return true;
        case 0x1E: put(account.time_zone, 0x41); return true;
        case 0x1F: u8(account.mii_updated); return true;
        case 0x20: u8(linked); return true;
        case 0x22: u8(0); return true;
        case 0x24: u8(0); return true;
        case 0x25: out.assign(0x101, 0); return true;
        case 0x27: u32(0); return true; // access token: uninitialized
        case 0x28: case 0x29: out.assign(0x24, 0); return true;
        case 0x2A: {
            uint8_t in[8];
            const uint32_t id = device_id(), k = 0x547325A2; // A2257354 as bytes
            std::memcpy(in, &id, 4);
            std::memcpy(in + 4, &k, 4);
            const auto h = sha256(in, 8);
            put(h.data(), 8);
            return true;
        }
        case 0x2B: u8(0); return true;
        case 0x2C: { uint16_t v = 0; put(&v, 2); return true; }
        case 0x2D: case 0x2E: u8(0); return true;
        default: return false;
        }
    }

    // only the header: the words of act's commands can carry the NNID's password (AcquireAccountTokenEx,
    // UpdateAccountPassword, SetAccountPasswordInput, Bind*...), and the log is a plain file
    void log_request(const Request &req) {
        if (!logged.insert(req.id()).second) return;
        LOG("act: %#06x request %08x (not implemented)", req.id(), req.header());
    }

    void reply_block(Request &req, uint32_t id, uint32_t size) {
        const Passed passed(req);
        std::vector<uint8_t> data;
        const bool found = block(id, data);
        if (!found) LOG("act: block %#x is unknown", id);
        if (!passed.mapped.empty() && passed.mapped[0].addr) {
            const uint32_t n = std::min<uint32_t>({size, passed.mapped[0].size, uint32_t(data.size())});
            std::memset(mem::ptr(passed.mapped[0].addr), 0, std::min(size, passed.mapped[0].size));
            if (n) std::memcpy(mem::ptr(passed.mapped[0].addr), data.data(), n);
        }
        auto r = req.reply(1, 2, found ? kernel::RESULT_OK : ERR_NOT_FOUND);
        r.push(passed.mapped.empty() ? 0 : passed.mapped[0].descriptor);
        r.push(passed.mapped.empty() ? 0 : passed.mapped[0].addr);
    }

    // a server error as a result: its code in the description bits (GetErrorCode shows 022-5xxx)
    uint32_t server_error(const act_server::Response &r) {
        last_server_code = r.code() ? r.code() : r.status ? 2000 + r.status % 1000 : 2001;
        return 0xC8A12000 | uint32_t(last_server_code & 0xFFF);
    }

    std::vector<uint8_t> password_input; // the hash of SetAccountPasswordInput's

    // the account's token for a server of its own (the eShop's), without the kernel lock. The access token
    // it needs is asked for with the password's hash kept when the NNID was linked
    uint32_t service_token(const std::string &client) {
        independent_token.clear();
        if (!account.account_id[0] || !account.principal_id || !act_server::ready()) return server_error({});
        for (int attempt = 0; attempt < 2; attempt++) {
            if (access_token.empty()) {
                const auto token = act_server::request("POST", "oauth20/access_token/generate",
                                                       "grant_type=password&user_id=" + form_escape(account.account_id) + "&password=" +
                                                           hex({account.password_hash, account.password_hash + 32}) + "&password_type=hash",
                                                       "", true);
                if (token.status != 200) return server_error(token);
                access_token = act_server::tag(token.body, "token");
            }
            const auto given = act_server::request("GET", "provider/service_token/@me", "client_id=" + form_escape(client), "Bearer " + access_token, true);
            if (given.status == 200) {
                independent_token = act_server::tag(given.body, "token");
                return independent_token.empty() ? server_error({}) : kernel::RESULT_OK;
            }
            if (given.status != 401 || attempt) return server_error(given);
            access_token.clear(); // it expired: once more with a new one
        }
        return server_error({});
    }

    // InquireBindingToExistentServerAccount / BindToExistentServerAccount, without the kernel lock
    uint32_t existing_account(const std::string &user, const std::string &password, bool bind, const std::string &mail) {
        if (!act_server::ready()) return server_error({});
        auto ids = act_server::request("GET", "admin/mapped_ids", "input_type=user_id&output_type=pid&input=" + form_escape(user), "", false);
        if (ids.status != 200) return server_error(ids);
        const uint32_t pid = uint32_t(std::strtoul(act_server::tag(ids.body, "out_id").c_str(), nullptr, 10));
        if (!pid) {
            last_server_code = 106; // no such NNID: as a wrong ID or password
            return 0xC8A12000 | 106;
        }
        act_server::Response owner;
        std::vector<uint8_t> hash;
        for (bool big : {false, true}) {
            hash = password_hash(pid, password, big);
            const std::string credentials = user + " " + hex(hash);
            owner = act_server::request("GET", "people/@me/devices/owner", "",
                                        "HashedBasic " + act_server::base64({credentials.begin(), credentials.end()}), true,
                                        // as act does: the account's email, not a PIN
                                        "X-Nintendo-EMAIL: " + mail + "\r\nX-Nintendo-Local-Pin-Flag: N\r\n");
            if (owner.code() != 106) break;
        }
        // the NNID already belongs to this console (the same device and serial: it was made on it), so
        // it can't be linked to it as a new one (0115, association limit): sign in to it instead. The
        // access token is only given to a device the account is associated with, and with its password
        const std::string token_form = "grant_type=password&user_id=" + form_escape(user) + "&password=" + hex(hash) + "&password_type=hash";
        act_server::Response token, profile;
        const act_server::Response *details = &owner;
        if (owner.code() == 115) {
            LOG("act: the NNID is already this console's: signing in to it");
            token = act_server::request("POST", "oauth20/access_token/generate", token_form, "", true);
            if (token.code() == 110) { // "Unlinked device": what the server knows of this one (logged)
                const auto status = act_server::request("GET", "devices/@current/status", "", "", true);
                LOG("act: this device's status: %s", status.body.c_str());
            }
            if (token.status != 200) return server_error(token);
            access_token = act_server::tag(token.body, "token");
            profile = act_server::request("GET", "people/@me/profile", "", "Bearer " + access_token, false);
            if (profile.status != 200) return server_error(profile);
            details = &profile;
        } else if (owner.status != 200) {
            return server_error(owner);
        }
        // InquireBindingToExistentServerAccountData (0x178)
        async_result.assign(0x178, 0);
        const auto mii = act_server::unbase64(act_server::tag(act_server::tag(details->body, "mii"), "data"));
        if (mii.size() >= 0x60) async_result[0] = 1, std::memcpy(&async_result[4], mii.data(), 0x60);
        std::memcpy(&async_result[0x64], &pid, 4);
        const std::string birth = act_server::tag(details->body, "birth_date"); // YYYY-MM-DD
        if (birth.size() >= 10) {
            const uint16_t y = uint16_t(std::atoi(birth.c_str()));
            std::memcpy(&async_result[0x174], &y, 2);
            async_result[0x176] = uint8_t(std::atoi(birth.c_str() + 5));
            async_result[0x177] = uint8_t(std::atoi(birth.c_str() + 8));
        }
        if (!bind) return kernel::RESULT_OK;
        if (profile.status != 200) {
            token = act_server::request("POST", "oauth20/access_token/generate", token_form, "", true);
            if (token.status != 200) return server_error(token);
            access_token = act_server::tag(token.body, "token");
            profile = act_server::request("GET", "people/@me/profile", "", "Bearer " + access_token, false);
            if (profile.status != 200) return server_error(profile);
        }
        std::snprintf(account.account_id, sizeof account.account_id, "%s", act_server::tag(profile.body, "user_id").c_str());
        account.principal_id = pid;
        std::memcpy(account.password_hash, hash.data(), 32);
        const auto cache = sha256(hash.data(), 32);
        std::memcpy(account.password_cache, cache.data(), 32);
        std::snprintf(account.country, sizeof account.country, "%s", act_server::tag(profile.body, "country").c_str());
        std::snprintf(account.mail, sizeof account.mail, "%s", act_server::tag(act_server::tag(profile.body, "email"), "address").c_str());
        std::snprintf(account.time_zone, sizeof account.time_zone, "%s", act_server::tag(profile.body, "tz_name").c_str());
        account.gender = act_server::tag(profile.body, "gender") == "F" ? 0 : 1;
        const std::string b = act_server::tag(profile.body, "birth_date");
        if (b.size() >= 10)
            account.birth_year = uint16_t(std::atoi(b.c_str())), account.birth_month = uint8_t(std::atoi(b.c_str() + 5)),
            account.birth_day = uint8_t(std::atoi(b.c_str() + 8));
        save();
        LOG("act: the NNID is linked to this console (pid %u)", pid);
        return kernel::RESULT_OK;
    }

    void handle(Request &req) override {
        std::unique_lock<std::mutex> g(lock);
        switch (req.id()) {
        case 0x0001: // Initialize(sdk version, shared memory size, process id, handle)
            req.reply(1, 0);
            break;
        case 0x0002: { // GetErrorCode(result) -> error code (shown as 022-xxxx)
            auto r = req.reply(2, 0);
            const uint32_t result = req.arg(0);
            r.push(!result ? 0 : (result & 0xFFFFF000) == 0xC8A12000 ? 225000 + (result & 0xFFF) % 1000 : 222001);
            break;
        }
        case 0x0007: { // GetAsyncResult(size, ?; buffer) -> the data of the last request
            const Passed passed(req);
            uint32_t n = 0;
            if (!passed.mapped.empty() && passed.mapped[0].addr) {
                n = std::min<uint32_t>({req.arg(0), passed.mapped[0].size, uint32_t(async_result.size())});
                if (n) std::memcpy(mem::ptr(passed.mapped[0].addr), async_result.data(), n);
            }
            auto r = req.reply(2, 2);
            r.push(n);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].descriptor);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].addr);
            break;
        }
        case 0x041A: { // AcquireAccountTokenEx(slot, password of 17 bytes, saved; event): signing in.
                       // With `saved` the password comes empty: the one act keeps is the one to use
            char password[18] = {};
            std::memcpy(password, &req.in[2], 17);
            const bool saved = req.in[7] & 0xFF;
            const Passed passed(req);
            const std::string user = account.account_id;
            const uint32_t pid = account.principal_id;
            req.lock->unlock();
            uint32_t result = 0xC8A12000 | 106;
            if (!user.empty() && pid && act_server::ready()) {
                const std::vector<uint8_t> kept(account.password_hash, account.password_hash + 32);
                auto hash = saved ? password_input.empty() ? kept : password_input : password_hash(pid, password, false);
                if (!saved && hash != kept && password_hash(pid, password, true) == kept) hash = kept;
                LOG("act: signing in with %s", saved          ? "the saved password"
                                               : !password[0] ? "an empty password"
                                               : hash == kept ? "a typed password, the same as when the NNID was linked"
                                                              : "a typed password, different from the one the NNID was linked with");
                const auto token = act_server::request(
                    "POST", "oauth20/access_token/generate",
                    "grant_type=password&user_id=" + form_escape(user) + "&password=" + hex(hash) + "&password_type=hash", "", true);
                if (token.status == 200) {
                    access_token = act_server::tag(token.body, "token");
                    result = kernel::RESULT_OK;
                    if (hash != kept) { // changed since: the server has just accepted this one
                        std::memcpy(account.password_hash, hash.data(), 32);
                        const auto cache = sha256(hash.data(), 32);
                        std::memcpy(account.password_cache, cache.data(), 32);
                        save();
                    }
                } else {
                    result = server_error(token);
                }
            }
            std::memset(password, 0, sizeof password);
            req.lock->lock();
            last_result = result;
            LOG("act: AcquireAccountTokenEx (signing in): %08x", result);
            for (uint32_t h : passed.handles)
                if (auto e = kernel::get<kernel::Event>(h)) e->signal();
            req.reply(1, 0);
            break;
        }
        case 0x0408: // EnableAccountPasswordCache(slot, on): "remember the password"
            account.password_cache_enabled = req.arg(1) & 0xFF ? 1 : 0;
            save();
            req.reply(1, 0);
            break;
        case 0x0420: { // SetAccountPasswordInput(slot, password of 17 bytes): for a sign-in with `saved`
            char password[18] = {};
            std::memcpy(password, &req.in[2], 17);
            password_input = password_hash(account.principal_id, password, false);
            std::memset(password, 0, sizeof password);
            req.reply(1, 0);
            break;
        }
        case 0x0014: { // AcquireIndependentServiceToken(slot, client id of 33 bytes, cache time, 2 flags, ?; event)
            char client[34] = {};
            std::memcpy(client, &req.in[2], 33);
            const Passed passed(req);
            // the other threads may ask act for something meanwhile: its lock is free too
            g.unlock();
            const uint32_t result = wait_outside(req, [&] {
                std::lock_guard<std::mutex> one(token_lock);
                return service_token(client);
            });
            g.lock();
            last_result = result;
            LOG("act: AcquireIndependentServiceToken: %08x", result);
            for (uint32_t h : passed.handles)
                if (auto e = kernel::get<kernel::Event>(h)) e->signal();
            req.reply(1, 0);
            break;
        }
        case 0x0015: { // GetIndependentServiceToken(; buffer of 0x201 bytes) -> the one just acquired
            const Passed passed(req);
            if (!passed.mapped.empty() && passed.mapped[0].addr && passed.mapped[0].size) {
                const Buffer &b = passed.mapped[0];
                std::memset(mem::ptr(b.addr), 0, b.size);
                std::memcpy(mem::ptr(b.addr), independent_token.data(), std::min<size_t>(independent_token.size(), b.size - 1));
            }
            auto r = req.reply(1, 2, independent_token.empty() ? ERR_NOT_FOUND : kernel::RESULT_OK);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].descriptor);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].addr);
            break;
        }
        case 0x0416:   // BindToExistentServerAccount(slot, NNID, password; event, buffer)
        case 0x0417: { // InquireBindingToExistentServerAccount (the same)
            char user[18] = {}, password[18] = {};
            std::memcpy(user, &req.in[2], 17);
            std::memcpy(password, &req.in[7], 17);
            const Passed passed(req);
            // the account's email address comes in the buffer (0x101 bytes, read only)
            std::string mail;
            if (!passed.mapped.empty() && passed.mapped[0].addr) {
                const char *m = reinterpret_cast<const char *>(mem::ptr(passed.mapped[0].addr));
                mail.assign(m, strnlen(m, std::min<uint32_t>(passed.mapped[0].size, 0x100)));
            }
            async_result.clear();
            req.lock->unlock();
            const uint32_t result = existing_account(user, password, req.id() == 0x0416, mail);
            req.lock->lock();
            last_result = result;
            LOG("act: %s for \"%s\" (email given: %s): %08x", req.id() == 0x0416 ? "BindToExistentServerAccount" : "InquireBindingToExistentServerAccount",
                user, mail.empty() ? "no" : "yes", result);
            for (uint32_t h : passed.handles)
                if (auto e = kernel::get<kernel::Event>(h)) e->signal();
            auto r = req.reply(1, 2);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].descriptor);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].addr);
            break;
        }
        // the parental controls' email address (System Settings). It never goes to the log
        case 0x001D:   // InquireMailAddressAvailability(; event, address of 0x101 bytes)
        case 0x0426:   // SendConfirmationMailForPin(slot; event, address): the one that confirms it
        case 0x0427: { // SendMasterKeyMailForPin(slot, master key; event, address): for a forgotten PIN
            const uint32_t id = req.id(), key = id == 0x0427 ? req.arg(1) : 0;
            const Passed passed(req);
            std::string mail;
            if (!passed.mapped.empty() && passed.mapped[0].addr) {
                const char *m = reinterpret_cast<const char *>(mem::ptr(passed.mapped[0].addr));
                mail.assign(m, strnlen(m, std::min<uint32_t>(passed.mapped[0].size, 0x100)));
            }
            g.unlock();
            const auto answer = wait_outside(req, [&] {
                if (mail.empty() || !act_server::ready()) return act_server::Response{};
                if (id == 0x001D) return act_server::request("POST", "support/validate/email", "email=" + form_escape(mail), "", false);
                char number[16];
                std::snprintf(number, sizeof number, "/%05u", key);
                return act_server::request("GET", id == 0x0426 ? "support/send_confirmation/pin/" + form_escape(mail)
                                                               : "support/send_forgotten/pin/" + form_escape(mail) + number, "", "", false);
            });
            g.lock();
            last_result = answer.status >= 200 && answer.status < 300 ? kernel::RESULT_OK : answer.status ? server_error(answer) : ERR_NO_CONNECTION;
            LOG("act: %s: %08x", id == 0x001D ? "InquireMailAddressAvailability" : id == 0x0426 ? "SendConfirmationMailForPin" : "SendMasterKeyMailForPin", last_result);
            for (uint32_t h : passed.handles)
                if (auto e = kernel::get<kernel::Event>(h)) e->signal();
            auto r = req.reply(1, 2);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].descriptor);
            r.push(passed.mapped.empty() ? 0 : passed.mapped[0].addr);
            break;
        }
        case 0x0003: // GetLastResponseResult
            req.reply(1, 0, last_result);
            break;
        case 0x0004: // Cancel
            req.reply(1, 0);
            break;
        case 0x0005: // GetCommonInfo(size, block; buffer)
            reply_block(req, req.arg(1), req.arg(0));
            break;
        case 0x0006: // GetAccountDataBlock(slot, size, block; buffer)
            reply_block(req, req.arg(2), req.arg(1));
            break;
        case 0x0010: // Save
            save();
            req.reply(1, 0);
            break;
        default: {
            log_request(req);
            // a request to the server (it passes an event): not yet; the program is told at once
            const Passed passed(req);
            bool event = false;
            for (uint32_t h : passed.handles)
                if (auto e = kernel::get<kernel::Event>(h)) e->signal(), event = true;
            if (event) last_result = ERR_NO_CONNECTION;
            auto r = req.reply(1, 0);
            (void)r;
        }
        }
    }
};

} // namespace

uint32_t console_device_id() { return device_id(); }

void register_act() { register_service({"act:u", "act:a"}, std::make_shared<Act>()); }

} // namespace hle
