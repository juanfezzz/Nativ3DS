// nfc:u and nfc:m: the New 3DS's NFC reader (and the Old 3DS's NFC Reader/Writer), with the amiibo
// the player places from the window (F6, or by itself when a program starts looking: the host's
// picker, amiibo_picker.h), as Wumiibo does on a console. The amiibo are real dumps (.bin) in
// <data>/amiibo, read and written with the console's keys (amiibo.cpp); what the programs write is
// saved back into the file at Flush.
//
// The host and this module talk through SDL's global properties: home.amiibo (the path of the amiibo
// on the reader, empty: none) and home.amiibo_serial (changes with every placement); this module sets
// home.nfc_scanning while a program looks for a tag.
//
// Tag states (GetTagState 0x0D): 0 not initialized, 1 initialized, 2 scanning, 3 in range, 4 out of
// range, 5 data loaded. Fields of the decrypted tag (amiibo.cpp, the tag's own order): 0x11 write
// counter (BE), 0x14 flags (bit 4: registered, bit 5: game data), 0x15 country, 0x18 setup date and
// 0x1A last write (BE, year-2000 << 9 | month << 5 | day), 0x20 nickname (10 UTF-16 BE), 0x54 the 8-byte
// amiibo ID, 0xA0 the owner's Mii (0x60), 0x100 title ID (BE), 0x108 app write counter (BE), 0x10A
// app ID (BE), 0x130 game data (0xD8).
#include "amiibo.h"
#include "console_model.h"
#include "dump.h"
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <ctime>

namespace hle {
namespace {

constexpr uint32_t ERR_STATE = 0xC8A17600, ERR_NO_DATA = 0xC8A17620, ERR_NOT_SET_UP = 0xC8A17628,
                   ERR_APP_ID = 0xC8A17638, ERR_CORRUPT = 0xC8A1760C;
constexpr uint32_t APP_DATA = 0x130, APP_DATA_SIZE = 0xD8;

enum State : uint32_t { NONE = 0, INITIALIZED = 1, SCANNING = 2, IN_RANGE = 3, OUT_OF_RANGE = 4, LOADED = 5 };

uint16_t be16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }
void put_be16(uint8_t *p, uint16_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
void put_be32(uint8_t *p, uint32_t v) { put_be16(p, uint16_t(v >> 16)), put_be16(p + 2, uint16_t(v)); }

uint16_t today() {
    const std::time_t now = std::time(nullptr);
    std::tm t{};
    localtime_s(&t, &now);
    return uint16_t((t.tm_year + 1900 - 2000) << 9 | (t.tm_mon + 1) << 5 | t.tm_mday);
}

struct Nfc : Service {
    std::shared_ptr<kernel::Event> in_range = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "nfc tag in range");
    std::shared_ptr<kernel::Event> out_of_range = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "nfc tag out of range");
    State state = NONE;
    bool communicating = false, opened = false, dirty = false, read_only = false;
    std::string path;     // the amiibo on the reader
    int64_t serial = -1;  // its placement
    amiibo::Tag tag{};
    bool tag_ok = false;  // decrypted and checked
    bool saved = false;   // written since it was placed
    uint64_t busy_at = 0; // the last command that did something with it (SDL_GetTicks)

    Nfc() : Service("nfc") {}

    static void scanning(bool on) { SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.nfc_scanning", on); }

    // the host's placement (every 100 ms, and at each command)
    void poll() {
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        lift();
        const int64_t now_serial = SDL_GetNumberProperty(g, "home.amiibo_serial", 0);
        if (now_serial == serial) return;
        serial = now_serial;
        const char *p = SDL_GetStringProperty(g, "home.amiibo", "");
        const bool present = p && *p;
        if (state == IN_RANGE || state == LOADED) { // the one there is taken away (or swapped)
            flush();
            state = OUT_OF_RANGE, opened = false, tag_ok = false;
            out_of_range->signal();
            LOG("nfc: the amiibo is taken away");
        }
        path = present ? p : "";
        if (present && (state == SCANNING || state == OUT_OF_RANGE)) place();
    }

    // The amiibo settings read or write the amiibo and then wait until the player takes it off the
    // reader («Retira el amiibo del área NFC»): a moment after they are done with it, it is. One that
    // was only read comes back when they look for it again; one that was written is put away, and the
    // picker asks for the next
    void lift() {
        if (state != IN_RANGE && state != LOADED) return;
        if (dump().program_id() != 0x0004003000009E02ULL || SDL_GetTicks() - busy_at < 1500) return;
        flush();
        if (saved) {
            const SDL_PropertiesID g = SDL_GetGlobalProperties();
            SDL_SetStringProperty(g, "home.amiibo", "");
            SDL_SetNumberProperty(g, "home.amiibo_serial", SDL_GetNumberProperty(g, "home.amiibo_serial", 0) + 1);
            return; // poll() sees it go
        }
        state = OUT_OF_RANGE, opened = false, tag_ok = false;
        out_of_range->signal();
        LOG("nfc: the amiibo is lifted off the reader");
    }

    void place() {
        saved = false, busy_at = SDL_GetTicks();
        std::string why;
        tag_ok = amiibo::load(std::filesystem::u8path(path), tag, why);
        if (!tag_ok) LOG("nfc: %s can't be read: %s", path.c_str(), why.c_str());
        else {
            const auto u = amiibo::uid(tag);
            LOG("nfc: amiibo %016llx on the reader (%s, UID %02x%02x%02x%02x%02x%02x%02x)", (unsigned long long)amiibo::id(tag),
                amiibo::utf8(std::filesystem::u8path(path).filename()).c_str(), u[0], u[1], u[2], u[3], u[4], u[5], u[6]);
        }
        state = IN_RANGE;
        scanning(false);
        in_range->signal();
    }

    void flush() {
        if (!dirty || !tag_ok || path.empty()) return;
        dirty = false;
        put_be16(&tag[0x11], uint16_t(be16(&tag[0x11]) + 1)); // the tag's write counter
        put_be16(&tag[0x1A], today());
        std::string why;
        if (amiibo::save(std::filesystem::u8path(path), tag, why)) saved = true, LOG("nfc: the amiibo is saved");
        else LOG("nfc: the amiibo couldn't be saved: %s", why.c_str());
    }

    // a static buffer the program passes (translate descriptor type 2): address and size
    static bool static_input(const Request &req, uint32_t &addr, uint32_t &size) {
        uint32_t at = 1 + req.normal_count();
        const uint32_t end = std::min<uint32_t>(at + (req.header() & 0x3F), 64);
        for (; at + 1 < end; at += 2)
            if ((req.in[at] & 0xF) == 2) return addr = req.in[at + 1], size = req.in[at] >> 14, true;
        return false;
    }

    template <size_t N> void reply_words(Request &req, const uint8_t (&data)[N]) {
        auto r = req.reply(1 + uint32_t(N / 4), 0);
        for (size_t i = 0; i < N; i += 4) {
            uint32_t w;
            std::memcpy(&w, data + i, 4);
            r.push(w);
        }
    }

    void clear_owner() {
        std::memset(&tag[0x20], 0, 20);
        std::memset(&tag[0xA0], 0, 0x60);
        tag[0x14] &= uint8_t(~0x1F), tag[0x15] = 0, tag[0x18] = tag[0x19] = 0;
    }

    void clear_app_data() {
        std::memset(&tag[APP_DATA], 0, APP_DATA_SIZE);
        std::memset(&tag[0x100], 0, 8);
        put_be32(&tag[0x10A], 0);
        put_be16(&tag[0x108], uint16_t(be16(&tag[0x108]) + 1));
        tag[0x14] &= uint8_t(~0x20), opened = false;
    }

    // the decrypted tag is needed (Mount): the right state and readable
    bool need_loaded(Request &req) {
        if (state != LOADED) return req.reply(1, 0, ERR_STATE), false;
        if (!tag_ok) return req.reply(1, 0, ERR_CORRUPT), false;
        return true;
    }

    void tag_info(Request &req, size_t size) {
        uint8_t info[0x60] = {};
        if (state != IN_RANGE && state != LOADED) {
            req.reply(1, 0, ERR_STATE);
            return;
        }
        info[0] = 7;          // id_offset_size: the UID's length
        info[2] = 0x02;       // NFC-A
        const auto u = amiibo::uid(tag);
        std::memcpy(info + 4, u.data(), 7);
        if (size == 0x2C) reply_words(req, reinterpret_cast<const uint8_t(&)[0x2C]>(info));
        else reply_words(req, info);
    }

    void handle(Request &req) override {
        if (req.id() != 0x000D && req.id() != 0x000F) busy_at = SDL_GetTicks(); // not the state's polling
        poll();
        switch (req.id()) {
        case 0x0001: // Initialize(type)
            state = INITIALIZED;
            LOG("nfc: Initialize(%u) as a %s", req.arg(0) & 0xFF, console_model::is_new() ? "New 3DS" : "3DS");
            req.reply(1, 0);
            break;
        case 0x0002: // Finalize(type)
            flush();
            state = NONE, communicating = false, opened = false;
            scanning(false);
            req.reply(1, 0);
            break;
        case 0x0003: communicating = true, req.reply(1, 0); break;  // StartCommunication
        case 0x0004: communicating = false, req.reply(1, 0); break; // StopCommunication
        case 0x0005: // StartTagScanning(in_val)
            state = SCANNING, opened = false;
            scanning(true);
            LOG("nfc: the program looks for an amiibo");
            if (!path.empty()) place(); // already on the reader
            req.reply(1, 0);
            break;
        case 0x0006: // StopTagScanning
            flush();
            state = INITIALIZED, opened = false;
            scanning(false);
            req.reply(1, 0);
            break;
        case 0x0007: // LoadAmiiboData (Mount)
        case 0x001A: // LoadAmiiboPartially (MountRom: only the identification)
            if (state != IN_RANGE) req.reply(1, 0, ERR_STATE);
            else if (!tag_ok) req.reply(1, 0, ERR_CORRUPT);
            else state = LOADED, read_only = req.id() == 0x001A, req.reply(1, 0);
            break;
        case 0x0008: // ResetTagScanState (Unmount)
            flush();
            if (state == LOADED) state = IN_RANGE;
            opened = false;
            req.reply(1, 0);
            break;
        case 0x0009: // UpdateStoredAmiiboData (Flush)
            if (state != LOADED) req.reply(1, 0, ERR_STATE);
            else flush(), req.reply(1, 0);
            break;
        case 0x000B: { // GetTagInRangeEvent
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(in_range)});
            break;
        }
        case 0x000C: { // GetTagOutOfRangeEvent
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(out_of_range)});
            break;
        }
        case 0x000D: { // GetTagState
            auto r = req.reply(2, 0);
            r.push(uint32_t(state));
            break;
        }
        case 0x000F: { // CommunicationGetStatus: 2 = established
            auto r = req.reply(2, 0);
            r.push(communicating ? 2 : 0);
            break;
        }
        case 0x0010: tag_info(req, 0x60); break; // GetTagInfo2
        case 0x0011: tag_info(req, 0x2C); break; // GetTagInfo
        case 0x0012: { // CommunicationGetResult
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x0013: { // OpenAppData(app id)
            if (!need_loaded(req)) break;
            const uint32_t app = req.arg(0);
            if (!(tag[0x14] & 0x20)) req.reply(1, 0, ERR_NO_DATA);
            else if (be32(&tag[0x10A]) != app) req.reply(1, 0, ERR_APP_ID);
            else opened = true, req.reply(1, 0);
            LOG("nfc: OpenAppData(%08x): %s", app, opened ? "open" : (tag[0x14] & 0x20) ? "another game's" : "none yet");
            break;
        }
        case 0x0014: { // InitializeWriteAppData(app id, size, 0x30 bytes; static buffer with the data)
            if (!need_loaded(req)) break;
            uint32_t addr = 0, size = 0;
            static_input(req, addr, size);
            const uint32_t app = req.arg(0), n = std::min<uint32_t>({req.arg(1), size, APP_DATA_SIZE});
            std::memset(&tag[APP_DATA], 0, APP_DATA_SIZE);
            if (addr && n) std::memcpy(&tag[APP_DATA], mem::ptr(addr), n);
            put_be32(&tag[0x10A], app);
            const uint64_t title = dump().program_id();
            for (int i = 0; i < 8; i++) tag[0x100 + size_t(i)] = uint8_t(title >> (56 - 8 * i));
            put_be16(&tag[0x108], uint16_t(be16(&tag[0x108]) + 1));
            tag[0x14] |= 0x20;
            dirty = true;
            LOG("nfc: game data created for %08x (%u bytes)", app, n);
            req.reply(1, 0);
            break;
        }
        case 0x0015: { // ReadAppData(size) -> static buffer
            if (!need_loaded(req)) break;
            if (!opened) {
                req.reply(1, 0, ERR_STATE);
                break;
            }
            const uint32_t n = std::min<uint32_t>(req.arg(0), APP_DATA_SIZE);
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, &tag[APP_DATA], n);
            break;
        }
        case 0x0016: { // WriteAppData(size, ...; static buffer)
            if (!need_loaded(req)) break;
            if (!opened || read_only) {
                req.reply(1, 0, ERR_STATE);
                break;
            }
            uint32_t addr = 0, size = 0;
            static_input(req, addr, size);
            const uint32_t n = std::min<uint32_t>({req.arg(0), size, APP_DATA_SIZE});
            if (addr && n) std::memcpy(&tag[APP_DATA], mem::ptr(addr), n);
            put_be16(&tag[0x108], uint16_t(be16(&tag[0x108]) + 1));
            dirty = true;
            req.reply(1, 0);
            break;
        }
        case 0x0017: { // GetAmiiboSettings -> 0xA8 bytes: Mii, nickname, flags, country, setup date
            if (!need_loaded(req)) break;
            if (!(tag[0x14] & 0x10)) {
                req.reply(1, 0, ERR_NOT_SET_UP);
                break;
            }
            uint8_t s[0xA8] = {};
            std::memcpy(s, &tag[0xA0], 0x60);
            for (int i = 0; i < 10; i++) { // the nickname: big-endian on the tag, little-endian here
                s[0x60 + 2 * i] = tag[0x21 + 2 * size_t(i)];
                s[0x61 + 2 * i] = tag[0x20 + 2 * size_t(i)];
            }
            s[0x76] = tag[0x14] & 0x0F;
            s[0x77] = tag[0x15];
            const uint16_t d = be16(&tag[0x18]);
            const uint16_t year = uint16_t(2000 + (d >> 9));
            std::memcpy(s + 0x78, &year, 2);
            s[0x7A] = uint8_t(d >> 5 & 0x0F), s[0x7B] = uint8_t(d & 0x1F);
            reply_words(req, s); // in the reply itself: the program offers no buffer
            break;
        }
        case 0x0018: { // GetAmiiboConfig -> 0x40 bytes
            if (!need_loaded(req)) break;
            uint8_t c[0x40] = {};
            const uint16_t d = be16(&tag[0x1A]);
            const uint16_t year = uint16_t(2000 + (d >> 9));
            std::memcpy(c, &year, 2);
            c[2] = uint8_t(d >> 5 & 0x0F), c[3] = uint8_t(d & 0x1F);
            const uint16_t counter = be16(&tag[0x108]);
            std::memcpy(c + 4, &counter, 2);
            c[6] = tag[0x54], c[7] = tag[0x55], c[8] = tag[0x56]; // game/character and variant
            c[9] = tag[0x5A];                                     // series
            const uint16_t model = be16(&tag[0x58]);
            std::memcpy(c + 10, &model, 2);
            c[12] = tag[0x57];                                    // figure type
            c[13] = tag[0x5B];
            const uint16_t app_size = APP_DATA_SIZE;
            std::memcpy(c + 14, &app_size, 2);
            reply_words(req, c);
            break;
        }
        case 0x0019: { // GetAppDataInitStruct -> 0x3C bytes, zeros
            uint8_t z[0x3C] = {};
            reply_words(req, z);
            break;
        }
        case 0x001B: { // GetAmiiboIdentificationInfo -> 0x36 bytes (in 0x38)
            if (state != LOADED || !tag_ok) {
                req.reply(1, 0, state != LOADED ? ERR_STATE : ERR_CORRUPT);
                break;
            }
            uint8_t b[0x38] = {};
            const uint16_t character = be16(&tag[0x54]), model = be16(&tag[0x58]);
            std::memcpy(b, &character, 2);
            b[2] = tag[0x56], b[3] = tag[0x5A];
            std::memcpy(b + 4, &model, 2);
            b[6] = tag[0x57];
            reply_words(req, b);
            break;
        }
        // nfc:m, the amiibo settings' (3dbrew: NFC Services)
        case 0x0401: // Format(...): no owner and no game data
            if (state != IN_RANGE && state != LOADED) req.reply(1, 0, ERR_STATE);
            else if (!tag_ok) req.reply(1, 0, ERR_CORRUPT);
            else {
                clear_app_data(), clear_owner();
                dirty = true, flush();
                LOG("nfc: the amiibo is formatted");
                req.reply(1, 0);
            }
            break;
        case 0x0402: { // GetAdminInfo -> 0x40 bytes: whose game data it has
            if (!need_loaded(req)) break;
            uint8_t a[0x40] = {};
            a[0x0E] = tag[0x14] >> 4 & 3; // registered, game data
            a[0x0F] = 2;                  // the tag's type
            a[0x10] = 0xFF;               // the game data's console: none
            a[0x0C] = tag[0x17], a[0x0D] = tag[0x16];
            if (tag[0x14] & 0x20) {
                for (size_t i = 0; i < 8; i++) a[i] = tag[0x107 - i];
                for (size_t i = 0; i < 4; i++) a[8 + i] = tag[0x10D - i];
                a[0x10] = tag[0x104] >> 4; // 0: a 3DS game's
            }
            reply_words(req, a);
            break;
        }
        case 0x0403: { // GetEmptyRegisterInfo -> 0xA4 bytes: Mii, nickname, flags, country
            uint8_t z[0xA4] = {};
            reply_words(req, z);
            break;
        }
        case 0x0404: { // SetRegisterInfo(0xA4 bytes, as above)
            if (!need_loaded(req)) break;
            uint8_t s[0xA4];
            std::memcpy(s, &req.in[1], sizeof s);
            std::memcpy(&tag[0xA0], s, 0x60);
            for (size_t i = 0; i < 10; i++) tag[0x20 + 2 * i] = s[0x61 + 2 * i], tag[0x21 + 2 * i] = s[0x60 + 2 * i];
            if (!(tag[0x14] & 0x10)) put_be16(&tag[0x18], today()); // registered now
            tag[0x14] = uint8_t((tag[0x14] & 0x20) | 0x10 | (s[0x76] & 0x0F));
            tag[0x15] = s[0x77];
            dirty = true, flush();
            LOG("nfc: the amiibo's owner and nickname are set");
            req.reply(1, 0);
            break;
        }
        case 0x0405: // DeleteRegisterInfo
            if (!need_loaded(req)) break;
            if (!(tag[0x14] & 0x10)) {
                req.reply(1, 0, ERR_NOT_SET_UP);
                break;
            }
            clear_owner();
            dirty = true, flush();
            req.reply(1, 0);
            break;
        case 0x0406: // DeleteApplicationArea
            if (!need_loaded(req)) break;
            if (!(tag[0x14] & 0x20)) {
                req.reply(1, 0, ERR_NO_DATA);
                break;
            }
            clear_app_data();
            dirty = true, flush();
            LOG("nfc: the amiibo's game data is deleted");
            req.reply(1, 0);
            break;
        case 0x0407: { // ExistsApplicationArea
            if (!need_loaded(req)) break;
            auto r = req.reply(2, 0);
            r.push(tag[0x14] >> 5 & 1);
            break;
        }
        default:
            unimplemented(*this, req);
        }
    }
};

std::shared_ptr<Nfc> service;

} // namespace

void register_nfc() {
    service = std::make_shared<Nfc>();
    register_service({"nfc:u", "nfc:m", "nfc:p"}, service);
    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.nfc_scanning", false);
    kernel::schedule_periodic(100000000ull, [] {
        if (service) service->poll();
    });
}

} // namespace hle
