// news:u / news:s: the notifications (the HOME Menu's «Notificaciones», SpotPass and the ones programs
// add). There is no 3dbrew page for it; this follows what the programs pass (libctru's news.h and the
// HOME Menu's calls):
// - a notification is a header of 0x70 bytes, a message (UTF-16) and an optional image (JPEG/MPO);
//   header: +0 data set, +1 unread, +2 has a JPEG, +3 SpotPass, +4 opted out, +8 program id (u64),
//   +0x18 jump parameter (u64), +0x28 time (u64, ms since 1900), +0x30 title (32 UTF-16)
// - news:u AddNotification(header size, message size, image size; process id, header, message, image)
// - news:s reads and changes them by index: Get/SetNotificationHeader/Message/Image(index, size; buffer)
//   -> bytes; GetTotalNotifications; Get/SetNewsDBHeader (0x10 bytes, kept as given)
// They are kept in <data>/news: db.bin (the DB header) and <index>.hdr/.msg/.img, as the console keeps
// them in its system save data, so they survive a restart. At most 100: adding one more drops the oldest.
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"
#include "platform.h"
#include "console_clock.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <vector>

namespace hle {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t HEADER = 0x70, MAX = 100, MESSAGE_MAX = 0x1780, IMAGE_MAX = 0xC800 * 4;

struct Notification {
    std::vector<uint8_t> header, message, image;
};

fs::path dir() { return platform::state_dir() / "news"; }

std::vector<uint8_t> load(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

void store(const fs::path &p, const std::vector<uint8_t> &data) {
    fs::create_directories(p.parent_path());
    const fs::path tmp = fs::path(p).concat(".tmp");
    std::ofstream(tmp, std::ios::binary).write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
    std::error_code ec;
    fs::rename(tmp, p, ec);
}

struct Buffer {
    uint32_t desc, addr;
    uint32_t size() const { return desc >> 4; }
};

std::vector<Buffer> buffers(const Request &req) {
    std::vector<Buffer> out;
    const uint32_t normals = req.normal_count(), translates = req.header() & 0x3F;
    for (uint32_t i = 1 + normals; i < 1 + normals + translates && i + 1 < 64;) {
        const uint32_t d = req.in[i];
        if (d & 8) out.push_back({d, req.in[i + 1]}), i += 2;
        else if ((d & 0xE) == 0) i += 2 + ((d & 0x20) ? 0 : (d >> 26));
        else i += 2;
    }
    return out;
}

std::vector<uint8_t> take(const Buffer &b, uint32_t size) {
    size = std::min(size, b.size());
    return size ? std::vector<uint8_t>(mem::ptr(b.addr), mem::ptr(b.addr) + size) : std::vector<uint8_t>{};
}

uint64_t now_since_1900() {
    const auto now = console_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    utc.tm_isdst = -1;
    const int64_t offset = int64_t(t) - int64_t(std::mktime(&utc));
    const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    return uint64_t(ms + (offset + 2208988800ll) * 1000);
}

struct News : Service {
    std::vector<Notification> list;
    std::vector<uint8_t> db = std::vector<uint8_t>(0x10, 0);
    bool loaded = false;

    News() : Service("news") {}

    // The menu stays loaded under a game, which may add one of its own: the number of changes is the window's
    static constexpr const char *CHANGES = "home.news_changes";
    Sint64 changes = 0;
    void changed() {
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        changes = SDL_GetNumberProperty(g, CHANGES, 0) + 1;
        SDL_SetNumberProperty(g, CHANGES, changes);
    }

    // the DB header's flags (+1), as the console's news module sets them: bit 0, a notification came;
    // bit 1, a StreetPass message did. The Notifications applet clears them
    void flag(uint8_t bit) {
        load_all();
        if (db[1] & bit) return;
        db[1] |= bit;
        store(dir() / "db.bin", db);
        changed();
    }

    void load_all() {
        const Sint64 now = SDL_GetNumberProperty(SDL_GetGlobalProperties(), CHANGES, 0);
        if (loaded && now == changes) return;
        loaded = true, changes = now;
        list.clear();
        if (fs::exists(dir() / "db.bin")) db = load(dir() / "db.bin"), db.resize(0x10);
        for (uint32_t i = 0; i < MAX; i++) {
            const fs::path base = dir() / std::to_string(i);
            if (!fs::exists(fs::path(base).concat(".hdr"))) break;
            Notification n{load(fs::path(base).concat(".hdr")), load(fs::path(base).concat(".msg")),
                           load(fs::path(base).concat(".img"))};
            n.header.resize(HEADER);
            list.push_back(std::move(n));
        }
        LOG("news: %zu notifications", list.size());
    }

    void save(size_t from = 0) {
        for (size_t i = from; i < list.size(); i++) {
            changed();
            const fs::path base = dir() / std::to_string(i);
            store(fs::path(base).concat(".hdr"), list[i].header);
            store(fs::path(base).concat(".msg"), list[i].message);
            store(fs::path(base).concat(".img"), list[i].image);
        }
        std::error_code ec;
        for (size_t i = list.size(); i < MAX; i++) {
            const fs::path base = dir() / std::to_string(i);
            if (!fs::exists(fs::path(base).concat(".hdr"))) break;
            for (const char *e : {".hdr", ".msg", ".img"}) fs::remove(fs::path(base).concat(e), ec);
        }
    }

    // the part of a notification a command reads or writes: 0 header, 1 message, 2 image
    std::vector<uint8_t> *part(uint32_t index, int which) {
        if (index >= list.size()) return nullptr;
        return which == 0 ? &list[index].header : which == 1 ? &list[index].message : &list[index].image;
    }

    void handle(Request &req) override {
        load_all();
        static const bool log = std::getenv("HOME_CEC_LOG") != nullptr;
        if (log) LOG("news: %04x %08x (lr %08x)", req.id(), req.arg(0), kernel::current_thread()->ctx.r[14]);
        const auto bufs = buffers(req);
        auto give_back = [&](Request::Response &r) {
            for (auto &b : bufs) r.push(b.desc), r.push(b.addr);
        };
        switch (req.id()) {
        case 0x0001: { // AddNotification(header size, message size, image size; process id, header, message, image)
            Notification n;
            if (bufs.size() >= 1) n.header = take(bufs[0], req.arg(0));
            if (bufs.size() >= 2) n.message = take(bufs[1], std::min(req.arg(1), MESSAGE_MAX));
            if (bufs.size() >= 3) n.image = take(bufs[2], std::min(req.arg(2), IMAGE_MAX));
            n.header.resize(HEADER);
            n.header[0] = 1; // data set
            uint64_t time;
            std::memcpy(&time, &n.header[0x28], 8);
            if (!time) time = now_since_1900(), std::memcpy(&n.header[0x28], &time, 8);
            std::u16string title(reinterpret_cast<const char16_t *>(&n.header[0x30]), 32);
            title = title.substr(0, title.find(u'\0'));
            LOG("news: notification added (%zu characters of title, %zu bytes of message, %zu of image)",
                title.size(), n.message.size(), n.image.size());
            if (list.size() >= MAX) list.erase(list.begin());
            list.push_back(std::move(n));
            save();
            flag(1);
            auto r = req.reply(1, uint32_t(bufs.size() * 2));
            give_back(r);
            break;
        }
        case 0x0005: { // GetTotalNotifications
            auto r = req.reply(2, 0);
            r.push(uint32_t(list.size()));
            break;
        }
        case 0x0014: { // GetTotalArrivedNotifications: those still to be taken in with 0x0010. Here they are taken
                       // in as they arrive; with any other answer the HOME Menu asks without end and never looks
                       // at its marks again
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x0006: { // SetNewsDBHeader(size; buffer)
            if (!bufs.empty()) db = take(bufs[0], req.arg(0)), db.resize(0x10);
            store(dir() / "db.bin", db);
            changed();
            auto r = req.reply(1, uint32_t(bufs.size() * 2));
            give_back(r);
            break;
        }
        case 0x000A: { // GetNewsDBHeader(size; buffer) -> bytes
            uint32_t n = 0;
            if (!bufs.empty()) n = std::min({req.arg(0), bufs[0].size(), uint32_t(db.size())}),
                               std::memcpy(mem::ptr(bufs[0].addr), db.data(), n);
            auto r = req.reply(2, uint32_t(bufs.size() * 2));
            r.push(n);
            give_back(r);
            break;
        }
        case 0x0007:   // SetNotificationHeader(index, size; buffer)
        case 0x0008:   // SetNotificationMessage
        case 0x0009:   // SetNotificationImage
        case 0x0012: { // SetNotificationHeaderOther: a header too. The HOME Menu notes in it that it has told
                       // of the notification; without it, it told again each time it opened
            const uint32_t which = req.id() == 0x0012 ? 0 : req.id() - 0x0007;
            auto *p = part(req.arg(0), which);
            uint32_t result = kernel::RESULT_OK;
            if (p && !bufs.empty()) {
                *p = take(bufs[0], req.arg(1));
                if (!which) p->resize(HEADER);
                save(req.arg(0));
            } else {
                result = 0xC8A0F80A; // NEWS, out of range
            }
            auto r = req.reply(1, uint32_t(bufs.size() * 2), result);
            give_back(r);
            break;
        }
        case 0x000B:   // GetNotificationHeader(index, size; buffer) -> bytes
        case 0x000C:   // GetNotificationMessage
        case 0x000D: { // GetNotificationImage
            auto *p = part(req.arg(0), req.id() - 0x000B);
            uint32_t n = 0, result = kernel::RESULT_OK;
            if (p && !bufs.empty()) {
                n = std::min({req.arg(1), bufs[0].size(), uint32_t(p->size())});
                if (n) std::memcpy(mem::ptr(bufs[0].addr), p->data(), n);
            } else if (!p) {
                result = 0xC8A0F80A;
            }
            auto r = req.reply(2, uint32_t(bufs.size() * 2), result);
            r.push(n);
            give_back(r);
            break;
        }
        case 0x000E: // SetInfoLEDPattern
        case 0x000F: // SyncArrivedNotifications: they are stored as they arrive (boss.cpp)
        case 0x0010: // SyncOneArrivedNotification
        case 0x0011: // SetAutomaticSyncFlag
        case 0x0015: // WriteNewsDBSavedata (later system versions)
        case 0x0013: // WriteNewsDBSavedata: written as they change
        default: {
            if (!(req.id() >= 0x000E && req.id() <= 0x0011) && req.id() != 0x0013 && req.id() != 0x0015) {
                static std::set<uint16_t> told;
                if (told.insert(req.id()).second)
                    LOG("[missing] news command %#06x (header %08x): success, nothing to report", req.id(), req.header());
            }
            auto r = req.reply(1, uint32_t(bufs.size() * 2));
            give_back(r);
        }
        }
    }
};

std::shared_ptr<News> service;

} // namespace

void register_news_service() { register_service({"news:u", "news:s"}, service = std::make_shared<News>()); }

// StreetPass messages arrived (the kernel's lock held)
void news_streetpass() {
    if (service) service->flag(2);
}

} // namespace hle
