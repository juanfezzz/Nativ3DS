#pragma once
// The user's 3DS friends, and the name of the console. The friends come from Nintendo's own server through HomeFriends.dll, the
// client the console uses, with the user's own console's files: a process of its own ("--friends"), stopped before the console
// opens, because an account is in one place at a time. It writes what it sees to <data>/cache/friends.txt.
#include "../friends_api.h"
#include "info.h"

namespace people {
namespace fs = std::filesystem;

struct Friend { uint32_t pid = 0; bool online = false; uint64_t playing = 0, favourite = 0, code = 0; std::string name, comment; std::vector<uint8_t> mii; };
struct Seen { int state = 0; uint32_t error = 0; uint64_t code = 0; std::vector<Friend> all; }; // state: 0 offline, 1 on its way, 2 online, 3 failed

inline fs::path file() { return info::cache() / "friends.txt"; }
inline std::string code_text(uint64_t c) { char s[20]; std::snprintf(s, sizeof s, "%04d-%04d-%04d", int(c / 100000000 % 10000), int(c / 10000 % 10000), int(c % 10000)); return s; }
inline std::string bytes_text(const uint8_t *p, size_t n) { std::string s; char h[3]; for (size_t i = 0; i < n; i++) std::snprintf(h, 3, "%02x", p[i]), s += h; return s; }

// ---- the process of its own ----

inline int helper(DWORD parent) {
    const HANDLE launcher = OpenProcess(SYNCHRONIZE, FALSE, parent);
    const HMODULE dll = LoadLibraryW((native_build::dist() / "HomeFriends.dll").c_str());
    const auto get = dll ? reinterpret_cast<const HomeFriendsApi *(*)()>(GetProcAddress(dll, "home_friends_api")) : nullptr;
    const HomeFriendsApi *a = get ? get() : nullptr;
    if (!launcher || !a || a->version != HOME_FRIENDS_VERSION) return 1;
    HomeFriendsIdentity id{};
    const std::string l = library::line_of(native_build::dist() / "userdata" / "settings.ini", "language");
    id.language = uint8_t(l.empty() ? 1 : std::atoi(l.c_str())), id.region = 1, id.country = 49; // as the console says it (hle/cfg.cpp)
    if (const auto b = library::bytes_of(library::data() / "extdata" / "shared" / "f000000b" / "CFL_DB.dat"); b.size() > 0x70 && b[8] == 3) {
        std::memcpy(id.mii, &b[8], 0x5C), id.has_mii = 1;
        uint16_t c = 0;
        for (int i = 0; i < 0x5E; i++) {
            c = uint16_t(c ^ id.mii[i] << 8);
            for (int k = 0; k < 8; k++) c = uint16_t(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1);
        }
        id.mii[0x5E] = uint8_t(c >> 8), id.mii[0x5F] = uint8_t(c), std::memcpy(id.name, &id.mii[0x1A], 20);
    }
    a->start(&id);
    std::string before;
    std::vector<HomeFriendsEntry> all(128);
    std::error_code ec;
    fs::create_directories(info::cache(), ec);
    do {
        const int state = a->state();
        const uint32_t n = std::min<uint32_t>(a->list(all.data(), uint32_t(all.size())), uint32_t(all.size())), pid = a->pid();
        std::ostringstream o;
        o << state << '\t' << a->last_error() << '\t' << (pid ? a->friend_code(pid) : 0) << '\n';
        for (uint32_t i = 0; i < n; i++) {
            const HomeFriendsEntry &e = all[i];
            if (e.relationship == 2) continue; // no such account
            o << e.pid << '\t' << int(e.online) << '\t' << native_build::hex(e.playing) << '\t' << native_build::hex(e.favorite) << '\t' << a->friend_code(e.pid) << '\t'
              << info::escaped(std::string(e.name, strnlen(e.name, 64))) << '\t' << info::escaped(std::string(e.comment, strnlen(e.comment, 64))) << '\t' << bytes_text(e.mii, std::min<uint32_t>(e.mii_size, 0x5C)) << '\n';
        }
        if (o.str() != before && (state >= 2 || before.empty())) { // the last list stays while it connects
            before = o.str();
            const fs::path fresh = file().wstring() + L".new";
            if (state == 2) std::ofstream(fresh, std::ios::binary) << before;
            else { // what was seen last, with the state of now
                std::ifstream f(file(), std::ios::binary);
                std::string line, rest;
                for (bool first = true; std::getline(f, line); first = false) if (!first) rest += line + "\n";
                std::ofstream(fresh, std::ios::binary) << before.substr(0, before.find('\n') + 1) << rest;
            }
            MoveFileExW(fresh.c_str(), file().c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    } while (WaitForSingleObject(launcher, 700) == WAIT_TIMEOUT);
    return 0;
}

// ---- the launcher's side ----

class Friends {
public:
    Seen seen;
    bool ever = false; // a list was read
    bool running() const { return process_ != nullptr; }
    static bool possible() { // the console's files are here, and it may go online
        std::error_code ec;
        if (std::getenv("NATIV3DS_FRIENDS")) return true; // tests: a list written by hand
        const auto settings = native_build::dist() / "userdata" / "settings.ini";
        const std::string own = library::line_of(settings, "identity_dir");
        const fs::path from = own.empty() ? places::identity() : fs::u8path(own);
        return library::line_of(settings, "friends_online") != "0" && fs::exists(from / "LocalFriendCodeSeed_B", ec) && fs::exists(from / "ctr-common-1-key.der", ec) && fs::exists(native_build::dist() / "HomeFriends.dll", ec);
    }
    void start(bool asked) {
        if (process_ || std::getenv("NATIV3DS_FRIENDS") || std::getenv("NATIV3DS_LAUNCHER_TEST") || !possible()) return;
        const uint64_t now = SDL_GetTicks();
        if (tried_ && now - tried_ < (asked ? 60000u : 300000u)) return; // the server cuts off who comes too often
        if (const HANDLE h = pc::console_running()) { CloseHandle(h); return; }
        wchar_t me[2048];
        GetModuleFileNameW(nullptr, me, 2048);
        tried_ = now, process_ = pc::run(L"\"" + std::wstring(me) + L"\" --friends " + std::to_wstring(GetCurrentProcessId()), CREATE_NO_WINDOW);
    }
    void stop() {
        if (!process_) return;
        TerminateProcess(process_, 0), WaitForSingleObject(process_, 2000), CloseHandle(process_), process_ = nullptr;
    }
    // true when something is new; who came: those that have just connected
    bool look(std::vector<std::string> &came) {
        if (process_ && WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) CloseHandle(process_), process_ = nullptr;
        std::error_code ec;
        const char *test = std::getenv("NATIV3DS_FRIENDS");
        const fs::path f = test ? fs::u8path(test) : file();
        const auto t = fs::last_write_time(f, ec);
        const bool live = test || process_;
        if (ec || (t == time_ && live == live_)) return false;
        time_ = t, live_ = live;
        std::ifstream in(f);
        std::string line;
        if (!std::getline(in, line)) return false;
        Seen s;
        if (const auto c = info::cells(line); c.size() >= 3) s.state = std::atoi(c[0].c_str()), s.error = uint32_t(std::strtoul(c[1].c_str(), nullptr, 10)), s.code = std::strtoull(c[2].c_str(), nullptr, 10);
        while (std::getline(in, line)) {
            const auto c = info::cells(line);
            if (c.size() < 8) continue;
            Friend x;
            x.pid = uint32_t(std::strtoul(c[0].c_str(), nullptr, 10)), x.online = live && s.state == 2 && c[1] == "1";
            if (x.online) x.playing = std::strtoull(c[2].c_str(), nullptr, 16);
            x.favourite = std::strtoull(c[3].c_str(), nullptr, 16), x.code = std::strtoull(c[4].c_str(), nullptr, 10), x.name = c[5], x.comment = c[6];
            for (size_t i = 0; i + 1 < c[7].size(); i += 2) x.mii.push_back(uint8_t(std::strtoul(c[7].substr(i, 2).c_str(), nullptr, 16)));
            s.all.push_back(std::move(x));
        }
        if (!live) s.state = s.state == 3 ? 3 : 0;
        std::stable_sort(s.all.begin(), s.all.end(), [](const Friend &a, const Friend &b) { return std::pair(!a.online, !a.playing) < std::pair(!b.online, !b.playing); });
        if (ever && seen.state == 2 && s.state == 2)
            for (const Friend &x : s.all) if (x.online) for (const Friend &y : seen.all) if (y.pid == x.pid && !y.online) came.push_back(x.name);
        if (!s.code) s.code = seen.code;
        seen = std::move(s), ever = true;
        return true;
    }
    int online() const { return int(std::count_if(seen.all.begin(), seen.all.end(), [](const Friend &f) { return f.online; })); }

private:
    HANDLE process_ = nullptr;
    uint64_t tried_ = 0;
    fs::file_time_type time_{};
    bool live_ = false;
};

// ---- the console's name: the block System Settings writes (cfg_blocks.bin: id, size, bytes) ----

inline fs::path blocks() { return library::data() / "cfg_blocks.bin"; }
inline std::vector<std::pair<uint32_t, std::vector<uint8_t>>> read_blocks() {
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> r;
    std::ifstream f(blocks(), std::ios::binary);
    for (uint32_t head[2]; f.read(reinterpret_cast<char *>(head), 8) && head[1] <= 0x10000;) {
        std::vector<uint8_t> b(head[1]);
        if (!f.read(reinterpret_cast<char *>(b.data()), std::streamsize(b.size()))) break;
        r.push_back({head[0], std::move(b)});
    }
    return r;
}
inline std::string console_name() {
    for (const auto &[id, b] : read_blocks())
        if (id == 0x000A0000 && b.size() >= 20) {
            uint16_t t[10];
            std::memcpy(t, b.data(), 20);
            const std::string s = title_identity::utf8_of(t, 10);
            return s == "Player" ? "" : s;
        }
    return "";
}
inline bool set_console_name(const std::string &name) { // ten letters; not while the console runs, nor before its first setup
    if (const HANDLE h = pc::console_running()) return CloseHandle(h), false;
    auto all = read_blocks();
    const std::wstring w = fs::u8path(name).wstring();
    if (all.empty() || w.empty()) return false;
    auto i = std::find_if(all.begin(), all.end(), [](const auto &b) { return b.first == 0x000A0000; });
    if (i == all.end()) all.push_back({0x000A0000, {}}), i = all.end() - 1;
    i->second.resize(0x1C);
    std::fill_n(i->second.begin(), 20, uint8_t(0));
    std::memcpy(i->second.data(), w.data(), std::min<size_t>(w.size(), 10) * 2);
    const fs::path fresh = blocks().wstring() + L".new";
    {
        std::ofstream f(fresh, std::ios::binary | std::ios::trunc);
        for (const auto &[id, b] : all) {
            const uint32_t head[2] = {id, uint32_t(b.size())};
            f.write(reinterpret_cast<const char *>(head), 8).write(reinterpret_cast<const char *>(b.data()), std::streamsize(b.size()));
        }
        if (!f.flush()) return false;
    }
    return MoveFileExW(fresh.c_str(), blocks().c_str(), MOVEFILE_REPLACE_EXISTING);
}

} // namespace people
