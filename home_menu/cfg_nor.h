// cfg:nor: the flash memory of the console's wireless chip, where a DS keeps its owner's settings ("Perfil de
// Nintendo DS" in System Settings: name, message and colour; the DS games read them, ds/ds_module.cpp).
// 128 KiB in <data>/ds/nvram.bin, laid out as a DS's firmware: at 0x20 the place of the two copies of the
// settings (/8), each with a counter and a checksum. Until a program writes, it is made from the console's own.
#pragma once
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"
#include "platform.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace hle {

bool console_username(char16_t name[11]); // hle/cfg.cpp

namespace nor {

constexpr uint32_t SIZE = 0x20000, SETTINGS = 0x1FE00;

inline uint16_t crc16(const uint8_t *p, size_t n) {
    uint16_t crc = 0xFFFF;
    for (; n; n--, p++) {
        crc ^= *p;
        for (int i = 0; i < 8; i++) crc = uint16_t(crc & 1 ? crc >> 1 ^ 0xA001 : crc >> 1);
    }
    return crc;
}

inline std::filesystem::path file() { return platform::state_dir() / "ds" / "nvram.bin"; }

inline std::vector<uint8_t> made() {
    std::vector<uint8_t> flash(SIZE, 0xFF);
    auto put16 = [&](size_t at, uint32_t v) { flash[at] = uint8_t(v), flash[at + 1] = uint8_t(v >> 8); };
    put16(0x20, SETTINGS / 8);
    uint8_t month = 1, day = 1;
    char16_t own[11] = {};
    const std::u16string name = console_username(own) && own[0] ? own : u"3DS";
    std::ifstream f(platform::state_dir() / "cfg_blocks.bin", std::ios::binary);
    uint32_t head[2];
    while (f.read(reinterpret_cast<char *>(head), sizeof head) && head[1] <= 0x10000) {
        std::vector<uint8_t> data(head[1]);
        if (!f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()))) break;
        if (head[0] == 0x000A0001 && data.size() >= 2 && data[0]) month = data[0], day = data[1];
    }
    const uint8_t language = console_identity().language;
    for (int copy = 0; copy < 2; copy++) {
        const size_t s = SETTINGS + 0x100 * copy;
        std::fill_n(flash.begin() + s, 0x100, uint8_t(0));
        flash[s] = 5; // version
        flash[s + 3] = month, flash[s + 4] = day;
        std::memcpy(&flash[s + 6], name.data(), name.size() * 2);
        put16(s + 0x1A, uint32_t(name.size()));
        // the touch screen's calibration: position and pixel of two corners
        put16(s + 0x5E, 255 << 4), put16(s + 0x60, 191 << 4), flash[s + 0x62] = 255, flash[s + 0x63] = 191;
        put16(s + 0x64, 0xFC00u | (language <= 5 ? language : 1)); // nothing left to set up
        put16(s + 0x70, uint32_t(copy));                            // the second one is the newest
        put16(s + 0x72, crc16(&flash[s], 0x70));
        // the second part (language again, and which there are: English to Spanish) has its own checksum. Settings
        // wants both right, or it goes on with a birthday in month 0 and stops
        flash[s + 0x74] = 1, flash[s + 0x75] = language <= 5 ? language : 1;
        put16(s + 0x76, 0x3E);
        put16(s + 0xFE, crc16(&flash[s + 0x74], 0x8A));
    }
    return flash;
}

inline std::vector<uint8_t> load() {
    std::ifstream f(file(), std::ios::binary);
    std::vector<uint8_t> flash((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return flash.size() == SIZE ? flash : made();
}

} // namespace nor

struct CfgNor : Service {
    std::vector<uint8_t> flash;
    CfgNor() : Service("cfg:nor") {}

    void handle(Request &req) override {
        const uint32_t id = req.id(), at = req.arg(0), size = req.arg(1), descriptor = req.in[3], address = req.in[4];
        const bool read = id == 0x0005 || id == 0x000F, write = id == 0x0006 || id == 0x0010;
        if (read || write) { // (offset, size; buffer)
            if (flash.empty()) flash = nor::load();
            const uint32_t n = at < nor::SIZE ? std::min({size, nor::SIZE - at, descriptor >> 4}) : 0;
            if (n && address && read) std::memcpy(mem::ptr(address), &flash[at], n);
            if (n && address && write && std::memcmp(&flash[at], mem::ptr(address), n)) {
                std::memcpy(&flash[at], mem::ptr(address), n);
                std::error_code ec;
                auto made = nor::file();
                std::filesystem::create_directories(made.parent_path(), ec);
                made += ".tmp";
                const bool whole = bool(std::ofstream(made, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char *>(flash.data()), nor::SIZE));
                if (whole) std::filesystem::rename(made, nor::file(), ec);
                LOG("cfg:nor: %u bytes written at %#x%s", n, at, whole && !ec ? "" : " (the file couldn't be saved)");
            }
            auto r = req.reply(1, 2);
            r.push(descriptor);
            r.push(address);
            return;
        }
        switch (id) {
        case 0x0001: case 0x0002: case 0x0003: case 0x0007: case 0x0008: // Initialize, Shutdown, writing on and off:
        case 0x000A: case 0x000B: case 0x0013: case 0x0014:              // nothing to wait for
            req.reply(1, 0);
            break;
        case 0x0004: case 0x000C: case 0x000D: case 0x000E: // its state: nothing being written
            req.reply(2, 0).push(0);
            break;
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace hle
