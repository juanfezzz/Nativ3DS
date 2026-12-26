// The window's log in a file too: <data>/log.txt (earlier runs are kept in <data>/logs/, the last 20,
// named by the time they ended).
// Everything the host and the modules write to stdout/stderr goes through a pipe; a thread copies it
// to the console (if there is one: the program is a window's, it opens none) and to the file. Modules loaded later take the pipe as their
// stderr, because their C runtime starts from the process's standard handles. A run whose stderr is
// already redirected (the tests: a file or a pipe) is left alone.
#pragma once

#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <filesystem>
#include <vector>
#include <algorithm>
#include <thread>

namespace log_file {

inline void start(const std::filesystem::path &directory) {
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err && err != INVALID_HANDLE_VALUE && GetFileType(err) != FILE_TYPE_CHAR) return;
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const std::filesystem::path path = directory / "log.txt";
    // earlier logs go to logs/log-<when it was last written>.txt; the oldest beyond 20 go
    const std::filesystem::path logs = directory / "logs";
    const auto keep = [&](const std::filesystem::path &file) {
        if (!std::filesystem::exists(file, ec)) return;
        std::filesystem::create_directories(logs, ec);
        WIN32_FILE_ATTRIBUTE_DATA data{};
        SYSTEMTIME utc{}, local{};
        char name[64] = "log-unknown.txt";
        if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data) && FileTimeToSystemTime(&data.ftLastWriteTime, &utc) &&
            SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
            std::snprintf(name, sizeof name, "log-%04u%02u%02u-%02u%02u%02u.txt", local.wYear, local.wMonth, local.wDay,
                          local.wHour, local.wMinute, local.wSecond);
        std::filesystem::rename(file, logs / name, ec);
    };
    keep(directory / "log.old.txt"); // the name earlier versions used
    keep(path);
    std::vector<std::filesystem::path> old;
    for (const auto &e : std::filesystem::directory_iterator(logs, ec))
        if (e.path().filename().string().rfind("log-", 0) == 0) old.push_back(e.path());
    std::sort(old.begin(), old.end());
    for (size_t i = 0; i + 20 < old.size(); i++) std::filesystem::remove(old[i], ec);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    // a copy of the console's handle: the one of fd 2 is closed when fd 2 is pointed at the pipe
    HANDLE console = nullptr;
    if (err && err != INVALID_HANDLE_VALUE)
        DuplicateHandle(GetCurrentProcess(), err, GetCurrentProcess(), &console, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, nullptr, 1 << 16)) {
        CloseHandle(file);
        return;
    }
    std::fflush(stdout);
    std::fflush(stderr);
    if (_fileno(stderr) < 0) std::freopen("NUL", "w", stderr); // without a console they are nowhere: they need a place to be pointed from
    if (_fileno(stdout) < 0) std::freopen("NUL", "w", stdout);
    SetStdHandle(STD_ERROR_HANDLE, write);
    SetStdHandle(STD_OUTPUT_HANDLE, write);
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(write), _O_WRONLY | _O_BINARY);
    if (fd >= 0) {
        for (const int to : {2, 1, _fileno(stderr), _fileno(stdout)}) if (to >= 0 && to != fd) _dup2(fd, to);
        std::setvbuf(stderr, nullptr, _IONBF, 0);
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::thread([read, file, console] {
        char buffer[4096];
        DWORD got = 0, put = 0;
        while (ReadFile(read, buffer, sizeof buffer, &got, nullptr) && got) {
            if (console) WriteFile(console, buffer, got, &put, nullptr);
            WriteFile(file, buffer, got, &put, nullptr);
        }
    }).detach();
}

// before the process ends: lets the thread write what is still in the pipe
inline void drain() {
    std::fflush(nullptr);
    Sleep(30);
}

} // namespace log_file
