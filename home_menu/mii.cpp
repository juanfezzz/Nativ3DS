// The console's own Mii: the first one in the Mii database (CFL_DB.dat, in the shared extdata
// f000000b), where Mii Maker keeps it. frd (GetMyMii, GetMyScreenName) and APT's Mii selector
// (home_menu/prepare_runtime.py) hand it out.
#include "platform.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace hle {

// the Mii (0x5C bytes), two of padding and its CRC-16 (CCITT, big endian): 0x60 bytes. False: none yet
bool own_mii(uint8_t *checksummed) {
    uint8_t mii[0x5E] = {};
    std::ifstream db(platform::state_dir() / "extdata" / "shared" / "f000000b" / "CFL_DB.dat", std::ios::binary);
    db.seekg(8); // after "CFOG" and its version
    if (!db.read(reinterpret_cast<char *>(mii), 0x5C) || std::all_of(mii, mii + 0x5C, [](uint8_t b) { return !b; }))
        return false;
    uint32_t crc = 0;
    for (uint8_t b : mii) {
        crc ^= uint32_t(b) << 8;
        for (int i = 0; i < 8; i++) {
            crc <<= 1;
            if (crc & 0x10000) crc = (crc ^ 0x1021) & 0xFFFF;
        }
    }
    std::memcpy(checksummed, mii, 0x5E);
    checksummed[0x5E] = uint8_t(crc >> 8);
    checksummed[0x5F] = uint8_t(crc);
    return true;
}

// its nickname: up to 10 UTF-16 units, at 0x1A of the Mii
bool own_mii_name(char16_t name[11]) {
    uint8_t mii[0x60];
    std::fill(name, name + 11, u'\0');
    if (!own_mii(mii)) return false;
    std::memcpy(name, mii + 0x1A, 20);
    return true;
}

} // namespace hle
