// frd:u / frd:a over the online friends client (friends.cpp), in place of the runtime's offline
// stand-in (registered after it). Formats from Azahar's command table where it has them; the rest
// log their whole request the first time ("frd: ... request"), to be checked against the programs.
#include "friends.h"
#include "my_card.h"
#include "platform.h"
#include "titles.h"

#include "dump.h"

#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace hle {
bool own_mii(uint8_t *checksummed);
bool own_mii_name(char16_t name[11]);

namespace {

// A static buffer for the reply, only as far as the program offered one: its receive descriptor
// (TLS +0x180 + 8 * id: size << 14 | id << 10 | 2, then the address) says where and how much. A
// program that offers only buffer 0 (Mario Kart 7's GetFriendScreenName) left buffer 1's address at
// 0, and copying there was a write to address 0.
void push_static(Request &req, Request::Response &r, uint32_t id, const void *data, uint32_t size) {
    const uint32_t descriptor = mem::read32(req.ctx->tls + 0x180 + id * 8);
    const uint32_t dest = mem::read32(req.ctx->tls + 0x180 + id * 8 + 4);
    if (!dest || (descriptor & 0x3C0F) != (2 | id << 10)) size = 0;
    else size = std::min(size, descriptor >> 14);
    req.push_static_buffer(r, id, data, size);
}

struct Buffer {
    uint32_t addr = 0, size = 0;
};

// the translate descriptors of a request: static buffers, mapped buffers, handles
struct Passed {
    Buffer statics[16];
    std::vector<Buffer> mapped;
    std::vector<uint32_t> handles;

    explicit Passed(const Request &req) {
        uint32_t at = 1 + req.normal_count();
        const uint32_t end = std::min<uint32_t>(at + (req.header() & 0x3F), 64);
        while (at < end) {
            const uint32_t d = req.in[at];
            if ((d & 0xF) == 2) {
                if (at + 1 < 64) statics[(d >> 10) & 0xF] = {req.in[at + 1], d >> 14};
                at += 2;
            } else if (d & 0x8) {
                if (at + 1 < 64) mapped.push_back({req.in[at + 1], d >> 4});
                at += 2;
            } else if ((d & 0xF) == 0) {
                const uint32_t count = (d >> 26) + 1;
                for (uint32_t i = 0; i < count && at + 1 + i < 64; i++)
                    if (!(d & 0x20)) handles.push_back(req.in[at + 1 + i]);
                at += 1 + count;
            } else {
                at += 2;
            }
        }
    }
};

// FriendKey: principal id, padding, friend code
struct FriendKey {
    uint32_t pid, padding;
    uint64_t code;
};
static_assert(sizeof(FriendKey) == 16);

// a friend's name as the server gives it (UTF-8) in the console's UTF-16
std::u16string utf8_to_utf16(const std::string &in) {
    std::u16string out;
    for (size_t i = 0; i < in.size();) {
        const uint8_t c = uint8_t(in[i]);
        uint32_t cp = c, extra = 0;
        if (c >= 0xF0) cp = c & 0x07, extra = 3;
        else if (c >= 0xE0) cp = c & 0x0F, extra = 2;
        else if (c >= 0xC0) cp = c & 0x1F, extra = 1;
        i++;
        for (uint32_t k = 0; k < extra && i < in.size(); k++, i++) cp = cp << 6 | (uint8_t(in[i]) & 0x3F);
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += char16_t(0xD800 + (cp >> 10));
            out += char16_t(0xDC00 + (cp & 0x3FF));
        } else {
            out += char16_t(cp);
        }
    }
    return out;
}

std::mutex events_lock;
std::shared_ptr<kernel::Event> login_event, notification_event;
// AddFriendOnline: its event, signalled once the server has answered for this PID, and the
// result GetLastResponseResult gives then
std::shared_ptr<kernel::Event> add_event;
uint32_t add_pid = 0;
bool add_answered = false;
bool nat_last = false; // the last request answered was DetectNatProperties (always a success)
uint32_t add_result_code = 0;
std::shared_ptr<kernel::Event> game_event; // RequestGameAuthentication, RequestServiceLocator
bool game_last = false;                    // GetLastResponseResult is about it

// NotificationEvent (GetEventNotification, 0x22): type, padding, the friend's key
struct NotificationEvent {
    uint8_t type, padding[7];
    FriendKey key;
};
static_assert(sizeof(NotificationEvent) == 0x18);
enum : uint8_t { FRIEND_WENT_ONLINE = 3, FRIEND_WENT_OFFLINE = 7, FRIEND_REGISTERED = 8 };
std::deque<NotificationEvent> pending_events;            // with events_lock
std::map<uint32_t, std::pair<uint8_t, bool>> last_seen; // pid -> relationship, online (events_lock)
bool seen_once = false;

// compares the friend list with the last one seen and queues what changed; true if anything did
bool queue_changes() {
    const std::vector<friends::Friend> list = friends::list();
    std::lock_guard lk(events_lock);
    bool any = false;
    for (const friends::Friend &f : list) {
        auto it = last_seen.find(f.pid);
        const FriendKey key{f.pid, 0, friends::friend_code(f.pid)};
        if (seen_once) {
            const bool was_online = it != last_seen.end() && it->second.second;
            const uint8_t was = it == last_seen.end() ? 0 : it->second.first;
            if (f.relationship == 1 && was != 1) pending_events.push_back({FRIEND_REGISTERED, {}, key}), any = true;
            if (f.online != was_online)
                pending_events.push_back({f.online ? FRIEND_WENT_ONLINE : FRIEND_WENT_OFFLINE, {}, key}), any = true;
        }
        last_seen[f.pid] = {f.relationship, f.online};
    }
    seen_once = true;
    while (pending_events.size() > 64) pending_events.pop_front();
    return any;
}

// from the client's thread: wake whoever waits on Login and on the event notifications
void signal_events() {
    const bool changes = queue_changes();
    std::shared_ptr<kernel::Event> login, notification, added, game;
    {
        std::lock_guard lk(events_lock);
        login = login_event;
        if (HomeFriendsGameAnswer answer; game_event && friends::game_answer(answer)) game = std::move(game_event), game_event.reset();
        notification = notification_event;
        if (friends::state() != friends::State::Connecting) login_event.reset();
        if (add_event && add_pid) {
            const uint32_t r = friends::add_result(add_pid);
            if (r != friends::ADD_PENDING) {
                add_answered = true, add_result_code = r;
                added = std::move(add_event);
                add_event.reset();
            }
        }
    }
    if (!changes) notification.reset();
    if (!login && !added && !notification && !game) return;
    std::lock_guard lk(kernel::k().lock);
    if (added) added->signal();
    if (game) game->signal();
    if (login && friends::state() != friends::State::Connecting) login->signal();
    if (notification) notification->signal(); // GetEventNotification gives what changed
}

std::vector<friends::Friend> friend_list() {
    std::vector<friends::Friend> list = friends::list();
    // HOME_FRIENDS_FAKE=<pid>: a friend that isn't there, to see what a program asks about one
    if (const char *fake = std::getenv("HOME_FRIENDS_FAKE"); fake && *fake) {
        friends::Friend f;
        f.pid = uint32_t(std::strtoul(fake, nullptr, 10));
        f.relationship = 1;
        f.online = true;
        f.name = "Fake";
        // HOME_FRIENDS_FAKE_COMMENT=<text>, HOME_FRIENDS_FAKE_PLAYING=<title id in hex>
        if (const char *c = std::getenv("HOME_FRIENDS_FAKE_COMMENT")) f.comment = c;
        if (const char *t = std::getenv("HOME_FRIENDS_FAKE_PLAYING")) f.playing = std::strtoull(t, nullptr, 16);
        list.push_back(f);
    }
    return list;
}

struct Frd : Service {
    std::set<uint16_t> logged;
    uint8_t presence[0x12C] = {}; // MyPresence: the program's Presence (0x2C) and its description (UTF-16)
    my_card::Card card = my_card::load(platform::state_dir()); // the console's own friend card

    void keep_card(const char *what) {
        if (!my_card::save(platform::state_dir(), card)) LOG("frd: the friend card could not be saved");
        else LOG("frd: friend card saved (%s)", what);
    }
    static my_card::GameKey game_key(const Request &req) {
        return {uint64_t(req.arg(0)) | uint64_t(req.arg(1)) << 32, req.arg(2), 0};
    }
    static void push_key(Request::Response &r, const my_card::GameKey &k) {
        r.push64(k.title);
        r.push(k.version);
        r.push(0);
    }

    Frd() : Service("frd:u") {}

    static void reply_word(Request &req, uint32_t v) {
        auto r = req.reply(2, 0);
        r.push(v);
    }

    void log_request(const Request &req, const char *what) {
        if (!logged.insert(req.id()).second) return;
        std::string words;
        const uint32_t count = std::min<uint32_t>(1 + req.normal_count() + (req.header() & 0x3F), 64);
        for (uint32_t i = 0; i < count; i++) {
            char buf[12];
            std::snprintf(buf, sizeof buf, " %08x", req.in[i]);
            words += buf;
        }
        LOG("frd: %s %#06x request%s", what, req.id(), words.c_str());
    }

    std::vector<FriendKey> keys_in(const Request &req, uint32_t count) {
        const Passed passed(req);
        std::vector<FriendKey> keys;
        for (const Buffer &b : passed.statics)
            if (b.addr && b.size >= sizeof(FriendKey)) {
                keys.resize(std::min<uint32_t>(count, b.size / sizeof(FriendKey)));
                std::memcpy(keys.data(), mem::ptr(b.addr), keys.size() * sizeof(FriendKey));
                break;
            }
        return keys;
    }

    static const friends::Friend *find(const std::vector<friends::Friend> &list, uint32_t pid) {
        for (const auto &f : list)
            if (f.pid == pid) return &f;
        return nullptr;
    }

    void handle(Request &req) override {
        friends::start();
        const bool online = friends::state() == friends::State::Online;
        switch (req.id()) {
        case 0x0032: // SetClientSdkVersion(version, process)
            req.reply(1, 0);
            break;
        case 0x0001:   // HasLoggedIn
        case 0x0002: { // IsOnline
            auto r = req.reply(2, 0);
            r.push(online);
            break;
        }
        case 0x0003: { // Login(event): signalled when it's done (GetLastResponseResult tells how)
            const Passed passed(req);
            auto event = passed.handles.empty() ? nullptr : kernel::get<kernel::Event>(passed.handles[0]);
            {
                std::lock_guard lk(events_lock);
                login_event = event;
                game_last = false;
            }
            if (event && friends::state() != friends::State::Connecting) event->signal();
            req.reply(1, 0);
            break;
        }
        case 0x0004: // Logout
            req.reply(1, 0);
            break;
        case 0x0023: { // GetLastResponseResult: of the last AddFriendOnline, or else of the login
            std::unique_lock lk(events_lock);
            if (game_last) {
                HomeFriendsGameAnswer answer{};
                const bool reached = friends::game_answer(answer) && answer.http == 200;
                lk.unlock();
                req.reply(1, 0, reached ? kernel::RESULT_OK : 0xC8A0F000);
                break;
            }
            if (nat_last) {
                lk.unlock();
                req.reply(1, 0, kernel::RESULT_OK);
                break;
            }
            if (add_pid && add_answered) {
                const uint32_t r = add_result_code;
                lk.unlock();
                req.reply(1, 0, r);
                break;
            }
            lk.unlock();
            req.reply(1, 0,
                      friends::state() == friends::State::Failed ? (friends::last_error() ? friends::last_error() : 0xC8A0F000)
                                                                 : kernel::RESULT_OK);
            break;
        }
        case 0x0005: { // GetMyFriendKey -> principal id, padding, friend code
            const uint32_t pid = friends::pid();
            auto r = req.reply(5, 0);
            if (pid) {
                r.push(pid);
                r.push(0);
                r.push64(friends::friend_code(pid));
            } else { // offline and no account yet: the made-up one, as before
                r.push(1);
                r.push(0);
                r.push64(0);
            }
            break;
        }
        case 0x0006: { // GetMyPreference -> public, show the game, show the history
            auto r = req.reply(4, 0);
            r.push(card.is_public);
            r.push(card.show_game);
            r.push(card.show_history);
            break;
        }
        case 0x0007: { // GetMyProfile -> region, country, area, language, platform (8 bytes)
            auto r = req.reply(3, 0);
            const ConsoleIdentity &id = console_identity();
            r.push(uint32_t(id.region) | uint32_t(id.country) << 8 | uint32_t(id.language) << 24);
            r.push(0x00000002);
            break;
        }
        case 0x0008: { // GetMyPresence -> 0x12C bytes, static buffer
            auto r = req.reply(1, 2);
            push_static(req, r, 0, presence, sizeof presence);
            break;
        }
        case 0x0009: { // GetMyScreenName -> 11 UTF-16 units: the Mii's nickname
            auto r = req.reply(7, 0);
            char16_t name[11] = {};
            uint16_t units[12] = {};
            if (own_mii_name(name)) std::copy(name, name + 10, units);
            else for (size_t i = 0; i < 6; i++) units[i] = uint16_t("Player"[i]);
            for (int i = 0; i < 6; i++) r.push(uint32_t(units[i * 2]) | uint32_t(units[i * 2 + 1]) << 16);
            break;
        }
        case 0x000A: { // GetMyMii -> the Mii with its checksum (0x60 bytes)
            uint32_t words[24] = {};
            own_mii(reinterpret_cast<uint8_t *>(words));
            auto r = req.reply(25, 0);
            for (uint32_t w : words) r.push(w);
            break;
        }
        case 0x000C: { // GetMyPlayingGame -> game key (title id, version, padding)
            auto r = req.reply(5, 0);
            push_key(r, card.playing);
            break;
        }
        case 0x000D: { // GetMyFavoriteGame -> game key
            auto r = req.reply(5, 0);
            push_key(r, card.favorite);
            break;
        }
        case 0x000F: { // GetMyComment -> 16 UTF-16 units and a zero
            auto r = req.reply(10, 0);
            uint16_t units[18] = {};
            for (int i = 0; i < 17; i++) units[i] = uint16_t(card.comment[i]);
            for (int i = 0; i < 9; i++) r.push(uint32_t(units[i * 2]) | uint32_t(units[i * 2 + 1]) << 16);
            break;
        }
        // frd:a: the Friend List's card (my_card.h). SaveData keeps it; the others change it, and
        // are kept at once too (the Friend List can be stopped before it saves)
        case 0x0405: // SaveData
            card.saved = 1;
            keep_card("SaveData");
            req.reply(1, 0);
            break;
        case 0x040A: // UpdatePlayingGame(game key)
            card.playing = game_key(req);
            req.reply(1, 0);
            break;
        case 0x040B: // UpdatePreference(public, show the game, show the history): a byte each
            card.is_public = uint8_t(req.arg(0) & 0xFF), card.show_game = uint8_t(req.arg(1) & 0xFF);
            card.show_history = uint8_t(req.arg(2) & 0xFF);
            keep_card("preference");
            req.reply(1, 0);
            break;
        case 0x040D: // UpdateFavoriteGame(game key)
            card.favorite = game_key(req);
            keep_card("favorite game");
            req.reply(1, 0);
            break;
        case 0x040E: // UpdateNcPrincipalId(pid)
            card.nc_principal_id = req.arg(0);
            keep_card("NC principal id");
            req.reply(1, 0);
            break;
        case 0x040F: { // UpdateComment(comment): 16 UTF-16 units and a zero, in its words or a buffer
            log_request(req, "UpdateComment");
            char16_t comment[17] = {};
            if (req.normal_count() >= 8) {
                std::memcpy(comment, &req.in[1], std::min<size_t>(req.normal_count() * 4, sizeof comment));
            } else {
                const Passed passed(req);
                for (const Buffer &b : passed.statics)
                    if (b.addr && b.size) {
                        std::memcpy(comment, mem::ptr(b.addr), std::min<size_t>(b.size, sizeof comment));
                        break;
                    }
            }
            comment[16] = 0;
            std::memcpy(card.comment, comment, sizeof comment);
            keep_card("comment");
            req.reply(1, 0);
            break;
        }
        case 0x0011: { // GetFriendKeyList(offset, max) -> count, FriendKeys in static buffer 0
            const uint32_t offset = req.arg(0), max = req.arg(1);
            std::vector<FriendKey> keys;
            const auto list = friend_list();
            for (size_t i = offset; i < list.size() && keys.size() < max; i++)
                keys.push_back({list[i].pid, 0, friends::friend_code(list[i].pid)});
            auto r = req.reply(2, 2);
            r.push(uint32_t(keys.size()));
            push_static(req, r, 0, keys.data(), uint32_t(keys.size() * sizeof(FriendKey)));
            break;
        }
        case 0x0015: { // GetFriendProfile(count, keys) -> 8 bytes each
            log_request(req, "GetFriendProfile");
            const auto keys = keys_in(req, req.arg(0));
            std::vector<uint8_t> out(keys.size() * 8);
            const ConsoleIdentity &id = console_identity();
            for (size_t i = 0; i < keys.size(); i++) {
                out[i * 8] = id.region, out[i * 8 + 1] = id.country, out[i * 8 + 3] = id.language, out[i * 8 + 4] = 2;
            }
            auto r = req.reply(1, 2);
            push_static(req, r, 0, out.data(), uint32_t(out.size()));
            break;
        }
        case 0x0018: { // GetFriendPlayingGame(count, keys in a static buffer) -> mapped buffer: for each,
            // its GameKey (title, version, padding: 0x10 B) and the game's description (UTF-16)
            log_request(req, "GetFriendPlayingGame");
            const Passed passed(req);
            const auto keys = keys_in(req, req.arg(0));
            const auto list = friend_list();
            if (!passed.mapped.empty() && passed.mapped[0].addr && !keys.empty()) {
                const Buffer out = passed.mapped[0];
                const uint32_t each = out.size / uint32_t(keys.size());
                static bool told = false;
                if (!told) told = true, LOG("frd: GetFriendPlayingGame: %u bytes for %zu friends", out.size, keys.size());
                uint8_t *p = mem::ptr(out.addr);
                std::memset(p, 0, out.size);
                if (each >= 0x10)
                    for (size_t i = 0; i < keys.size(); i++)
                        if (const auto *f = find(list, keys[i].pid); f && f->online && f->playing)
                            std::memcpy(p + i * each, &f->playing, 8);
            }
            auto r = req.reply(1, 2);
            r.push(passed.mapped.empty() ? 0u : (passed.mapped[0].size << 4 | 0xC));
            r.push(passed.mapped.empty() ? 0u : passed.mapped[0].addr);
            break;
        }
        case 0x0016:   // GetFriendRelationship(count, keys) -> a byte each
        case 0x0017: { // GetFriendAttributeFlags(count, keys) -> a byte each
            log_request(req, req.id() == 0x16 ? "GetFriendRelationship" : "GetFriendAttributeFlags");
            const auto keys = keys_in(req, req.arg(0));
            const auto list = friend_list();
            std::vector<uint8_t> out(keys.size());
            for (size_t i = 0; i < keys.size(); i++)
                if (const auto *f = find(list, keys[i].pid))
                    out[i] = req.id() == 0x16 ? f->relationship : uint8_t(f->relationship == 1 ? 1 : 0);
            auto r = req.reply(1, 2);
            push_static(req, r, 0, out.data(), uint32_t(out.size()));
            break;
        }
        case 0x001B: { // IsIncludedInFriendList(friend code) -> bool
            const uint64_t code = uint64_t(req.arg(0)) | uint64_t(req.arg(1)) << 32;
            const auto list = friend_list();
            auto r = req.reply(2, 0);
            r.push(find(list, uint32_t(code)) != nullptr);
            break;
        }
        case 0x0014: { // GetFriendMii(count, keys in a static buffer) -> 0x60 bytes each, mapped
            // the Mii the server keeps (with its CRC); none yet for a friend who hasn't registered
            // back: the program then shows its default Mii and "???"
            log_request(req, "GetFriendMii");
            const Passed passed(req);
            const auto keys = keys_in(req, req.arg(0));
            const auto list = friend_list();
            constexpr uint32_t MII = 0x60;
            if (!passed.mapped.empty() && passed.mapped[0].addr) {
                const Buffer out = passed.mapped[0];
                uint8_t *p = mem::ptr(out.addr);
                std::memset(p, 0, out.size);
                for (size_t i = 0; i < keys.size() && (i + 1) * MII <= out.size; i++)
                    if (const auto *f = find(list, keys[i].pid); f && f->mii.size() >= MII)
                        std::memcpy(p + i * MII, f->mii.data(), MII);
            }
            auto r = req.reply(1, 2);
            r.push(passed.mapped.empty() ? 0u : (passed.mapped[0].size << 4 | 0xC));
            r.push(passed.mapped.empty() ? 0u : passed.mapped[0].addr);
            break;
        }
        case 0x0013: { // GetFriendScreenName(max names, max languages, count, 2 flags, keys)
            // -> static buffer 0: 11 UTF-16 units each; static buffer 1: a character set byte each
            log_request(req, "GetFriendScreenName");
            const uint32_t count = req.arg(2);
            const auto keys = keys_in(req, count);
            const auto list = friend_list();
            std::vector<uint16_t> names(keys.size() * 11, 0);
            std::vector<uint8_t> sets(keys.size(), 0);
            for (size_t i = 0; i < keys.size(); i++)
                if (const auto *f = find(list, keys[i].pid)) {
                    const std::u16string name = utf8_to_utf16(f->name);
                    for (size_t k = 0; k < name.size() && k < 10; k++) names[i * 11 + k] = uint16_t(name[k]);
                }
            auto r = req.reply(1, 4);
            push_static(req, r, 0, names.data(), uint32_t(names.size() * 2));
            push_static(req, r, 1, sets.data(), uint32_t(sets.size()));
            break;
        }
        case 0x001A: { // GetFriendInfo(count, 2 flags, pids in a static buffer) -> 0xE0 bytes each, mapped
            // The Friend List asks it for a friend code it is about to register, and goes on only if
            // the relationship byte (+0x18) is 2, "not in the list" (0x1d6618); anything else is
            // "this friend code is already registered". Friends get their friend key and their
            // relationship; the rest only that 2 (left zero, every code was already registered).
            log_request(req, "GetFriendInfo");
            const Passed passed(req);
            const uint32_t count = req.arg(0);
            std::vector<uint32_t> pids;
            for (const Buffer &b : passed.statics)
                if (b.addr && b.size >= 4) {
                    pids.resize(std::min<uint32_t>(count, b.size / 4));
                    std::memcpy(pids.data(), mem::ptr(b.addr), pids.size() * 4);
                    break;
                }
            constexpr uint32_t INFO = 0xE0;
            for (uint32_t pid : pids) LOG("frd: GetFriendInfo of PID %u (friend code %012llu)", pid, (unsigned long long)friends::friend_code(pid));
            const auto list = friend_list();
            if (!passed.mapped.empty() && passed.mapped[0].addr) {
                const Buffer out = passed.mapped[0];
                uint8_t *p = mem::ptr(out.addr);
                std::memset(p, 0, out.size);
                for (size_t i = 0; i < pids.size() && (i + 1) * INFO <= out.size; i++) {
                    uint8_t *info = p + i * INFO;
                    if (const auto *f = find(list, pids[i])) {
                        const FriendKey key{f->pid, 0, friends::friend_code(f->pid)};
                        std::memcpy(info, &key, sizeof key);
                        info[0x18] = f->relationship;
                        // its name (11 UTF-16 units) at +0x68, its Mii (0x60 bytes, with the CRC)
                        // at +0x80: the card's Mii is compared with +0x80 (0x1dea30); none for a
                        // friend who hasn't registered back (the program shows "???")
                        const std::u16string name = utf8_to_utf16(f->name);
                        for (size_t k = 0; k < name.size() && k < 10; k++) {
                            info[0x68 + 2 * k] = uint8_t(name[k]);
                            info[0x69 + 2 * k] = uint8_t(name[k] >> 8);
                        }
                        if (f->mii.size() >= 0x60) std::memcpy(info + 0x80, f->mii.data(), 0x60);
                        // their favorite title (GameKey: title, version) at +0x28: the card reads
                        // it there (0x15be80)
                        std::memcpy(info + 0x28, &f->favorite, 8);
                        // their profile at +0x20: region, country, area, language, platform (the
                        // card names their favorite title in their language: 0x1dece4)
                        info[0x20] = f->region, info[0x21] = f->country, info[0x22] = f->area;
                        info[0x23] = f->language, info[0x24] = f->platform;
                        std::memcpy(info + 0x30, &f->favorite_version, 2);
                        // their message (FriendComment: 16 UTF-16 units and a terminator) at +0x3C
                        const std::u16string comment = utf8_to_utf16(f->comment);
                        for (size_t k = 0; k < comment.size() && k < 16; k++) {
                            info[0x3C + 2 * k] = uint8_t(comment[k]);
                            info[0x3D + 2 * k] = uint8_t(comment[k] >> 8);
                        }
                    } else {
                        info[0x18] = 2; // not a friend
                    }
                }
            }
            auto r = req.reply(1, 2);
            r.push(passed.mapped.empty() ? 0u : (passed.mapped[0].size << 4 | 0xC));
            r.push(passed.mapped.empty() ? 0u : passed.mapped[0].addr);
            break;
        }
        case 0x0020: { // AttachToEventNotification(event)
            const Passed passed(req);
            std::lock_guard lk(events_lock);
            notification_event = passed.handles.empty() ? nullptr : kernel::get<kernel::Event>(passed.handles[0]);
            req.reply(1, 0);
            break;
        }
        case 0x0021: // SetNotificationMask(mask)
            req.reply(1, 0);
            break;
        case 0x0022: { // GetEventNotification(max) -> more left (byte), count, events (0x18 B) in static buffer 0
            // the HOME Menu (0x181040) and the Friend List (0x18e630) read [2] as a byte and [3] as the
            // count; [3] used to be the buffer's descriptor (2): two events of garbage
            const uint32_t max = req.arg(0);
            std::vector<NotificationEvent> out;
            bool more = false;
            {
                std::lock_guard lk(events_lock);
                while (!pending_events.empty() && out.size() < max) out.push_back(pending_events.front()), pending_events.pop_front();
                more = !pending_events.empty();
            }
            auto r = req.reply(3, 2);
            r.push(more ? 1u : 0u);
            r.push(uint32_t(out.size()));
            push_static(req, r, 0, out.data(), uint32_t(out.size() * sizeof(NotificationEvent)));
            break;
        }
        case 0x0012: { // GetFriendPresence(count, keys) -> FriendPresence (0x30 B) each, static buffer 0
            // GameMode (0x2C: join availability, matchmaking type, game id and mode, owner, group,
            // parameters; zeros: nothing to join), then is online, is inviting me, is valid. The Friend
            // List sizes its buffer as count * 0x30 (0x18e390); MyPresence is GameMode + 0x100.
            log_request(req, "GetFriendPresence");
            const auto keys = keys_in(req, req.arg(0));
            const auto list = friend_list();
            std::vector<uint8_t> out(keys.size() * 0x30);
            for (size_t i = 0; i < keys.size(); i++)
                if (const auto *f = find(list, keys[i].pid)) {
                    out[i * 0x30 + 0x2C] = f->online ? 1 : 0;
                    out[i * 0x30 + 0x2E] = 1;
                }
            auto r = req.reply(1, 2);
            push_static(req, r, 0, out.data(), uint32_t(out.size()));
            break;
        }
        case 0x002C: { // DetectNatProperties(event): Configuración's connection test waits for it
            // (wrapper 0x17a1a4 of 0004001000021000); the PC's router is taken as it is: done at once
            const Passed passed(req);
            log_request(req, "DetectNatProperties");
            std::shared_ptr<kernel::Event> event =
                passed.handles.empty() ? nullptr : kernel::get<kernel::Event>(passed.handles[0]);
            {
                std::lock_guard lk(events_lock);
                nat_last = true;
                game_last = false;
            }
            if (event) event->signal();
            req.reply(1, 0);
            break;
        }
        case 0x002D: { // GetNatProperties -> mapping, filtering: 1 and 1 (endpoint independent, NAT type A)
            log_request(req, "GetNatProperties");
            auto r = req.reply(3, 0);
            r.push(1u);
            r.push(1u);
            break;
        }
        case 0x0027: { // ResultToErrorCode(result) -> the number shown (003-xxxx)
            // only of the friends module's own results (60). The eShop, once logged in, passes one it never
            // set (0xE7E3FFFF) and goes on only with 0
            const uint32_t result = req.arg(0), module = result >> 10 & 0xFF;
            auto r = req.reply(2, 0);
            r.push(!(result >> 31) || module != 60 ? 0 : 32000 + (result & 0xFFF));
            break;
        }
        case 0x0024: { // PrincipalIdToFriendCode(pid) -> friend code
            auto r = req.reply(3, 0);
            r.push64(friends::friend_code(req.arg(0)));
            break;
        }
        case 0x0025: { // FriendCodeToPrincipalId(friend code) -> pid
            log_request(req, req.id() == 0x25 ? "FriendCodeToPrincipalId" : "IsValidFriendCode");
            auto r = req.reply(2, 0);
            r.push(req.arg(0));
            break;
        }
        case 0x0026: { // IsValidFriendCode(friend code) -> bool: the checksum above the PID
            log_request(req, req.id() == 0x25 ? "FriendCodeToPrincipalId" : "IsValidFriendCode");
            const uint64_t code = uint64_t(req.arg(0)) | uint64_t(req.arg(1)) << 32;
            auto r = req.reply(2, 0);
            r.push(code && friends::friend_code(uint32_t(code)) == code);
            break;
        }
        case 0x0406: { // AddFriendOnline(event, pid): signalled once the server answers
            log_request(req, "AddFriendOnline");
            {
                std::lock_guard lk(events_lock);
                nat_last = false;
                game_last = false;
            }
            const Passed passed(req);
            uint32_t pid = 0;
            for (uint32_t i = 0; i < req.normal_count(); i++)
                if (req.arg(int(i))) pid = req.arg(int(i));
            // the event is signalled when the server has answered (signal_events), and
            // GetLastResponseResult then gives how it went
            auto e = passed.handles.empty() ? nullptr : kernel::get<kernel::Event>(passed.handles[0]);
            {
                std::lock_guard lk(events_lock);
                add_event = e, add_pid = pid, add_answered = false, add_result_code = 0;
            }
            if (pid) friends::add(pid);
            {
                // answered already (offline): this thread has the kernel's lock
                std::lock_guard lk(events_lock);
                const uint32_t r = pid ? friends::add_result(pid) : 0xC8A0F000u;
                if (add_event && r != friends::ADD_PENDING) {
                    add_answered = true, add_result_code = r;
                    add_event->signal();
                    add_event.reset();
                }
            }
            req.reply(1, 0);
            break;
        }
        case 0x0409: { // RemoveFriend(pid, friend code)
            log_request(req, "RemoveFriend");
            if (req.arg(0)) friends::remove(req.arg(0));
            req.reply(1, 0);
            break;
        }
        case 0x000B: // GetMyLocalAccountId
            reply_word(req, 1);
            break;
        case 0x000E: // GetMyNcPrincipalId
            reply_word(req, card.nc_principal_id);
            break;
        case 0x0010: { // GetMyPassword(size) -> text, static buffer 0
            const std::string password = friends::password();
            auto r = req.reply(1, 2);
            push_static(req, r, 0, password.c_str(), std::min<uint32_t>(req.arg(0), uint32_t(password.size()) + 1));
            break;
        }
        case 0x0019: { // GetFriendFavoriteGame(count, keys) -> a GameKey (0x10 B) each, static buffer 0
            const auto keys = keys_in(req, req.arg(0));
            const auto list = friend_list();
            std::vector<uint8_t> out(keys.size() * 0x10);
            for (size_t i = 0; i < keys.size(); i++)
                if (const auto *f = find(list, keys[i].pid)) {
                    std::memcpy(&out[i * 0x10], &f->favorite, 8);
                    std::memcpy(&out[i * 0x10 + 8], &f->favorite_version, 2);
                }
            auto r = req.reply(1, 2);
            push_static(req, r, 0, out.data(), uint32_t(out.size()));
            break;
        }
        case 0x0031: { // GetFriendComment(count, keys) -> 17 UTF-16 units each, static buffer 0
            const auto keys = keys_in(req, req.arg(0));
            const auto list = friend_list();
            std::vector<uint16_t> out(keys.size() * 17);
            for (size_t i = 0; i < keys.size(); i++)
                if (const auto *f = find(list, keys[i].pid)) {
                    const std::u16string text = utf8_to_utf16(f->comment);
                    for (size_t k = 0; k < text.size() && k < 16; k++) out[i * 17 + k] = uint16_t(text[k]);
                }
            auto r = req.reply(1, 2);
            push_static(req, r, 0, out.data(), uint32_t(out.size() * 2));
            break;
        }
        case 0x001C: { // UnscrambleLocalFriendCode(count, scrambled codes: 12 B each) -> u64 each, static buffer 0
            // four 16-bit parts of the friend code, each XORed with the sixth (what UDS puts in a node's
            // information: local_play.cpp)
            const Passed passed(req);
            std::vector<uint8_t> out;
            for (const Buffer &b : passed.statics)
                if (b.addr && b.size >= 12) {
                    const uint32_t n = std::min<uint32_t>(req.arg(0), b.size / 12);
                    out.resize(n * 8);
                    for (uint32_t i = 0; i < n; i++) {
                        uint16_t in[6];
                        std::memcpy(in, mem::ptr(b.addr + i * 12), sizeof in);
                        for (int k = 0; k < 4; k++) in[k] ^= in[5];
                        std::memcpy(&out[i * 8], in, 8);
                    }
                    break;
                }
            auto r = req.reply(1, 2);
            push_static(req, r, 0, out.data(), uint32_t(out.size()));
            break;
        }
        case 0x001D:   // UpdateGameModeDescription(description: 128 UTF-16 units)
        case 0x001E: { // UpdateMyPresence(Presence: 11 words, description)
            const Passed passed(req);
            if (req.id() == 0x001E)
                for (int i = 0; i < 11; i++) {
                    const uint32_t w = req.arg(i);
                    std::memcpy(presence + i * 4, &w, 4);
                }
            for (const Buffer &b : passed.statics)
                if (b.addr && b.size) {
                    std::memset(presence + 0x2C, 0, 0x100);
                    std::memcpy(presence + 0x2C, mem::ptr(b.addr), std::min<uint32_t>(b.size, 0x100));
                    break;
                }
            req.reply(1, 0);
            break;
        }
        case 0x0028:   // RequestGameAuthentication(server id, name (6 words), SDK major, minor, process, event)
        case 0x002A: { // RequestServiceLocator(server id, key hash (3 words), service (2 words), SDK, process, event)
            log_request(req, req.id() == 0x28 ? "RequestGameAuthentication" : "RequestServiceLocator");
            HomeFriendsGame game{};
            const int sdk = req.id() == 0x28 ? 7 : 6;
            game.server = req.arg(0);
            game.locator = req.id() == 0x2A;
            if (game.locator) std::memcpy(game.keyhash, &req.in[2], 12), std::memcpy(game.svc, &req.in[5], 8);
            else std::memcpy(game.name, &req.in[2], 22);
            game.sdk_major = uint8_t(req.arg(sdk)), game.sdk_minor = uint8_t(req.arg(sdk + 1));
            game.title = dump().program_id();
            std::strcpy(game.code, "----");
            if (const titles::Title *t = titles::find(game.title)) {
                game.version = t->version, game.media = uint8_t(t->media);
                if (t->product_code.size() >= 10) std::memcpy(game.code, t->product_code.data() + 6, 4);
            }
            const Passed passed(req);
            {
                std::lock_guard lk(events_lock);
                game_event = passed.handles.empty() ? nullptr : kernel::get<kernel::Event>(passed.handles[0]);
                game_last = true, nat_last = false;
            }
            friends::game_login(game); // signal_events wakes the program when it has the answer
            req.reply(1, 0);
            break;
        }
        case 0x0029:   // GetGameAuthenticationData -> 0x138 bytes, static buffer 0
        case 0x002B: { // GetServiceLocatorData -> 0x198 bytes, static buffer 0
            HomeFriendsGameAnswer answer{};
            friends::game_answer(answer);
            uint8_t out[0x198] = {};
            const bool locator = req.id() == 0x2B;
            std::memcpy(out, &answer.result, 4);
            std::memcpy(out + 4, &answer.http, 4);
            std::memcpy(out + 8, answer.host, locator ? 0x7F : 0x1F);
            if (locator) out[0x188] = answer.statusdata;
            else std::memcpy(out + 0x28, &answer.port, 2);
            std::memcpy(out + (locator ? 0x88 : 0x30), answer.token, 0xFF);
            std::memcpy(out + (locator ? 0x190 : 0x130), &answer.time, 8);
            auto r = req.reply(1, 2);
            push_static(req, r, 0, out, locator ? 0x198 : 0x138);
            break;
        }
        case 0x002E: { // GetServerTimeDifference -> the PC's clock is right
            auto r = req.reply(3, 0);
            r.push64(0);
            break;
        }
        case 0x0030: { // GetServerTypes -> NASC environment, NFS type and number: retail's
            auto r = req.reply(4, 0);
            r.push(0), r.push(0), r.push(1);
            break;
        }
        case 0x0036: { // GetExtendedNatProperties -> mapping, filtering (as 0x2D), port mapping
            auto r = req.reply(4, 0);
            r.push(1), r.push(1), r.push(0);
            break;
        }
        case 0x001F: // SendInvitation
        case 0x002F: // AllowHalfAwake
        case 0x0402: // DeleteLocalAccount
        case 0x0404: // UnloadLocalAccount
        case 0x040C: // UpdateMii: friends.cpp sends the console's own at each login
            req.reply(1, 0);
            break;
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace

// home_menu/net.cpp registers it with the network services, after the runtime's own frd
void register_friends() {
    friends::on_change(signal_events);
    register_service({"frd:u", "frd:a"}, std::make_shared<Frd>());
}

} // namespace hle
