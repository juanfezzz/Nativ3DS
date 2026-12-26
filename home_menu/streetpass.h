#pragma once
// StreetPass's files and rules, as the console's cecd module keeps them: mailboxes, messages (with
// their HMAC), and the exchange with a relay (SPR), used by the cecd service (cecd.cpp, the programs')
// and by SpotPass's own relay task (boss.cpp). Nothing here touches the guest.
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace streetpass {

using Bytes = std::vector<uint8_t>;
using MessageId = std::array<uint8_t, 8>;

enum Path : uint32_t {
    MBOX_LIST = 1, MBOX_INFO, INBOX_INFO, OUTBOX_INFO, OUTBOX_INDEX, INBOX_MSG, OUTBOX_MSG,
    ROOT_DIR = 10, MBOX_DIR, INBOX_DIR, OUTBOX_DIR,
};
constexpr uint32_t OK = 0;
constexpr uint32_t ERR_NO_DATA = 0xC8A10BEF;    // CEC, not found (what the programs expect for a missing file)
constexpr uint32_t ERR_WRONG_STATE = 0xE0A10BEE; // the exchange's steps are out of order
constexpr uint32_t ERR_NO_TITLE = 0xC8810BEF;
constexpr uint32_t ERR_SIZE = 0xC8E1086A;
constexpr uint32_t ERR_OTHER_TITLE = 0xC8E1086B, ERR_FULL = 0xC8E10869;
constexpr uint32_t ERR_TOO_BIG = 0xE0E10BFD;
constexpr uint32_t SLOT_MAX = 0x19000; // a slot's messages

// where a path type is kept; empty if the type is not one
std::filesystem::path path_of(uint32_t id, uint32_t type, const Bytes &message = {});
inline bool is_dir(uint32_t type) { return type >= ROOT_DIR && type <= OUTBOX_DIR; }
Bytes read_file(const std::filesystem::path &p);
bool write_file(const std::filesystem::path &p, const uint8_t *data, size_t size);

// one at a time, also between the menu's module and a program's (the relay runs in the menu's)
struct Lock {
    Lock();
    ~Lock();
    Lock(const Lock &) = delete;
    void *handle;
};

void ensure_list();                 // the list of mailboxes, and every mailbox in it
void list_mailbox(uint32_t id);     // a mailbox was made
void unlist_mailbox(uint32_t id);   // or deleted
std::vector<uint32_t> mailboxes();

// a program's message into its inbox or outbox. An id of zeros gets a new one (returned in `id`);
// with a key the message's HMAC is made here
uint32_t write_message(uint32_t box, bool outbox, MessageId &id, Bytes message, const Bytes *hmac_key);
void delete_message(uint32_t box, bool outbox, const Bytes &id);
// BoxInfo's list of messages from the ones that are there: a program writes the file back with none (the
// Mii Plaza, after each message it puts in the outbox), and only its limits are the program's
void rebuild_box(uint32_t box, bool outbox);
void rebuild_index(uint32_t box);                             // OBIndex from what is in the outbox
void index_message(uint32_t box, const Bytes &id, bool add);  // one id in or out of it
// a message's body changed in place, with its HMAC (SetData 6)
uint32_t replace_body(uint32_t box, bool outbox, const Bytes &id, const Bytes &body);

struct Arrival {
    uint32_t box = 0;
    MessageId id{};
};

struct Metadata { // of a slot: how the title exchanges, and its size
    uint8_t method = 0; // 0 exchange, 1 only receives, 2 only sends, 3 sends and receives
    uint32_t title = 0, size = 0;
};

// the exchange with a relay: what is sent is chosen when it is made; what comes is stored when
// the reception is finished
class Exchange {
public:
    enum State : uint8_t { CREATED, SEND_READY = 2, SEND_DONE, RECEIVING, RECEIVED, FINISHED };
    explicit Exchange(bool all_messages); // NetPass's patch: also what isn't meant for everyone
    uint32_t initialise();
    const std::vector<Metadata> &to_send() const { return send_; }
    uint32_t slot(uint32_t title, Bytes &out) const;
    uint32_t set_sent(uint32_t title, bool ok);
    uint32_t finish_send();
    uint32_t start_receive();
    uint32_t set_received(const std::vector<Metadata> &m);
    uint32_t add_slot(uint32_t title, const Bytes &slot);
    uint32_t finish_receive(); // send counts and times
    uint32_t done(bool ok);
    State state() const { return state_; }
    const std::vector<Arrival> &arrivals() const { return arrivals_; }

private:
    struct Title {
        Metadata meta;
        Bytes slot;
        std::vector<MessageId> messages;
        bool sent = false, failed = false;
    };
    std::vector<Title> titles_;
    std::vector<Metadata> send_, receive_;
    std::vector<Arrival> arrivals_;
    State state_ = CREATED;
};

// Luma's replaced system modules (<sd>/luma/sysmodules/<id>.ips with enable_external_firm_and_modules
// = 1 in luma/config.ini): what NetPass's change is done here as behaviour
bool netpass_patch(uint32_t module_low); // 0x2602 cecd, 0x3402 boss, 0x8002 ns

} // namespace streetpass
