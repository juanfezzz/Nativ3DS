#pragma once
// The console's play history (ptm:play GetPlayHistory, 0x0807): what the Friend List offers as a
// favorite title, and the like. The host writes an entry when an application starts and when it
// ends; every module's ptm reads them. <data>/play_history.bin: entries of 12 bytes, oldest first,
// the title id (u64, little-endian here; ptm hands it out high word first, as the console does), then a word with the event in its low 4 bits (0: an
// application started, 1: it ended; the Friend List takes 0, 2 and 4 for starts) and the minutes
// since 2000-01-01 (local time) above them.
#include "console_clock.h"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <vector>

namespace play_history {

constexpr uint32_t ENTRY = 12, MOST = 4096; // the oldest go first past this
constexpr uint32_t STARTED = 0, ENDED = 1;

inline std::filesystem::path file(const std::filesystem::path &data) { return data / "play_history.bin"; }

inline std::vector<uint8_t> load(const std::filesystem::path &data) {
    std::ifstream f(file(data), std::ios::binary);
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    bytes.resize(bytes.size() / ENTRY * ENTRY);
    return bytes;
}

inline uint32_t minutes_since_2000() {
    const time_t now = console_clock::seconds();
    tm local{};
    localtime_s(&local, &now);
    tm start{};
    start.tm_year = 100, start.tm_mday = 1, start.tm_isdst = -1;
    // the local wall clock, as the console keeps it
    const double seconds = difftime(_mkgmtime(&local), _mkgmtime(&start));
    return seconds > 0 ? uint32_t(seconds / 60) : 0;
}

inline void add(const std::filesystem::path &data, uint64_t title, uint32_t event) {
    std::vector<uint8_t> bytes = load(data);
    uint8_t entry[ENTRY];
    const uint32_t info = minutes_since_2000() << 4 | (event & 0xF);
    for (int i = 0; i < 8; i++) entry[i] = uint8_t(title >> (8 * i));
    for (int i = 0; i < 4; i++) entry[8 + i] = uint8_t(info >> (8 * i));
    bytes.insert(bytes.end(), entry, entry + ENTRY);
    if (bytes.size() > size_t(MOST) * ENTRY) bytes.erase(bytes.begin(), bytes.end() - size_t(MOST) * ENTRY);
    std::error_code ec;
    std::filesystem::create_directories(data, ec);
    const auto temporary = file(data).string() + ".new";
    {
        std::ofstream f(temporary, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    }
    std::filesystem::rename(temporary, file(data), ec);
}

} // namespace play_history
