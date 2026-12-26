// APT as the HOME Menu (the system applet) sees it: the first applet to register, so APT enables
// it and wakes it up. Starting an application runs its native program (launch.h); when that closes,
// the menu receives the parameter that wakes it up after an application's exit.
#include "hle/service.h"

#include "launch.h"
#include "title_dialog.h"
#include "module_api.h"
#include "titles.h"
#include "log.h"
#include "memory.h"
#include "apt_common.h"

#include <SDL3/SDL_properties.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>
#include <deque>
#include <cstdio>
#include <string>

namespace hle {
void reply_shared_font(Request &req); // src/shared_font.cpp: APT:GetSharedFont

namespace {

constexpr uint32_t APPID_NONE = 0, APPID_HOMEMENU = 0x101, APPID_APPLICATION = 0x300;
constexpr uint32_t SIGNAL_WAKEUP = 1, SIGNAL_WAKEUP_BY_EXIT = 10, SIGNAL_WAKEUP_TO_JUMP_HOME = 15;
constexpr uint32_t ERR_NO_PARAMETER = 0xC8A0CFEF, ERR_NO_APPLET = 0xC880CFFA,
                   ERR_ALREADY_NEWEST = 0xC8A0CFFC;
constexpr uint32_t POSITION_SYSTEM = 2;

// The menu keeps the system applet it came back from (the Friend List: 0x112...) at 0x32e634, to
// play the "Menú HOME" banner of that return; it clears it (0x2b8a50) only when its attributes have
// the bit 0x10000000, which it sets only on a New 3DS (APT 0x0102, CheckNew3DS). As an Old 3DS, the
// next HOME over the application played that banner again instead of the application shrinking
// into the menu. Both are cleared when the application is suspended or resumed, only if the
// code is the one of this menu (USA 0004003000008F02).
void forget_returning_applet() {
    constexpr uint32_t RETURNING_APPLET = 0x32e634;
    if (mem::read32(0x2b94d8) != RETURNING_APPLET) return;
    if (const uint32_t app = mem::read32(RETURNING_APPLET); app && app != 0xFFFFFFFFu) {
        LOG("apt: the menu forgets it came back from applet %#x", app);
        mem::write32(RETURNING_APPLET, 0);
    }
    // and the flags of that return (bits 3-4: 0x18 after the Friend List; 0 after a plain HOME)
    constexpr uint32_t RETURN_FLAGS = 0x32e624;
    if (mem::read32(0x2dfc30) != RETURN_FLAGS) return;
    if (const uint32_t flags = mem::read32(RETURN_FLAGS); flags & 0x18) mem::write32(RETURN_FLAGS, flags & ~0x18u);
}

struct AptSystem : Service {
    std::shared_ptr<kernel::Mutex> lock = std::make_shared<kernel::Mutex>();
    std::shared_ptr<kernel::Event> notification =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "APT notification");
    std::shared_ptr<kernel::Event> parameter_event =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "APT parameter");
    bool initialized = false, has_parameter = false;
    uint32_t sender = APPID_NONE, signal = SIGNAL_WAKEUP; // of the pending parameter
    std::deque<uint32_t> notifications; // pending, oldest first
    uint64_t to_start = 0;                                // PrepareToStartApplication's title
    uint32_t library_applet = 0; // the library applet prepared: the menu waits for it to register
    uint32_t cpu_time_limit = 0, preparation = 0;

    AptSystem() : Service("APT") {}

    // what goes with the pending parameter: a handle and bytes (a library applet's answer)
    std::shared_ptr<kernel::Object> parameter_object;
    std::vector<uint8_t> parameter_data;
    std::vector<uint8_t> capture_request;                // the last Request's CaptureBufferInfo
    std::shared_ptr<kernel::SharedMemory> library_block; // the running library applet's

    void send(uint32_t from, uint32_t what) {
        sender = from, signal = what, has_parameter = true;
        parameter_object.reset();
        parameter_data.clear();
        parameter_event->signal();
    }

    void reply_word(Request &req, uint32_t v) {
        auto r = req.reply(2, 0);
        r.push(v);
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001: { // GetLockHandle(attributes) -> attributes, power button state, lock
            auto r = req.reply(3, 2);
            r.push(req.arg(0));
            r.push(0);
            r.push_handles({kernel::add_handle(lock)});
            break;
        }
        case 0x0002: { // Initialize(app id, attributes) -> notification and parameter events
            LOG("apt: Initialize(app %#x, attributes %#x)", req.arg(0), req.arg(1));
            auto r = req.reply(1, 3);
            r.push_handles({kernel::add_handle(notification), kernel::add_handle(parameter_event)});
            if (!initialized) {
                initialized = true;
                // from the system applet that closed (Friend List, Notifications...), or from APT itself
                const uint32_t from = uint32_t(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.started_by", 0));
                LOG("apt: started by %#x", from);
                send(from ? from : APPID_NONE, SIGNAL_WAKEUP);
            }
            break;
        }
        case 0x0003: // Enable(attributes)
        case 0x0004: // Finalize(app id)
            LOG("apt: %s(%#x)", req.id() == 3 ? "Enable" : "Finalize", req.arg(0));
            req.reply(1, 0);
            break;
        case 0x0005: { // GetAppletManInfo(position) -> active position; requested, HOME Menu and active app ids
            auto r = req.reply(5, 0);
            r.push(POSITION_SYSTEM);
            r.push(req.arg(0) == POSITION_SYSTEM ? APPID_HOMEMENU : APPID_NONE);
            r.push(APPID_HOMEMENU);
            r.push(APPID_HOMEMENU);
            break;
        }
        case 0x0006: { // GetAppletInfo(app id) -> title id, media, registered, loaded, attributes
            LOG("apt: GetAppletInfo(%#x)", req.arg(0));
            const bool application = req.arg(0) == APPID_APPLICATION && launch::active();
            if (req.arg(0) != APPID_HOMEMENU && !application) {
                req.reply(1, 0, ERR_NO_APPLET);
                break;
            }
            auto r = req.reply(7, 0);
            r.push64(application ? launch::title() : 0x0004003000008F02);
            // the application's medium: a built-in one (System Settings, Mii Maker...) is in the NAND, and
            // the menu looks for it there (on the SD card it never finds it and stops drawing)
            const titles::Title *found = application ? titles::find(launch::title()) : nullptr;
            r.push(application ? (found ? found->media : titles::MEDIA_SD) : titles::MEDIA_NAND);
            r.push(1);
            r.push(1);
            r.push(application ? 0 : POSITION_SYSTEM);
            break;
        }
        case 0x0007: reply_word(req, APPID_NONE); break;                   // GetLastSignaledAppletId
        case 0x0008: reply_word(req, 1); break;                            // CountRegisteredApplet
        case 0x0009: // IsRegistered(app id)
            reply_word(req, req.arg(0) == APPID_HOMEMENU || (req.arg(0) == APPID_APPLICATION && launch::active()) ||
                                (library_applet && req.arg(0) == library_applet));
            break;
        case 0x000B: // InquireNotification(app id) -> the pending one; 0: none
        { // one per signal of the event. The program can read it before its wait sees the event: the
          // event must not stay signaled with nothing left, as an empty answer (0) makes it stop (svcBreak)
            const uint32_t next = notifications.empty() ? 0 : notifications.front();
            if (!notifications.empty()) notifications.pop_front();
            if (notifications.empty()) notification->clear();
            else notification->signal(); // the next one
            reply_word(req, next);
            break;
        }
        case 0x000C: { // SendParameter(from, to, signal, size, handle, buffer): to a library applet that
                       // isn't there, which answers at once (signal 3, Response) so the menu goes on to start it
            const uint32_t size = req.in[7] ? std::min<uint32_t>(req.arg(3), 0x40) : 0;
            std::string bytes;
            char byte[4];
            for (uint32_t i = 0; i < size; i++) std::snprintf(byte, sizeof byte, "%02x", mem::ptr(req.in[8])[i]), bytes += byte;
            LOG("apt: SendParameter(%#x -> %#x, signal %u, %s)", req.arg(0), req.arg(1), req.arg(2), bytes.c_str());
            req.reply(1, 0);
            if (req.arg(2) == 2) { // Request with the capture info: the applet gives back its capture memory
                std::vector<uint8_t> info(size);
                if (size) std::memcpy(info.data(), mem::ptr(req.in[8]), size);
                send(req.arg(1), 3);
                auto block = std::make_shared<kernel::SharedMemory>();
                uint32_t bytes = 0;
                if (info.size() >= 4) std::memcpy(&bytes, info.data(), 4);
                block->size = std::clamp<uint32_t>(bytes, 0x1000, 0x400000);
                block->name = "library applet capture";
                parameter_object = block;
                capture_request = info;
                parameter_data = std::move(info);
            }
            break;
        }
        case 0x000D:   // ReceiveParameter(app id, buffer size)
        case 0x000E: { // GlanceParameter
            if (!has_parameter) {
                req.reply(1, 0, ERR_NO_PARAMETER);
                break;
            }
            auto r = req.reply(4, 4);
            r.push(sender);
            r.push(signal);
            const uint32_t n = std::min<uint32_t>(uint32_t(parameter_data.size()), req.arg(1));
            r.push(n);
            r.push_handles({parameter_object ? kernel::add_handle(parameter_object) : 0}, true);
            req.push_static_buffer(r, 0, parameter_data.data(), n);
            if (req.id() == 0x000D) has_parameter = false;
            LOG("apt: %sParameter -> signal %u from %#x", req.id() == 0x000D ? "Receive" : "Glance", signal, sender);
            break;
        }
        case 0x000F: // CancelParameter -> whether there was one
            reply_word(req, has_parameter);
            has_parameter = false;
            break;
        case 0x0013: reply_word(req, preparation); break; // GetPreparationState
        case 0x0014:                                      // SetPreparationState(state)
            preparation = req.arg(0);
            req.reply(1, 0);
            break;
        case 0x0015: // PrepareToStartApplication(title id, media, flags)
            LOG("apt: PrepareToStartApplication(%08x%08x, media %u)", req.arg(1), req.arg(0), req.arg(2));
            to_start = uint64_t(req.arg(1)) << 32 | req.arg(0);
            req.reply(1, 0);
            break;
        case 0x0016: // PreloadLibraryApplet(app id)
        case 0x0018: // PrepareToStartLibraryApplet(app id)
        case 0x0019: // PrepareToStartSystemApplet(app id)
            LOG("apt: %s(%#x)", req.id() == 0x16 ? "PreloadLibraryApplet" : req.id() == 0x18
                ? "PrepareToStartLibraryApplet" : "PrepareToStartSystemApplet", req.arg(0));
            if (req.id() == 0x18) library_applet = req.arg(0);
            req.reply(1, 0);
            break;
        case 0x001E: // StartLibraryApplet(app id, parameter size): it ends at once, with nothing to return
        { // the parameter tells what it was for (the error applet's: its error code)
            // the real one, over the menu (the eShop's, 0x407, updates a game: "Nueva actualización")
            LibraryApplet start{};
            start.app = req.arg(0), start.caller = APPID_HOMEMENU;
            const uint32_t whole = req.in[5] ? std::min<uint32_t>(req.arg(1), 0x1000) : 0;
            start.parameter = whole ? mem::ptr(req.in[6]) : nullptr, start.parameter_size = whole;
            auto block = kernel::get<kernel::SharedMemory>(req.in[4]);
            if (block && block->mapped && block->address) start.block = mem::ptr(block->address), start.block_size = block->size;
            start.capture_info = capture_request.data(), start.capture_info_size = capture_request.size();
            if (launch::library_applet(start)) {
                LOG("apt: StartLibraryApplet(%#x, %#x bytes): it runs over the HOME Menu", req.arg(0), whole);
                library_block = block;
                req.reply(1, 0);
                break;
            }
            const uint32_t size = req.in[5] ? std::min<uint32_t>(req.arg(1), 0x40) : 0;
            std::string bytes;
            char byte[4];
            for (uint32_t i = 0; i < size; i++) std::snprintf(byte, sizeof byte, "%02x", mem::ptr(req.in[6])[i]), bytes += byte;
            LOG("apt: StartLibraryApplet(%#x, %s): not available", req.arg(0), bytes.c_str());
            library_applet = 0;
            req.reply(1, 0);
            send(req.arg(0), SIGNAL_WAKEUP_BY_EXIT);
            break;
        }
        case 0x001F: { // StartSystemApplet(app id, parameter size, handle, parameter): the menu ends next
            const uint32_t size = req.in[5] ? std::min<uint32_t>(req.arg(1), 0x1000) : 0;
            std::string bytes;
            char byte[4];
            for (uint32_t i = 0; i < std::min<uint32_t>(size, 0x40); i++)
                std::snprintf(byte, sizeof byte, "%02x", mem::ptr(req.in[6])[i]), bytes += byte;
            LOG("apt: StartSystemApplet(%#x, %#x bytes: %s)", req.arg(0), size, bytes.c_str());
            launch::system_applet(req.arg(0), size ? mem::ptr(req.in[6]) : nullptr, size);
            req.reply(1, 0);
            break;
        }
        case 0x001A: // PrepareToStartNewestHomeMenu: success would make this menu give way to a newer one
            req.reply(1, 0, ERR_ALREADY_NEWEST);
            break;
        case 0x001B: // StartApplication(parameter size, hmac size, paused, buffers)
            LOG("apt: StartApplication(%08x%08x, parameter %#x)", uint32_t(to_start >> 32), uint32_t(to_start),
                req.arg(0));
            launch::request(to_start);
            req.reply(1, 0);
            break;
        case 0x001C: // WakeupApplication: the logo has faded out, the application takes the screens
            LOG("apt: WakeupApplication");
            launch::wakeup();
            req.reply(1, 0);
            break;
        case 0x0021: // OrderToCloseApplication: the suspended application closes
            LOG("apt: OrderToCloseApplication");
            launch::close();
            req.reply(1, 0);
            break;
        case 0x0023: // PrepareToJumpToApplication(exiting)
            LOG("apt: PrepareToJumpToApplication(%u)", req.arg(0));
            req.reply(1, 0);
            break;
        case 0x0024: // JumpToApplication(parameter size, handle, parameter): back to the suspended application
            LOG("apt: JumpToApplication(parameter %#x)", req.arg(0));
            forget_returning_applet();
            launch::resume();
            req.reply(1, 0);
            break;
        case 0x002D: // PrepareToLeaveHomeMenu: the HOME button (or "Reanudar") over the suspended application
            LOG("apt: PrepareToLeaveHomeMenu");
            req.reply(1, 0);
            break;
        case 0x002E: // LeaveHomeMenu(parameter size, handle, parameter): back to the suspended application
            LOG("apt: LeaveHomeMenu(parameter %#x)", req.arg(0));
            forget_returning_applet();
            launch::resume();
            req.reply(1, 0);
            break;
        case 0x0041:   // ReceiveCaptureBufferInfo(size) -> size, the application's capture info
        case 0x004A: { // GetCaptureInfo(size) -> the application's capture info
            LOG("apt: %s(%#x)", req.id() == 0x41 ? "ReceiveCaptureBufferInfo" : "GetCaptureInfo", req.arg(0));
            home_write_capture();
            const uint32_t info[8] = {CAPTURE_TOP_SIZE + CAPTURE_BOTTOM_SIZE, 0,
                                      0, 0, CAPTURE_FORMAT_BGR8, // offsets from CAPTURE_ADDRESS
                                      CAPTURE_TOP_SIZE, CAPTURE_TOP_SIZE, CAPTURE_FORMAT_BGR8};
            const uint32_t size = std::min<uint32_t>(req.arg(0), sizeof info);
            if (req.id() == 0x41) {
                auto r = req.reply(2, 2);
                r.push(size);
                req.push_static_buffer(r, 0, info, size);
            } else {
                auto r = req.reply(1, 2);
                req.push_static_buffer(r, 0, info, size);
            }
            break;
        }
        case 0x0040: { // SendCaptureBufferInfo(size, info): where the menu's screens go, for a library applet
            const uint32_t n = std::min<uint32_t>(req.arg(0), 0x40);
            capture_request.assign(mem::ptr(req.in[3]), mem::ptr(req.in[3]) + n);
            req.reply(1, 0);
            break;
        }
        case 0x0017: // FinishPreloadingLibraryApplet(app id)
        case 0x003E: // ReplySleepQuery
        case 0x003F: // ReplySleepNotificationComplete
        case 0x0043: // NotifyToWait(app id)
        case 0x004C: // SetFatalErrDispMode
        case 0x0055: // SetScreencapPostPermission
            req.reply(1, 0);
            break;
        case 0x0044: reply_shared_font(req); break; // GetSharedFont
        case 0x004B: { // AppletUtility(utility, input size, output size, input) -> result, output
            LOG("apt: AppletUtility(%u, in %#x, out %#x)", req.arg(0), req.arg(1), req.arg(2));
            uint32_t out_size = std::min<uint32_t>(req.arg(2), 0x100);
            uint8_t zeros[0x100] = {};
            auto r = req.reply(2, 2);
            r.push(kernel::RESULT_OK);
            req.push_static_buffer(r, 0, zeros, out_size);
            break;
        }
        case 0x004F: // SetApplicationCpuTimeLimit(fixed, percent)
            cpu_time_limit = req.arg(1);
            req.reply(1, 0);
            break;
        case 0x0050: reply_word(req, cpu_time_limit); break; // GetApplicationCpuTimeLimit
        case 0x0101:                                         // GetTargetPlatform: 1 = a New 3DS
        case 0x0102: reply_word(req, new_3ds() ? 1 : 0); break; // CheckNew3DS (console_model.cpp)
        case 0x0103: reply_word(req, 0); break;              // GetApplicationRunningMode: no application
        // IsStandardMemoryLayout: yes (0 = "can't use Miiverse with the suspended program", even with none)
        case 0x0104: reply_word(req, 1); break;
        case 0x0105: // IsTitleAllowed(title id, media, remaster version). Asked when a title is opened, with the
                     // grid still in sight. No: it has to be prepared first, and the menu shows its progress
            reply_word(req, title_dialog::prepare(uint64_t(req.arg(1)) << 32 | req.arg(0)) ? 0 : 1);
            break;
        default:
            if (!apt_common::handle(req, 0x0004003000008F02ULL)) unimplemented(*this, req);
        }
    }
};

std::shared_ptr<AptSystem> apt;
} // namespace

void home_application_exited() {
    std::unique_lock lk(kernel::k().lock);
    LOG("apt: the application closed");
    apt->send(APPID_APPLICATION, SIGNAL_WAKEUP_BY_EXIT);
}

// the library applet over the menu has ended (host thread): its block and its parameter come back
void home_library_result(const LibraryApplet *result) {
    std::unique_lock lk(kernel::k().lock);
    AptSystem &a = *apt;
    if (a.library_block && a.library_block->mapped && result->block)
        std::memcpy(mem::ptr(a.library_block->address), result->block, std::min<size_t>(result->block_size, a.library_block->size));
    LOG("apt: library applet %#x has ended (%zu bytes back)", result->app, result->parameter_size);
    a.library_applet = 0;
    a.send(result->app, SIGNAL_WAKEUP_BY_EXIT);
    a.parameter_data.assign(result->parameter, result->parameter + result->parameter_size);
    a.parameter_object = std::exchange(a.library_block, nullptr);
}

void home_application_suspended() {
    std::unique_lock lk(kernel::k().lock);
    LOG("apt: the application is suspended: the HOME Menu wakes up over it");
    forget_returning_applet();
    apt->send(APPID_APPLICATION, SIGNAL_WAKEUP_TO_JUMP_HOME);
}

void home_notify(uint32_t what) {
    std::unique_lock lk(kernel::k().lock);
    LOG("apt: notification %u", what);
    // the same one twice in a row (HOME pressed again before the menu saw it) is one
    if (!apt->notifications.empty() && apt->notifications.back() == what) return;
    apt->notifications.push_back(what);
    apt->notification->signal();
}

void register_home_apt() {
    apt = std::make_shared<AptSystem>();
    register_service({"APT:A", "APT:U", "APT:S"}, apt);
}

} // namespace hle
