// InstallCia.exe <file.cia | title .app | .cxi> [more ...] [--dist DIR]: installs titles in the HOME Menu's
// NAND (<dist>/nand/title), decrypted with the user's aes_keys.txt (home_menu/cia_installer.h). The same
// as tools/install_cia.py, without Python: it comes with the program. Without --dist, the folder of
// this program.
#include "cia_installer.h"

#include <cstdio>
#include <vector>

int wmain(int argc, wchar_t **argv) {
    namespace fs = std::filesystem;
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    fs::path dist = fs::path(self).parent_path();
    std::vector<fs::path> files;
    for (int i = 1; i < argc; i++) {
        if (std::wstring(argv[i]) == L"--dist" && i + 1 < argc) dist = argv[++i];
        else files.push_back(argv[i]);
    }
    if (files.empty()) {
        std::fprintf(stderr, "InstallCia <file.cia> [more ...] [--dist DIR]\n");
        return 2;
    }
    int failures = 0;
    for (const fs::path &f : files) {
        const cia_installer::Result r = cia_installer::install(f, dist);
        std::printf("%s\n", r.message.c_str());
        if (!r.ok) failures++;
    }
    return failures ? 1 : 0;
}
