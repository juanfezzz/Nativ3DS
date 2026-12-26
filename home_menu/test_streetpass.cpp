// Two consoles exchange StreetPass messages through a relay, without any network: the files and rules
// of streetpass.cpp. sh home_menu/test_streetpass.sh
#include "streetpass.h"
#include "platform.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

static std::filesystem::path console;
namespace platform {
std::filesystem::path state_dir() { return console; }
}

using namespace streetpass;
static int failures = 0, checks = 0;
#define CHECK(x) (checks++, (x) ? void() : (failures++, void(std::printf("FAILED line %d: %s\n", __LINE__, #x))))

static uint32_t u32(const Bytes &b, size_t at) { uint32_t v = 0; if (at + 4 <= b.size()) std::memcpy(&v, &b[at], 4); return v; }
static void put(Bytes &b, size_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); }
static const Bytes KEY(0x20, 'k');

static void make_box(uint32_t id, uint32_t most, uint8_t enabled = 1) {
    Bytes info(0x60, 0);
    info[0] = info[1] = 0x63, put(info, 4, id), info[0xC] = 1, info[0xD] = enabled;
    std::copy(KEY.begin(), KEY.end(), info.begin() + 0x10);
    write_file(path_of(id, MBOX_INFO), info.data(), info.size());
    Bytes box(0x20, 0);
    box[0] = box[1] = 0x62, put(box, 8, 0x8000), put(box, 0x10, most), put(box, 0x18, most), put(box, 0x1C, 0x4000);
    write_file(path_of(id, INBOX_INFO), box.data(), box.size());
    write_file(path_of(id, OUTBOX_INFO), box.data(), box.size());
    list_mailbox(id);
}
static Bytes message(uint32_t title, const char *text, uint8_t method = 0, uint8_t sends = 0xFF, uint8_t forward = 1, uint8_t whom = 1) {
    const size_t n = std::strlen(text);
    Bytes m(0x70, 0);
    m[0] = m[1] = 0x60;
    put(m, 4, uint32_t(0x70 + n + 0x20)), put(m, 8, 0x70), put(m, 0xC, uint32_t(n)), put(m, 0x10, title);
    m[0x34] = whom, m[0x35] = method, m[0x6C] = sends, m[0x6D] = forward;
    m.insert(m.end(), text, text + n);
    m.resize(m.size() + 0x20);
    return m;
}
static MessageId send(uint32_t title, const Bytes &m, uint32_t expect = OK) {
    MessageId id{};
    CHECK(write_message(title, true, id, m, &KEY) == expect);
    return id;
}
static Bytes box_of(uint32_t t, bool out) { return read_file(path_of(t, out ? OUTBOX_INFO : INBOX_INFO)); }

int main(int, char **argv) {
    const std::filesystem::path root = argv[1], a = root / "a", b = root / "b";
    const uint32_t T = 0x0007AD00, U = 0x00030800;
    console = a;
    ensure_list();
    CHECK(read_file(path_of(0, MBOX_LIST)).size() == 0x18C);
    make_box(T, 2), make_box(U, 5);
    CHECK(mailboxes().size() == 2);
    const MessageId first = send(T, message(T, "from A"));
    CHECK(first != MessageId{});
    Bytes info = box_of(T, true), index = read_file(path_of(T, OUTBOX_INDEX));
    CHECK(info.size() == 0x20 + 0x70 && u32(info, 4) == info.size() && u32(info, 0x14) == 1 && u32(info, 0xC) == 0x70 + 6 + 0x20);
    CHECK(index.size() == 16 && index[0] == 0x67 && u32(index, 4) == 1 && !std::memcmp(&index[8], first.data(), 8));
    // written again under its id: still one
    MessageId again = first;
    CHECK(write_message(T, true, again, message(T, "from A, longer"), &KEY) == OK && again == first);
    CHECK(u32(box_of(T, true), 0x14) == 1 && u32(box_of(T, true), 0xC) == 0x70 + 14 + 0x20);
    const MessageId second = send(T, message(T, "two", 0, 2));
    send(T, message(T, "three"), ERR_FULL);      // the mailbox takes 2
    send(T, message(U, "other"), ERR_OTHER_TITLE);
    delete_message(T, true, Bytes(second.begin(), second.end()));
    CHECK(u32(box_of(T, true), 0x14) == 1 && read_file(path_of(T, OUTBOX_INDEX)).size() == 16);
    CHECK(read_file(path_of(T, OUTBOX_MSG, Bytes(second.begin(), second.end()))).empty());
    const MessageId twice = send(T, message(T, "two", 0, 2));
    // the other console
    console = b;
    make_box(T, 2);
    const MessageId theirs = send(T, message(T, "from B"));
    Exchange eb(false);
    CHECK(eb.add_slot(T, {}) == ERR_WRONG_STATE && eb.finish_send() == ERR_WRONG_STATE);
    Bytes slot_b;
    CHECK(eb.slot(T, slot_b) == ERR_WRONG_STATE && eb.initialise() == OK && eb.slot(T, slot_b) == OK && eb.slot(U, slot_b) == ERR_NO_TITLE);
    // A's exchange
    console = a;
    send(U, message(U, "only for friends", 0, 0xFF, 1, 2));
    CHECK(Exchange(false).to_send().size() == 1 && Exchange(true).to_send().size() == 2); // NetPass's patch
    Exchange ea(false);
    ea.initialise();
    Bytes slot_a;
    CHECK(ea.slot(T, slot_a) == OK && u32(slot_a, 4) == slot_a.size() && u32(slot_a, 0x10) == 2 && u32(slot_a, 8) == T);
    CHECK(ea.to_send()[0].size == slot_a.size());
    CHECK(ea.set_sent(T, true) == OK && ea.finish_send() == OK && ea.start_receive() == OK);
    CHECK(ea.set_received({{0, T, uint32_t(slot_b.size())}}) == OK && ea.add_slot(T, slot_b) == OK);
    CHECK(ea.add_slot(T, slot_b) == OK && ea.arrivals().size() == 1); // the same again: once
    CHECK(ea.finish_receive() == OK && ea.done(true) == OK);
    Bytes in = box_of(T, false);
    CHECK(u32(in, 0x14) == 1 && !std::memcmp(&in[0x20 + 0x20], theirs.data(), 8) && in[0x20 + 0x36] == 1 && in[0x20 + 0x37] == 1);
    CHECK(in[0x20 + 0x6D] == 0 && u32(in, 0x20 + 0x54) > 2000 && !std::memcmp(&in[0x20 + 0x2C], first.data(), 8));
    CHECK(read_file(path_of(T, INBOX_MSG, Bytes(theirs.begin(), theirs.end()))).size() == 0x70 + 6 + 0x20);
    // sent once: the one with 2 times left has 1, the one for always is the same
    CHECK(read_file(path_of(T, OUTBOX_MSG, Bytes(twice.begin(), twice.end())))[0x6C] == 1);
    CHECK(read_file(path_of(T, OUTBOX_MSG, Bytes(first.begin(), first.end())))[0x6C] == 0xFF);
    // B: a signature that isn't right, then A's two; then full
    console = b;
    eb.set_sent(T, true), eb.finish_send(), eb.start_receive();
    Bytes wrong = slot_a;
    wrong[0x14 + 0x70] ^= 1;
    CHECK(eb.add_slot(T, wrong) == OK && eb.arrivals().size() == 1);
    CHECK(eb.add_slot(T, slot_a) == OK && eb.arrivals().size() == 2 && u32(box_of(T, false), 0x14) == 2);
    eb.finish_receive();
    CHECK(Exchange(false).to_send().empty()); // the inbox is full: no exchange
    // passed on: two steps left, so it goes to the outbox too
    delete_message(T, false, Bytes(first.begin(), first.end())), delete_message(T, false, Bytes(twice.begin(), twice.end()));
    CHECK(u32(box_of(T, false), 0x14) == 0 && u32(box_of(T, false), 0xC) == 0);
    console = a;
    const MessageId far = send(U, message(U, "far", 0, 1, 2));
    Exchange e2(false);
    e2.initialise();
    Bytes slot_far;
    CHECK(e2.slot(U, slot_far) == OK);
    console = b;
    make_box(U, 3);
    Exchange e3(false);
    e3.initialise(), e3.finish_send(), e3.start_receive();
    CHECK(e3.add_slot(U, slot_far) == OK && u32(box_of(U, true), 0x14) == 1 && u32(box_of(U, false), 0x14) == 1);
    // the body changed in place keeps a right signature
    console = a;
    const Bytes far_id(far.begin(), far.end());
    CHECK(replace_body(U, true, far_id, {'n', 'e', 'w'}) == OK);
    Exchange e4(false);
    e4.initialise();
    CHECK(e4.slot(U, slot_far) == OK);
    console = b;
    delete_message(U, false, far_id);
    Exchange e5(false);
    e5.initialise(), e5.finish_send(), e5.start_receive();
    CHECK(e5.add_slot(U, slot_far) == OK && e5.arrivals().size() == 1);
    const Bytes marked = read_file(path_of(U, MBOX_INFO));
    CHECK(marked[0x40] == 1 && marked[0x41] == 1 && marked[0x42] == 1);
    // broken slots: nothing happens
    for (size_t cut = 0; cut < slot_a.size(); cut += 7) e5.add_slot(T, Bytes(slot_a.begin(), slot_a.begin() + ptrdiff_t(cut)));
    for (size_t at = 0; at < 0x84; at++) {
        Bytes bad = slot_a;
        bad[at] ^= 0xFF;
        e5.add_slot(T, bad);
    }
    CHECK(u32(box_of(T, false), 0x14) <= 2);
    // the program writes the box's information back without its messages, after putting one in the outbox
    // (the Mii Plaza): they are listed again and still go out
    delete_message(U, true, far_id);
    const MessageId kept = send(U, message(U, "the Plaza's card"));
    Bytes emptied = box_of(U, true);
    const uint32_t bytes = u32(emptied, 0xC), listed = u32(emptied, 0x14);
    emptied.resize(0x20), put(emptied, 0x14, 0), put(emptied, 0xC, 0);
    write_file(path_of(U, OUTBOX_INFO), emptied.data(), emptied.size());
    rebuild_box(U, true);
    CHECK(listed >= 1 && u32(box_of(U, true), 0x14) == listed && u32(box_of(U, true), 0xC) == bytes && u32(box_of(U, true), 4) == box_of(U, true).size());
    write_file(path_of(U, OUTBOX_INFO), emptied.data(), emptied.size()); // or found so when it is sent
    {
        Exchange e6(false);
        e6.initialise();
        Bytes slot;
        CHECK(e6.slot(U, slot) == OK && std::search(slot.begin(), slot.end(), kept.begin(), kept.end()) != slot.end());
    }
    unlist_mailbox(U);
    CHECK(mailboxes().size() == 1);
    ensure_list(); // its folder is still there: in the list again
    CHECK(mailboxes().size() == 2);
    make_box(U, 3, 0); // StreetPass off for it
    CHECK(Exchange(true).to_send().size() <= 1);
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
