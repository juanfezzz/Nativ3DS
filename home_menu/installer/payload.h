#pragma once
// What the installer carries, at the end of its own .exe (make_kit.py says how it is packed): unpacked with Windows'
// own decompressor.
#include <windows.h>

#include <compressapi.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace payload {

// Writes each file `wanted` says 1 to, under `folder`; -1 stops there. told: how much of it is done, 0 to 1.
// False: it is damaged, or it could not be written (GetLastError()).
inline bool unpack(const std::filesystem::path &folder, const std::function<int(const std::string &)> &wanted, const std::function<bool(float)> &told) {
    wchar_t self[4096];
    GetModuleFileNameW(nullptr, self, 4096);
    std::ifstream in(self, std::ios::binary);
    char mark[8];
    uint64_t at = 0, total = 0, seen = 0;
    in.seekg(-16, std::ios::end), in.read(mark, 8), in.read(reinterpret_cast<char *>(&at), 8);
    if (!in || std::memcmp(mark, "NATIV3DS", 8)) return false;
    in.seekg(std::streamoff(at)), in.read(mark, 8), in.read(reinterpret_cast<char *>(&total), 8);
    if (!in || std::memcmp(mark, "NATIV3DS", 8)) return false;
    DECOMPRESSOR_HANDLE unpacker = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &unpacker)) return false;
    std::vector<char> packed, data; // data: what is unpacked and not read yet
    size_t read = 0;
    bool fine = true;
    const auto need = [&](size_t n) {
        while (data.size() - read < n) {
            uint32_t size[2];
            in.read(reinterpret_cast<char *>(size), 8);
            if (!in || !size[0] || size[0] > 1u << 28 || size[1] > 1u << 28) return false;
            packed.resize(size[0]), in.read(packed.data(), size[0]);
            data.erase(data.begin(), data.begin() + std::ptrdiff_t(read)), read = 0;
            const size_t had = data.size();
            data.resize(had + size[1]);
            SIZE_T got = 0;
            if (!in || !Decompress(unpacker, packed.data(), size[0], data.data() + had, size[1], &got) || got != size[1]) return false;
        }
        return true;
    };
    while (seen < total) {
        uint16_t length;
        uint64_t size;
        if (!(fine = need(2))) break;
        std::memcpy(&length, data.data() + read, 2);
        if (!(fine = need(size_t(2) + length + 8))) break;
        const std::string name(data.data() + read + 2, length);
        std::memcpy(&size, data.data() + read + 2 + length, 8);
        read += size_t(2) + length + 8;
        const int want = wanted(name);
        if (want < 0) break;
        if (!(fine = need(size_t(size)))) break;
        if (want) {
            const std::filesystem::path to = folder / std::filesystem::u8path(name);
            std::error_code e;
            std::filesystem::create_directories(to.parent_path(), e);
            const HANDLE file = CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            DWORD wrote = 0;
            fine = file != INVALID_HANDLE_VALUE && WriteFile(file, data.data() + read, DWORD(size), &wrote, nullptr) && wrote == size;
            const DWORD why = GetLastError();
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
            SetLastError(why);
            if (!fine) break;
        }
        read += size_t(size), seen += uint64_t(2) + length + 8 + size;
        if (!told(float(double(seen) / double(total)))) { fine = false; break; }
    }
    const DWORD why = GetLastError();
    CloseDecompressor(unpacker);
    SetLastError(why);
    return fine;
}

} // namespace payload
