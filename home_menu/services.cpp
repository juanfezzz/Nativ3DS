// First stubs of the system services only the HOME Menu uses. Commands not listed go through
// unimplemented(): logged, then answered with success and zeros.
#include "hle/service.h"

#include "am_titles.h"
#include "launch.h"
#include "titles.h"

#include "log.h"
#include "memory.h"

#include <algorithm>
#include <cstring>

namespace hle {
void register_home_apt();
void register_cia_install();

namespace {

// am:sys: the installed titles (am_titles.h), on the SD card and in the NAND, each with a ticket.
} // namespace
void patch_title_infos(Request &req); // dlc.cpp
namespace {
struct AmSys : Service {
    AmSys() : Service("am:sys") {}

    void handle(Request &req) override {
        using am_titles::reply_word;
        if (am_titles::handle(req)) return;
        switch (req.id()) {
        case 0x0013: reply_word(req, 0); break; // NeedsCleanup(media): no
        case 0x0014:                            // DoCleanup(media)
        case 0x0018:                            // InitializeTitleDatabase(media, overwrite)
            req.reply(1, 0);
            break;
        case 0x0019: reply_word(req, 1); break; // QueryAvailableTitleDatabase(media): yes
        case 0x100D: patch_title_infos(req); break; // GetPatchTitleInfos (dlc.cpp)
        default: unimplemented(*this, req);
        }
    }
};

// ns:s: starts and ends processes. Nothing is started yet.
struct NsS : Service {
    uint32_t next_process = 0x30;
    NsS() : Service("ns:s") {}

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0002: { // LaunchTitle(title id, flags) -> process id
            LOG("ns: LaunchTitle(%08x%08x, flags %#x)", req.arg(1), req.arg(0), req.arg(2));
            auto r = req.reply(2, 0);
            r.push(next_process++);
            break;
        }
        case 0x0010: { // RebootSystem(launch title, title id, media, reserved, memory type)
            // The menu asks for it once System Settings has closed (it never draws again after it):
            // the console starts again into the HOME Menu. Starting a title from a reboot isn't done
            const bool launch_title = (req.arg(0) & 0xFF) != 0;
            LOG("ns: RebootSystem(%s%08x%08x, media %u): the HOME Menu starts again",
                launch_title ? "then " : "no title; ", req.arg(2), req.arg(1), req.arg(3) & 0xFF);
            req.reply(1, 0);
            launch::reboot();
        }
        default: unimplemented(*this, req);
        }
    }
};

// accepts everything, through the log
struct Logged : Service {
    using Service::Service;
    void handle(Request &req) override { unimplemented(*this, req); }
};

} // namespace

void register_program_services() {
    register_home_apt();
    register_cia_install();
    register_service({"am:sys"}, std::make_shared<AmSys>());
    register_service({"ns:s"}, std::make_shared<NsS>());
    for (const char *name : {"act:u", "nwm::EXT", "ir:rst"})
        register_service({name}, std::make_shared<Logged>(name));
}

} // namespace hle
