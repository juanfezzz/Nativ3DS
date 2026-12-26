// The local wireless room (room_server.h, room_protocol.h): one thread with an ENet host.
#include "room_server.h"
#include "room_protocol.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <enet/enet.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace room {
namespace {

struct Joined {
    ENetPeer *peer = nullptr;
    Member member;
    std::string console_id;
};

struct Server {
    ServerSettings settings;
    void (*log_line)(const char *) = nullptr;
    ENetHost *host = nullptr;
    std::vector<Joined> members;
    std::atomic<bool> stopping{false};
    std::thread thread;
    std::mt19937 random{std::random_device{}()};

    void log(const char *format, ...) {
        if (!log_line) return;
        char line[512];
        va_list args;
        va_start(args, format);
        std::vsnprintf(line, sizeof line, format, args);
        va_end(args);
        log_line(line);
    }

    static std::string mac_text(const Mac &m) {
        char buf[18];
        std::snprintf(buf, sizeof buf, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        return buf;
    }

    void send(ENetPeer *peer, const std::vector<uint8_t> &message) {
        enet_peer_send(peer, 0, enet_packet_create(message.data(), message.size(), ENET_PACKET_FLAG_RELIABLE));
    }
    void refuse(ENetPeer *peer, Message why) {
        send(peer, Writer(why).b);
        enet_host_flush(host);
    }

    Joined *member_of(ENetPeer *peer) {
        for (auto &m : members)
            if (m.peer == peer) return &m;
        return nullptr;
    }
    bool mac_taken(const Mac &mac) const {
        return std::any_of(members.begin(), members.end(), [&](const Joined &m) { return m.member.mac == mac; });
    }
    // a free address with Nintendo's prefix, as the consoles' own
    Mac new_mac() {
        Mac mac = {0x00, 0x1F, 0x32, 0, 0, 0};
        do {
            for (int i = 3; i < 6; i++) mac[i] = uint8_t(random());
        } while (mac_taken(mac) || mac == BROADCAST_MAC);
        return mac;
    }

    void broadcast_information() {
        RoomInformation info;
        info.name = settings.name;
        info.member_slots = settings.slots;
        info.port = settings.port;
        for (const auto &m : members) info.members.push_back(m.member);
        const auto message = room_information_message(info);
        enet_host_broadcast(host, 0, enet_packet_create(message.data(), message.size(), ENET_PACKET_FLAG_RELIABLE));
        enet_host_flush(host);
    }

    void status(StatusMessage type, const std::string &nickname) {
        Writer m(STATUS_MESSAGE);
        m.u8(type).str(nickname).str("");
        for (const auto &x : members) send(x.peer, m.b);
    }

    void join(ENetPeer *peer, const uint8_t *data, size_t size) {
        Reader r(data, size);
        const std::string nickname = r.str(), console_id = r.str();
        Mac mac = r.mac();
        const uint32_t version = r.u32();
        const std::string password = r.str();
        r.str(); // token (a web service's: none here)
        if (!r.ok) return;
        char address[64] = {};
        enet_address_get_host_ip(&peer->address, address, sizeof address - 1);
        if (member_of(peer)) return; // asked twice
        if (password != settings.password) return log("room: %s (%s): wrong password", nickname.c_str(), address), refuse(peer, WRONG_PASSWORD);
        // the same console again (its link dropped and ENet has not noticed yet): its old connection goes
        auto old = std::find_if(members.begin(), members.end(), [&](const Joined &m) { return m.console_id == console_id; });
        if (old != members.end() && !console_id.empty()) {
            ENetPeer *stale = old->peer;
            log("room: %s (%s) is back: its old connection is dropped", nickname.c_str(), address);
            left(stale);
            enet_peer_reset(stale);
        }
        if (members.size() >= settings.slots) return log("room: %s (%s) can't join: full", nickname.c_str(), address), refuse(peer, ROOM_IS_FULL);
        const bool name_taken = nickname.empty() ||
            std::any_of(members.begin(), members.end(), [&](const Joined &m) { return m.member.nickname == nickname; });
        if (name_taken) return log("room: %s (%s): the name is taken", nickname.c_str(), address), refuse(peer, NAME_COLLISION);
        if (mac == NO_PREFERRED_MAC) mac = new_mac();
        else if (mac_taken(mac)) return log("room: %s (%s): its MAC is taken", nickname.c_str(), address), refuse(peer, MAC_COLLISION);
        if (std::any_of(members.begin(), members.end(), [&](const Joined &m) { return m.console_id == console_id; }))
            return log("room: %s (%s): the same console is already in", nickname.c_str(), address), refuse(peer, CONSOLE_ID_COLLISION);
        if (version != NETWORK_VERSION)
            return log("room: %s (%s): protocol version %u, not %u", nickname.c_str(), address, version, NETWORK_VERSION),
                   refuse(peer, VERSION_MISMATCH);
        Joined j;
        j.peer = peer, j.console_id = console_id;
        j.member.nickname = nickname, j.member.mac = mac;
        status(MEMBER_JOIN, nickname);
        members.push_back(std::move(j));
        log("room: %s joined from %s as %s (%zu in the room)", nickname.c_str(), address, mac_text(mac).c_str(), members.size());
        broadcast_information();
        Writer ok(JOIN_SUCCESS);
        ok.mac(mac);
        send(peer, ok.b);
        enet_host_flush(host);
    }

    void game_info(ENetPeer *peer, const uint8_t *data, size_t size) {
        Joined *m = member_of(peer);
        if (!m) return;
        Reader r(data, size);
        std::string name = r.str();
        const uint64_t id = r.u64();
        if (!r.ok) return;
        if (name != m->member.game_name || id != m->member.game_id)
            log("room: %s is playing %s (%016llx)", m->member.nickname.c_str(), name.empty() ? "nothing" : name.c_str(), (unsigned long long)id);
        m->member.game_name = std::move(name), m->member.game_id = id;
        broadcast_information();
    }

    // a frame on the air: to everyone else, or to the member with its destination MAC
    // passed on as it came: reliably or not (data and beacons are not, like on the air)
    void wifi(ENetPeer *peer, const uint8_t *data, size_t size, uint32_t flags) {
        if (!member_of(peer) || size < 15) return;
        Mac to;
        std::memcpy(to.data(), data + 9, 6);
        ENetPacket *packet = enet_packet_create(data, size, flags & ENET_PACKET_FLAG_RELIABLE);
        bool sent = false;
        for (const auto &m : members)
            if (m.peer != peer && (to == BROADCAST_MAC || m.member.mac == to)) enet_peer_send(m.peer, 0, packet), sent = true;
        if (!sent) enet_packet_destroy(packet);
    }

    void chat(ENetPeer *peer, const uint8_t *data, size_t size) {
        Joined *m = member_of(peer);
        if (!m) return;
        Reader r(data, size);
        const std::string text = r.str();
        if (!r.ok || text.size() > 500) return;
        Writer out(CHAT_MESSAGE);
        out.str(m->member.nickname).str("").str(text);
        for (const auto &x : members)
            if (x.peer != peer) send(x.peer, out.b);
        log("room: <%s> %s", m->member.nickname.c_str(), text.c_str());
    }

    void left(ENetPeer *peer) {
        auto it = std::find_if(members.begin(), members.end(), [&](const Joined &m) { return m.peer == peer; });
        if (it == members.end()) return;
        const std::string nickname = it->member.nickname;
        members.erase(it);
        log("room: %s left (%zu in the room)", nickname.c_str(), members.size());
        status(MEMBER_LEAVE, nickname);
        broadcast_information();
    }

    void loop() {
        while (!stopping) {
            ENetEvent e;
            if (enet_host_service(host, &e, 16) <= 0) continue;
            switch (e.type) {
            case ENET_EVENT_TYPE_RECEIVE:
                if (e.packet->dataLength) switch (e.packet->data[0]) {
                    case JOIN_REQUEST: join(e.peer, e.packet->data, e.packet->dataLength); break;
                    case SET_GAME_INFO: game_info(e.peer, e.packet->data, e.packet->dataLength); break;
                    case WIFI_PACKET: wifi(e.peer, e.packet->data, e.packet->dataLength, e.packet->flags); break;
                    case CHAT_MESSAGE: chat(e.peer, e.packet->data, e.packet->dataLength); break;
                    default: break; // moderation: not offered
                    }
                enet_packet_destroy(e.packet);
                break;
            case ENET_EVENT_TYPE_DISCONNECT: left(e.peer); break;
            default: break;
            }
        }
        for (const auto &m : members) send(m.peer, Writer(CLOSE_ROOM).b);
        enet_host_flush(host);
        for (const auto &m : members) enet_peer_disconnect(m.peer, 0);
        enet_host_flush(host);
        enet_host_destroy(host);
        host = nullptr;
    }
};

Server *server = nullptr;

// this PC's IPv4 addresses on the network, for the log (what to type in 3DS Link)
std::string local_addresses() {
    char name[256] = {};
    if (gethostname(name, sizeof name) != 0) return {};
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(name, nullptr, &hints, &list) != 0) return {};
    std::string out;
    for (addrinfo *a = list; a; a = a->ai_next) {
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(a->ai_addr)->sin_addr, ip, sizeof ip);
        if (std::strncmp(ip, "127.", 4) == 0) continue;
        if (!out.empty()) out += ", ";
        out += ip;
    }
    freeaddrinfo(list);
    return out;
}

} // namespace

bool server_start(const ServerSettings &settings, void (*log)(const char *line)) {
    if (server) return true;
    if (enet_initialize() != 0) return false;
    auto *s = new Server;
    s->settings = settings;
    s->settings.slots = std::clamp<uint32_t>(settings.slots, 2, MAX_MEMBERS);
    s->log_line = log;
    ENetAddress address{};
    address.host = ENET_HOST_ANY;
    address.port = settings.port;
    s->host = enet_host_create(&address, 64, 1, 0, 0);
    if (!s->host) {
        s->log("room: port %u is taken (another window has the room): joining it instead", settings.port);
        delete s;
        enet_deinitialize();
        return false;
    }
    const std::string ips = local_addresses();
    s->log("room: open on UDP port %u%s%s%s", settings.port, ips.empty() ? "" : " (this PC: ", ips.c_str(), ips.empty() ? "" : ")");
    s->thread = std::thread([s] { s->loop(); });
    server = s;
    return true;
}

void server_stop() {
    if (!server) return;
    server->stopping = true;
    server->thread.join();
    delete server;
    server = nullptr;
    enet_deinitialize();
}

} // namespace room
