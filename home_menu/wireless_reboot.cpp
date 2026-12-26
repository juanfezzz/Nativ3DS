// Download play's hand-over, from the Download Play application to the child it downloaded: before
// jumping to the child (APT DoApplicationJump) it leaves the host's network details (the "wireless
// reboot info", 0x10 bytes: the host's MAC and the network's passphrase) with ns:s
// SetWirelessRebootInfo; the child reads them with APT GetWirelessRebootInfo (0x45, in
// prepare_runtime.py's application_jump) to join the game the host has started. Between the two the
// bytes travel with the host's jump (title_program.cpp: "jump:<hex>", then the child's start parameter).
#include "console_clock.h"
#include "hle/service.h"
#include "log.h"
#include "memory.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace hle {

std::vector<uint8_t> wireless_reboot_info; // set by ns:s 0x06 (the Download Play application), or given to the child

namespace {
struct NsSystem : Service {
    NsSystem() : Service("ns:s") {}
    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0006: { // SetWirelessRebootInfo(size, static buffer)
            const uint32_t size = std::min<uint32_t>(req.arg(0), 0x100), at = req.arg(2);
            wireless_reboot_info.assign(mem::ptr(at), mem::ptr(at) + size);
            LOG("ns: wireless reboot info for the next application (%u bytes)", size);
            req.reply(1, 0);
            break;
        }
        case 0x0002: // LaunchTitle(title id, flags): what the Download Play application asks at its start
            LOG("ns: LaunchTitle(%08x%08x) ignored", req.arg(1), req.arg(0));
            req.reply(2, 0).push(0);
            break;
        case 0x0010: // RebootSystem
        case 0x0016: // RebootSystemClean: the same, with nothing to start (NetPass, once its patches are in)
            LOG("ns: RebootSystem%s", console_clock::restart() ? " after the format" : "");
            req.reply(1, 0);
            break;
        default:
            LOG("ns: command %#06x not implemented: answered with success", req.id());
            req.reply(1, 0);
        }
    }
};
} // namespace

void register_ns_system() { register_service({"ns:s"}, std::make_shared<NsSystem>()); }

} // namespace hle
