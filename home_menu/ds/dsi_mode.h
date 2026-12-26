#pragma once
// A DSi, for the programs that only run on one: the console's own DS programs (00048005: "DS INTERNET",
// which the Settings open) and DSi games. It needs what a DSi has inside and nobody can replace: its two
// BIOSes and its NAND, dumped by the user, in a folder next to the program whose name has "bios" in it
// (whatever the files' names: they are known by their contents). The NAND is never written: the DSi uses a
// copy in <data>/ds/dsi-nand.bin, with the console's name and language, where a program is installed the
// first time and keeps its save data. The DSi's own launcher starts it, as after a restart on a real one.
// SPDX-License-Identifier: GPL-3.0-or-later (part of the melonDS module).
#include "ds_module.h"

#include "Args.h"
#include "CRC32.h"
#include "DSi.h"
#include "DSi_I2C.h"
#include "DSi_NAND.h"
#include "DSi_TMD.h"
#include "MemConstants.h"
#include "Platform.h"
#include "sha1/sha1.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ds::dsi {

inline std::string text(const std::filesystem::path &p) { return reinterpret_cast<const char *>(p.u8string().c_str()); }

struct Dumps { // empty: not there
    std::filesystem::path arm9, arm7, arm9i, arm7i, nand;
    bool dsi() const { return !arm9i.empty() && !arm7i.empty() && !nand.empty(); }
    bool ds() const { return !arm9.empty() && !arm7.empty(); }
};

inline Dumps find() {
    namespace fs = std::filesystem;
    Dumps d;
    if (std::getenv("HOME_NO_DSI")) return d; // for tests: as if they weren't there
    const char *base = SDL_GetBasePath();
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(fs::u8path(base ? base : "."), ec)) {
        std::string name = text(e.path().filename());
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        std::error_code e2;
        if (name.find("bios") == std::string::npos || !e.is_directory(e2)) continue;
        for (fs::recursive_directory_iterator it(e.path(), fs::directory_options::skip_permission_denied, e2), end; !e2 && it != end; it.increment(e2)) {
            std::error_code e3;
            if (!it->is_regular_file(e3)) continue;
            const uint64_t size = it->file_size(e3);
            std::ifstream f(it->path(), std::ios::binary);
            if (size == 0x10000 || size == 0x4000 || size == 0x1000) {
                std::vector<uint8_t> b(size);
                if (!f.read(reinterpret_cast<char *>(b.data()), std::streamsize(size))) continue;
                const uint32_t low = melonDS::CRC32(b.data(), int(std::min<uint64_t>(size, 0x8000)));
                if (size == 0x10000 && low == melonDS::ARM9iBIOSLowCRC32 && d.arm9i.empty()) d.arm9i = it->path();
                else if (size == 0x10000 && low == melonDS::ARM7iBIOSLowCRC32 && d.arm7i.empty()) d.arm7i = it->path();
                else if (size == 0x1000 && low == melonDS::ARM9BIOSCRC32 && d.arm9.empty()) d.arm9 = it->path();
                else if (size == 0x4000 && low == melonDS::ARM7BIOSCRC32 && d.arm7.empty()) d.arm7 = it->path();
            } else if (d.nand.empty() && size >= 0xF000000 && size <= 0x10000000) { // the first found stays: "bios", where the launcher puts them, comes before others // with no$gba's footer: the eMMC's and the console's numbers
                char mark[17] = {};
                for (const uint64_t at : {size - 0x40, uint64_t(0xFF800)})
                    if (f.seekg(std::streamoff(at)) && f.read(mark, 16) && std::memcmp(mark, "DSi eMMC CID/CPU", 16) == 0) {
                        d.nand = it->path();
                        break;
                    }
            }
        }
    }
    return d;
}

template <size_t N> bool read_into(const std::filesystem::path &p, std::array<melonDS::u8, N> &to) {
    std::ifstream f(p, std::ios::binary);
    return bool(f.read(reinterpret_cast<char *>(to.data()), N));
}

// the DSi's NAND, a copy of the dump (one for each window), with `program` (a whole .app/.dsi file; none:
// empty) installed in it
inline std::optional<melonDS::DSi_NAND::NANDImage> nand(const Dumps &dumps, const melonDS::DSiBIOSImage &arm7i, const std::vector<uint8_t> &program,
                                                        const melonDS::Firmware &settings, uint8_t country, int window, std::string &why) {
    namespace fs = std::filesystem;
    using namespace melonDS;
    std::error_code ec;
    const fs::path copy = data_directory() / "ds" / (window ? "dsi-nand-" + std::to_string(window + 1) + ".bin" : std::string("dsi-nand.bin"));
    fs::create_directories(copy.parent_path(), ec);
    if (!fs::exists(copy, ec)) {
        fs::path made = copy;
        made += ".new";
        if (!fs::copy_file(dumps.nand, made, fs::copy_options::overwrite_existing, ec) || (fs::rename(made, copy, ec), ec))
            return why = "the DSi's NAND can't be copied", std::nullopt;
        fs::permissions(copy, fs::perms::owner_write, fs::perm_options::add, ec);
        log("ds: the DSi's NAND was copied to %s", text(copy).c_str());
    }
    Platform::FileHandle *file = Platform::OpenFile(text(copy), Platform::FileMode::ReadWriteExisting);
    if (!file) return why = "the copy of the DSi's NAND can't be opened", std::nullopt;
    DSi_NAND::NANDImage image(file, &arm7i[0x8308]);
    if (!image) return why = "the DSi's NAND isn't a whole one", std::nullopt;
    {
        DSi_NAND::NANDMount mount(image);
        DSi_NAND::DSiFirmwareSystemSettings own{};
        if (!mount || !mount.ReadUserData(own)) return why = "the DSi's NAND can't be read", std::nullopt;
        const auto &user = settings.GetUserData()[0];
        std::memcpy(own.Nickname, user.Nickname, sizeof user.Nickname);
        if (fs::exists(data_directory() / "ds" / "nvram.bin", ec)) { // the DS profile was saved in System Settings
            own.FavoriteColor = user.FavoriteColor;
            std::memset(own.Message, 0, sizeof own.Message);
            std::memcpy(own.Message, user.Message, std::min<size_t>(user.MessageLength * 2, sizeof user.Message));
        }
        own.Language = Firmware::Language(user.Settings & 7);
        own.BirthdayMonth = user.BirthdayMonth, own.BirthdayDay = user.BirthdayDay;
        own.ConfigFlags |= 0x0100000F; // set up: a dump of a console never used would ask for it all first
        if (!own.CountryCode) own.CountryCode = country;
        own.TouchCalibrationADC1 = {0, 0}, own.TouchCalibrationPixel1 = {0, 0};
        own.TouchCalibrationADC2 = {255 << 4, 191 << 4}, own.TouchCalibrationPixel2 = {255, 191};
        own.UpdateHash();
        if (!mount.ApplyUserData(own)) log("ds: the DSi's settings couldn't be changed");

        if (program.empty()) return image;
        const auto &header = *reinterpret_cast<const NDSHeader *>(program.data());
        if (!mount.TitleExists(header.DSiTitleIDHigh, header.DSiTitleIDLow)) {
            DSi_TMD::TitleMetadata tmd{};
            const uint32_t high = header.DSiTitleIDHigh, low = header.DSiTitleIDLow;
            for (int i = 0; i < 4; i++) tmd.TitleId[i] = u8(high >> (24 - 8 * i)), tmd.TitleId[4 + i] = u8(low >> (24 - 8 * i));
            tmd.SignatureType = 0x01000100; // RSA-2048, SHA-1, as every number here the other way round
            tmd.GroupId[0] = '0', tmd.GroupId[1] = '1';
            tmd.NumberOfContents = 0x0100;
            tmd.Contents.ContentType[1] = 1;
            for (int i = 0; i < 8; i++) tmd.Contents.ContentSize[i] = u8(uint64_t(program.size()) >> (56 - 8 * i));
            SHA1_CTX sha;
            SHA1Init(&sha), SHA1Update(&sha, program.data(), uint32_t(program.size())), SHA1Final(tmd.Contents.ContentSha1Hash, &sha);
            if (!mount.ImportTitle(program.data(), program.size(), tmd, false)) return why = "it can't be installed in the DSi's NAND", std::nullopt;
            log("ds: %08x%08x installed in the DSi's NAND", high, low);
        }
    }
    return image;
}

// what a program leaves in memory for the DSi's launcher before a restart, to open another one
inline void start_title(melonDS::DSi &console, uint32_t high, uint32_t low) {
    uint8_t t[0x20] = {'T', 'L', 'N', 'C', 1, 0x18};
    std::memcpy(t + 0x10, &low, 4), std::memcpy(t + 0x14, &high, 4);
    t[0x18] = 0x17; // valid, from the NAND, without the launcher's own screens
    const uint16_t crc = melonDS::CRC16(t + 8, 0x18, 0xFFFF);
    std::memcpy(t + 6, &crc, 2);
    std::memcpy(console.MainRAM + 0x300, t, sizeof t);
    console.I2C.GetBPTWL()->SetBootFlag(1);
    // and what the BIOS's first stage, which isn't run, would leave of it for the launcher
    console.ARM9Write8(0x02FFFDFA, 0x81);
    console.ARM9Write8(0x02FFFDFB, 0x01);
}

// Two tests of the DSi's launcher that a program taken from a 3DS can't pass, in its code in memory (never in the
// NAND). The launcher drops a launch order unless a byte of its own is set, which stays 0 when melonDS starts the
// NAND's second stage by itself; and it wants the program's metadata signed for a DSi, where a 3DS checks its own.
inline bool keep_order(melonDS::DSi &console) {
    struct Test { // the bytes around a conditional branch, and where the byte that says when is
        std::vector<int> bytes;
        int condition;
    };
    static const Test tests[] = {
        {{0x00, 0x79, 0x00, 0x28, 0x07, 0xD1, 0x00, 0x20}, 5},             // ldrb; cmp r0, #0; bne; movs r0, #0
        {{0x00, 0x28, 0x07, 0xD0, -1, 0x49, 0x88, 0x60, 0x12, 0x20}, 3}}; // cmp r0, #0; beq; ldr; str; movs r0, #18
    uint8_t *begin = console.MainRAM, *end = begin + console.MainRAMMask + 1;
    std::vector<uint8_t *> found;
    for (const Test &test : tests) {
        uint8_t *at = std::search(begin, end, test.bytes.begin(), test.bytes.end(),
                                  [](uint8_t have, int want) { return want < 0 || have == want; });
        if (at == end) return false; // not in memory yet
        found.push_back(at + test.condition);
    }
    for (uint8_t *at : found) *at = 0xE0; // always
    return true;
}

} // namespace ds::dsi
