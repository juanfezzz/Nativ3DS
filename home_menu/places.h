#pragma once
// Where things are around the program (<dist>, the folder of the executable). Installed (home_menu/installer) it
// has everything inside; while developing, the source tree is around it:
//   what builds programs    <dist>/kit              or <dist>/..
//   the user's console      <dist>/identity         or <dist>/../system_dumps/identity
//   the user's keys         <dist>/keys             or Azahar's and AzaharPlus' folders
#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace places {

inline std::filesystem::path dist() {
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), DWORD(self.size())));
    return std::filesystem::path(self).parent_path();
}
inline bool installed(const std::filesystem::path &dist) {
    std::error_code ec;
    return std::filesystem::exists(dist / "kit" / "kit.txt", ec);
}
inline std::filesystem::path source_tree(const std::filesystem::path &dist) { return installed(dist) ? dist / "kit" : dist.parent_path(); }
inline std::filesystem::path identity() {
    const std::filesystem::path d = dist();
    return installed(d) ? d / "identity" : d.parent_path() / "system_dumps" / "identity";
}
// where aes_keys.txt or seeddb.bin can be, the first ones first; `variable` names one by itself (tests)
inline std::vector<std::filesystem::path> keys(const char *name, const char *variable) {
    std::vector<std::filesystem::path> files;
    if (const char *p = std::getenv(variable); p && *p) files.push_back(std::filesystem::u8path(p));
    files.push_back(dist() / "keys" / name);
    if (const wchar_t *app = _wgetenv(L"APPDATA"))
        for (const char *emulator : {"AzaharPlus", "Azahar"}) files.push_back(std::filesystem::path(app) / emulator / "sysdata" / name);
    return files;
}

} // namespace places
