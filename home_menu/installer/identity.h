#pragma once
// The files of the user's own console (its friend code, its number, its certificate), for the installer and the launcher.
#include <windows.h>

#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <string>

namespace friend_files {
namespace fs = std::filesystem;

// The files that make a console that one and no other. Only what is asked for is copied, into the installation.
struct Identity {
    fs::path seed, serial, certificate, otp, mac;
    bool any() const { return !seed.empty() || !serial.empty() || !certificate.empty() || !otp.empty(); }

    void look_in(const fs::path &folder) {
        std::error_code e;
        int seen = 0;
        for (fs::recursive_directory_iterator i(folder, fs::directory_options::skip_permission_denied, e), end; !e && i != end && ++seen < 50000; i.increment(e)) {
            std::wstring name = i->path().filename().wstring();
            for (wchar_t &c : name) c = wchar_t(towlower(c));
            if (i->is_directory(e)) {
                if (i.depth() > 5 || name == L"title" || name == L"sdmc" || name == L"nintendo 3ds" || name == L"node_modules" || name.starts_with(L"before-") || name[0] == L'$') i.disable_recursion_pending();
                continue;
            }
            const auto size = i->file_size(e);
            const auto take = [&](fs::path &to, bool fits) { if (to.empty() && fits) to = i->path(); };
            if (name == L"localfriendcodeseed_b" || name == L"localfriendcodeseed_a") take(seed, size >= 0x110);
            if (name == L"secureinfo_a" || name == L"secureinfo_b") take(serial, size == 0x111);
            if (name == L"ctcert.bin") take(certificate, size >= 0x180);
            if (name == L"otp.bin" || name == L"otp.mem") take(otp, size >= 0x100);
            if (name == L"mac.txt") take(mac, size >= 12 && size < 64);
        }
    }
    // what was there with the same name is kept, in before-<date>; false if one of them could not be copied
    bool copy_into(const fs::path &to) const {
        std::error_code e;
        fs::create_directories(to, e);
        wchar_t day[32];
        SYSTEMTIME t;
        GetLocalTime(&t);
        swprintf(day, 32, L"before-%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        bool all = true;
        const auto aside = [&](const char *name) {
            if (!fs::exists(to / name, e)) return;
            fs::create_directories(to / day, e), fs::rename(to / name, to / day / name, e);
            all = all && !e;
        };
        const auto copy = [&](const fs::path &from, const char *name) {
            if (from.empty() || fs::equivalent(from, to / name, e)) return;
            const fs::path part = (to / name).wstring() + L".part"; // first the new one, whole: only then the old one leaves
            if (!fs::copy_file(from, part, fs::copy_options::overwrite_existing, e)) { all = false; return; }
            aside(name);
            fs::rename(part, to / name, e), all = all && !e;
        };
        if (!otp.empty() && !fs::equivalent(otp, to / "otp.mem", e) && !fs::equivalent(otp, to / "otp.bin", e)) {
            aside("otp.bin");
            if (certificate.empty()) aside("ctcert.bin"); // they are made of it
        }
        copy(seed, "LocalFriendCodeSeed_B"), copy(serial, "SecureInfo_A"), copy(certificate, "ctcert.bin");
        copy(otp, "otp.mem"); // otp.bin is made of it, encrypted or not
        copy(mac, "mac.txt");
        return all;
    }
};

} // namespace friend_files
