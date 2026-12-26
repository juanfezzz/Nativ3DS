// See streetpass.h. The formats (3dbrew: CECD Savegame, StreetPass; checked against the console's cecd):
//   message   0x6060: +4 size (all of it), +8 header and extra headers, +0xC body, +0x10 title,
//             +0x18 batch, +0x20 id (8), +0x2C the other side's id (8), +0x34 whom it is for (bit 0:
//             everyone), +0x35 send method, +0x36 unopened, +0x37 new, +0x48 sent, +0x54 received,
//             +0x60 made, +0x6C times left to send, +0x6D times left to pass on;
//             extra headers, body, HMAC-SHA256 of the body (0x20, key: MBoxInfo+0x10)
//   BoxInfo   0x6262: +4 file size, +8 most bytes, +0xC bytes, +0x10 most messages, +0x14 messages,
//             +0x18 biggest batch, +0x1C biggest message; then a copy of each message's 0x70 header
//   OBIndex   0x6767: +4 count, then the ids
//   MBoxInfo  0x6363: +4 title, +8 private id, +0xC two flags, +0x10 key, +0x34 used, +0x40 has unopened
//             messages, +0x41 and +0x42 not seen yet (by the program and Notifications), +0x44 received
//   MBoxList  0x6868: +4 version, +8 count, then 24 names of 16 characters
//   slot      0x6161: +4 size, +8 title, +0xC batch, +0x10 messages; the messages, one after another
#include "streetpass.h"

#include "log.h"
#include "platform.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>

namespace streetpass {
namespace {

namespace fs = std::filesystem;

constexpr size_t MSG = 0x70, HMAC = 0x20, BOX = 0x20, SLOT = 0x14, TIME = 12;
constexpr size_t MAX_BOXES = 24;

uint32_t rd(const Bytes &b, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= b.size()) std::memcpy(&v, &b[at], 4);
    return v;
}
void wr(Bytes &b, size_t at, uint32_t v) {
    if (at + 4 <= b.size()) std::memcpy(&b[at], &v, 4);
}
bool magic(const Bytes &b, uint8_t m, size_t least) { return b.size() >= least && b[0] == m && b[1] == m; }

std::string hex8(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%08x", v);
    return b;
}

// year (u32), month, day, weekday, hour, minute, second, milliseconds (u16)
void put_now(Bytes &b, size_t at) {
    if (at + TIME > b.size()) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wr(b, at, t.wYear);
    const uint8_t rest[8] = {uint8_t(t.wMonth), uint8_t(t.wDay), uint8_t(t.wDayOfWeek), uint8_t(t.wHour),
                             uint8_t(t.wMinute), uint8_t(t.wSecond), uint8_t(t.wMilliseconds), uint8_t(t.wMilliseconds >> 8)};
    std::memcpy(&b[at + 4], rest, 8);
}

std::array<uint8_t, HMAC> hmac(const uint8_t *key, size_t key_size, const uint8_t *data, size_t size) {
    std::array<uint8_t, HMAC> out{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    BCryptCreateHash(alg, &h, nullptr, 0, const_cast<PUCHAR>(key), ULONG(key_size), 0);
    BCryptHashData(h, const_cast<PUCHAR>(data), ULONG(size), 0);
    BCryptFinishHash(h, out.data(), HMAC, 0);
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

// the sizes in a message's header make sense for `size` bytes
bool sound(const Bytes &m) {
    if (!magic(m, 0x60, MSG)) return false;
    const uint64_t head = rd(m, 8), body = rd(m, 0xC);
    return head >= MSG && head + body <= m.size();
}
bool hmac_ok(const Bytes &m, const Bytes &info) {
    const size_t head = rd(m, 8), body = rd(m, 0xC);
    if (!sound(m) || info.size() < 0x30 || head + body + HMAC > m.size()) return false;
    const auto h = hmac(&info[0x10], 0x20, m.data() + head, body);
    return std::memcmp(h.data(), &m[head + body], HMAC) == 0;
}

Bytes as_bytes(const MessageId &id) { return {id.begin(), id.end()}; }
MessageId id_of(const uint8_t *p) {
    MessageId id;
    std::memcpy(id.data(), p, 8);
    return id;
}

// a BoxInfo, with its entries
struct Box {
    fs::path file;
    Bytes data;
    Box(uint32_t box, bool outbox) : file(path_of(box, outbox ? OUTBOX_INFO : INBOX_INFO)), data(read_file(file)) {}
    bool ok() const { return magic(data, 0x62, BOX); }
    size_t count() const { return std::min<size_t>(rd(data, 0x14), (data.size() - BOX) / MSG); }
    uint8_t *entry(size_t i) { return &data[BOX + i * MSG]; }
    uint32_t most_bytes() const { return rd(data, 8); }
    uint32_t bytes() const { return rd(data, 0xC); }
    uint32_t most() const { return rd(data, 0x10); }
    int find(const uint8_t *id) {
        for (size_t i = 0; i < count(); i++)
            if (!std::memcmp(entry(i) + 0x20, id, 8)) return int(i);
        return -1;
    }
    bool full() const {
        return (most() && count() >= most()) || (most_bytes() && bytes() >= most_bytes());
    }
    // the entry of a message (new, or in place of the one with its id) of `size` bytes, `old` before
    void put(const Bytes &message, uint32_t size, uint32_t old) {
        const int at = find(&message[0x20]);
        const size_t n = count();
        if (at >= 0) {
            std::memcpy(entry(size_t(at)), message.data(), MSG);
        } else {
            data.resize(BOX + n * MSG);
            data.insert(data.end(), message.begin(), message.begin() + MSG);
            wr(data, 0x14, uint32_t(n + 1));
        }
        wr(data, 0xC, bytes() - std::min(bytes(), old) + size);
        save();
    }
    void drop(const uint8_t *id, uint32_t size) {
        const int at = find(id);
        if (at < 0) return;
        const size_t n = count();
        data.erase(data.begin() + BOX + at * MSG, data.begin() + BOX + (at + 1) * MSG);
        wr(data, 0x14, uint32_t(n - 1));
        wr(data, 0xC, bytes() - std::min(bytes(), size));
        save();
    }
    void save() {
        wr(data, 4, uint32_t(data.size()));
        write_file(file, data.data(), data.size());
    }
};

void touch_mailbox(uint32_t box, size_t field) {
    Bytes info = read_file(path_of(box, MBOX_INFO));
    if (!magic(info, 0x63, 0x60)) return;
    put_now(info, field);
    write_file(path_of(box, MBOX_INFO), info.data(), info.size());
}

// what the HOME Menu's green mark and Notifications' unread count go by; the programs clear them
void mark_new(uint32_t box) {
    Bytes info = read_file(path_of(box, MBOX_INFO));
    if (!magic(info, 0x63, 0x60)) return;
    info[0x40] = info[0x41] = info[0x42] = 1;
    write_file(path_of(box, MBOX_INFO), info.data(), info.size());
}

Bytes read_list() {
    Bytes list = read_file(path_of(0, MBOX_LIST));
    if (!magic(list, 0x68, 12)) {
        list.assign(0x18C, 0);
        list[0] = 0x68, list[1] = 0x68, list[4] = 1;
    }
    list.resize(std::max<size_t>(list.size(), 0x18C));
    return list;
}
std::vector<uint32_t> names(const Bytes &list) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < std::min<size_t>(rd(list, 8), MAX_BOXES); i++) {
        const std::string s(reinterpret_cast<const char *>(&list[12 + i * 16]), 16);
        if (const uint32_t id = uint32_t(std::strtoul(s.c_str(), nullptr, 16))) out.push_back(id);
    }
    return out;
}
void write_list(const std::vector<uint32_t> &ids) {
    Bytes list = read_list();
    std::fill(list.begin() + 12, list.begin() + 0x18C, uint8_t(0));
    const size_t n = std::min(ids.size(), MAX_BOXES);
    wr(list, 8, uint32_t(n));
    for (size_t i = 0; i < n; i++) std::memcpy(&list[12 + i * 16], hex8(ids[i]).data(), 8);
    write_file(path_of(0, MBOX_LIST), list.data(), list.size());
}

} // namespace

Lock::Lock() {
    // named for the process: its modules have their own copies of everything else
    handle = CreateMutexW(nullptr, FALSE, (L"Local\\HomeMenu3DS-cec-" + std::to_wstring(GetCurrentProcessId())).c_str());
    WaitForSingleObject(handle, INFINITE);
}
Lock::~Lock() {
    ReleaseMutex(handle);
    CloseHandle(handle);
}

fs::path path_of(uint32_t id, uint32_t type, const Bytes &message) {
    const fs::path root = platform::state_dir() / "cec" / "CEC", box = root / hex8(id);
    auto name = [&] {
        std::string s = "_";
        char b[4];
        for (uint8_t c : message) std::snprintf(b, sizeof b, "%02x", c), s += b;
        return s;
    };
    switch (type) {
    case MBOX_LIST: return root / "MBoxList____";
    case MBOX_INFO: return box / "MBoxInfo____";
    case INBOX_INFO: return box / "InBox___" / "BoxInfo_____";
    case OUTBOX_INFO: return box / "OutBox__" / "BoxInfo_____";
    case OUTBOX_INDEX: return box / "OutBox__" / "OBIndex_____";
    case INBOX_MSG: return box / "InBox___" / name();
    case OUTBOX_MSG: return box / "OutBox__" / name();
    case ROOT_DIR: return root;
    case MBOX_DIR: return box;
    case INBOX_DIR: return box / "InBox___";
    case OUTBOX_DIR: return box / "OutBox__";
    }
    if (type >= 101 && type <= 199) {
        char b[16];
        std::snprintf(b, sizeof b, "MBoxData.%03u", type - 100);
        return box / b;
    }
    return {};
}

Bytes read_file(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

bool write_file(const fs::path &p, const uint8_t *data, size_t size) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char *>(data), std::streamsize(size));
    return bool(f);
}

void ensure_list() {
    const Bytes list = read_list();
    auto ids = names(list);
    std::error_code ec;
    // the ones made before the list was kept
    for (auto &e : fs::directory_iterator(path_of(0, ROOT_DIR), ec)) {
        const uint32_t id = uint32_t(std::strtoul(e.path().filename().string().c_str(), nullptr, 16));
        if (e.is_directory(ec) && id && magic(read_file(path_of(id, MBOX_INFO)), 0x63, 0x60) &&
            std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(id);
    }
    if (ids != names(list) || !fs::exists(path_of(0, MBOX_LIST))) write_list(ids);
}

std::vector<uint32_t> mailboxes() { return names(read_list()); }

void list_mailbox(uint32_t id) {
    auto ids = mailboxes();
    if (!id || std::find(ids.begin(), ids.end(), id) != ids.end()) return;
    ids.push_back(id);
    write_list(ids);
    LOG("cecd: mailbox %08x is in the list (%zu)", id, ids.size());
}

void unlist_mailbox(uint32_t id) {
    auto ids = mailboxes();
    if (std::erase(ids, id)) write_list(ids);
}

uint32_t write_message(uint32_t box, bool outbox, MessageId &id, Bytes m, const Bytes *key) {
    if (!magic(m, 0x60, MSG)) return ERR_SIZE;
    if (rd(m, 0x10) != box) return ERR_OTHER_TITLE;
    const bool fresh = std::all_of(id.begin(), id.end(), [](uint8_t c) { return c == 0; });
    if (fresh) {
        BCryptGenRandom(nullptr, id.data(), 8, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        put_now(m, 0x60);
    }
    std::memcpy(&m[0x20], id.data(), 8);
    if (key) {
        const size_t head = rd(m, 8), body = rd(m, 0xC);
        if (!sound(m)) return ERR_SIZE;
        m.resize(head + body);
        const auto h = hmac(key->data(), key->size(), m.data() + head, body);
        m.insert(m.end(), h.begin(), h.end());
    }
    const fs::path file = path_of(box, outbox ? OUTBOX_MSG : INBOX_MSG, as_bytes(id));
    std::error_code ec;
    const bool there = fs::exists(file, ec);
    const uint32_t old = there ? uint32_t(fs::file_size(file, ec)) : 0;
    Box info(box, outbox);
    if (info.ok()) {
        const uint32_t biggest = rd(info.data, 0x1C);
        if ((biggest && m.size() > biggest) || (!there && info.most() && info.count() >= info.most()) ||
            (info.most_bytes() && info.bytes() - std::min(info.bytes(), old) + m.size() > info.most_bytes())) {
            LOG("cecd: %08x: no room for a message of %zu bytes (%zu of %u messages, %u of %u bytes)", box, m.size(),
                info.count(), info.most(), info.bytes(), info.most_bytes());
            return ERR_FULL;
        }
    }
    if (!write_file(file, m.data(), m.size())) return ERR_NO_DATA;
    if (info.ok()) info.put(m, uint32_t(m.size()), old);
    if (outbox) index_message(box, as_bytes(id), true);
    return OK;
}

void delete_message(uint32_t box, bool outbox, const Bytes &id) {
    if (id.size() < 8) return;
    const fs::path file = path_of(box, outbox ? OUTBOX_MSG : INBOX_MSG, id);
    std::error_code ec;
    const uint32_t size = fs::exists(file, ec) ? uint32_t(fs::file_size(file, ec)) : 0;
    fs::remove(file, ec);
    if (Box info(box, outbox); info.ok()) info.drop(id.data(), size);
    if (outbox) index_message(box, id, false);
}

void rebuild_box(uint32_t box, bool outbox) {
    Box info(box, outbox);
    if (!info.ok()) return;
    std::vector<Bytes> heads;
    uint32_t bytes = 0;
    std::error_code ec;
    for (auto &e : fs::directory_iterator(path_of(box, outbox ? OUTBOX_DIR : INBOX_DIR), ec)) {
        if (e.path().filename().string()[0] != '_') continue;
        const Bytes m = read_file(e.path());
        if (!magic(m, 0x60, MSG)) continue;
        heads.emplace_back(m.begin(), m.begin() + MSG);
        bytes += uint32_t(m.size());
    }
    if (heads.size() == info.count() && bytes == info.bytes() && info.data.size() == BOX + heads.size() * MSG) {
        bool same = true;
        for (const Bytes &h : heads) same = same && info.find(&h[0x20]) >= 0;
        if (same) return;
    }
    // the oldest first, as they were put in
    std::sort(heads.begin(), heads.end(), [](const Bytes &a, const Bytes &b) {
        if (rd(a, 0x60) != rd(b, 0x60)) return rd(a, 0x60) < rd(b, 0x60);
        return std::memcmp(&a[0x64], &b[0x64], 8) < 0;
    });
    LOG("cecd: %08x: the %s lists its %zu messages again (it had %zu)", box, outbox ? "outbox" : "inbox", heads.size(), info.count());
    info.data.resize(BOX);
    for (const Bytes &h : heads) info.data.insert(info.data.end(), h.begin(), h.end());
    wr(info.data, 0x14, uint32_t(heads.size())), wr(info.data, 0xC, bytes);
    info.save();
}

void rebuild_index(uint32_t box) {
    Bytes index(8, 0);
    index[0] = 0x67, index[1] = 0x67;
    uint32_t n = 0;
    std::error_code ec;
    for (auto &e : fs::directory_iterator(path_of(box, OUTBOX_DIR), ec)) {
        if (e.path().filename().string()[0] != '_') continue;
        const Bytes m = read_file(e.path());
        if (magic(m, 0x60, MSG)) index.insert(index.end(), m.begin() + 0x20, m.begin() + 0x28), n++;
    }
    wr(index, 4, n);
    write_file(path_of(box, OUTBOX_INDEX), index.data(), index.size());
}

void index_message(uint32_t box, const Bytes &id, bool add) {
    if (id.size() < 8) return;
    const fs::path file = path_of(box, OUTBOX_INDEX);
    Bytes index = read_file(file);
    if (!magic(index, 0x67, 8) || index.size() != 8 + size_t(rd(index, 4)) * 8) {
        rebuild_index(box);
        index = read_file(file);
    }
    size_t at = 8;
    while (at < index.size() && std::memcmp(&index[at], id.data(), 8)) at += 8;
    if (add == (at < index.size())) return;
    if (add) index.insert(index.end(), id.begin(), id.begin() + 8);
    else index.erase(index.begin() + ptrdiff_t(at), index.begin() + ptrdiff_t(at) + 8);
    wr(index, 4, uint32_t((index.size() - 8) / 8));
    write_file(file, index.data(), index.size());
}

uint32_t replace_body(uint32_t box, bool outbox, const Bytes &id, const Bytes &body) {
    const fs::path file = path_of(box, outbox ? OUTBOX_MSG : INBOX_MSG, id);
    Bytes m = read_file(file);
    const Bytes info = read_file(path_of(box, MBOX_INFO));
    const size_t head = rd(m, 8);
    if (!sound(m) || !magic(info, 0x63, 0x60) || head + body.size() + HMAC > m.size()) return ERR_NO_DATA;
    std::copy(body.begin(), body.end(), m.begin() + ptrdiff_t(head));
    const auto h = hmac(&info[0x10], 0x20, body.data(), body.size());
    std::copy(h.begin(), h.end(), m.begin() + ptrdiff_t(head + body.size()));
    return write_file(file, m.data(), m.size()) ? OK : ERR_NO_DATA;
}

// ---- the exchange ----

Exchange::Exchange(bool all_messages) {
    const uint8_t whom = all_messages ? 3 : 1;
    for (const uint32_t id : mailboxes()) {
        const Bytes info = read_file(path_of(id, MBOX_INFO));
        if (!magic(info, 0x63, 0x60) || !info[0xD]) continue; // not made, or StreetPass off for it
        rebuild_box(id, false), rebuild_box(id, true);
        Box in(id, false), out(id, true);
        if (!in.ok() || !out.ok()) continue;
        Title t;
        t.meta.title = id;
        Bytes messages;
        uint32_t batch = 0;
        for (size_t i = 0; i < out.count() && t.messages.size() < 0x40; i++) {
            const uint8_t *h = out.entry(i);
            if (h[0x6C] == 0 || (!(h[0x34] & whom) && h[0x35] != 1)) continue; // sent enough, or not for this
            uint32_t its = 0;
            std::memcpy(&its, h + 0x18, 4);
            if (t.messages.empty()) batch = its, t.meta.method = h[0x35];
            else if (its != batch) continue;
            const Bytes m = read_file(path_of(id, OUTBOX_MSG, Bytes(h + 0x20, h + 0x28)));
            if (!sound(m) || rd(m, 4) != m.size() || messages.size() + m.size() > SLOT_MAX) continue;
            messages.insert(messages.end(), m.begin(), m.end());
            t.messages.push_back(id_of(h + 0x20));
        }
        if (t.messages.empty()) continue;
        if (in.full()) {
            if (t.meta.method == 3) t.meta.method = 2;
            else if (t.meta.method != 2) continue;
        }
        if (t.meta.method != 1) {
            Bytes s(SLOT, 0);
            s[0] = s[1] = 0x61;
            wr(s, 4, uint32_t(SLOT + messages.size())), wr(s, 8, id), wr(s, 0xC, batch);
            wr(s, 0x10, uint32_t(t.messages.size()));
            s.insert(s.end(), messages.begin(), messages.end());
            t.slot = std::move(s);
        }
        t.meta.size = uint32_t(t.slot.size());
        send_.push_back(t.meta);
        titles_.push_back(std::move(t));
    }
}

uint32_t Exchange::initialise() { return state_ == CREATED ? (state_ = SEND_READY, OK) : ERR_WRONG_STATE; }

uint32_t Exchange::slot(uint32_t title, Bytes &out) const {
    if (state_ != SEND_READY) return ERR_WRONG_STATE;
    for (auto &t : titles_)
        if (t.meta.title == title) return out = t.slot, OK;
    return ERR_NO_TITLE;
}

uint32_t Exchange::set_sent(uint32_t title, bool ok) {
    if (state_ < SEND_READY || state_ > RECEIVING) return ERR_WRONG_STATE;
    for (auto &t : titles_)
        if (t.meta.title == title) return t.sent = ok, OK;
    return ERR_NO_TITLE;
}

uint32_t Exchange::finish_send() { return state_ == SEND_READY ? (state_ = SEND_DONE, OK) : ERR_WRONG_STATE; }
uint32_t Exchange::start_receive() { return state_ == SEND_DONE ? (state_ = RECEIVING, OK) : ERR_WRONG_STATE; }

uint32_t Exchange::set_received(const std::vector<Metadata> &m) {
    if (state_ != RECEIVING) return ERR_WRONG_STATE;
    receive_ = m;
    return OK;
}

uint32_t Exchange::add_slot(uint32_t title, const Bytes &s) {
    if (state_ != RECEIVING) return ERR_WRONG_STATE;
    if (s.size() > SLOT_MAX + SLOT) return ERR_TOO_BIG;
    const auto box = mailboxes();
    const Bytes info = read_file(path_of(title, MBOX_INFO));
    Box in(title, false);
    if (std::find(box.begin(), box.end(), title) == box.end() || !magic(info, 0x63, 0x60) || !in.ok()) return ERR_NO_TITLE;
    if (!magic(s, 0x61, SLOT) || rd(s, 4) > s.size()) return ERR_SIZE;
    size_t at = SLOT, stored = 0;
    for (uint32_t i = 0; i < std::min<uint32_t>(rd(s, 0x10), 0x40) && at + MSG <= s.size(); i++) {
        const uint32_t size = rd(s, at + 4);
        if (size < MSG || size > s.size() - at) break;
        Bytes m(s.begin() + ptrdiff_t(at), s.begin() + ptrdiff_t(at + size));
        at += size;
        if (rd(m, 0x10) != title || !hmac_ok(m, info)) {
            LOG("cecd: %08x: a message came with a wrong signature: dropped", title);
            continue;
        }
        if (Box now(title, false); now.find(&m[0x20]) >= 0) continue; // here already
        if (m[0x6D] == 0) continue;                                  // it may not go any further
        m[0x6D]--;
        m[0x36] = 1, m[0x37] = 1;
        put_now(m, 0x48), put_now(m, 0x54);
        for (auto &t : titles_) // the one it was exchanged for
            if (t.meta.title == title && t.sent && t.meta.method != 1) std::memcpy(&m[0x2C], t.messages[0].data(), 8);
        MessageId id = id_of(&m[0x20]);
        if (const uint32_t r = write_message(title, false, id, m, nullptr)) return stored ? OK : r;
        if (m[0x6D]) write_message(title, true, id, m, nullptr); // passed on to the next ones
        arrivals_.push_back({title, id});
        stored++;
    }
    if (stored) touch_mailbox(title, 0x44), mark_new(title);
    return OK;
}

uint32_t Exchange::finish_receive() {
    if (state_ != RECEIVING) return ERR_WRONG_STATE;
    state_ = RECEIVED;
    for (auto &t : titles_) {
        if (!t.sent || t.meta.method == 1) continue;
        for (const MessageId &id : t.messages) {
            const fs::path file = path_of(t.meta.title, OUTBOX_MSG, as_bytes(id));
            Bytes m = read_file(file);
            if (!magic(m, 0x60, MSG) || m[0x6C] == 0 || m[0x6C] == 0xFF) continue; // 0xFF: always sent
            m[0x6C]--;
            write_file(file, m.data(), m.size());
            if (Box out(t.meta.title, true); out.ok()) out.put(m, uint32_t(m.size()), uint32_t(m.size()));
        }
        touch_mailbox(t.meta.title, 0x34);
    }
    return OK;
}

uint32_t Exchange::done(bool) {
    state_ = FINISHED;
    return OK;
}

bool netpass_patch(uint32_t module_low) {
    const char *data = std::getenv("HOME_DATA_DIR");
    const fs::path luma = (data && *data ? platform::state_dir() : platform::state_dir().parent_path().parent_path()) / "sdmc" / "luma";
    char name[32];
    std::snprintf(name, sizeof name, "00040130%08x.ips", module_low);
    const Bytes ips = read_file(luma / "sysmodules" / name);
    if (ips.empty()) return false;
    std::ifstream ini(luma / "config.ini");
    bool on = false;
    for (std::string line; std::getline(ini, line);) {
        std::erase_if(line, [](char c) { return c == ' ' || c == '\r' || c == '\t'; });
        if (line == "enable_external_firm_and_modules=1") on = true;
    }
    if (!on) return false;
    static const std::string mark = "netpass";
    // cecd's is a single number (whom the messages are for); the others name the server
    return module_low == 0x2602 || std::search(ips.begin(), ips.end(), mark.begin(), mark.end()) != ips.end();
}

} // namespace streetpass
