// ManualApplet.dll: the real USA Instruction Manual applet (0004003000009202), recompiled. The HOME
// Menu starts it as a system applet (APT StartSystemApplet) with a parameter that names the title whose
// e-manual to show; it reads that title's icon and its manual (content 1) through the NCCH archive
// (fs, titles.h). When it closes, the host starts the menu again.
// The same program runs the HOME Menu's other system applets (applets/<title id>.dll: Game Notes,
// Friend List, Notifications, Miiverse), built with APPLET_TITLE, APPLET_APP and APPLET_NAME, and the
// library applets (the software keyboard, the error display), which run over the program that starts
// them (ModuleHost::library): that one stands still, and gets their parameter and memory block back.
#include "program.h"

#include "am_titles.h"
#include "capture.h"

#include "hle/service.h"
#include "host.h"
#include "log.h"
#include "memory.h"
#include "apt_common.h"
#include "swkbd_keys.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#ifndef APPLET_TITLE
#define APPLET_TITLE 0x0004003000009202ULL
#define APPLET_APP 0x115
#define APPLET_NAME "USA Instruction Manual applet"
#endif

namespace frontend {
extern bool publish_screens; // prepare_runtime.py: published_screens
}

namespace program {
const uint64_t ID = APPLET_TITLE;
const char *const NAME = APPLET_NAME;
}

namespace hle {
void reply_shared_font(Request &req); // src/shared_font.cpp

namespace {

constexpr uint32_t APPID_NONE = 0, APPID_HOMEMENU = 0x101, APPID_MANUAL = APPLET_APP; // this applet's
constexpr uint32_t APPID_APPLICATION = 0x300;
constexpr uint32_t SIGNAL_WAKEUP = 1;
constexpr uint32_t ERR_NO_PARAMETER = 0xC8A0CFEF, ERR_NO_APPLET = 0xC880CFFA;
constexpr uint32_t POSITION_SYSTEM = 2;

std::vector<uint8_t> start_parameter; // from the HOME Menu, through the host
const ModuleHost *host_program = nullptr;
uint64_t suspended_title = 0; // the application that stands still, if any

// As a library applet: what the program that started it gave (ModuleHost::library, copied)
struct Library {
    uint32_t caller = 0;
    std::vector<uint8_t> block, capture_info, top, bottom;
} library;
bool is_library = false;

// As a system applet: the screens of what was in front of it (the HOME Menu's), which the amiibo
// settings draw behind theirs. Kept until it asks for them: its memory may not be there yet
std::mutex behind_lock;
std::vector<uint8_t> behind_top, behind_bottom;
constexpr uint32_t CAPTURE_ADDRESS = 0x1F500000; // in VRAM, where APT leaves them
constexpr uint32_t SIGNAL_REQUEST = 2, SIGNAL_RESPONSE = 3, SIGNAL_MESSAGE = 5, SIGNAL_WAKEUP_BY_EXIT = 10,
                   SIGNAL_SYSTEM_REQUEST = 16;

// APT as a system applet sees it: the HOME Menu has started it, and wakes it up with its parameter
struct AptApplet : Service {
    std::shared_ptr<kernel::Mutex> lock = std::make_shared<kernel::Mutex>();
    std::shared_ptr<kernel::Event> notification =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "APT notification");
    std::shared_ptr<kernel::Event> parameter_event =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "APT parameter");
    bool woken = false, has_parameter = false;
    uint32_t sender = APPID_NONE, signal = 0;
    std::vector<uint8_t> data; // of the pending parameter
    std::deque<uint32_t> notifications; // pending, oldest first
    std::shared_ptr<kernel::Object> parameter_object; // the handle the pending parameter carries
    uint32_t library_applet = 0; // prepared to start (it runs over this one, or ends at once)
    std::vector<uint8_t> capture_request; // the last Request's (CaptureBufferInfo)
    std::shared_ptr<kernel::SharedMemory> library_block; // the running library applet's
    std::shared_ptr<kernel::SharedMemory> given_block; // as a library applet: the caller's, here

    AptApplet() : Service("APT") {}

    void send(uint32_t from, uint32_t what, std::vector<uint8_t> bytes) {
        sender = from, signal = what, data = std::move(bytes), has_parameter = true;
        parameter_object.reset();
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
            break;
        }
        case 0x0003: // Enable(attributes): the menu's parameter wakes the applet up
            LOG("apt: Enable(%#x)", req.arg(0));
            req.reply(1, 0);
            if (!woken) {
                woken = true;
                if (!is_library) send(APPID_HOMEMENU, SIGNAL_WAKEUP, start_parameter);
                else { // as on the console: the caller asks for its capture memory first
                    std::vector<uint8_t> info = library.capture_info;
                    if (info.size() < sizeof(capture::Info)) {
                        const capture::Info d = capture::default_info();
                        info.assign(reinterpret_cast<const uint8_t *>(&d), reinterpret_cast<const uint8_t *>(&d + 1));
                    }
                    send(library.caller, SIGNAL_REQUEST, std::move(info));
                }
            }
            break;
        case 0x0004: // Finalize(app id)
            LOG("apt: Finalize(%#x)", req.arg(0));
            req.reply(1, 0);
            break;
        case 0x0005: { // GetAppletManInfo(position) -> active position; requested, HOME Menu and active app ids
            auto r = req.reply(5, 0);
            r.push(POSITION_SYSTEM);
            r.push(req.arg(0) == POSITION_SYSTEM ? APPID_MANUAL : APPID_NONE);
            r.push(APPID_HOMEMENU);
            r.push(APPID_MANUAL);
            break;
        }
        case 0x0006: { // GetAppletInfo(app id) -> title id, media, registered, loaded, attributes
            const uint32_t app = req.arg(0);
            if (library_applet && app == library_applet) {
                // preloaded (0x16): the program asks until it is registered and loaded. The host loads
                // it when it starts
                auto r = req.reply(7, 0);
                r.push64(0x0004003000000000ULL);
                r.push(0); // NAND
                r.push(1);
                r.push(1);
                r.push(3); // a library applet's position
                break;
            }
            // the program that stands still under the HOME Menu (the game notes show its screens)
            if (app == APPID_APPLICATION && suspended_title) {
                const titles::Title *found = titles::find(suspended_title);
                auto r = req.reply(7, 0);
                r.push64(suspended_title);
                r.push(found ? found->media : titles::MEDIA_SD);
                r.push(1);
                r.push(0); // not "loaded" (loaded and not started yet): with it the game notes see no suspended program
                r.push(0); // an application's position
                break;
            }
            if (app != APPID_HOMEMENU && app != APPID_MANUAL && !(is_library && app == library.caller)) {
                req.reply(1, 0, ERR_NO_APPLET);
                break;
            }
            auto r = req.reply(7, 0);
            r.push64(app == APPID_HOMEMENU ? 0x0004003000008F02 : program::ID);
            r.push(0); // NAND
            r.push(1);
            r.push(1);
            r.push(POSITION_SYSTEM);
            break;
        }
        case 0x0009: // IsRegistered
            reply_word(req, req.arg(0) == APPID_HOMEMENU || req.arg(0) == APPID_MANUAL ||
                                (suspended_title && req.arg(0) == APPID_APPLICATION) ||
                                (library_applet && req.arg(0) == library_applet) ||
                                (is_library && req.arg(0) == library.caller));
            break;
        case 0x0040: { // SendCaptureBufferInfo(size, info): before it starts a library applet
            const uint32_t size = std::min<uint32_t>(req.arg(0), 0x40);
            capture_request.assign(mem::ptr(req.in[3]), mem::ptr(req.in[3]) + size);
            req.reply(1, 0);
            break;
        }
        case 0x0041: { // ReceiveCaptureBufferInfo(size) -> size, the caller's capture info: where each
                       // screen is in the capture memory (all zeros: the upper one read from the lower's)
            std::vector<uint8_t> info = library.capture_info;
            if (info.size() < sizeof(capture::Info)) {
                const capture::Info d = capture::default_info();
                info.assign(reinterpret_cast<const uint8_t *>(&d), reinterpret_cast<const uint8_t *>(&d + 1));
            }
            const uint32_t size = std::min<uint32_t>(req.arg(0), uint32_t(info.size()));
            auto r = req.reply(2, 2);
            r.push(size);
            req.push_static_buffer(r, 0, info.data(), size);
            break;
        }
        case 0x004A: { // GetCaptureInfo(size) -> where the screens captured in VRAM are
            const capture::Info info = capture::default_info();
            {
                std::lock_guard lk(behind_lock);
                if (!behind_top.empty())
                    capture::put(info, behind_top.data(), behind_bottom.data(), mem::ptr(CAPTURE_ADDRESS), info.size);
                LOG("apt: GetCaptureInfo: %s", behind_top.empty() ? "no picture" : "the picture is in VRAM");
            }
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, &info, std::min<uint32_t>(req.arg(0), sizeof info));
            break;
        }
        case 0x0017: // FinishPreloadingLibraryApplet(app id)
            req.reply(1, 0);
            break;
        case 0x0025: // PrepareToCloseLibraryApplet(not paused, exiting, jump home)
            LOG("apt: PrepareToCloseLibraryApplet(%u, %u, %u)", req.arg(0), req.arg(1), req.arg(2));
            req.reply(1, 0);
            break;
        case 0x0028: { // CloseLibraryApplet(parameter size, handle, parameter): back to the caller
            const uint32_t size = req.in[4] ? std::min<uint32_t>(req.arg(0), 0x1000) : 0;
            std::vector<uint8_t> bytes(size);
            if (size) std::memcpy(bytes.data(), mem::ptr(req.in[5]), size);
            auto block = kernel::get<kernel::SharedMemory>(req.in[3]);
            if (!block || !block->mapped) block = given_block; // the one it was given, as it is now
            LibraryApplet result{};
            result.app = APPID_MANUAL, result.caller = library.caller;
            result.parameter = bytes.data(), result.parameter_size = size;
            if (block && block->mapped && block->address)
                result.block = mem::ptr(block->address), result.block_size = block->size;
            LOG("apt: CloseLibraryApplet(%#x bytes, block %#x bytes)", size, unsigned(result.block_size));
            if (is_library) host_program->library_done(&result);
            req.reply(1, 0);
            break;
        }
        case 0x0016: // PreloadLibraryApplet(app id)
        case 0x0018: // PrepareToStartLibraryApplet(app id): the error display (0x406) and the like
            library_applet = req.arg(0);
            LOG("apt: Prepare library applet %#x", library_applet);
            req.reply(1, 0);
            break;
        case 0x001E: { // StartLibraryApplet(app id, size, handle, parameter): over this one, or it ends at once
            const uint32_t size = req.in[5] ? std::min<uint32_t>(req.arg(1), 0x1000) : 0;
            std::vector<uint8_t> bytes(size);
            if (size) std::memcpy(bytes.data(), mem::ptr(req.in[6]), size);
            if (host_program->library_applet) {
                auto block = kernel::get<kernel::SharedMemory>(req.in[4]);
                LibraryApplet start{};
                start.app = req.arg(0), start.caller = APPID_MANUAL;
                start.parameter = bytes.data(), start.parameter_size = size;
                if (block && block->mapped && block->address)
                    start.block = mem::ptr(block->address), start.block_size = block->size;
                start.capture_info = capture_request.data(), start.capture_info_size = capture_request.size();
                if (host_program->library_applet(&start)) {
                    LOG("apt: StartLibraryApplet(%#x, %#x bytes): it runs over this applet", req.arg(0), size);
                    library_block = block;
                    req.reply(1, 0);
                    break;
                }
            }
            LOG("apt: StartLibraryApplet(%#x, %#x bytes): not available", req.arg(0), size);
            if (std::getenv("HOME_LIBRARY_APPLET_LOG"))
                for (uint32_t at = 0; at < size; at += 32) {
                    std::string line;
                    for (uint32_t i = at; i < std::min(size, at + 32); i++) {
                        char hex[4];
                        std::snprintf(hex, sizeof hex, "%02x", bytes[i]);
                        line += hex;
                    }
                    LOG("apt:   %04x %s", at, line.c_str());
                }
            // the error display (errorConf): as if its message had been read and closed (returnCode
            // ERROR_SUCCESS at 0xF70; it comes as -1, unknown, and the program takes it for a failure)
            if (req.arg(0) == 0x406 && size >= 0xF74) {
                const int32_t success = 1;
                std::memcpy(bytes.data() + 0xF70, &success, 4);
            }
            req.reply(1, 0);
            send(req.arg(0), 10, std::move(bytes)); // WakeupByExit, with its parameter as it was
            library_applet = 0;
            break;
        }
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
        case 0x000C: { // SendParameter(source, destination, signal, size, handle, parameter)
            LOG("apt: SendParameter(from %#x to %#x, signal %u, %#x bytes)", req.arg(0), req.arg(1), req.arg(2),
                req.arg(3));
            const uint32_t size = req.in[7] ? std::min<uint32_t>(req.arg(3), 0x1000) : 0;
            std::vector<uint8_t> bytes(size);
            if (size) std::memcpy(bytes.data(), mem::ptr(req.in[8]), size);
            req.reply(1, 0);
            // a message between a library applet and its caller (the software keyboard's text check):
            // through the host, with the shared memory as it is now
            if (req.arg(2) == SIGNAL_MESSAGE && host_program->library_message &&
                ((is_library && req.arg(1) == library.caller) || (library_applet && req.arg(1) == library_applet))) {
                auto block = kernel::get<kernel::SharedMemory>(req.in[6]);
                if (!block || !block->mapped) block = is_library ? given_block : library_block;
                LibraryApplet message{};
                message.app = APPID_MANUAL, message.caller = is_library ? library.caller : APPID_MANUAL;
                message.parameter = bytes.data(), message.parameter_size = size;
                if (block && block->mapped && block->address)
                    message.block = mem::ptr(block->address), message.block_size = block->size;
                host_program->library_message(&message);
                break;
            }
            if (is_library && req.arg(1) == library.caller && req.arg(2) == SIGNAL_RESPONSE) {
                // the applet's capture memory: the caller's picture goes in, and the applet wakes up
                // with its parameter and the caller's memory block
                capture::Info info = capture::default_info();
                if (library.capture_info.size() >= sizeof info) std::memcpy(&info, library.capture_info.data(), sizeof info);
                auto capture_block = kernel::get<kernel::SharedMemory>(req.in[6]);
                if (capture_block && capture_block->mapped && capture_block->address && !library.top.empty())
                    capture::put(info, library.top.data(), library.bottom.data(), mem::ptr(capture_block->address),
                                 capture_block->size);
                LOG("apt: the caller's picture is in the applet's capture memory (%#x bytes)",
                    capture_block ? capture_block->size : 0);
                std::vector<uint8_t> given = start_parameter;
                send(library.caller, SIGNAL_WAKEUP, std::move(given));
                if (!library.block.empty()) {
                    auto block = std::make_shared<kernel::SharedMemory>();
                    block->size = uint32_t(library.block.size());
                    block->name = "library applet's parameter block";
                    block->initial = library.block;
                    parameter_object = block;
                    given_block = block;
                }
                break;
            }
            if (req.arg(2) == SIGNAL_SYSTEM_REQUEST) {
                // RequestForSysApplet: the applet waits until the one it names (the HOME Menu, or
                // itself as it starts: the amiibo settings) answers that the screens are captured
                send(req.arg(1), SIGNAL_RESPONSE, {});
                break;
            }
            if (library_applet && req.arg(1) == library_applet && req.arg(2) == 2) {
                // Request: the library applet answers with its capture memory (Response)
                capture_request = bytes;
                uint32_t capture = 0;
                if (size >= 4) std::memcpy(&capture, bytes.data(), 4);
                auto block = std::make_shared<kernel::SharedMemory>();
                block->size = std::clamp<uint32_t>(capture, 0x1000, 0x400000);
                block->name = "library applet capture";
                send(library_applet, 3, std::move(bytes));
                parameter_object = block;
            }
            break;
        }
        case 0x000D:   // ReceiveParameter(app id, buffer size)
        case 0x000E: { // GlanceParameter
            if (!has_parameter) {
                req.reply(1, 0, ERR_NO_PARAMETER);
                break;
            }
            const uint32_t size = std::min<uint32_t>(uint32_t(data.size()), req.arg(1));
            auto r = req.reply(4, 4);
            r.push(sender);
            r.push(signal);
            r.push(size);
            r.push_handles({parameter_object ? kernel::add_handle(parameter_object) : 0}, true);
            req.push_static_buffer(r, 0, data.data(), size);
            if (req.id() == 0x000D) has_parameter = false;
            LOG("apt: %sParameter -> signal %u from %#x, %u bytes", req.id() == 0x000D ? "Receive" : "Glance", signal,
                sender, size);
            break;
        }
        case 0x000F: // CancelParameter -> whether there was one
            reply_word(req, has_parameter);
            has_parameter = false;
            break;
        case 0x0019: // PrepareToStartSystemApplet(app id): the HOME Menu, on closing
            LOG("apt: PrepareToStartSystemApplet(%#x)", req.arg(0));
            req.reply(1, 0);
            break;
        case 0x001F: { // StartSystemApplet(app id, parameter size, handle, parameter): the applet ends next
            const uint32_t size = req.in[5] ? std::min<uint32_t>(req.arg(1), 0x1000) : 0;
            std::string bytes;
            char byte[4];
            for (uint32_t i = 0; i < std::min<uint32_t>(size, 0x40); i++)
                std::snprintf(byte, sizeof byte, "%02x", mem::ptr(req.in[6])[i]), bytes += byte;
            LOG("apt: StartSystemApplet(%#x, %#x bytes: %s)", req.arg(0), size, bytes.c_str());
            host_program->applet(req.arg(0), size ? mem::ptr(req.in[6]) : nullptr, size);
            req.reply(1, 0);
            break;
        }
        case 0x0026: // PrepareToCloseSystemApplet
            LOG("apt: PrepareToCloseSystemApplet");
            req.reply(1, 0);
            break;
        case 0x0029: // CloseSystemApplet(parameter size, handle, parameter): the HOME Menu comes back
            LOG("apt: CloseSystemApplet(%#x bytes)", req.arg(0));
            req.reply(1, 0);
            break;
        case 0x002B: // PrepareToJumpToHomeMenu
        case 0x002C: // JumpToHomeMenu
            LOG("apt: %sJumpToHomeMenu", req.id() == 0x2B ? "PrepareTo" : "");
            req.reply(1, 0);
            // The browser stays in the background on the console, until the menu needs its memory. Here
            // one system module runs at a time: it gets right away what it would get then (the order to
            // close, and to wake up because of it), and it saves and ends by itself
            if (req.id() == 0x2C && !is_library) {
                // each once the one before has been seen: first it sleeps, then it is ordered to close. A plain
                // wake-up: with WakeupByCancel (12) it doesn't take the GPU back, and its closing waits for it
                kernel::schedule_timer(100'000'000, [this] {
                    notifications.push_back(11);
                    notification->signal();
                    kernel::schedule_timer(50'000'000, [this] { send(APPID_HOMEMENU, SIGNAL_WAKEUP, {}); });
                });
            }
            break;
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
            if (req.arg(0) == 6) zeros[0] = 1; // TryLockTransition: locked (with 0 the browser never leaves with HOME)
            auto r = req.reply(2, 2);
            r.push(kernel::RESULT_OK);
            req.push_static_buffer(r, 0, zeros, out_size);
            break;
        }
        case 0x0101: // GetTargetPlatform: 1 = a New 3DS
        case 0x0102: // CheckNew3DS (console_model.cpp)
            reply_word(req, hle::new_3ds() ? 1 : 0);
            break;
        default:
            if (!apt_common::handle(req, program::ID)) unimplemented(*this, req);
        }
    }
};

// ns:c: the e-manual (special content) of a title is locked while it is shown; nothing to do here
struct NsC : Service {
    NsC() : Service("ns:c") {}
    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001: // LockSpecialContent(media, title id, content type)
        case 0x0002: // UnlockSpecialContent
            LOG("ns:c: %sSpecialContent(%08x%08x, media %u, type %u)", req.id() == 1 ? "Lock" : "Unlock", req.arg(2),
                req.arg(1), req.arg(0), req.arg(3) & 0xFF);
            req.reply(1, 0);
            break;
        default: unimplemented(*this, req);
        }
    }
};

// am:sys: the installed titles (the Friend List and Notifications show their icons)
struct AmSys : Service {
    AmSys() : Service("am:sys") {}
    void handle(Request &req) override {
        if (!am_titles::handle(req)) unimplemented(*this, req);
    }
};

std::shared_ptr<AptApplet> apt;
} // namespace

// the library applet this one started has ended (host thread): its block and its parameter
void applet_library_result(const LibraryApplet *result) {
    if (!apt) return;
    std::unique_lock lk(kernel::k().lock);
    auto &a = *apt;
    if (a.library_block && a.library_block->mapped && result->block)
        std::memcpy(mem::ptr(a.library_block->address), result->block,
                    std::min<size_t>(result->block_size, a.library_block->size));
    LOG("apt: library applet %#x has ended (%zu bytes back)", a.library_applet, result->parameter_size);
    a.send(a.library_applet, SIGNAL_WAKEUP_BY_EXIT,
           std::vector<uint8_t>(result->parameter, result->parameter + result->parameter_size));
    a.parameter_object = a.library_block;
    a.library_block.reset();
    a.library_applet = 0;
}

// a message from the library applet this one started, or from the caller of this one (host thread)
void applet_library_message(const LibraryApplet *message) {
    if (!apt) return;
    std::unique_lock lk(kernel::k().lock);
    auto &a = *apt;
    const auto &block = is_library ? a.given_block : a.library_block;
    if (block && block->mapped && block->address && message->block)
        std::memcpy(mem::ptr(block->address), message->block, std::min<size_t>(message->block_size, block->size));
    LOG("apt: message from %#x (%zu bytes)", message->app, message->parameter_size);
    a.send(message->app, SIGNAL_MESSAGE,
           std::vector<uint8_t>(message->parameter, message->parameter + message->parameter_size));
    a.parameter_object = block;
}

void register_program_services() {
    apt = std::make_shared<AptApplet>();
    register_service({"APT:A", "APT:U", "APT:S"}, apt);
    register_service({"ns:c"}, std::make_shared<NsC>());
    register_service({"am:sys"}, std::make_shared<AmSys>());
}

} // namespace hle

namespace program {

void attach(const ModuleHost *host) {
    hle::host_program = host;
    hle::suspended_title = host->suspended_title;
    // its screens, each on its own, for a library applet it starts (it draws over their capture)
    frontend::publish_screens = true;
    const uint8_t *p = host->parameter;
    hle::start_parameter.assign(p, p + host->parameter_size);
    if (const LibraryApplet *l = host->library) {
        hle::is_library = true;
        auto &to = hle::library;
        to.caller = l->caller;
        if (l->block) to.block.assign(l->block, l->block + l->block_size);
        if (l->capture_info) to.capture_info.assign(l->capture_info, l->capture_info + l->capture_info_size);
        if (l->capture_top) to.top.assign(l->capture_top, l->capture_top + size_t(CAPTURE_TOP_WIDTH) * CAPTURE_HEIGHT * 4);
        if (l->capture_bottom)
            to.bottom.assign(l->capture_bottom, l->capture_bottom + size_t(CAPTURE_BOTTOM_WIDTH) * CAPTURE_HEIGHT * 4);
        LOG("%s: a library applet over %#x (block %#zx bytes)", program::NAME, to.caller, to.block.size());
        if (program::ID == 0x000400300000C802ULL) // the software keyboard: the PC's keyboard types on it
            swkbd_keys::start(host->window, p, host->parameter_size);
    }
    std::string bytes;
    char byte[4];
    for (uint8_t b : hle::start_parameter) std::snprintf(byte, sizeof byte, "%02x", b), bytes += byte;
    LOG("%s: started with %s", program::NAME, bytes.c_str());
}

void notify(ModuleNotice what) {
    // the window closes: the applet is told the power button was pressed, then to close
    // the HOME button: it saves and goes back to the HOME Menu by itself
    if ((what != ModuleNotice::PowerButton && what != ModuleNotice::OrderToClose && what != ModuleNotice::HomeButton) || !hle::apt) return;
    std::unique_lock lk(kernel::k().lock);
    hle::apt->notifications.push_back(what == ModuleNotice::PowerButton ? 8 : what == ModuleNotice::HomeButton ? 1 : 11);
    hle::apt->notification->signal();
}

void capture(const uint8_t *top, const uint8_t *bottom) {
    std::lock_guard lk(hle::behind_lock);
    hle::behind_top.assign(top, top + size_t(CAPTURE_TOP_WIDTH) * CAPTURE_HEIGHT * 4);
    hle::behind_bottom.assign(bottom, bottom + size_t(CAPTURE_BOTTOM_WIDTH) * CAPTURE_HEIGHT * 4);
}

void library_result(const LibraryApplet *result) { hle::applet_library_result(result); }

void library_message(const LibraryApplet *message) { hle::applet_library_message(message); }

} // namespace program
