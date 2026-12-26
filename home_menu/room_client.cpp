// A module's connection to the local wireless room (room_client.h).
#include "room_client.h"

#include "log.h"

#include <winsock2.h>

#include <enet/enet.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>

namespace room {
namespace {

struct Settings {
    std::string host = "127.0.0.1";
    uint16_t port = DEFAULT_PORT;
    std::string password, nickname;
};

std::filesystem::path program_directory() {
    const char *base = SDL_GetBasePath();
    std::string dir = base ? base : ".";
    while (dir.size() > 1 && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    return std::filesystem::u8path(dir);
}

void set_address(Settings &s, std::string value) {
    if (value.empty()) return;
    if (const size_t colon = value.rfind(':'); colon != std::string::npos) {
        s.port = uint16_t(std::atoi(value.c_str() + colon + 1));
        value.resize(colon);
    }
    if (!value.empty()) s.host = value;
}

Settings read_settings() {
    Settings s;
    std::ifstream f(program_directory() / "userdata" / "settings.ini");
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "room_port") s.port = uint16_t(std::atoi(value.c_str()));
        else if (key == "room_address") set_address(s, value);
        else if (key == "room_password") s.password = value;
        else if (key == "room_nickname") s.nickname = value;
    }
    if (const char *room = std::getenv("HOME_ROOM"); room && *room) set_address(s, room);
    return s;
}

struct Client {
    Settings settings;
    std::string nickname, base_nickname, console_id;
    Mac preferred{}, mac{};
    uint64_t game_id = 0;
    std::string game_name;
    std::atomic<bool> stopping{false}, joined{false};
    std::thread thread;
    std::mutex lock; // the queues and the members
    std::deque<WifiPacket> outgoing, incoming;
    std::vector<Mac> members;
    uint32_t members_version = 0;
    int name_tries = 0;
    std::mt19937_64 random{std::random_device{}()};

    void new_console_id() {
        char id[17];
        std::snprintf(id, sizeof id, "%016llx", (unsigned long long)random());
        console_id = id;
    }

    void send(ENetPeer *peer, const std::vector<uint8_t> &m, bool reliable = true) {
        enet_peer_send(peer, 0, enet_packet_create(m.data(), m.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0));
    }
    void ask_to_join(ENetPeer *peer) {
        Writer m(JOIN_REQUEST);
        m.str(nickname).str(console_id).mac(preferred).u32(NETWORK_VERSION).str(settings.password).str("");
        send(peer, m.b);
    }

    // one connection to the room, until it ends; false to stop trying
    bool session(ENetHost *host) {
        ENetAddress address{};
        if (enet_address_set_host(&address, settings.host.c_str()) != 0) {
            LOG("room: can't find %s", settings.host.c_str());
            return true;
        }
        address.port = settings.port;
        ENetPeer *peer = enet_host_connect(host, &address, 1, 0);
        if (!peer) return true;
        ENetEvent e;
        bool connected = false;
        for (int waited = 0; waited < 3000 && !stopping && !connected; waited += 50)
            while (enet_host_service(host, &e, 50) > 0)
                if (e.type == ENET_EVENT_TYPE_CONNECT) connected = true;
                else if (e.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(e.packet);
        if (!connected) {
            enet_peer_reset(peer);
            return true;
        }
        ask_to_join(peer);
        bool done = false, keep_trying = true;
        while (!stopping && !done) {
            {
                std::lock_guard lk(lock);
                if (joined)
                    for (auto &w : outgoing) {
                        // data and beacons as on the air: they may be lost (the games expect it); sent reliably,
                        // a lossy link (a console on a hotspot) made ENet fall behind until it dropped the peer
                        const bool reliable = w.type != FrameType::Data && w.type != FrameType::Beacon;
                        w.transmitter = mac, send(peer, wifi_message(w), reliable);
                    }
                outgoing.clear();
            }
            while (!done && enet_host_service(host, &e, 2) > 0) {
                if (e.type == ENET_EVENT_TYPE_DISCONNECT) {
                    LOG("room: the connection to %s:%u ended", settings.host.c_str(), settings.port);
                    done = true;
                    break;
                }
                if (e.type != ENET_EVENT_TYPE_RECEIVE) continue;
                const uint8_t *d = e.packet->data;
                const size_t n = e.packet->dataLength;
                switch (n ? d[0] : 0) {
                case JOIN_SUCCESS:
                case JOIN_SUCCESS_AS_MOD: {
                    Reader r(d, n);
                    const Mac given = r.mac();
                    if (!r.ok) break;
                    {
                        std::lock_guard lk(lock);
                        mac = given;
                    }
                    joined = true;
                    LOG("room: joined %s:%u as \"%s\", %02x:%02x:%02x:%02x:%02x:%02x", settings.host.c_str(), settings.port,
                        nickname.c_str(), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
                    Writer game(SET_GAME_INFO);
                    game.str(game_name).u64(game_id);
                    send(peer, game.b);
                    break;
                }
                case ROOM_INFORMATION: {
                    RoomInformation info;
                    if (!read_room_information(d, n, info)) break;
                    std::lock_guard lk(lock);
                    members.clear();
                    for (auto &m : info.members) members.push_back(m.mac);
                    members_version++;
                    break;
                }
                case WIFI_PACKET: {
                    WifiPacket w;
                    if (!read_wifi(d, n, w)) break;
                    std::lock_guard lk(lock);
                    if (incoming.size() < 4096) incoming.push_back(std::move(w));
                    break;
                }
                case NAME_COLLISION: // someone else has the name: the next one
                    nickname = base_nickname + " (" + std::to_string(++name_tries + 1) + ")";
                    ask_to_join(peer);
                    break;
                case MAC_COLLISION:
                    preferred = NO_PREFERRED_MAC;
                    ask_to_join(peer);
                    break;
                case CONSOLE_ID_COLLISION:
                    new_console_id();
                    ask_to_join(peer);
                    break;
                case WRONG_PASSWORD:
                    LOG("room: %s:%u wants a different password (room_password= in settings.ini)", settings.host.c_str(), settings.port);
                    done = true, keep_trying = false;
                    break;
                case VERSION_MISMATCH:
                    LOG("room: %s:%u speaks another version of the protocol", settings.host.c_str(), settings.port);
                    done = true, keep_trying = false;
                    break;
                case ROOM_IS_FULL:
                    LOG("room: %s:%u is full", settings.host.c_str(), settings.port);
                    done = true;
                    break;
                case CLOSE_ROOM:
                case HOST_KICKED:
                case HOST_BANNED:
                    LOG("room: the room closed or let us go (%u)", d[0]);
                    done = true;
                    break;
                default: break;
                }
                enet_packet_destroy(e.packet);
            }
        }
        joined = false;
        {
            std::lock_guard lk(lock);
            members.clear();
            members_version++;
        }
        enet_peer_disconnect(peer, 0);
        for (int i = 0; i < 10 && enet_host_service(host, &e, 20) > 0;)
            if (e.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(e.packet);
            else if (e.type == ENET_EVENT_TYPE_DISCONNECT) break;
            else i++;
        enet_peer_reset(peer);
        return keep_trying;
    }

    void run() {
        ENetHost *host = enet_host_create(nullptr, 1, 1, 0, 0);
        if (!host) {
            LOG("room: no UDP socket");
            return;
        }
        bool said = false;
        while (!stopping) {
            if (!session(host)) break;
            if (stopping) break;
            if (!said) LOG("room: no room at %s:%u yet: trying again every 5 s", settings.host.c_str(), settings.port);
            said = true;
            for (int i = 0; i < 100 && !stopping; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        enet_host_destroy(host);
    }
};

Client *client = nullptr;
std::mutex client_lock;

} // namespace

void client_start(const std::string &nickname, const Mac &preferred, uint64_t game_id, const std::string &game_name) {
    std::lock_guard lk(client_lock);
    if (client) return;
    if (enet_initialize() != 0) return;
    client = new Client;
    client->settings = read_settings();
    client->base_nickname = client->settings.nickname.empty() ? nickname : client->settings.nickname;
    if (client->base_nickname.empty()) client->base_nickname = "3DS";
    client->nickname = client->base_nickname;
    client->preferred = preferred;
    client->game_id = game_id, client->game_name = game_name;
    client->new_console_id();
    client->thread = std::thread([c = client] { c->run(); });
}

void client_stop() {
    std::lock_guard lk(client_lock);
    if (!client) return;
    client->stopping = true;
    client->thread.join();
    delete client;
    client = nullptr;
    enet_deinitialize();
}

bool client_joined(Mac *mac) {
    if (!client || !client->joined) return false;
    if (mac) {
        std::lock_guard lk(client->lock);
        *mac = client->mac;
    }
    return true;
}

void client_send(WifiPacket packet) {
    if (!client || !client->joined) return;
    std::lock_guard lk(client->lock);
    if (client->outgoing.size() < 4096) client->outgoing.push_back(std::move(packet));
}

bool client_recv(WifiPacket &packet) {
    if (!client) return false;
    std::lock_guard lk(client->lock);
    if (client->incoming.empty()) return false;
    packet = std::move(client->incoming.front());
    client->incoming.pop_front();
    return true;
}

std::vector<Mac> client_members(uint32_t *version) {
    if (!client) return {};
    std::lock_guard lk(client->lock);
    if (version) *version = client->members_version;
    return client->members;
}

} // namespace room
