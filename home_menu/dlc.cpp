// am:app: a game's own view of its downloadable content and of its update (3dbrew "Application Manager
// Services"). The contents themselves are read through fs, the NCCH archive 0x2345678A (prepare_runtime.py).
#include "dlc.h"

#include "dump.h"
#include "hle/service.h"
#include "log.h"
#include "memory.h"
#include "titles.h"

#include <algorithm>
#include <cstring>

namespace hle {
namespace {

constexpr uint32_t ERR_NOT_FOUND = 0xD8A08078; // as Citra: the title isn't installed

uint64_t id_of(uint32_t low, uint32_t high) { return uint64_t(high) << 32 | low; }

struct AmApp : Service {
    AmApp() : Service("am:app") {}

    static const titles::Title *dlc_title(uint64_t id) {
        return uint32_t(id >> 32) == dlc::CATEGORY ? titles::find(id) : nullptr;
    }
    static dlc::Info info_of(uint64_t id) {
        const titles::Title *t = dlc_title(id);
        return t ? dlc::read(t->folder) : dlc::Info{};
    }

    // ContentInfo, 0x18 bytes: index, type, id, size, flags (1: downloaded, 2: owned)
    static void write_content(uint32_t at, const dlc::Content &c) {
        uint8_t *p = mem::ptr(at);
        std::memset(p, 0, 0x18);
        std::memcpy(p, &c.index, 2), std::memcpy(p + 2, &c.type, 2), std::memcpy(p + 4, &c.id, 4);
        std::memcpy(p + 8, &c.size, 8);
        p[0x10] = uint8_t((c.here ? 1 : 0) | (c.owned ? 2 : 0));
    }

    // TitleInfo, 0x18 bytes: id, size, version, type
    static bool write_title(uint32_t at, uint64_t id) {
        uint8_t *p = mem::ptr(at);
        std::memset(p, 0, 0x18);
        std::memcpy(p, &id, 8);
        const titles::Title *t = titles::find(id);
        if (!t) return false;
        const uint32_t type = 0x40;
        std::memcpy(p + 8, &t->size, 8), std::memcpy(p + 0x10, &t->version, 2), std::memcpy(p + 0x14, &type, 4);
        return true;
    }

    // the reply with the request's buffer descriptors back
    static void echo(Request &req, uint32_t result, const uint32_t *word) {
        const uint32_t normals = req.normal_count(), translates = req.in[0] & 0x3F;
        auto r = req.reply(word ? 2 : 1, translates, result);
        if (word) r.push(*word);
        for (uint32_t i = 0; i < translates; i++) r.push(req.arg(int(normals + i)));
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x1001: { // GetDLCContentInfoCount(media, title id) -> how many contents its TMD lists
            const uint64_t id = id_of(req.arg(1), req.arg(2));
            const uint32_t n = uint32_t(info_of(id).contents.size());
            LOG("am:app: GetDLCContentInfoCount(%016llx) -> %u", (unsigned long long)id, n);
            auto r = req.reply(2, 0, dlc_title(id) ? 0 : ERR_NOT_FOUND);
            r.push(n);
            break;
        }
        case 0x1002: { // FindDLCContentInfos(media, title id, count; indices (u16), infos)
            const dlc::Info info = info_of(id_of(req.arg(1), req.arg(2)));
            uint32_t result = 0;
            for (uint32_t i = 0; i < req.arg(3); i++) {
                uint16_t index;
                std::memcpy(&index, mem::ptr(req.arg(5) + i * 2), 2);
                auto c = std::find_if(info.contents.begin(), info.contents.end(), [&](const dlc::Content &c) { return c.index == index; });
                if (c == info.contents.end()) { result = ERR_NOT_FOUND; break; }
                write_content(req.arg(7) + i * 0x18, *c);
            }
            echo(req, result, nullptr);
            break;
        }
        case 0x1003: { // ListDLCContentInfos(count, media, title id, first; infos) -> how many
            const dlc::Info info = info_of(id_of(req.arg(2), req.arg(3)));
            uint32_t n = 0;
            for (size_t i = req.arg(4); i < info.contents.size() && n < req.arg(0); i++) write_content(req.arg(6) + n++ * 0x18, info.contents[i]);
            LOG("am:app: ListDLCContentInfos(%08x%08x, from %u) -> %u", req.arg(3), req.arg(2), req.arg(4), n);
            echo(req, 0, &n);
            break;
        }
        case 0x1004: { // DeleteDLCContents(media, title id, count; indices (u16)): only a game's own, as on the console
            const uint64_t id = id_of(req.arg(1), req.arg(2));
            const titles::Title *t = dlc_title(id);
            const uint64_t self = dump().program_id();
            uint32_t result = t && uint32_t(id) == uint32_t(self) ? 0 : ERR_NOT_FOUND, gone = 0;
            if (!result) {
                dlc::Info info = dlc::read(t->folder);
                for (uint32_t i = 0; i < std::min(req.arg(3), (req.arg(4) >> 4) / 2); i++) {
                    uint16_t index;
                    std::memcpy(&index, mem::ptr(req.arg(5) + i * 2), 2);
                    auto c = std::find_if(info.contents.begin(), info.contents.end(), [&](const dlc::Content &c) { return c.index == index; });
                    if (c == info.contents.end()) { result = ERR_NOT_FOUND; continue; }
                    std::error_code ec;
                    std::filesystem::remove(dlc::content_path(t->folder, index), ec);
                    if (!ec) gone += c->here, c->here = false;
                }
                if (gone) dlc::write(t->folder, info);
            }
            LOG("am:app: DeleteDLCContents(%016llx, %u) -> %u deleted", (unsigned long long)id, req.arg(3), gone);
            echo(req, result, nullptr);
            break;
        }
        case 0x1005:   // GetDLCTitleInfos(media, count; title ids, infos)
        case 0x100D: { // GetPatchTitleInfos: the same, of updates (0004000e...)
            uint32_t result = 0;
            for (uint32_t i = 0; i < req.arg(1); i++) {
                uint64_t id;
                std::memcpy(&id, mem::ptr(req.arg(3) + i * 8), 8);
                const bool there = write_title(req.arg(5) + i * 0x18, id);
                LOG("am:app: %s %016llx: %s", req.id() == 0x1005 ? "DLC" : "update", (unsigned long long)id, there ? "installed" : "not installed");
                if (!there) result = ERR_NOT_FOUND;
            }
            echo(req, result, nullptr);
            break;
        }
        case 0x1006: { // GetNumDataTitleTickets(title id)
            auto r = req.reply(2, 0);
            r.push(dlc_title(id_of(req.arg(0), req.arg(1))) ? 1 : 0);
            break;
        }
        case 0x1007: { // ListDataTitleTicketInfos(count, title id, first; infos) -> how many
            const uint64_t id = id_of(req.arg(1), req.arg(2));
            uint32_t n = 0;
            if (const titles::Title *t = dlc_title(id); t && req.arg(0) && !req.arg(3)) {
                const dlc::Info info = dlc::read(t->folder);
                const uint32_t size = 848; // TicketInfo, 0x18 bytes: title, ticket, version, size
                uint8_t *p = mem::ptr(req.arg(5));
                std::memset(p, 0, 0x18);
                std::memcpy(p, &id, 8), std::memcpy(p + 8, &info.ticket, 8), std::memcpy(p + 0x10, &info.version, 2);
                std::memcpy(p + 0x14, &size, 4);
                n = 1;
            }
            echo(req, 0, &n);
            break;
        }
        case 0x1009: { // IsDataTitleInUse(media, title id)
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x100A: { // IsExternalTitleDatabaseInitialized
            auto r = req.reply(2, 0);
            r.push(1);
            break;
        }
        case 0x100B: { // GetNumExistingContentInfos(media, title id)
            uint32_t n = 1;
            if (req.normal_count() >= 3) {
                const dlc::Info info = info_of(id_of(req.arg(1), req.arg(2)));
                n = uint32_t(std::count_if(info.contents.begin(), info.contents.end(), [](const dlc::Content &c) { return c.here; }));
            }
            auto r = req.reply(2, 0);
            r.push(n);
            break;
        }
        case 0x100C: { // ListExistingContentInfos(count, media, title id, first; infos) -> how many
            uint32_t n = 0;
            if (req.normal_count() >= 5) {
                uint32_t skip = req.arg(4);
                for (const dlc::Content &c : info_of(id_of(req.arg(2), req.arg(3))).contents) {
                    if (!c.here) continue;
                    if (skip) { skip--; continue; }
                    if (n == req.arg(0)) break;
                    write_content(req.arg(6) + n++ * 0x18, c);
                }
            }
            echo(req, 0, &n);
            break;
        }
        default: unimplemented(*this, req);
        }
    }
};

} // namespace

void register_dlc() { register_service({"am:app"}, std::make_shared<AmApp>()); }

// am:sys has GetPatchTitleInfos (0x100D) too: the HOME Menu, before the eShop's applet updates a game
void patch_title_infos(Request &req) { AmApp().handle(req); }

} // namespace hle
