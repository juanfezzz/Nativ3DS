#pragma once
// Local wireless rooms: the protocol of Citra/Azahar's multiplayer rooms, so a real 3DS with the
// 3DS Link plugin (Luma3DS) and other emulators can share the air with us. Written from the
// protocol's description (no code taken from those projects):
//   - ENet over UDP (default port 24872), one channel, every message reliable
//   - a message is a type byte and its fields; integers big-endian, a string is a u32 length and
//     its bytes, a list a u32 count and its items, a MAC address its 6 bytes
//   - member -> room: JoinRequest, SetGameInfo, WifiPacket (and chat, ignored here)
//   - room -> member: JoinSuccess (the MAC the room gives it), RoomInformation (members), the
//     refusals, WifiPacket (from another member: to everyone, or to the one with that MAC)
// A WifiPacket stands for an 802.11 frame on the air: its type (beacon, data, authentication,
// association response, deauthentication, node map), channel, transmitter and destination MAC,
// and the frame's body (local_play.cpp builds and reads them as the console's wireless module does).
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace room {

constexpr uint16_t DEFAULT_PORT = 24872;
constexpr uint32_t NETWORK_VERSION = 4;
constexpr uint32_t MAX_MEMBERS = 16;

using Mac = std::array<uint8_t, 6>;
constexpr Mac BROADCAST_MAC = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr Mac NO_PREFERRED_MAC = BROADCAST_MAC; // JoinRequest: let the room choose

enum Message : uint8_t {
    JOIN_REQUEST = 1,
    JOIN_SUCCESS,
    ROOM_INFORMATION,
    SET_GAME_INFO,
    WIFI_PACKET,
    CHAT_MESSAGE,
    NAME_COLLISION,
    MAC_COLLISION,
    VERSION_MISMATCH,
    WRONG_PASSWORD,
    CLOSE_ROOM,
    ROOM_IS_FULL,
    CONSOLE_ID_COLLISION,
    STATUS_MESSAGE,
    HOST_KICKED,
    HOST_BANNED,
    MOD_KICK,
    MOD_BAN,
    MOD_UNBAN,
    MOD_GET_BAN_LIST,
    MOD_BAN_LIST_RESPONSE,
    MOD_PERMISSION_DENIED,
    MOD_NO_SUCH_USER,
    JOIN_SUCCESS_AS_MOD,
};

enum StatusMessage : uint8_t { MEMBER_JOIN = 1, MEMBER_LEAVE, MEMBER_KICKED, MEMBER_BANNED, ADDRESS_UNBANNED };

enum class FrameType : uint8_t { Beacon, Data, Authentication, AssociationResponse, Deauthentication, NodeMap };

struct WifiPacket {
    FrameType type = FrameType::Data;
    uint8_t channel = 0;
    Mac transmitter{}, destination{};
    std::vector<uint8_t> data;
};

struct Member {
    std::string nickname;
    Mac mac{};
    std::string game_name;
    uint64_t game_id = 0;
    std::string username, display_name, avatar_url;
};

struct RoomInformation {
    std::string name, description;
    uint32_t member_slots = MAX_MEMBERS;
    uint16_t port = DEFAULT_PORT;
    std::string preferred_game, host_username;
    std::vector<Member> members;
};

// writing a message
struct Writer {
    std::vector<uint8_t> b;
    explicit Writer(uint8_t type) { b.push_back(type); }
    Writer &u8(uint8_t v) { return b.push_back(v), *this; }
    Writer &u16(uint16_t v) { return u8(uint8_t(v >> 8)).u8(uint8_t(v)); }
    Writer &u32(uint32_t v) { return u16(uint16_t(v >> 16)).u16(uint16_t(v)); }
    Writer &u64(uint64_t v) { return u32(uint32_t(v >> 32)).u32(uint32_t(v)); }
    Writer &str(const std::string &s) {
        u32(uint32_t(s.size()));
        b.insert(b.end(), s.begin(), s.end());
        return *this;
    }
    Writer &mac(const Mac &m) {
        b.insert(b.end(), m.begin(), m.end());
        return *this;
    }
    Writer &bytes(const std::vector<uint8_t> &v) {
        u32(uint32_t(v.size()));
        b.insert(b.end(), v.begin(), v.end());
        return *this;
    }
};

// reading one (after its type byte); ok turns false when a field runs past the end
struct Reader {
    const uint8_t *p;
    size_t size, at = 1;
    bool ok = true;
    Reader(const uint8_t *data, size_t n) : p(data), size(n) {}
    bool need(size_t n) {
        if (at + n > size) ok = false;
        return ok;
    }
    uint8_t u8() { return need(1) ? p[at++] : 0; }
    uint16_t u16() { return uint16_t(u8() << 8 | u8()); }
    uint32_t u32() { return uint32_t(u16()) << 16 | u16(); }
    uint64_t u64() { return uint64_t(u32()) << 32 | u32(); }
    std::string str() {
        const uint32_t n = u32();
        if (!need(n)) return {};
        std::string s(reinterpret_cast<const char *>(p + at), n);
        at += n;
        return s;
    }
    Mac mac() {
        Mac m{};
        if (need(6)) std::memcpy(m.data(), p + at, 6), at += 6;
        return m;
    }
    std::vector<uint8_t> bytes() {
        const uint32_t n = u32();
        if (!need(n)) return {};
        std::vector<uint8_t> v(p + at, p + at + n);
        at += n;
        return v;
    }
};

inline std::vector<uint8_t> wifi_message(const WifiPacket &w) {
    Writer m(WIFI_PACKET);
    m.u8(uint8_t(w.type)).u8(w.channel).mac(w.transmitter).mac(w.destination).bytes(w.data);
    return m.b;
}

inline bool read_wifi(const uint8_t *data, size_t size, WifiPacket &w) {
    Reader r(data, size);
    w.type = FrameType(r.u8());
    w.channel = r.u8();
    w.transmitter = r.mac();
    w.destination = r.mac();
    w.data = r.bytes();
    return r.ok;
}

inline std::vector<uint8_t> room_information_message(const RoomInformation &info) {
    Writer m(ROOM_INFORMATION);
    m.str(info.name).str(info.description).u32(info.member_slots).u16(info.port).str(info.preferred_game).str(info.host_username);
    m.u32(uint32_t(info.members.size()));
    for (const Member &x : info.members)
        m.str(x.nickname).mac(x.mac).str(x.game_name).u64(x.game_id).str(x.username).str(x.display_name).str(x.avatar_url);
    return m.b;
}

inline bool read_room_information(const uint8_t *data, size_t size, RoomInformation &info) {
    Reader r(data, size);
    info.name = r.str();
    info.description = r.str();
    info.member_slots = r.u32();
    info.port = r.u16();
    info.preferred_game = r.str();
    info.host_username = r.str();
    const uint32_t n = r.u32();
    info.members.clear();
    for (uint32_t i = 0; i < n && r.ok && i < 256; i++) {
        Member x;
        x.nickname = r.str();
        x.mac = r.mac();
        x.game_name = r.str();
        x.game_id = r.u64();
        x.username = r.str();
        x.display_name = r.str();
        x.avatar_url = r.str();
        info.members.push_back(std::move(x));
    }
    return r.ok;
}

} // namespace room
