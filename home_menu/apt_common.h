// APT commands that every program answers the same way (3dbrew: NS and APT Services), for the HOME
// Menu's APT (apt.cpp) and the applets' (manual_program.cpp): what isn't a real thing here succeeds,
// and the deliver argument and the system menu argument outlive the module, in a global SDL property
// (hex), as the application's APT keeps them (prepare_runtime.py, apt_rules). Returns false for a
// command it doesn't answer.
#pragma once
#include "hle/service.h"
#include "log.h"
#include "memory.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace apt_common {

inline void keep(const char *name, const std::vector<uint8_t> &data) {
    std::string s;
    char b[4];
    for (uint8_t c : data) std::snprintf(b, sizeof b, "%02x", c), s += b;
    SDL_SetStringProperty(SDL_GetGlobalProperties(), name, s.c_str());
}

inline std::vector<uint8_t> kept(const char *name) {
    std::vector<uint8_t> out;
    const char *s = SDL_GetStringProperty(SDL_GetGlobalProperties(), name, "");
    for (size_t i = 0; s[i] && s[i + 1]; i += 2) out.push_back(uint8_t(std::strtoul(std::string(s + i, 2).c_str(), nullptr, 16)));
    return out;
}

inline std::vector<uint8_t> bytes_at(uint32_t address, uint32_t size) {
    std::vector<uint8_t> v(size);
    if (size && address) std::memcpy(v.data(), mem::ptr(address), size);
    return v;
}

inline bool handle(hle::Request &req, uint64_t self) {
    switch (req.id()) {
    case 0x0010: // DebugFunc
    case 0x0011: // MapProgramIdForDebug
    case 0x0012: // SetHomeMenuAppletIdForDebug
    case 0x001D: // CancelApplication
    case 0x0020: // StartNewestHomeMenu
    case 0x0022: // PrepareToCloseApplication
    case 0x0025: // PrepareToCloseLibraryApplet
    case 0x0026: // PrepareToCloseSystemApplet
    case 0x0027: // CloseApplication
    case 0x0028: // CloseLibraryApplet
    case 0x0029: // CloseSystemApplet
    case 0x002A: // OrderToCloseSystemApplet
    case 0x002F: // PrepareToLeaveResidentApplet
    case 0x0030: // LeaveResidentApplet
    case 0x0038: // PreloadResidentApplet
    case 0x0039: // PrepareToStartResidentApplet
    case 0x003A: // StartResidentApplet
    case 0x003B: // CancelLibraryApplet
    case 0x003C: // SendDspSleep
    case 0x003D: // SendDspWakeUp
    case 0x003E: // ReplySleepQuery
    case 0x003F: // ReplySleepNotificationComplete
    case 0x0042: // SleepSystem
    case 0x0043: // NotifyToWait
    case 0x0048: // GetProgramInfo
    case 0x0049: // Reboot
    case 0x004C: // SetFatalErrDispMode
    case 0x004E: // HardwareResetAsync
    case 0x0055: // SetScreenCapturePostPermission
    case 0x0057: // WakeupApplication2
        req.reply(1, 0);
        return true;
    case 0x0034: { // SendDeliverArg(parameter size, HMAC size, parameter, HMAC)
        const uint32_t ps = std::min<uint32_t>(req.arg(0), 0x300), hs = std::min<uint32_t>(req.arg(1), 0x20);
        std::vector<uint8_t> blob(16);
        std::memcpy(blob.data(), &self, 8), std::memcpy(blob.data() + 8, &ps, 4), std::memcpy(blob.data() + 12, &hs, 4);
        auto p = bytes_at(req.in[4], ps), h = bytes_at(req.in[6], hs);
        blob.insert(blob.end(), p.begin(), p.end()), blob.insert(blob.end(), h.begin(), h.end());
        keep("home.deliver_arg", blob);
        req.reply(1, 0);
        return true;
    }
    case 0x0035: { // ReceiveDeliverArg(parameter size, HMAC size) -> source program, received, buffers
        const auto blob = kept("home.deliver_arg");
        uint64_t source = 0;
        uint32_t ps = 0, hs = 0;
        const bool received = blob.size() >= 16;
        if (received) std::memcpy(&source, blob.data(), 8), std::memcpy(&ps, blob.data() + 8, 4), std::memcpy(&hs, blob.data() + 12, 4);
        std::vector<uint8_t> param(std::min<uint32_t>(req.arg(0), 0x1000), 0), mac(std::min<uint32_t>(req.arg(1), 0x100), 0);
        if (received && blob.size() >= 16 + ps) {
            std::copy_n(blob.begin() + 16, std::min<size_t>(param.size(), ps), param.begin());
            std::copy_n(blob.begin() + 16 + ps, std::min<size_t>(mac.size(), std::min<size_t>(hs, blob.size() - 16 - ps)), mac.begin());
        }
        auto r = req.reply(4, 4);
        r.push64(source);
        r.push(received ? 1 : 0);
        req.push_static_buffer(r, 0, param.data(), uint32_t(param.size()));
        req.push_static_buffer(r, 1, mac.data(), uint32_t(mac.size()));
        return true;
    }
    case 0x0036: { // LoadSysMenuArg(size) -> buffer
        auto arg = kept("home.sys_menu_arg");
        arg.resize(std::min<uint32_t>(req.arg(0), 0x40), 0);
        auto r = req.reply(1, 2);
        req.push_static_buffer(r, 0, arg.data(), uint32_t(arg.size()));
        return true;
    }
    case 0x0037: // StoreSysMenuArg(size, buffer)
        keep("home.sys_menu_arg", bytes_at(req.in[3], std::min<uint32_t>(req.arg(0), 0x40)));
        LOG("apt: StoreSysMenuArg(%#x: %s)", req.arg(0), SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.sys_menu_arg", ""));
        req.reply(1, 0);
        return true;
    // GetAppletProgramInfo(id, flags) -> title version. Flags: 1 in the console, 2 on the SD card, 4 in the card
    // slot, 0x20 the id is the title's low word (else its unique id), 0x100 a system application. Notifications
    // asks card, console, SD, and tells the HOME Menu to start the title where it was found
    case 0x004D: {
        const uint32_t id = req.arg(0), flags = req.arg(1);
        const titles::Title *found = nullptr;
        for (const titles::Title &t : titles::installed()) {
            const uint32_t category = uint32_t(t.id >> 32), low = uint32_t(t.id);
            const bool system = category == 0x00040010;
            if (category != 0x00040000 && !system) continue;
            if ((flags & 0x20 ? low : low >> 8 & 0xFFFFF) != id) continue;
            if (!(flags & (t.media == titles::MEDIA_NAND ? 1 : t.media == titles::MEDIA_SD ? 2 : 4))) continue;
            if (system == bool(flags & 0x100)) found = &t;
        }
        auto r = req.reply(2, 0, found ? 0 : 0xC8A0CFFB); // not found
        r.push(found ? found->version : 0);
        return true;
    }
    case 0x0051: { // GetStartupArgument(size, type) -> exists, buffer
        std::vector<uint8_t> none(std::min<uint32_t>(req.arg(0), 0x1000), 0);
        auto r = req.reply(2, 2);
        r.push(0);
        req.push_static_buffer(r, 0, none.data(), uint32_t(none.size()));
        return true;
    }
    case 0x0054: { // (unknown) -> media type
        auto r = req.reply(2, 0);
        r.push(0); // NAND, where the menu and the applets are
        return true;
    }
    case 0x0056: { // GetScreenCapturePostPermission
        auto r = req.reply(2, 0);
        r.push(0);
        return true;
    }
    case 0x0058: { // GetProgramID(process) -> u64
        auto r = req.reply(3, 0);
        r.push64(self);
        return true;
    }
    case 0x0104: // IsStandardMemoryLayout
    case 0x0105: { // IsTitleAllowed
        auto r = req.reply(2, 0);
        r.push(1);
        return true;
    }
    }
    return false;
}

} // namespace apt_common
