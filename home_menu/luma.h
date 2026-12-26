#pragma once
// What Luma3DS does for a game with the files the player puts on the SD card, under its own paths
// (<sd>/luma/titles/<title id>/):
//   romfs/        LayeredFS: files over the game's (and its update's) RomFS, new ones too
//   locale.txt    "<region> <language>" ("EUR ES"): what the console tells this game it is. Without it, a
//                 game not sold for the console's region is told its own (its SMDH says which)
//   code.ips, code.bin
//                 its code changed: the game is recompiled with it (install_title.ps1, native_build.h)
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace luma {

std::filesystem::path sd_root();                  // as fs serves sdmc:
std::filesystem::path title_folder(uint64_t id);  // <sd>/luma/titles/<ID>, there or not

struct Locale {
    int region = -1;   // SecureInfoGetRegion's numbers; -1: not said
    int language = -1; // block 0x000A0002's
};
const Locale &locale(); // of the title apply() was called for

// a RomFS (IVFC level 3) with the files of a folder over it
class Layer {
public:
    using Read = std::function<uint64_t(uint64_t offset, void *out, uint64_t size)>;
    // nullptr if the folder has nothing for it or the RomFS doesn't read; size 0: no RomFS at all
    static std::shared_ptr<Layer> make(const Read &original, uint64_t size, const std::filesystem::path &folder);
    virtual ~Layer() = default;
    virtual uint64_t size() const = 0;
    virtual uint64_t read(const Read &original, uint64_t offset, void *out, uint64_t size) = 0;
};

// before the program starts (module.cpp), with its dump open
// title: its installed folder (nand/title/<id>), empty for the console's own
void apply(uint64_t id, const std::filesystem::path &title);

// a program's error, as Luma3DS keeps it: <sd>/luma/dumps/arm11/crash_dump_XXXXXXXX.dmp, which its
// luma3ds_exception_dump_parser reads. On the thread that failed; only the first of the program
void write_crash(uint64_t id, const char *message, uint32_t fault_address = 0);

} // namespace luma
