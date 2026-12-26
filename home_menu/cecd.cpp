// cecd:u / cecd:s: StreetPass (3dbrew: CECD Services). Replaces the runtime's.
//
// The files live where a console keeps them (data:/CEC/...), under <data>/cec/CEC:
//   MBoxList____                    the list of mailboxes
//   <id>/MBoxInfo____               a mailbox
//   <id>/InBox___/BoxInfo_____      its inbox, and _<message id> for each message
//   <id>/OutBox__/BoxInfo_____      its outbox, OBIndex_____ and _<message id>
//   <id>/MBoxData.0nn               the mailbox's data (icon 001, title 010...)
// <id> is the program's StreetPass id (8 hex digits); a message id is 8 bytes (16 hex digits here).
//
// Each session keeps the file it opened (Open, then Read/Write), as the console's cecd does. Open's
// flags (as the programs pass them): 2 read, 4 write, 8 create, 0x10 check. The files' formats and
// the rules are in streetpass.cpp. A PC has no console's wireless, so nobody passes by; what the
// exchange with a relay does (cecd:s 0x040A-0x0414: NetPass, and boss.cpp's own relay task) is whole.
#include "hle/service.h"
#include "kernel/kernel.h"
#include "dump.h"
#include "log.h"
#include "memory.h"
#include "platform.h"
#include "streetpass.h"

#include <SDL3/SDL_properties.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <vector>

namespace hle {
void news_streetpass(); // news.cpp

uint64_t boss_user_id();

namespace {

namespace fs = std::filesystem;
using namespace streetpass;

constexpr uint32_t OPEN_READ = 2, OPEN_WRITE = 4, OPEN_CREATE = 8;
constexpr uint32_t STATE_IDLE = 1, STATE_INACTIVE = 2; // GetCecdState, as NDM and the programs see it
constexpr uint32_t COMMAND_OVER_BOSS = 18;             // the wireless is lent to SpotPass or a relay

// An inbox's or outbox's BoxInfo holds its own size at +4, which the console's cecd fills in: the
// programs write it as 0 when they make their mailbox and compare it with the file's size the next
// time (NSMB2 gave up with svcBreak from its second start on). On reading too: some were kept with 0
void fill_size(uint32_t type, std::vector<uint8_t> &data) {
    if ((type != INBOX_INFO && type != OUTBOX_INFO) || data.size() < 0x20 || data[0] != 0x62 || data[1] != 0x62) return;
    const uint32_t size = uint32_t(data.size());
    std::memcpy(&data[4], &size, 4);
}

// before: one file per (id, type) in <data>/cec, <id>_<type>.bin
void move_old_files() {
    const fs::path old = platform::state_dir() / "cec";
    std::error_code ec;
    for (auto &e : fs::directory_iterator(old, ec)) {
        unsigned id = 0, type = 0;
        if (!e.is_regular_file() || std::sscanf(e.path().filename().string().c_str(), "%x_%u.bin", &id, &type) != 2)
            continue;
        const fs::path to = path_of(id, type);
        if (to.empty() || is_dir(type) || type == INBOX_MSG || type == OUTBOX_MSG) continue;
        if (!fs::exists(to)) {
            fs::create_directories(to.parent_path());
            fs::rename(e.path(), to, ec);
            LOG("cecd: %s moved to %s", e.path().filename().string().c_str(), to.string().c_str());
        }
    }
}

struct Buffer {
    uint32_t desc, addr;
    uint32_t size() const { return desc >> 4; }
};

// the mapped buffers of a request, in order
std::vector<Buffer> buffers(const Request &req) {
    std::vector<Buffer> out;
    const uint32_t normals = req.normal_count(), translates = req.header() & 0x3F;
    for (uint32_t i = 1 + normals; i < 1 + normals + translates && i + 1 < 64;) {
        const uint32_t d = req.in[i];
        if (d & 8) out.push_back({d, req.in[i + 1]}), i += 2;
        else if ((d & 0xE) == 0) i += 2 + ((d & 0x20) ? 0 : (d >> 26)); // handles, process id
        else i += 2;                                                     // static
    }
    return out;
}

std::vector<uint8_t> bytes_of(const Buffer &b, uint32_t size) {
    size = std::min(size, b.size());
    return size ? std::vector<uint8_t>(mem::ptr(b.addr), mem::ptr(b.addr) + size) : std::vector<uint8_t>{};
}

struct Opened {
    uint32_t id = 0, type = 0, flags = 0;
    fs::path path;
};

struct Cecd : Service {
    std::shared_ptr<kernel::Event> info = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "CECD info");
    std::shared_ptr<kernel::Event> info_sys =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "CECD info (system)");
    std::shared_ptr<kernel::Event> change =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "CECD state change");
    std::map<const void *, Opened> sessions;
    bool moved = false;
    uint32_t state = STATE_IDLE;
    std::unique_ptr<Exchange> exchange;
    std::array<uint8_t, 0x14> last_info{}; // what GetCecInfoBuffer tells: kind, mailbox, message
    uint32_t chosen_box = 0;               // SetData 7: the message SetData 6 changes
    bool chosen_outbox = false;
    Bytes chosen;

    // a mailbox's file was written by its program
    static void written(uint32_t id, uint32_t type) {
        if (type == MBOX_INFO) list_mailbox(id);
        if (type == INBOX_INFO || type == OUTBOX_INFO) rebuild_box(id, type == OUTBOX_INFO);
    }
    // an arrival in this program (NetPass): the other modules of the window hear of it too
    void arrived(const Arrival &a) {
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        Sint64 id = 0;
        std::memcpy(&id, a.id.data(), 8);
        SDL_SetNumberProperty(g, "home.streetpass_box", a.box);
        SDL_SetNumberProperty(g, "home.streetpass_message", id);
        seen = SDL_GetNumberProperty(g, "home.streetpass_count", 0) + 1;
        SDL_SetNumberProperty(g, "home.streetpass_count", seen);
        tell(a);
    }
    void tell(const Arrival &a) {
        news_streetpass();
        last_info = {1, 1, 1, 1};
        std::memcpy(&last_info[4], &a.box, 4);
        std::memcpy(&last_info[8], a.id.data(), 8);
        info->signal();
        info_sys->signal();
    }
    void set_state(uint32_t s) {
        state = s;
        change->signal(); // also when it already was: NetPass waits 10 s for it otherwise
    }

    Cecd() : Service("cecd") {}
    ~Cecd() override { stop(); }

    // what the relay task brings (boss.cpp, in the menu's module) is told to every module's programs
    std::atomic<Sint64> seen{0};
    std::thread watch;
    std::mutex watch_lock;
    std::condition_variable watch_wake;
    bool stopping = false;
    void start_watch() {
        if (watch.joinable()) return;
        seen = SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.streetpass_count", 0);
        watch = std::thread([this] {
            const SDL_PropertiesID g = SDL_GetGlobalProperties();
            std::unique_lock lk(watch_lock);
            while (!watch_wake.wait_for(lk, std::chrono::milliseconds(500), [this] { return stopping; })) {
                const Sint64 now = SDL_GetNumberProperty(g, "home.streetpass_count", 0);
                if (now == seen) continue;
                seen = now;
                Arrival a;
                a.box = uint32_t(SDL_GetNumberProperty(g, "home.streetpass_box", 0));
                const Sint64 id = SDL_GetNumberProperty(g, "home.streetpass_message", 0);
                std::memcpy(a.id.data(), &id, 8);
                std::lock_guard klk(kernel::k().lock);
                tell(a);
            }
        });
    }
    void stop() {
        {
            std::lock_guard lk(watch_lock);
            stopping = true;
        }
        watch_wake.notify_all();
        if (watch.joinable()) watch.join();
    }

    // the reply, giving back the request's buffers
    static Request::Response answer(Request &req, uint32_t words, const std::vector<Buffer> &bufs,
                                    uint32_t result = kernel::RESULT_OK) {
        return req.reply(words, uint32_t(bufs.size() * 2), result);
    }
    static void give_back(Request::Response &r, const std::vector<Buffer> &bufs) {
        for (auto &b : bufs) r.push(b.desc), r.push(b.addr);
    }

    // MBoxData.050: the mailbox's program, which cecd writes when the program makes the mailbox. The HOME
    // Menu and Notifications find by it which icon to mark and whom a message is from. The mailboxes made
    // before this was known get it when their program opens them again
    static void note_owner(uint32_t box, uint32_t type, uint32_t flags) {
        constexpr uint32_t OWNER = 150;
        constexpr uint64_t NETPASS = 0x000400000f657400ull; // opens everybody's
        const uint64_t program = dump().program_id();
        const uint32_t high = uint32_t(program >> 32);
        const bool made = ((flags & 8) && type == MBOX_DIR) || ((flags & 4) && type == OWNER);
        if (!box || program == NETPASS || (high != 0x00040000 && program != 0x0004001000021800ull)) return;
        const fs::path file = path_of(box, OWNER);
        if (!made && (fs::exists(file) || !fs::exists(path_of(box, MBOX_INFO)))) return;
        write_file(file, reinterpret_cast<const uint8_t *>(&program), 8);
        LOG("cecd: mailbox %08x is of %016llx", box, (unsigned long long)program);
    }

    void handle(Request &req) override {
        Lock files;
        if (!moved) moved = true, move_old_files(), ensure_list(), start_watch();
        const auto bufs = buffers(req);
        static const bool log = std::getenv("HOME_CEC_LOG") != nullptr;
        if (log) {
            LOG("cecd: %04x %08x %08x %08x %08x (lr %08x)", req.id(), req.arg(0), req.arg(1), req.arg(2), req.arg(3),
                kernel::current_thread()->ctx.r[14]);
        }
        if (req.id() == 0x0001) note_owner(req.arg(0), req.arg(1), req.arg(2));
        if (req.id() == 0x0011 || req.id() == 0x0012) note_owner(req.arg(1), req.arg(2), req.arg(3));
        switch (req.id()) {
        case 0x0001: { // Open(id, path type, flags) -> size
            const uint32_t id = req.arg(0), type = req.arg(1), flags = req.arg(2);
            Opened o{id, type, flags, path_of(id, type)};
            uint32_t size = 0, result = kernel::RESULT_OK;
            if (o.path.empty()) {
                result = ERR_NO_DATA;
            } else if (is_dir(type)) {
                if (flags & OPEN_CREATE) fs::create_directories(o.path);
                if (!fs::is_directory(o.path)) result = ERR_NO_DATA;
                else
                    for (auto &e : fs::directory_iterator(o.path)) (void)e, size++;
            } else if (fs::exists(o.path)) {
                size = uint32_t(fs::file_size(o.path));
            } else if (flags & OPEN_CREATE) {
                write_file(o.path, nullptr, 0);
                if (type == OUTBOX_INDEX) rebuild_index(id), size = uint32_t(fs::file_size(o.path));
            } else {
                result = ERR_NO_DATA;
            }
            if (result == kernel::RESULT_OK) sessions[current_session] = o;
            auto r = req.reply(2, 0, result);
            r.push(size);
            break;
        }
        case 0x0002: { // Read(size, buffer) -> bytes read
            auto it = sessions.find(current_session);
            uint32_t n = 0, result = ERR_NO_DATA;
            if (it != sessions.end() && !bufs.empty() && fs::is_regular_file(it->second.path)) {
                auto data = read_file(it->second.path);
                fill_size(it->second.type, data);
                n = std::min({req.arg(0), bufs[0].size(), uint32_t(data.size())});
                if (n) std::memcpy(mem::ptr(bufs[0].addr), data.data(), n);
                result = kernel::RESULT_OK;
            }
            auto r = answer(req, 2, bufs, result);
            r.push(n);
            give_back(r, bufs);
            break;
        }
        case 0x0005: { // Write(size, buffer)
            auto it = sessions.find(current_session);
            uint32_t result = ERR_NO_DATA;
            if (it != sessions.end() && !is_dir(it->second.type) && !bufs.empty()) {
                auto data = bytes_of(bufs[0], req.arg(0));
                fill_size(it->second.type, data);
                write_file(it->second.path, data.data(), uint32_t(data.size()));
                written(it->second.id, it->second.type);
                result = kernel::RESULT_OK;
            }
            auto r = answer(req, 1, bufs, result);
            give_back(r, bufs);
            break;
        }
        case 0x0003:   // ReadMessage(id, outbox, id size, size; id, buffer) -> bytes read
        case 0x0004: { // ReadMessageWithHMAC(...; id, HMAC key, buffer)
            uint32_t n = 0, result = ERR_NO_DATA;
            if (bufs.size() >= 2) {
                const auto msg = bytes_of(bufs.front(), req.arg(2));
                const auto data = read_file(path_of(req.arg(0), req.arg(1) & 0xFF ? OUTBOX_MSG : INBOX_MSG, msg));
                if (!data.empty()) {
                    n = std::min({req.arg(3), bufs.back().size(), uint32_t(data.size())});
                    std::memcpy(mem::ptr(bufs.back().addr), data.data(), n);
                    result = kernel::RESULT_OK;
                }
            }
            auto r = answer(req, 2, bufs, result);
            r.push(n);
            give_back(r, bufs);
            break;
        }
        case 0x0006:   // WriteMessage(id, outbox, id size, size; message, id)
        case 0x0007: { // WriteMessageWithHMAC(...; message, HMAC key, id). An id of zeros gets a new one.
            // (the id is last here, and first in ReadMessage: seen in what the programs send)
            uint32_t result = ERR_NO_DATA;
            if (bufs.size() >= 2) {
                MessageId msg{};
                const auto given = bytes_of(bufs.back(), std::min<uint32_t>(req.arg(2), 8));
                std::copy(given.begin(), given.end(), msg.begin());
                Bytes key;
                if (req.id() == 7 && bufs.size() >= 3) key = bytes_of(bufs[1], 0x20);
                result = write_message(req.arg(0), req.arg(1) & 0xFF, msg, bytes_of(bufs.front(), req.arg(3)),
                                       key.empty() ? nullptr : &key);
                if (result != OK) { // programs stop at this (svcBreak): what they gave
                    const Bytes head = bytes_of(bufs.front(), std::min<uint32_t>(req.arg(3), 0x70));
                    std::string text;
                    char byte[4];
                    for (size_t i = 0; i < head.size(); i++) std::snprintf(byte, sizeof byte, i % 4 ? "%02x" : " %02x", head[i]), text += byte;
                    LOG("cecd: WriteMessage(%08x, %s, id %u bytes, %#x bytes) refused: %08x; %zu buffers, message%s", req.arg(0),
                        req.arg(1) & 0xFF ? "outbox" : "inbox", req.arg(2), req.arg(3), result, bufs.size(), text.c_str());
                }
                if (result == OK && bufs.back().size() >= 8) std::memcpy(mem::ptr(bufs.back().addr), msg.data(), 8);
            }
            auto r = answer(req, 1, bufs, result);
            give_back(r, bufs);
            break;
        }
        case 0x0008: { // Delete(id, path type, outbox, id size; id)
            const uint32_t type = req.arg(1);
            Bytes msg;
            if (!bufs.empty()) msg = bytes_of(bufs[0], req.arg(3));
            if (type == INBOX_MSG || type == OUTBOX_MSG) {
                delete_message(req.arg(0), type == OUTBOX_MSG, msg);
            } else if (const fs::path p = path_of(req.arg(0), type, msg); !p.empty() && type != MBOX_LIST && type != ROOT_DIR) {
                std::error_code ec;
                fs::remove_all(p, ec);
                if (type == MBOX_DIR || type == MBOX_INFO) unlist_mailbox(req.arg(0));
            }
            auto r = answer(req, 1, bufs);
            give_back(r, bufs);
            break;
        }
        case 0x0009: { // SetData(id, size, option; buffer)
            const uint32_t id = req.arg(0), option = req.arg(2);
            const Bytes data = bufs.empty() ? Bytes{} : bytes_of(bufs[0], req.arg(1));
            uint32_t result = OK;
            switch (option) {
            case 0: rebuild_index(id); break;
            case 1:
            case 3: index_message(id, data, false); break;
            case 2: index_message(id, data, true); break;
            case 6: result = replace_body(chosen_box, chosen_outbox, chosen, data); break;
            case 7: // the message (id, outbox) the next 6 changes
                if (data.size() < 9) result = ERR_SIZE;
                else chosen_box = id, chosen.assign(data.begin(), data.begin() + 8), chosen_outbox = data[8] != 0;
                break;
            default: break; // 4: commit; 5: the mailboxes changed
            }
            auto r = answer(req, 1, bufs, result);
            give_back(r, bufs);
            break;
        }
        case 0x000A: { // ReadData/GetSystemInfo(size, info type, param size; param, buffer)
            if (!bufs.empty() && bufs.back().size()) {
                uint8_t *to = mem::ptr(bufs.back().addr);
                const uint32_t size = std::min(bufs.back().size(), req.arg(0));
                std::memset(to, 0, size);
                if (req.arg(1) == 1 && size >= 2) to[0] = to[1] = 0x7F; // the agreed EULA's version
                if (req.arg(1) == 2 && size >= 1) to[0] = 1;            // agreed
                // 3: StreetPass not restricted by the parental controls
            }
            auto r = answer(req, 1, bufs);
            give_back(r, bufs);
            break;
        }
        case 0x000B:   // Start(command)
        case 0x000C: { // Stop(command): what is over the wireless stops at once
            set_state(req.arg(0) == COMMAND_OVER_BOSS ? STATE_INACTIVE : STATE_IDLE);
            auto r = answer(req, 1, bufs);
            give_back(r, bufs);
            break;
        }
        case 0x000D: { // GetCecInfoBuffer(size, ?; buffer): what the info event was for
            if (!bufs.empty()) {
                const uint32_t size = std::min(bufs.back().size(), req.arg(0));
                std::memset(mem::ptr(bufs.back().addr), 0, size);
                std::memcpy(mem::ptr(bufs.back().addr), last_info.data(), std::min<size_t>(size, last_info.size()));
            }
            auto r = answer(req, 1, bufs);
            give_back(r, bufs);
            break;
        }
        case 0x000E: { // GetCecdState
            auto r = req.reply(2, 0);
            r.push(state);
            break;
        }
        // ---- the exchange with a relay (SPR), one step after another ----
        case 0x040A: { // SprCreate
            exchange = std::make_unique<Exchange>(netpass_patch(0x2602));
            LOG("cecd: relay: %zu titles have something to exchange", exchange->to_send().size());
            for (auto &m : exchange->to_send()) LOG("cecd: relay:   %08x: method %u, %u bytes", m.title, m.method, m.size);
            auto r = req.reply(1, 0);
            break;
        }
        case 0x040B:   // SprInitialise
        case 0x040F:   // SprFinaliseSend
        case 0x0410:   // SprStartRecv
        case 0x0413: { // SprFinaliseRecv
            uint32_t result = ERR_WRONG_STATE;
            if (exchange) {
                if (req.id() == 0x040B) result = exchange->initialise();
                if (req.id() == 0x040F) result = exchange->finish_send();
                if (req.id() == 0x0410) result = exchange->start_receive();
                if (req.id() == 0x0413) result = exchange->finish_receive();
            }
            auto r = req.reply(1, 0, result);
            break;
        }
        case 0x040C: { // SprGetSendSlotsMetadata(size; buffer) -> how many: method, title, size (12 bytes each)
            uint32_t n = 0, result = ERR_WRONG_STATE;
            if (exchange && exchange->state() >= Exchange::SEND_READY && exchange->state() <= Exchange::RECEIVING && !bufs.empty()) {
                const uint32_t room = std::min(bufs[0].size(), req.arg(0)) / 12;
                for (auto &m : exchange->to_send()) {
                    if (n >= room) break;
                    mem::write32(bufs[0].addr + n * 12, m.method);
                    mem::write32(bufs[0].addr + n * 12 + 4, m.title);
                    mem::write32(bufs[0].addr + n * 12 + 8, m.size);
                    n++;
                }
                result = OK;
            }
            auto r = answer(req, 2, bufs, result);
            r.push(n);
            give_back(r, bufs);
            break;
        }
        case 0x040D: { // SprGetSlot(title, size; buffer)
            Bytes slot;
            uint32_t result = exchange ? exchange->slot(req.arg(0), slot) : ERR_WRONG_STATE;
            if (result == OK && (bufs.empty() || slot.size() > std::min(bufs[0].size(), req.arg(1)))) result = ERR_SIZE;
            if (result == OK && !slot.empty()) std::memcpy(mem::ptr(bufs[0].addr), slot.data(), slot.size());
            auto r = answer(req, 1, bufs, result);
            give_back(r, bufs);
            break;
        }
        case 0x040E: { // SprSetTitleSent(title, sent)
            auto r = req.reply(1, 0, exchange ? exchange->set_sent(req.arg(0), req.arg(1) & 0xFF) : ERR_WRONG_STATE);
            break;
        }
        case 0x0411: { // SprSetRecvSlotsMetadata(size; buffer)
            std::vector<Metadata> got;
            const Bytes b = bufs.empty() ? Bytes{} : bytes_of(bufs[0], req.arg(0));
            for (size_t i = 0; i + 12 <= b.size(); i += 12) {
                Metadata m;
                m.method = b[i];
                std::memcpy(&m.title, &b[i + 4], 4), std::memcpy(&m.size, &b[i + 8], 4);
                got.push_back(m);
            }
            auto r = answer(req, 1, bufs, exchange ? exchange->set_received(got) : ERR_WRONG_STATE);
            give_back(r, bufs);
            break;
        }
        case 0x0412: { // SprAddSlot(title, size...; buffer): what came for a title. The slot has its own size
            uint32_t result = ERR_WRONG_STATE;
            if (exchange && !bufs.empty()) {
                const size_t before = exchange->arrivals().size();
                result = exchange->add_slot(req.arg(0), bytes_of(bufs.back(), bufs.back().size()));
                const auto &all = exchange->arrivals();
                LOG("cecd: relay: %08x: %zu messages arrived (%08x)", req.arg(0), all.size() - before, result);
                for (size_t i = before; i < all.size(); i++) arrived(all[i]);
            }
            auto r = answer(req, 1, bufs, result);
            give_back(r, bufs);
            break;
        }
        case 0x0414: { // SprDone(successful)
            if (exchange) exchange->done(req.arg(0) & 0xFF);
            exchange.reset();
            auto r = req.reply(1, 0);
            break;
        }
        case 0x0415: { // the console's id for SpotPass and the relay -> u64
            const uint64_t id = boss_user_id();
            auto r = req.reply(3, 0);
            r.push(uint32_t(id)), r.push(uint32_t(id >> 32));
            break;
        }
        case 0x000F: { // GetCecInfoEventHandle
            start_watch();
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(info)});
            break;
        }
        case 0x0402: { // GetCecInfoEventHandleSys
            start_watch();
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(info_sys)});
            break;
        }
        case 0x0010: { // GetChangeStateEventHandle
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(change)});
            break;
        }
        case 0x0011: { // OpenAndWrite(size, id, path type, flags; process id, buffer)
            const fs::path p = path_of(req.arg(1), req.arg(2));
            uint32_t result = ERR_NO_DATA;
            if (!p.empty() && !is_dir(req.arg(2)) && !bufs.empty()) {
                auto data = bytes_of(bufs[0], req.arg(0));
                fill_size(req.arg(2), data);
                write_file(p, data.data(), uint32_t(data.size()));
                written(req.arg(1), req.arg(2));
                result = kernel::RESULT_OK;
            }
            auto r = answer(req, 1, bufs, result);
            give_back(r, bufs);
            break;
        }
        case 0x0012: { // OpenAndRead(size, id, path type, flags; process id, buffer) -> bytes read
            const fs::path p = path_of(req.arg(1), req.arg(2));
            uint32_t n = 0, result = ERR_NO_DATA;
            if (!p.empty() && fs::is_regular_file(p) && !bufs.empty()) {
                auto data = read_file(p);
                fill_size(req.arg(2), data);
                n = std::min({req.arg(0), bufs[0].size(), uint32_t(data.size())});
                if (n) std::memcpy(mem::ptr(bufs[0].addr), data.data(), n);
                result = kernel::RESULT_OK;
            }
            auto r = answer(req, 2, bufs, result);
            r.push(n);
            give_back(r, bufs);
            break;
        }
        case 0x001E: { // GetEventLog(offset, size; buffer) -> bytes: no events
            auto r = answer(req, 2, bufs);
            r.push(0);
            give_back(r, bufs);
            break;
        }
        case 0x001F: // GetEventLogStart
        case 0x0020: { // GetEventLogEntryCount
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        default: {
            static std::set<uint16_t> told;
            if (told.insert(req.id()).second)
                LOG("[missing] cecd command %#06x (header %08x): success, nothing to report", req.id(), req.header());
            auto r = answer(req, 1, bufs);
            give_back(r, bufs);
        }
        }
    }
};

} // namespace

// GenHashConsoleUnique with SpotPass's salt: the same for cecd:s 0x0415 and boss's X-Boss-Userid
uint64_t boss_user_id() {
    // of the console itself: platform::console_id() is another one in a program over the menu (it counts
    // as a second window), and the relay is refused if the menu's id isn't the one NetPass registered
    uint64_t id = platform::console_id();
    if (std::ifstream in(platform::state_dir() / "console_id"); in) {
        uint64_t kept = 0;
        if (in >> std::hex >> kept && kept) id = kept;
    }
    uint64_t h = id ^ (uint64_t(0x98000) << 20);
    h = (h ^ (h >> 31)) * 0x7FB5D329728EA185ull, h ^= h >> 27;
    return h & 0xFFFFFFFFFFFFFull;
}

static std::shared_ptr<Cecd> &cecd_instance() {
    static std::shared_ptr<Cecd> cecd;
    return cecd;
}
void register_cecd_service() {
    cecd_instance() = std::make_shared<Cecd>();
    register_service({"cecd:u", "cecd:s"}, cecd_instance());
}
// before the kernel stops (module.cpp)
void cecd_stop() {
    if (cecd_instance()) cecd_instance()->stop();
}

} // namespace hle
