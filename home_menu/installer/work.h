#pragma once
// What the installer does behind its pages: its looks from the user's files, the installation itself (its own files, and
// then prepare_console.py), and the user's own console's identity if they want it. Nothing leaves the PC.
#include "console_files.h"
#include "handheld_files.h"
#include "identity.h"
#include "../app_id.h"
#include "payload.h"

#include <cstring>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;
using friend_files::Identity;

inline std::string utf8(const fs::path &p) { const auto s = p.u8string(); return {s.begin(), s.end()}; }

// Runs a program without a window and gives each line it says; everything it starts ends when the installer does.
inline int run(const std::wstring &command, const fs::path &folder, const std::function<void(const std::string &)> &line) {
    static const HANDLE job = [] {
        const HANDLE j = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(j, JobObjectExtendedLimitInformation, &limit, sizeof limit);
        return j;
    }();
    SECURITY_ATTRIBUTES inherited{sizeof inherited, nullptr, TRUE};
    HANDLE out, in, nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr);
    if (!CreatePipe(&out, &in, &inherited, 0)) return -1;
    SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW s{};
    s.cb = sizeof s, s.dwFlags = STARTF_USESTDHANDLES, s.hStdOutput = s.hStdError = in, s.hStdInput = nothing;
    PROCESS_INFORMATION p{};
    std::wstring c = command;
    const BOOL started = CreateProcessW(nullptr, c.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, folder.c_str(), &s, &p);
    CloseHandle(in), CloseHandle(nothing);
    if (!started) { CloseHandle(out); return -1; }
    AssignProcessToJobObject(job, p.hProcess), ResumeThread(p.hThread);
    std::string text;
    char piece[4096];
    for (DWORD n; ReadFile(out, piece, sizeof piece, &n, nullptr) && n;) {
        text.append(piece, n);
        for (size_t end; (end = text.find('\n')) != std::string::npos; text.erase(0, end + 1)) line(text.substr(0, end ? end - (text[end - 1] == '\r') : 0));
    }
    DWORD code = 1;
    WaitForSingleObject(p.hProcess, INFINITE), GetExitCodeProcess(p.hProcess, &code);
    CloseHandle(out), CloseHandle(p.hProcess), CloseHandle(p.hThread);
    return int(code);
}

// a .cia of the title 000400000f800100 (its TMD says so)
inline bool is_fbi(const fs::path &f) {
    std::ifstream in(f, std::ios::binary);
    uint32_t h[6] = {}; // header, type and version, certificates, ticket, TMD, meta
    if (f.empty() || !in.read(reinterpret_cast<char *>(h), sizeof h) || h[0] != 0x2020) return false;
    const auto round = [](uint64_t n) { return (n + 63) & ~uint64_t(63); };
    unsigned char id[8] = {};
    static const unsigned char want[8] = {0, 4, 0, 0, 0x0f, 0x80, 0x01, 0};
    in.seekg(std::streamoff(round(h[0]) + round(h[2]) + round(h[3]) + 0x140 + 0x4C));
    return in.read(reinterpret_cast<char *>(id), 8) && !memcmp(id, want, 8);
}

struct Installation {
    std::atomic<float> part{0};
    std::atomic<int> left{-1}, step{0}; // step: 0 its files, 1 the console's, 2 the menu, 3 the programs, 4 FBI
    std::atomic<int> state{0};          // 0 not started, 1 at it, 2 done, 3 failed
    std::string why;                    // of a failure: files, region, keys, space, build
    std::atomic<bool> stop{false};
    std::thread thread;

    void start(fs::path folder, ConsoleFiles files, Identity identity, HandheldFiles handheld, fs::path fbi, int language, bool shortcuts) {
        if (thread.joinable()) thread.join();
        part = 0, left = -1, step = 0, state = 1;
        thread = std::thread([=, this] {
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); // the PC doesn't go to sleep meanwhile
            why = work(folder, files, identity, handheld, fbi, language);
            if (why.empty() && shortcuts) link(folder, language);
            SetThreadExecutionState(ES_CONTINUOUS);
            state = why.empty() ? 2 : 3;
        });
    }

private:
    std::string work(const fs::path &folder, const ConsoleFiles &files, const Identity &identity, const HandheldFiles &handheld, const fs::path &fbi, int language) {
        std::error_code e;
        fs::create_directories(folder, e);
        if (!payload::unpack(folder, [](const std::string &) { return 1; }, [this](float f) { part = f * 0.04f; return !stop; }))
            return GetLastError() == ERROR_DISK_FULL ? "space" : "write";
        if (identity.any()) identity.copy_into(folder / "identity");
        handheld.copy_to(folder);
        const fs::path kit = folder / "kit", python = kit / "build/p/python/python.exe";
        if (!fbi.empty()) fs::copy_file(fbi, kit / "bin/FBI.cia", fs::copy_options::overwrite_existing, e);
        std::wstring c = L"\"" + python.wstring() + L"\" -u \"" + (kit / "home_menu/installer/prepare_console.py").wstring() + L"\" console --language " + std::to_wstring(language) +
                         L" --titles \"" + files.titles.wstring() + L"\"";
        if (const fs::path keys = files.keys(); !keys.empty()) c += L" --keys \"" + keys.wstring() + L"\" --seeds \"" + (keys.parent_path() / "seeddb.bin").wstring() + L"\"";
        std::ofstream log(folder / "install.log", std::ios::binary);
        std::string reason;
        const int code = run(c, kit, [&](const std::string &line) {
            log << line << "\n" << std::flush;
            int done, seconds;
            char what[32];
            if (line.starts_with("! ")) reason = line.substr(2);
            else if (std::sscanf(line.c_str(), "@ %d %d %31s", &done, &seconds, what) == 3) {
                const std::string w = what;
                part = 0.04f + 0.96f * float(done) / 1000, left = seconds;
                step = w == "files" ? 1 : w == "convert" ? 2 : w == "compile" ? 3 : 4;
            }
        });
        return !code ? "" : reason.empty() ? "build" : reason;
    }

    // On the desktop and in the Start menu, where the search of Windows finds them: the launcher, and the HOME Menu straight away
    static void link(const fs::path &folder, int language) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const std::pair<const wchar_t *, std::wstring> programs[] = {
            {L"Nativ3DS Launcher.exe", L"Nativ3DS Launcher"},
            {L"Nativ3DS.exe", language == 5 ? L"Nativ3DS Men\u00FA HOME" : language == 2 ? L"Nativ3DS Menu HOME" : L"Nativ3DS HOME Menu"}};
        for (const KNOWNFOLDERID &id : {FOLDERID_Desktop, FOLDERID_Programs}) {
            PWSTR where = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &where))) for (const auto &[program, name] : programs) {
                IShellLinkW *l = nullptr;
                IPersistFile *f = nullptr;
                if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l)))) continue;
                l->SetPath((folder / program).c_str()), l->SetWorkingDirectory(folder.c_str()), l->SetIconLocation((folder / program).c_str(), 0);
                app_id::of_shortcut(l, program == programs[0].first ? app_id::LAUNCHER : app_id::MENU);
                if (SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&f)))) f->Save((fs::path(where) / (name + L".lnk")).c_str(), TRUE), f->Release();
                l->Release();
            }
            CoTaskMemFree(where);
        }
        CoUninitialize();
    }
};

// The installer's own pictures and sounds, from the user's files, in a folder of its own that it deletes at its end.
struct Looks {
    fs::path folder;
    std::atomic<int> state{0}; // 1 ready, 2 it could not be
    std::string why;
    std::thread thread;

    void start(const ConsoleFiles &files) {
        std::error_code e;
        folder = fs::temp_directory_path(e) / ("Nativ3DS-" + std::to_string(GetCurrentProcessId()));
        thread = std::thread([=, this] {
            const auto early = [](const std::string &n) { return n.starts_with("kit/build/p/python/") || n.starts_with("kit/home_menu/") || n.starts_with("kit/tools/") ? 1 : -1; };
            if (!payload::unpack(folder, early, [](float) { return true; })) { state = 2; return; }
            std::wstring c = L"\"" + (folder / "kit/build/p/python/python.exe").wstring() + L"\" \"" + (folder / "kit/home_menu/installer/looks.py").wstring() + L"\" --titles \"" +
                             files.titles.wstring() + L"\" --out \"" + (folder / "looks").wstring() + L"\"";
            if (const fs::path keys = files.keys(); !keys.empty()) c += L" --keys \"" + keys.wstring() + L"\"";
            state = run(c, folder, [this](const std::string &l) { why = l; }) ? 2 : 1;
        });
    }
    ~Looks() {
        if (thread.joinable()) thread.join();
        std::error_code e;
        if (!folder.empty()) fs::remove_all(folder, e);
    }
};
