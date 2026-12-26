// The port "hb:ldr" (Luma3DS's loader): the Homebrew Launcher says which .3dsx its title runs next, and
// with which arguments; the host runs it (hbldr.h). And what Luma leaves in a .3dsx's memory when it
// loads it: its arguments, that it comes from a homebrew launcher, and its heap sizes.
#include "hbldr.h"

#include "console_model.h"
#include "hle/service.h"
#include "log.h"
#include "memory.h"

namespace hle {
namespace {
constexpr size_t ARGV = 0x400;

struct Loader : Service {
    Loader() : Service("hb:ldr") {}
    void handle(Request &req) override {
        const uint32_t size = req.arg(0) >> 14, from = req.arg(1);
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        switch (req.id()) {
        case 0x0002: { // SetTarget(path, from the SD card's root)
            std::string path;
            for (uint32_t i = 0; i < std::min<uint32_t>(size, 0x400) && *mem::ptr(from + i); i++) path += char(*mem::ptr(from + i));
            SDL_SetStringProperty(g, "hb.target", path.c_str());
            LOG("hb:ldr: next: %s", path.c_str());
            req.reply(1, 0);
            break;
        }
        case 0x0003: { // SetArgv(count, then each argument ended with 0)
            std::string hex;
            char two[3];
            for (uint32_t i = 0; i < std::min<uint32_t>(size, ARGV); i++) std::snprintf(two, sizeof two, "%02x", *mem::ptr(from + i)), hex += two;
            SDL_SetStringProperty(g, "hb.argv", hex.c_str());
            req.reply(1, 0);
            break;
        }
        default: req.reply(1, 0, 0xD900182F);
        }
    }
};

// the port to the ARM9's file system that programs take from the fs module (svcControlService): there is
// no ARM9 here; an error, so that they do without it
struct Pxi : Service {
    Pxi() : Service("PxiFS0") {}
    void handle(Request &req) override { req.reply(1, 0, 0xC8804478); }
};
} // namespace

void register_homebrew() { register_service({"PxiFS0"}, std::make_shared<Pxi>()); }

std::shared_ptr<Service> homebrew_loader() {
    static auto s = std::make_shared<Loader>();
    return s;
}

// once a .3dsx is in memory, before it runs (module.cpp); `end`: of its bss, whose last page is for this
void prepare_3dsx(uint32_t end) {
    if (std::memcmp(mem::ptr(hbldr::BASE + 4), "_prm", 4) != 0) return;
    const uint32_t page = end - 0x1000;
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    const std::string hex = SDL_GetStringProperty(g, "hb.argv", "");
    uint8_t *to = mem::ptr(page);
    std::memset(to, 0, 0x1000);
    if (hex.empty()) {
        const std::string name = std::string("sdmc:") + SDL_GetStringProperty(g, "hb.running", "/boot.3dsx");
        to[0] = 1;
        std::memcpy(to + 4, name.c_str(), std::min<size_t>(name.size(), ARGV - 5));
    }
    for (size_t i = 0; i + 1 < hex.size() && i / 2 < ARGV; i += 2) to[i / 2] = uint8_t(std::stoul(hex.substr(i, 2), nullptr, 16));
    const bool large = console_model::is_new();
    mem::write32(hbldr::BASE + 0x08, page + 0xFFC);                                   // no services handed over
    mem::write32(hbldr::BASE + 0x10, large ? 48 << 20 : 24 << 20);                    // heap
    mem::write32(hbldr::BASE + 0x14, large ? 64 << 20 : 32 << 20);                    // linear heap
    mem::write32(hbldr::BASE + 0x18, page);                                           // its arguments
    mem::write32(hbldr::BASE + 0x1C, mem::read32(hbldr::BASE + 0x1C) | 4);            // back to the launcher when it ends
    LOG("hb:ldr: %s", reinterpret_cast<const char *>(to + 4));
}

} // namespace hle
