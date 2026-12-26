// System services that a game may ask for and that have nothing to do here, answered as a console
// with nothing to report would (3dbrew: NEWS, QTM, NIM, NS and the rest of "Services"), so a newly
// installed game that uses one gets valid answers instead of zeros:
// - news:u/news:s: news.cpp
// - qtm:u/qtm:s/qtm:sp (New 3DS face tracking): nobody in front of the camera, not blacklisted
// - nim:s (eShop downloads): initialized, no tasks, no downloads; the console's shop account (shop_account.cpp)
// - cfg:nor (the DS settings in the flash memory): cfg_nor.h
// - ir:u (raw infrared): nothing received, nothing sent
// - mp:u (DS wireless), soc:P, nwm::INF, nwm::SOC (the system's network): idle
// - ns:p (reboot and shutdown from PTM): accepted
// A command not in a table answers success, gives back the mapped buffers of the request (as the
// kernel does with a reply), and is logged once with [missing].
#include "hle/service.h"
#include "cfg_nor.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"
#include "shop_account.h"
#include "wait_outside.h"

#include <SDL3/SDL_filesystem.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <cstring>
#include <map>
#include <set>
#include <vector>

namespace hle {
namespace {

struct Answer {
    uint32_t words = 0; // zero words after the result
    int events = 0;     // event handles after them
    uint32_t value = 0; // the first word, if words > 0
    uint32_t result = kernel::RESULT_OK;
};

struct Quiet : Service {
    std::map<uint16_t, Answer> table;
    std::map<uint16_t, std::vector<std::shared_ptr<kernel::Event>>> events;

    Quiet(const char *name, std::map<uint16_t, Answer> t) : Service(name), table(std::move(t)) {}

    // the mapped buffers (descriptors with bit 3) of the request, to give back
    std::vector<std::pair<uint32_t, uint32_t>> mapped(const Request &req) const {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        const uint32_t normals = req.normal_count(), translates = req.header() & 0x3F;
        for (uint32_t i = 1 + normals; i < 1 + normals + translates && i + 1 < 64;) {
            const uint32_t d = req.in[i];
            if (d & 8) out.push_back({d, req.in[i + 1]}), i += 2;
            else if ((d & 0xE) == 0) i += 2 + ((d & 0x20) ? 0 : (d >> 26)); // handles
            else i += 2;                                                     // static and PXI
        }
        return out;
    }

    void handle(Request &req) override {
        auto it = table.find(req.id());
        const auto buffers = mapped(req);
        if (name == "mcu::HWC" && req.id() == 0x0001) { // ReadRegister(register, size, buffer): a charged battery
            static const std::map<uint32_t, uint8_t> registers = {{0x00, 0x11}, {0x01, 0x25}, {0x0A, 25}, {0x0B, 100}, {0x0D, 0xD2}, {0x0F, 0x1E}};
            const uint32_t reg = req.in[1] & 0xFF, size = req.in[2];
            for (auto [d, a] : buffers)
                for (uint32_t i = 0; a && i < std::min(size, d >> 4); i++) {
                    const auto value = registers.find(reg + i);
                    *mem::ptr(a + i) = value == registers.end() ? 0 : value->second;
                }
            for (uint32_t i = 1; i < 0x40; i++) req.cmd[i] = 0;
            req.cmd[0] = 0x00010042;
            if (!buffers.empty()) req.cmd[2] = buffers[0].first, req.cmd[3] = buffers[0].second;
            return;
        }
        if (it == table.end()) {
            static std::set<std::pair<std::string, uint16_t>> told;
            if (told.insert({name, req.id()}).second)
                LOG("[missing] %s command %#06x (header %08x): success, nothing to report", name.c_str(), req.id(),
                    req.header());
            for (auto [d, a] : buffers) // what only the service writes: zeros
                if ((d & 0xF) == 0xC && a) std::memset(mem::ptr(a), 0, d >> 4);
            for (uint32_t i = 1; i < 0x40; i++) req.cmd[i] = 0;
            req.cmd[0] = uint32_t(req.id()) << 16 | 1 << 6;
            return;
        }
        const Answer &a = it->second;
        auto r = req.reply(1 + a.words, (a.events ? 1 + a.events : 0) + uint32_t(buffers.size() * 2), a.result);
        for (uint32_t i = 0; i < a.words; i++) r.push(i == 0 ? a.value : 0);
        if (a.events) {
            auto &list = events[req.id()];
            while (int(list.size()) < a.events)
                list.push_back(std::make_shared<kernel::Event>(kernel::ResetType::OneShot, name + " event"));
            r.push((uint32_t(a.events) - 1) << 26);
            for (auto &e : list) r.push(kernel::add_handle(e));
        }
        for (auto [d, b] : buffers) r.push(d), r.push(b);
    }
};

// nwm::SOC: the wireless card of the network's sockets; only its address is asked for (NetPass, 0x0008)
struct NwmSoc : Quiet {
    NwmSoc() : Quiet("nwm::SOC", std::map<uint16_t, Answer>{}) {}
    void handle(Request &req) override {
        if (req.id() != 0x0008) return Quiet::handle(req);
        uint8_t mac[6];
        std::memcpy(mac, mem::ptr(mem::SHARED_PAGE + 0x60), 6);
        // the user's console's (console_mac= in userdata/settings.ini), if it was given
        std::ifstream ini(std::filesystem::u8path(SDL_GetBasePath()) / "userdata" / "settings.ini");
        for (std::string line; std::getline(ini, line);) {
            if (line.rfind("console_mac=", 0) != 0) continue;
            std::string digits;
            for (char c : line.substr(12))
                if (std::isxdigit(uint8_t(c))) digits += c;
            if (digits.size() == 12)
                for (int i = 0; i < 6; i++) mac[i] = uint8_t(std::stoul(digits.substr(size_t(i) * 2, 2), nullptr, 16));
        }
        auto r = req.reply(1, 2);
        req.push_static_buffer(r, 0, mac, std::min<uint32_t>(req.arg(0), 6));
    }
};

// nim:s: the account the eShop asks for before it opens its session
struct NimShop : Quiet {
    explicit NimShop(std::map<uint16_t, Answer> t) : Quiet("nim:s", std::move(t)) {}

    static shop_account::Account account(Request &req) {
        return wait_outside(req, [] { return shop_account::get(); });
    }

    void handle(Request &req) override {
        if (req.id() == 0x0053) { // -> device id, account (0x20 bytes) and device token (0x28 bytes)
            const auto a = account(req);
            uint32_t words[0x14] = {};
            std::memcpy(words, &a.device_id, 8);
            std::memcpy(words + 2, a.id.data(), std::min<size_t>(a.id.size(), 0x1F));
            std::memcpy(words + 10, a.device_token.data(), std::min<size_t>(a.device_token.size(), 0x27));
            auto r = req.reply(1 + 0x14, 0, a.known ? kernel::RESULT_OK : NOT_CONNECTED);
            for (uint32_t w : words) r.push(w);
            return;
        }
        if (req.id() == 0x0057) { // ConnectNoTicketDownload(buffer, size; the buffer) -> the account's data in it
            const auto buffers = mapped(req);
            const auto a = account(req);
            // pointers in the program's own addresses: 0x00 account, 0x04 status, 0x14 country (0: none)
            const uint32_t at = req.arg(0), room = buffers.empty() ? 0 : std::min(req.arg(1), buffers[0].first >> 4);
            const bool ok = a.known && at && room >= 0x200;
            if (ok) {
                auto *p = static_cast<uint8_t *>(static_cast<void *>(mem::ptr(buffers[0].second)));
                std::memset(p, 0, 0x200);
                uint32_t next = 0x100;
                auto text = [&](uint32_t field, const std::string &s) {
                    const uint32_t where = at + next, n = uint32_t(std::min<size_t>(s.size(), 0x3F));
                    std::memcpy(p + field, &where, 4);
                    std::memcpy(p + next, s.data(), n);
                    next += 0x40;
                };
                text(0x00, a.id), text(0x04, a.status), text(0x14, a.country);
            }
            auto r = req.reply(2, uint32_t(buffers.size() * 2), ok ? kernel::RESULT_OK : NOT_CONNECTED);
            r.push(ok ? at : 0);
            for (auto [d, b] : buffers) r.push(d), r.push(b);
            return;
        }
        Quiet::handle(req);
    }

    static constexpr uint32_t NOT_CONNECTED = 0xC8A0D018; // the eShop's own result for "no connection" (0x1e9440)
};

// qtm: the head tracking data (0x40 bytes in the reply words): all zero = no face found
struct Qtm : Quiet {
    Qtm() : Quiet("qtm", {
                             {0x0003, {}},          // EnableManualIrLedControl
                             {0x0004, {}},          // DisableManualIrLedControl
                             {0x0005, {}},          // SetIrLedStatus
                             {0x0006, {1}},         // IsCurrentAppBlacklisted: no
                             {0x0401, {}},          // SetCentralBarrierPosition
                             {0x0402, {1, 0, 100}}, // GetCameraLux
                             {0x0403, {}},          // EnableAutoBarrierControl
                             {0x0404, {}},          // DisableAutoBarrierControl
                             {0x0405, {}},          // SetBarrierPosition
                             {0x0406, {1}},         // GetCurrentBarrierPosition
                             {0x0407, {}},          // SetIrLedStatusOverride
                             {0x0408, {}},          // SetCalibrationData
                             {0x0409, {1}},         // GetQtmStatus
                             {0x040A, {}},          // SetQtmStatus
                             {0x0801, {}},          // NotifyTopLcdModeChange
                             {0x0802, {}},          // NotifyTopLcdPowerOn
                             {0x0803, {1}},         // IsExpanderInUse: no
                             {0x0804, {}},          // NotifyTopLcdPowerOff
                         }) {}
    void handle(Request &req) override {
        if (req.id() == 0x0001 || req.id() == 0x0002) { // Get(Raw)TrackingDataEx(time) -> 0x40 bytes
            auto r = req.reply(1 + 0x10, 0);
            for (int i = 0; i < 0x10; i++) r.push(0);
            return;
        }
        Quiet::handle(req);
    }
};

} // namespace

void register_cecd_service(); // cecd.cpp
void register_news_service(); // news.cpp
void register_boss_service(); // boss.cpp
void register_motion();       // motion.cpp

void register_system_services() {
    register_cecd_service();
    register_news_service();
    register_boss_service();
    register_motion();
    register_service({"qtm:u", "qtm:s", "qtm:sp"}, std::make_shared<Qtm>());
    register_service({"nim:s"}, std::make_shared<NimShop>(std::map<uint16_t, Answer>{
                                                                     {0x0002, {}},     // CancelDownload
                                                                     {0x0003, {0x18}}, // GetProgress: nothing
                                                                     {0x0006, {1}},    // IsTaskRegistered: no
                                                                     {0x0008, {1}},    // GetTaskList: 0
                                                                     {0x000A, {1}},    // CheckSysupdateAvailableSOAP: no
                                                                     {0x000B, {}},     // SetAttribute
                                                                     {0x003C, {}},     // RegisterSelf
                                                                     {0x003F, {}},     // GetInitializeResult: done
                                                                 }));
    // the games' own shop for downloadable content: closed, nothing on sale (what is installed is am:app's)
    register_service({"nim:aoc"}, std::make_shared<Quiet>("nim:aoc", std::map<uint16_t, Answer>{
                                                                         {0x0004, {}},  // SetTin
                                                                         {0x0009, {1}}, // ListContentSetsEx: 0
                                                                         {0x0021, {}},  // Initialize
                                                                         {0x0022, {}},  // Finalize
                                                                         {0x0024, {2}}, // CalculateContentsRequiredSize: 0
                                                                     }));
    register_service({"cfg:nor"}, std::make_shared<CfgNor>());
    register_service({"mcu::HWC"}, std::make_shared<Quiet>("mcu::HWC", std::map<uint16_t, Answer>{
                                                                           {0x0004, {1, 0, 0xD2}}, // GetBatteryVoltage: 4.2 V
                                                                           {0x0005, {1, 0, 100}},  // GetBatteryLevel: 100 %
                                                                           {0x0006, {}}, {0x0007, {}}, {0x0008, {}}, {0x0009, {}}, {0x000A, {}}, // the lights: none here
                                                                           {0x000B, {1, 0, 0x3F}}, // GetSoundVolume: the slider all the way up
                                                                           {0x000C, {}}, {0x000D, {}}, // Set*ScreenFlicker
                                                                           {0x000E, {1, 0, 25}},   // GetBatteryTemperature: 25 degrees, as register 0x0A
                                                                           {0x0010, {1, 0, 0x11}}, // GetFwVerHigh: 1.37
                                                                           {0x0011, {1, 0, 0x25}}, // GetFwVerLow
                                                                       }));
    register_service({"ir:u"}, std::make_shared<Quiet>("ir:u", std::map<uint16_t, Answer>{
                                                                   {0x0001, {}},          // Initialize
                                                                   {0x0002, {}},          // Shutdown
                                                                   {0x0007, {1}},         // GetRecvTransferCount
                                                                   {0x0008, {1}},         // GetSendState
                                                                   {0x0009, {}},          // SetBitRate
                                                                   {0x000A, {1, 0, 4}},   // GetBitRate: 96000 bps
                                                                   {0x000B, {}},          // SetIRLEDState
                                                                   {0x000C, {1}},         // GetIRLEDRecvState
                                                                   {0x000D, {0, 1}},      // GetSendFinishedEvent
                                                                   {0x000E, {0, 1}},      // GetRecvFinishedEvent
                                                                   {0x000F, {1}},         // GetTransferState
                                                                   {0x0010, {1}},         // GetErrorStatus
                                                                   {0x0011, {}},          // SetSleepModeActive
                                                                   {0x0012, {}},          // SetSleepModeState
                                                               }));
    register_service({"nwm::INF"}, std::make_shared<Quiet>("nwm::INF", std::map<uint16_t, Answer>{
                                                                           {0x000B, {0, 1}}, // an event
                                                                       }));
    register_service({"nwm::SOC"}, std::make_shared<NwmSoc>());
    register_service({"mp:u"}, std::make_shared<Quiet>("mp:u", std::map<uint16_t, Answer>{}));
    register_service({"soc:P"}, std::make_shared<Quiet>("soc:P", std::map<uint16_t, Answer>{}));
    register_service({"ns:p"}, std::make_shared<Quiet>("ns:p", std::map<uint16_t, Answer>{
                                                                   {0x0001, {}}, // RebootSystem
                                                                   {0x0002, {}}, // ShutdownAsync
                                                               }));
}

} // namespace hle
