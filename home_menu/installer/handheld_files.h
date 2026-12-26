#pragma once
// The BIOSes of a DS and a DSi and a DSi's NAND, if the user has them: DS games run without them, those only for a
// DSi don't. Known by what is in them, as ds/dsi_mode.h does, which finds them in <install>/bios.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <utility>
#include <vector>

struct HandheldFiles {
    std::filesystem::path arm9, arm7, arm9i, arm7i, nand;
    bool ds() const { return !arm9.empty() && !arm7.empty(); }
    bool dsi() const { return ds() && !arm9i.empty() && !arm7i.empty() && !nand.empty(); }

    bool any() const { return !arm9.empty() || !arm7.empty() || !arm9i.empty() || !arm7i.empty() || !nand.empty(); }

    static uint32_t crc(const std::vector<unsigned char> &b, size_t n) {
        uint32_t c = ~0u;
        for (size_t i = 0; i < n && i < b.size(); i++) { c ^= b[i]; for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0); }
        return ~c;
    }
    void look_in(const std::filesystem::path &folder) {
        std::error_code e;
        int seen = 0;
        for (std::filesystem::recursive_directory_iterator i(folder, std::filesystem::directory_options::skip_permission_denied, e), end; !e && i != end && ++seen < 50000; i.increment(e)) {
            std::error_code e2;
            if (!i->is_regular_file(e2)) continue;
            const auto size = i->file_size(e2);
            if (size == 0x10000 || size == 0x4000 || size == 0x1000) {
                std::vector<unsigned char> b(size);
                if (!std::ifstream(i->path(), std::ios::binary).read(reinterpret_cast<char *>(b.data()), std::streamsize(size))) continue;
                switch (crc(b, 0x8000)) {
                case 0x2AB23573: arm9 = i->path(); break;
                case 0x1280F0D5: arm7 = i->path(); break;
                case 0x11E7C1EA: arm9i = i->path(); break;
                case 0x5434691D: arm7i = i->path(); break;
                }
            } else if (size >= 0xF000000 && size <= 0x10000000) {
                std::ifstream f(i->path(), std::ios::binary);
                char mark[16] = {};
                for (const uint64_t at : {uint64_t(size) - 0x40, uint64_t(0xFF800)})
                    if (f.clear(), f.seekg(std::streamoff(at)) && f.read(mark, 16) && !memcmp(mark, "DSi eMMC CID/CPU", 16)) nand = i->path();
            }
        }
    }
    bool copy_to(const std::filesystem::path &install) const {
        std::error_code e;
        bool all = true;
        const std::filesystem::path to = install / "bios";
        for (const auto &[from, name] : {std::pair{&arm9, "bios9.bin"}, {&arm7, "bios7.bin"}, {&arm9i, "bios9i.bin"}, {&arm7i, "bios7i.bin"}, {&nand, "nand.bin"}})
            if (!from->empty()) std::filesystem::create_directories(to, e), std::filesystem::copy_file(*from, to / name, std::filesystem::copy_options::overwrite_existing, e), all = all && !e;
        return all;
    }
};
