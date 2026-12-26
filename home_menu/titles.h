#pragma once
// The installed titles as the HOME Menu sees them: those installed (on the SD card) from
// .cia files in nand/title/ (home_menu/install_title.ps1: decrypted,
// recompiled and built as titles/<id>.dll, which the host runs in its window) and the console's built-in
// applications in system-apps/ (their NCCH header, icon and banner, from tools/extract_system_apps.py).

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace titles {

constexpr uint32_t MEDIA_NAND = 0, MEDIA_SD = 1;

struct Title {
    uint64_t id = 0;
    uint32_t media = MEDIA_SD;
    std::string product_code;
    std::filesystem::path content; // its NCCH: icon, banner and logo
    std::filesystem::path manual;  // its e-manual (content 1, a CFA), if it is there
    std::filesystem::path folder;  // a DLC title's (dlc.h: contents.txt and <index>.cfa)
    std::filesystem::path ds;      // a Nintendo DS game's .nds (ds_titles.h): no NCCH, icon or banner of its own
    std::filesystem::path icon, banner; // loose ExeFS files, for a title without its NCCH here
    uint64_t size = 0;
    uint16_t version = 0; // its TMD's: version.txt (tools/title_versions.py) or title.json's "version"
};

const std::vector<Title> &installed(); // the SD card's first
// looks at nand/title again: true if a title was installed or removed since (installed() then has it)
bool refresh();
const Title *find(uint64_t id);

// a file of the title's ExeFS ("icon", "banner", "logo"); empty if it has none
std::vector<uint8_t> exefs_file(const Title &title, const std::string &name);

// the RomFS (its level 3, as programs read it) of the title's e-manual; empty if it has none
std::vector<uint8_t> manual_romfs(const Title &title);
// the RomFS (level 3) of the NCCH at path (a CFA: a manual, a download-play child...); empty if it has none
std::vector<uint8_t> romfs_of(const std::filesystem::path &path);

// the console's system data archives (Mii resources, bad words...; tools/extract_system_data.py),
// next to this program in system-data/<id>.cfa: its path (empty if it isn't there) and its RomFS
std::filesystem::path system_data(uint64_t id);
std::vector<uint8_t> system_data_romfs(uint64_t id);

// The console's list of the DS games it runs (title 0004800f484e4841, "NDHT"): a signed header of 0x88 bytes
// with the number of games at 0x84, and 48 for each one, in order: its code, its version and two hashes. The
// HOME Menu looks for the code and version, and stops with a fatal error when they aren't there: this one has
// the games on the SD card, so that a translated or changed one opens too
std::vector<uint8_t> ds_whitelist();

} // namespace titles
