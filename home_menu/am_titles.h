// The installed titles (titles.h), as AM lists them: on the SD card and in the NAND, each with a
// ticket. The same commands on am:sys (the HOME Menu, services.cpp) and on am:net / am:u (FBI's
// "Titles" and "Tickets", cia_install.cpp).
#pragma once

#include "hle/service.h"

#include "dlc.h"
#include "titles.h"

#include "log.h"
#include "memory.h"

#include <algorithm>
#include <cstring>

namespace hle::am_titles {

constexpr uint32_t ANY = ~0u;

inline void reply_word(Request &req, uint32_t v) {
    auto r = req.reply(2, 0);
    r.push(v);
}

// a download play child (00040001) is a passing title, as on the console: AM doesn't list it, so the
// HOME Menu never shows it; the host still runs it (download_play.cpp, apt 0x31/0x32)
inline bool listed(const titles::Title &t) { return uint32_t(t.id >> 32) != 0x00040001 && uint32_t(t.id >> 32) != 0x0004000F; } // nor a .3dsx (hbldr.h)

// the reply with the request's buffers back, and a word if there is one
inline void echo(Request &req, uint32_t result, uint32_t word, bool with_word) {
    const uint32_t normals = req.normal_count(), translates = req.header() & 0x3F;
    auto r = req.reply(with_word ? 2 : 1, translates, result);
    if (with_word) r.push(word);
    for (uint32_t i = 0; i < translates; i++) r.push(req.arg(int(normals + i)));
}

inline uint32_t count(uint32_t media) {
    uint32_t n = 0;
    for (const auto &t : titles::installed()) n += listed(t) && (media == ANY || t.media == media);
    return n;
}

// title ids (of one medium, or all) from `skip` on into guest memory; how many
inline uint32_t write_ids(uint32_t media, uint32_t dest, uint32_t room, uint32_t skip) {
    uint32_t n = 0;
    for (const auto &t : titles::installed())
        if (!listed(t) || (media != ANY && t.media != media)) continue;
        else if (skip) skip--;
        else if (n < room) std::memcpy(mem::ptr(dest + n++ * 8), &t.id, sizeof t.id);
    return n;
}

inline uint64_t id_at(uint32_t addr) { return uint64_t(mem::read32(addr + 4)) << 32 | mem::read32(addr); }

// answers the listing commands; false: not one of them
inline bool handle(Request &req) {
    switch (req.id()) {
    case 0x0001: // GetNumPrograms(media): the list as it is now (FBI may have installed a title)
        titles::refresh();
        LOG("am: GetNumPrograms(media %u)", req.arg(0));
        reply_word(req, count(req.arg(0)));
        return true;
    case 0x0002: { // GetProgramList(count, media, title ids) -> count
        LOG("am: GetProgramList(%u, media %u)", req.arg(0), req.arg(1));
        const uint32_t n = write_ids(req.arg(1), req.arg(3), req.arg(0), 0);
        auto r = req.reply(2, 2);
        r.push(n);
        r.push(req.arg(2));
        r.push(req.arg(3));
        return true;
    }
    case 0x0003:   // GetProgramInfos(media, count, title ids, infos)
    case 0x002C: { // GetProgramInfosIgnorePlatform
        const uint32_t count = req.arg(1), ids = req.arg(3), out = req.arg(5);
        for (uint32_t i = 0; i < count; i++) {
            // title id, size, version, padding, type
            uint8_t *info = mem::ptr(out + i * 0x18);
            const titles::Title *t = titles::find(id_at(ids + i * 8));
            LOG("am: GetProgramInfos(media %u, %016llx)%s", req.arg(0), (unsigned long long)id_at(ids + i * 8), t ? "" : ": not installed");
            const uint64_t size = t ? t->size : 0;
            const uint32_t type = 0x40;
            const uint16_t version = t ? t->version : 0; // the menu compares it with the version list (mmVerDl)
            std::memset(info, 0, 0x18);
            std::memcpy(info, mem::ptr(ids + i * 8), 8);
            std::memcpy(info + 8, &size, sizeof size);
            std::memcpy(info + 0x10, &version, sizeof version);
            std::memcpy(info + 0x14, &type, sizeof type);
        }
        auto r = req.reply(1, 4);
        for (int i = 2; i < 6; i++) r.push(req.arg(i));
        return true;
    }
    case 0x0005: { // GetProductCode(media, title id)
        const titles::Title *t = titles::find(uint64_t(req.arg(2)) << 32 | req.arg(1));
        if (!t) { // Universal-Updater took every program of its list for an installed one
            req.reply(1, 0, 0xD8A083FA); // am: not found
            return true;
        }
        uint32_t words[4] = {};
        std::memcpy(words, t->product_code.data(), std::min<size_t>(t->product_code.size(), sizeof words));
        auto r = req.reply(5, 0);
        for (uint32_t w : words) r.push(w);
        return true;
    }
    case 0x0008: // GetNumTickets
        titles::refresh();
        reply_word(req, count(ANY));
        return true;
    case 0x0009: { // GetTicketList(count, skip, title ids) -> count
        const uint32_t n = write_ids(ANY, req.arg(3), req.arg(0), req.arg(1));
        auto r = req.reply(2, 2);
        r.push(n);
        r.push(req.arg(2));
        r.push(req.arg(3));
        return true;
    }
    case 0x002D: // CheckContentRightsIgnorePlatform: without it System Settings crossed out every title
    case 0x0025: reply_word(req, 1); return true; // CheckContentRights(title id, content index): yes
    case 0x0016: // DeleteAllTemporaryPrograms
    case 0x0022: // DeleteAllImportContextsFiltered(media, filter): an import here is whole or nothing
        req.reply(1, 0);
        return true;
    case 0x000B: // GetNumImportTitleContexts(media)
    case 0x000F: // GetNumImportContentContexts(media, title id)
    case 0x0023: // GetNumImportTitleContextsFiltered(media, filter)
        reply_word(req, 0);
        return true;
    // lists of what isn't here: installations left half done, demos' and trials' limits, tickets of an account
    case 0x000C: // GetImportTitleContextList(count, media; title ids)
    case 0x0010: // GetImportContentContextList(count, media, title id; indices)
    case 0x0021: // GetPersonalizedTicketInfoList(count; infos)
    case 0x0024: // GetImportTitleContextListFiltered(count, media, filter; title ids)
        echo(req, 0, 0, true);
        return true;
    case 0x000D: // GetImportTitleContexts(media, count; title ids, infos)
    case 0x0011: // GetImportContentContexts(media, title id, count; indices, infos)
    case 0x0026: // GetTicketLimitInfos(count; tickets, infos): without limits
    case 0x0027: // GetDemoLaunchInfos(count; title ids, infos)
        for (int at = int(req.normal_count()) + 2, i = 0; i < 1; i++)
            if (req.arg(at) >> 4 && req.arg(at + 1)) std::memset(mem::ptr(req.arg(at + 1)), 0, req.arg(at) >> 4);
        echo(req, 0, 0, false);
        return true;
    case 0x002A:   // GetNumExistingContentInfos(media, title id) -> how many
    case 0x002B: { // ListExistingContentInfos(count, media, title id, first; infos) -> how many
        const bool list = req.id() == 0x002B;
        const int at = list ? 2 : 1;
        const titles::Title *t = titles::find(uint64_t(req.arg(at + 1)) << 32 | req.arg(at));
        std::vector<dlc::Content> here;
        if (t && !t->folder.empty()) {
            for (const dlc::Content &c : dlc::read(t->folder).contents)
                if (c.here) here.push_back(c);
        } else if (t) { // a program: its content 0 and its manual
            here.push_back({0, 0, 0, t->size, true, true});
            std::error_code ec;
            if (!t->manual.empty()) here.push_back({1, 0, 1, std::filesystem::file_size(t->manual, ec), true, true});
        }
        if (!list) {
            auto r = req.reply(2, 0, t ? 0 : 0xD8A08078);
            r.push(uint32_t(here.size()));
            return true;
        }
        uint32_t n = 0;
        for (size_t i = req.arg(4); i < here.size() && n < std::min(req.arg(0), (req.arg(5) >> 4) / 0x18); i++, n++) {
            uint8_t *p = mem::ptr(req.arg(6) + n * 0x18); // ContentInfo: index, type, id, size, flags
            std::memset(p, 0, 0x18);
            std::memcpy(p, &here[i].index, 2), std::memcpy(p + 2, &here[i].type, 2), std::memcpy(p + 4, &here[i].id, 4);
            std::memcpy(p + 8, &here[i].size, 8), p[0x10] = uint8_t(1 | here[i].owned << 1);
        }
        echo(req, t ? 0 : 0xD8A08078, n, true);
        return true;
    }
    default: return false;
    }
}

} // namespace hle::am_titles
