#pragma once
// What the launcher asks of Windows: starting the console and waiting for it, desktop shortcuts, installing what is
// dropped on the window, and giving the phone its app over the local network.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "library.h"
#include "../app_id.h"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>

#include <atomic>
#include <mutex>
#include <thread>

namespace pc {
namespace fs = std::filesystem;

// ---- the console ----

inline fs::path console() { return native_build::dist() / "Nativ3DS.exe"; }

inline HANDLE run(std::wstring command, DWORD flags = 0) {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, flags, nullptr, native_build::dist().c_str(), &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
inline DWORD own = 0; // the hidden one that the launcher has at work
// a console of this folder that is running, or nullptr: it starts itself again when it restarts
inline HANDLE console_running() {
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W p{};
    p.dwSize = sizeof p;
    HANDLE found = nullptr;
    for (BOOL more = Process32FirstW(all, &p); more && !found; more = Process32NextW(all, &p)) {
        if (_wcsicmp(p.szExeFile, L"Nativ3DS.exe") || p.th32ProcessID == own) continue;
        const HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.th32ProcessID);
        wchar_t path[2048];
        DWORD n = 2048;
        std::error_code ec;
        if (h && QueryFullProcessImageNameW(h, 0, path, &n) && fs::equivalent(path, console(), ec)) found = h;
        else if (h) CloseHandle(h);
    }
    CloseHandle(all);
    return found;
}
// a console of its own, hidden, with nothing of the user's but a copy: its account, its Miis and its settings
inline void seed(const fs::path &work) {
    const fs::path from = library::data();
    std::error_code ec;
    fs::remove_all(work, ec), fs::create_directories(work / "extdata" / "shared" / "f000000b", ec);
    const auto how = fs::copy_options::recursive | fs::copy_options::overwrite_existing;
    fs::copy(from / "extdata" / "shared" / "f000000b", work / "extdata" / "shared" / "f000000b", how, ec);
    fs::copy_file(from / "cfg_blocks.bin", work / "cfg_blocks.bin", ec);
    fs::copy(from / "sysdata", work / "sysdata", how, ec);
}
inline HANDLE hidden(const fs::path &work, const std::wstring &words, const std::vector<std::pair<std::wstring, std::wstring>> &more) {
    std::map<std::wstring, std::wstring> env;
    wchar_t *all = GetEnvironmentStringsW();
    for (const wchar_t *p = all; *p; p += std::wcslen(p) + 1)
        if (const wchar_t *e = std::wcschr(p + 1, L'=')) env[std::wstring(p, e)] = e + 1;
    FreeEnvironmentStringsW(all);
    for (const auto &[k, v] : std::initializer_list<std::pair<const wchar_t *, std::wstring>>{
             {L"HOME_HIDDEN", L"1"}, {L"HOME_DATA_DIR", work.wstring()}, {L"HOME_NO_DIALOG", L"1"}, {L"HOME_NO_SERVERS", L"1"}, {L"HOME_CAMERA", L"pattern"}, {L"HOME_NO_MICROPHONE", L"1"},
             {L"HOME_PHONE_NO_ADB", L"1"}, {L"HOME_FRIENDS_OFFLINE", L"1"}, {L"HOME_ROOM_SERVER", L"0"}}) env[k] = v;
    for (const auto &[k, v] : more) env[k] = v;
    std::wstring block, command = L"\"" + console().wstring() + L"\"" + words;
    for (const auto &[k, v] : env) block += k + L"=" + v, block += L'\0';
    block += L'\0';
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | BELOW_NORMAL_PRIORITY_CLASS, block.data(), native_build::dist().c_str(), &si, &pi)) return nullptr;
    static const HANDLE with = [] { // it ends with the launcher, however that one ends
        const HANDLE j = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION l{};
        l.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(j, JobObjectExtendedLimitInformation, &l, sizeof l);
        return j;
    }();
    AssignProcessToJobObject(with, pi.hProcess);
    CloseHandle(pi.hThread), own = pi.dwProcessId;
    return pi.hProcess;
}
// id 0: the HOME Menu
inline std::wstring words(uint64_t id, bool manual, const fs::path &splash) {
    std::wstring command = L"\"" + console().wstring() + L"\"";
    if (id) command += (manual ? L" --manual " : L" --launch ") + fs::path(native_build::hex(id)).wstring();
    if (const std::string games_ = library::kept("play_full", "1"); (id ? games_ : library::kept("menu_full", games_)) != "0") command += L" --fullscreen";
    if (!splash.empty()) command += L" --splash \"" + splash.wstring() + L"\"";
    return command;
}
// its first-time setup was never finished (cfg_blocks.bin: id, size, bytes), and System Settings is there to do it
inline bool to_set_up() {
    std::error_code ec;
    if (!fs::exists(native_build::dist() / "titles" / "0004001000021000.dll", ec)) return false;
    const auto b = library::bytes_of(library::data() / "cfg_blocks.bin");
    if (b.empty()) return !fs::exists(library::data() / "sysdata", ec);
    for (size_t at = 0; at + 8 <= b.size();) {
        uint32_t id, n;
        std::memcpy(&id, &b[at], 4), std::memcpy(&n, &b[at + 4], 4), at += 8;
        if (id == 0x00110000 && n >= 2 && at + 2 <= b.size()) return !(b[at] | b[at + 1]);
        if (n > b.size() - at) break;
        at += n;
    }
    return false;
}
// waits until the console has closed
inline bool follow(HANDLE h) {
    if (!h) return false;
    SetProcessWorkingSetSize(GetCurrentProcess(), SIZE_T(-1), SIZE_T(-1)); // nothing of ours is needed meanwhile
    while (h) {
        WaitForSingleObject(h, INFINITE);
        CloseHandle(h);
        h = nullptr;
        for (int i = 0; i < 5 && !h; i++) Sleep(100), h = console_running();
    }
    return true;
}

// ---- shortcuts ----

inline fs::path known_folder(const KNOWNFOLDERID &id) {
    PWSTR p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}
inline fs::path desktop() {
    const char *test = std::getenv("NATIV3DS_DESKTOP"); // tests never touch the real one
    return test && *test ? fs::u8path(test) : known_folder(FOLDERID_Desktop);
}
inline fs::path shortcut_of(const library::Game &g) {
    std::wstring name = fs::u8path(g.name).wstring();
    for (wchar_t &c : name)
        if (c < 32 || std::wcschr(L"<>:\"/\\|?*", c)) c = L' ';
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    return desktop() / ((name.empty() ? fs::path(native_build::hex(g.id)).wstring() : name) + L".lnk");
}
// the game's own icon, 48x48, and larger for the desktop
inline bool write_icon(const library::Game &g, const fs::path &file) {
    if (g.icon.size() != 48 * 48 * 4) return false;
    std::vector<uint8_t> out;
    auto put = [&](uint32_t v, int n) { for (int i = 0; i < n; i++) out.push_back(uint8_t(v >> 8 * i)); };
    const int sizes[] = {48, 144};
    put(0, 2), put(1, 2), put(2, 2);
    uint32_t at = 6 + 16 * 2;
    for (const int s : sizes) {
        const uint32_t bytes = uint32_t(40 + s * s * 4 + (s + 31) / 32 * 4 * s);
        put(uint32_t(s), 1), put(uint32_t(s), 1), put(0, 2), put(1, 2), put(32, 2), put(bytes, 4), put(at, 4);
        at += bytes;
    }
    for (const int s : sizes) {
        put(40, 4), put(uint32_t(s), 4), put(uint32_t(s * 2), 4), put(1, 2), put(32, 2);
        for (int i = 0; i < 6; i++) put(0, 4);
        for (int y = s - 1; y >= 0; y--)
            for (int x = 0; x < s; x++) {
                const uint8_t *p = &g.icon[size_t(y * 48 / s * 48 + x * 48 / s) * 4];
                put(p[2], 1), put(p[1], 1), put(p[0], 1), put(p[3], 1);
            }
        out.insert(out.end(), size_t((s + 31) / 32 * 4 * s), 0);
    }
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(out.data()), std::streamsize(out.size()));
    return bool(f.flush());
}
inline bool make_shortcut(const library::Game &g) {
    const fs::path icon = library::data() / "launcher-icons" / (native_build::hex(g.id) + ".ico");
    IShellLinkW *link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void **>(&link)))) return false;
    link->SetPath(console().c_str());
    link->SetArguments((L"--launch " + fs::path(native_build::hex(g.id)).wstring()).c_str());
    link->SetWorkingDirectory(native_build::dist().c_str());
    link->SetDescription(fs::u8path(g.name).c_str());
    if (write_icon(g, icon)) link->SetIconLocation(icon.c_str(), 0);
    app_id::of_shortcut(link, app_id::game(fs::path(native_build::hex(g.id)).wstring()));
    IPersistFile *file = nullptr;
    bool done = false;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void **>(&file)))) {
        done = SUCCEEDED(file->Save(shortcut_of(g).c_str(), TRUE));
        file->Release();
    }
    link->Release();
    return done;
}

// ---- what is dropped on the window ----

struct Installer {
    std::mutex lock;
    std::vector<fs::path> waiting;
    std::string now;                 // the file being installed
    std::vector<std::string> failed; // names, for the notice
    int done = 0;
    bool working = false;

    static bool takes(const fs::path &f) {
        const std::string e = lower(f);
        return e == ".cia" || e == ".nds" || e == ".dsi" || e == ".3dsx";
    }
    static std::string lower(const fs::path &f) {
        std::string e = native_build::utf8(f.extension());
        std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return e;
    }
    void add(const fs::path &f) {
        std::lock_guard lk(lock);
        waiting.push_back(f);
        if (!working) working = true, std::thread([this] { work(); }).detach();
    }

private:
    static bool copy_to(const fs::path &from, const fs::path &folder) { // never over another file
        std::error_code ec;
        fs::create_directories(folder, ec);
        fs::path to = folder / from.filename();
        if (fs::equivalent(from, to, ec)) return true;
        for (int i = 2; fs::exists(to, ec); i++) {
            if (fs::file_size(to, ec) == fs::file_size(from, ec)) return true; // it is there already
            to = folder / (from.stem().wstring() + L" (" + std::to_wstring(i) + L")" + from.extension().wstring());
        }
        const fs::path part = to.wstring() + L".part";
        if (!fs::copy_file(from, part, fs::copy_options::overwrite_existing, ec)) return fs::remove(part, ec), false;
        fs::rename(part, to, ec);
        return !ec;
    }
    static bool install(const fs::path &f) {
        const std::string e = lower(f);
        if (e == ".nds" || e == ".dsi") return copy_to(f, library::sd() / "roms" / "nds");
        if (e == ".3dsx") return copy_to(f, library::sd() / "3ds");
        const HANDLE h = run(L"\"" + (native_build::dist() / "InstallCia.exe").wstring() + L"\" \"" + f.wstring() + L"\"" +
                                 (native_build::own_nand() ? L" --dist \"" + native_build::nand().parent_path().wstring() + L"\"" : L""), CREATE_NO_WINDOW);
        if (!h) return false;
        WaitForSingleObject(h, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(h, &code), CloseHandle(h);
        return code == 0;
    }
    void work() {
        for (;;) {
            fs::path f;
            {
                std::lock_guard lk(lock);
                if (waiting.empty()) return now.clear(), void(working = false);
                f = waiting.front(), waiting.erase(waiting.begin()), now = native_build::utf8(f.filename());
            }
            const bool ok = install(f);
            std::lock_guard lk(lock);
            if (ok) done++;
            else failed.push_back(native_build::utf8(f.filename()));
        }
    }
};

// ---- the phone's app, over the local network: only while its page is open ----

class PhoneApp {
public:
    static constexpr uint16_t PORT = 24874; // 24873 is the console's (phone_screen.h)
    std::string address; // empty: no network, or no app to give

    void start() {
        if (on_) return;
        std::error_code ec;
        app_ = native_build::dist() / "PantallaTactil.apk";
        WSADATA w;
        if (!fs::exists(app_, ec) || WSAStartup(MAKEWORD(2, 2), &w)) return;
        // which of this PC's addresses the network sees: nothing is sent
        const SOCKET probe = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_port = htons(9), a.sin_addr.s_addr = inet_addr("192.0.2.1");
        int n = sizeof a;
        const bool online = !connect(probe, reinterpret_cast<sockaddr *>(&a), sizeof a) && !getsockname(probe, reinterpret_cast<sockaddr *>(&a), &n);
        closesocket(probe);
        listening_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in here{};
        here.sin_family = AF_INET, here.sin_port = htons(PORT);
        if (!online || bind(listening_, reinterpret_cast<sockaddr *>(&here), sizeof here) || listen(listening_, 4)) return closesocket(listening_), void(WSACleanup());
        address = "http://" + std::string(inet_ntoa(a.sin_addr)) + ":" + std::to_string(PORT) + "/";
        on_ = true;
        thread_ = std::thread([this] { serve(); });
    }
    void stop() {
        if (!on_.exchange(false)) return;
        closesocket(listening_);
        thread_.join();
        address.clear();
        WSACleanup();
    }
    ~PhoneApp() { stop(); }

private:
    std::atomic<bool> on_{false};
    SOCKET listening_ = INVALID_SOCKET;
    std::thread thread_;
    fs::path app_;

    void serve() { // whatever is asked for, the answer is the app
        while (on_) {
            const SOCKET s = accept(listening_, nullptr, nullptr);
            if (s == INVALID_SOCKET) return;
            const DWORD most = 5000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&most), sizeof most);
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&most), sizeof most);
            char asked[2048];
            const int n = recv(s, asked, sizeof asked, 0);
            if (n > 4) {
                const bool app = !std::memcmp(asked, "GET / ", 6) || !std::memcmp(asked, "HEAD / ", 7);
                const auto body = app ? library::bytes_of(app_) : std::vector<uint8_t>{};
                const std::string head = app ? "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.android.package-archive\r\nContent-Disposition: attachment; filename=\"Nativ3DS.apk\"\r\nContent-Length: " +
                                                   std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n"
                                             : "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send(s, head.data(), int(head.size()), 0);
                for (size_t at = 0; asked[0] == 'G' && at < body.size();) {
                    const int sent = send(s, reinterpret_cast<const char *>(&body[at]), int(std::min<size_t>(body.size() - at, 65536)), 0);
                    if (sent <= 0) break;
                    at += size_t(sent);
                }
                shutdown(s, SD_SEND);
            }
            closesocket(s);
        }
    }
};

} // namespace pc
