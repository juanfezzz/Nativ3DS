// nwm::UDS on the local wireless room (room_client.h): local play with other windows, emulators
// and real consoles with the 3DS Link plugin. Replaces the runtime's UDS, which spoke its own
// messages over net/air.cpp. Here every message is a frame of the console's wireless module, as
// another console would send or expect it (from 3dbrew's description of the UDS protocol):
//   - a host sends a beacon every 100 ms: the 802.11 beacon body with Nintendo's tags (the
//     network info with its SHA-1, and the node list, encrypted with AES-CTR as the module does)
//   - joining: authentication (sequence 1) -> the host answers authentication (2) and the
//     association response -> EAPoL-Start with our node info -> the host gives us a node id and
//     sends everyone the node list (EAPoL-Logoff, broadcast) and the node map (MAC of each node)
//   - data: LLC/SNAP + "secure data" header (sizes, channel, sequence, destination and source
//     node), then the payload; to a node's MAC, the host's, or to everyone
//   - leaving: deauthentication (a client to the host; a host closing, to everyone)
// Frames are not encrypted with the network's passphrase (as between emulators). The module
// (local_play.h) is shared with download play; the game's calls follow the runtime's UDS
// (upstream hle/uds.cpp), which this started from.
#include "local_play.h"
#include "room_client.h"

#include "dump.h"
#include "log.h"
#include "memory.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>

namespace hle::air {
namespace {

using room::FrameType;
using room::WifiPacket;

constexpr int ASK_MS = 500;     // how often a joining client asks again
constexpr int CONNECT_MS = 12000; // how long joining waits for the host (a console through the room can take several seconds)
constexpr int BEACON_MS = 100;  // how often a host announces its network (102.4 ms on hardware)
constexpr int GONE_MS = 5000;   // a host without beacons this long is gone
constexpr uint64_t POLL_NS = 2'000'000;
constexpr uint64_t SIGNAL_DELAY_NS = 20'000'000;
constexpr uint16_t CAPABILITIES = 0x0431;
constexpr uint16_t ETHER_SECURE_DATA = 0x876D, ETHER_EAPOL = 0x888E;
constexpr uint16_t EAPOL_START = 0x0201, EAPOL_LOGOFF = 0x0202;
constexpr size_t LLC_SIZE = 8, SECURE_HEADER = 14, ENCRYPTED_CUTOFF = 0xFA;
constexpr uint8_t OUI[3] = {0x00, 0x1F, 0x32};
// bit 1 keeps new players out: a game sets it until its own side of the network is ready
constexpr uint16_t ATTR_NO_NEW_PLAYERS = 0x0002;

int ms_since(Clock::time_point t) {
    return int(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count());
}
void put(std::vector<uint8_t> &v, const void *p, size_t n) {
    auto b = static_cast<const uint8_t *>(p);
    v.insert(v.end(), b, b + n);
}
void put16le(std::vector<uint8_t> &v, uint16_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
void put16be(std::vector<uint8_t> &v, uint16_t x) { v.push_back(uint8_t(x >> 8)), v.push_back(uint8_t(x)); }
uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }
uint16_t be16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t *p) { return uint32_t(be16(p)) << 16 | be16(p + 2); }

std::string mac_text(const Mac &m) {
    char buf[18];
    std::snprintf(buf, sizeof buf, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    return buf;
}

// ---- crypto (CNG) ----

std::vector<uint8_t> hash(const wchar_t *algorithm, const uint8_t *data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    std::vector<uint8_t> out;
    if (BCryptOpenAlgorithmProvider(&alg, algorithm, nullptr, 0) != 0) return out;
    DWORD length = 0, got = 0;
    BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&length), sizeof length, &got, 0);
    out.resize(length);
    BCryptHash(alg, nullptr, 0, const_cast<PUCHAR>(data), ULONG(size), out.data(), length);
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

// AES-128-CTR (the counter is the whole block, big-endian) in place
void aes_ctr(const uint8_t key[16], std::array<uint8_t, 16> counter, uint8_t *data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE k = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return;
    BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
    if (BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, const_cast<PUCHAR>(key), 16, 0) == 0) {
        for (size_t at = 0; at < size; at += 16) {
            uint8_t stream[16];
            ULONG got = 0;
            BCryptEncrypt(k, counter.data(), 16, nullptr, nullptr, 0, stream, 16, &got, 0);
            for (size_t i = 0; i < 16 && at + i < size; i++) data[at + i] ^= stream[i];
            for (int i = 15; i >= 0 && ++counter[i] == 0; i--) {
            }
        }
        BCryptDestroyKey(k);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
}

// The beacon's node list: encrypted with a key of zeros, the counter made of the host's MAC, the
// local communication id, the network id byte and the network id (3dbrew: UDS beacon)
void beacon_crypt(const std::vector<uint8_t> &info, uint8_t *data, size_t size) {
    std::array<uint8_t, 16> c{};
    std::memcpy(c.data(), info.data(), 6);
    for (int i = 0; i < 4; i++) c[6 + i] = info[0x13 - i]; // wlan comm id: big-endian there, little here
    c[10] = info[0x14];
    for (int i = 0; i < 4; i++) c[12 + i] = info[0x1B - i]; // network id, the same
    static const uint8_t zero_key[16] = {};
    aes_ctr(zero_key, c, data, size);
}

// ---- frames ----

std::vector<uint8_t> llc(uint16_t ether_type) {
    std::vector<uint8_t> b = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00};
    put16be(b, ether_type);
    return b;
}

uint16_t ether_type(const std::vector<uint8_t> &frame) { return frame.size() >= LLC_SIZE ? be16(frame.data() + 6) : 0; }

// a node info in the frames' big-endian form (EAPoL: 0x28 bytes; beacon: 0x1E, packed)
void put_node_be(std::vector<uint8_t> &b, const NodeInfo &n, bool packed) {
    for (int i = 7; i >= 0; i--) b.push_back(n[i]); // friend code seed
    for (int i = 0; i < 10; i++) put16be(b, le16(n.data() + 8 + i * 2));
    if (!packed) b.insert(b.end(), 4, 0);
    put16be(b, le16(n.data() + 0x20));
    if (!packed) b.insert(b.end(), 6, 0);
}

NodeInfo node_from_be(const uint8_t *p, bool packed) {
    NodeInfo n{};
    for (int i = 0; i < 8; i++) n[i] = p[7 - i];
    for (int i = 0; i < 10; i++) {
        const uint16_t c = be16(p + 8 + i * 2);
        n[8 + i * 2] = uint8_t(c), n[9 + i * 2] = uint8_t(c >> 8);
    }
    const uint16_t id = be16(p + (packed ? 0x1C : 0x20));
    n[0x20] = uint8_t(id), n[0x21] = uint8_t(id >> 8);
    return n;
}

std::vector<uint8_t> authentication(uint16_t sequence) {
    std::vector<uint8_t> b;
    put16le(b, 0); // open system
    put16le(b, sequence);
    put16le(b, 0); // successful
    return b;
}

std::vector<uint8_t> association_response(uint16_t association_id, uint32_t network_id) {
    std::vector<uint8_t> b;
    put16le(b, CAPABILITIES);
    put16le(b, 0); // successful
    put16le(b, uint16_t(association_id | 0xC000));
    char ssid[9];
    std::snprintf(ssid, sizeof ssid, "%08X", network_id);
    b.push_back(0x00), b.push_back(8);
    put(b, ssid, 8);
    return b;
}

// the beacon body (after the 802.11 header): fixed fields, the SSID, and Nintendo's tags
std::vector<uint8_t> beacon_body(const std::vector<uint8_t> &info, const std::vector<NodeInfo> &nodes) {
    std::vector<uint8_t> b;
    const uint64_t uptime = 900000000; // microseconds
    put(b, &uptime, 8);
    put16le(b, 100); // beacon interval (TU)
    put16le(b, CAPABILITIES);
    b.push_back(0x00), b.push_back(8), b.insert(b.end(), 8, 0); // SSID (hidden)
    const uint8_t dummy[] = {0xDD, 7, OUI[0], OUI[1], OUI[2], 20, 0x0A, 0x00, 0x00};
    put(b, dummy, sizeof dummy);
    // network info from its OUI on, its SHA-1 (over the tag's data with the hash zeroed),
    // application data size and data
    const uint8_t app_size = std::min<uint8_t>(info[0x3F], 0xC8);
    std::vector<uint8_t> net(info.begin() + 0xC, info.begin() + 0xC + 0x1F);
    net.resize(0x1F + 20, 0);
    net.push_back(app_size);
    put(net, info.data() + 0x40, app_size);
    const auto sha = hash(BCRYPT_SHA1_ALGORITHM, net.data(), net.size());
    if (sha.size() == 20) std::copy(sha.begin(), sha.end(), net.begin() + 0x1F);
    b.push_back(0xDD), b.push_back(uint8_t(net.size()));
    put(b, net.data(), net.size());
    // node list: MD5 of the rest, bitmask, then each node (max_nodes of them), encrypted
    std::vector<uint8_t> list(16, 0);
    put16be(list, 0);
    for (const NodeInfo &n : nodes) put_node_be(list, n, true);
    const auto md5 = hash(BCRYPT_MD5_ALGORITHM, list.data() + 16, list.size() - 16);
    if (md5.size() == 16) std::copy(md5.begin(), md5.end(), list.begin());
    beacon_crypt(info, list.data(), list.size());
    for (size_t at = 0, part = 0; at < list.size() && part < 2; part++) {
        const size_t n = part == 0 ? std::min(list.size(), ENCRYPTED_CUTOFF) : list.size() - at;
        b.push_back(0xDD), b.push_back(uint8_t(4 + n));
        b.push_back(OUI[0]), b.push_back(OUI[1]), b.push_back(OUI[2]), b.push_back(uint8_t(24 + part));
        put(b, list.data() + at, n);
        at += n;
    }
    return b;
}

// what a beacon says: its network info and node list
void read_beacon(Beacon &b) {
    const auto &d = b.body;
    std::vector<uint8_t> list;
    for (size_t at = 12; at + 2 <= d.size();) {
        const uint8_t id = d[at], length = d[at + 1];
        if (at + 2 + length > d.size()) break;
        const uint8_t *t = d.data() + at + 2;
        if (id == 0xDD && length >= 4 && std::memcmp(t, OUI, 3) == 0) {
            if (t[3] == 21 && length >= 0x1F + 20 + 1) {
                b.info.assign(NETWORK_INFO_SIZE, 0);
                std::memcpy(b.info.data(), b.mac.data(), 6);
                b.info[6] = b.channel;
                b.info[8] = 1;
                std::memcpy(b.info.data() + 0xC, t, 0x1F);
                const uint8_t app = std::min<uint8_t>(t[0x1F + 20], uint8_t(std::min<size_t>(0xC8, length - 0x34)));
                b.info[0x3F] = app;
                std::memcpy(b.info.data() + 0x40, t + 0x34, app);
            } else if (t[3] == 24 || t[3] == 25) {
                put(list, t + 4, length - 4);
            }
        }
        at += 2 + length;
    }
    b.nodes.clear();
    if (b.info.empty() || list.size() < 18) return;
    beacon_crypt(b.info, list.data(), list.size());
    for (size_t at = 18; at + 0x1E <= list.size(); at += 0x1E) b.nodes.push_back(node_from_be(list.data() + at, true));
}

} // namespace

struct Air::Impl {
    struct Binding {
        uint8_t channel = 0;
        uint16_t from = BROADCAST; // only this node's packets (BROADCAST: anyone's)
        uint32_t capacity = 0, queued = 0;
        std::deque<Packet> packets;
        std::shared_ptr<kernel::Event> event;
    };
    std::map<uint32_t, Binding> binds;
    std::map<Mac, Beacon> beacons;
    std::map<Mac, bool> knocking;     // host: clients past authentication, not yet in
    std::map<Mac, uint16_t> node_map; // client: each node's MAC, from the host's node map
    Clock::time_point last_beacon, host_seen, join_started, last_ask;
    bool polling = false, started = false, associated = false, join_deferred = false;
    uint8_t connection_type = CLIENT;
    uint32_t session = 0, members_version = 0;
    uint16_t sequence = 0;
    int received = 0;
    // traffic in the last 5 s, logged while there is any (to see packets lost between two consoles)
    struct Traffic {
        std::atomic<uint32_t> in{0}, delivered{0}, full{0}, unbound{0}, out{0}, out_bytes{0};
    } traffic;
    Clock::time_point traffic_since = Clock::now();
};

Air::Air() : impl(std::make_unique<Impl>()) {}

Air &air() {
    static Air a;
    return a;
}

uint16_t Air::node_bitmask() const {
    uint16_t mask = 0;
    for (uint32_t i = 0; i < MAX_NODES; i++)
        if (nodes[i].here) mask |= uint16_t(1u << i);
    return mask;
}
uint8_t Air::max_nodes() const { return network_info.size() > 0x1D ? std::min<uint8_t>(network_info[0x1D], MAX_NODES) : 0; }
uint8_t Air::total_nodes() const { return uint8_t(std::popcount(node_bitmask())); }
uint8_t Air::channel() const { return network_info.size() > 6 && network_info[6] ? network_info[6] : DEFAULT_CHANNEL; }
uint16_t Air::attributes() const {
    return network_info.size() > 0x17 ? uint16_t(network_info[0x16] << 8 | network_info[0x17]) : 0;
}
uint32_t Air::network_id() const {
    return network_info.size() > 0x1B ? uint32_t(network_info[0x18]) << 24 | network_info[0x19] << 16 | network_info[0x1A] << 8 | network_info[0x1B] : 0;
}
const NodeInfo *Air::node(uint16_t id) const { return id >= 1 && id <= MAX_NODES && nodes[id - 1].here ? &nodes[id - 1].info : nullptr; }
bool Air::in_room() const { return room::client_joined(); }

void Air::signal_after_reply() {
    kernel::schedule_timer(SIGNAL_DELAY_NS, [this, now = impl->session] {
        if (impl->session == now && status != NOT_CONNECTED) connection_event->signal();
    });
}

namespace {

void send(Air &a, FrameType type, const Mac &to, std::vector<uint8_t> data) {
    WifiPacket w;
    w.type = type, w.channel = a.channel(), w.transmitter = a.me, w.destination = to, w.data = std::move(data);
    room::client_send(std::move(w));
}

// every slot up to max_nodes, empty ones zero (the beacon and the node list carry them all)
std::vector<NodeInfo> node_slots(const Air &a) {
    std::vector<NodeInfo> list(std::max<uint8_t>(a.max_nodes(), 1));
    for (size_t i = 0; i < list.size() && i < MAX_NODES; i++)
        if (a.nodes[i].here) list[i] = a.nodes[i].info;
    return list;
}

void send_beacon(Air &a) {
    send(a, FrameType::Beacon, room::BROADCAST_MAC, beacon_body(a.network_info, node_slots(a)));
    a.impl->last_beacon = Clock::now();
}

// host: everyone's node list (EAPoL-Logoff, broadcast) and the node map
void send_nodes(Air &a, const Mac &newcomer, uint16_t new_id) {
    std::vector<uint8_t> f = llc(ETHER_EAPOL);
    put16be(f, EAPOL_LOGOFF);
    f.insert(f.end(), 2, 0);
    put16be(f, new_id);
    put(f, newcomer.data(), 6);
    f.insert(f.end(), 6, 0);
    f.push_back(a.total_nodes());
    f.push_back(a.max_nodes());
    f.insert(f.end(), 4, 0);
    for (uint32_t i = 0; i < MAX_NODES; i++) put_node_be(f, i < a.max_nodes() && a.nodes[i].here ? a.nodes[i].info : NodeInfo{}, false);
    std::vector<uint8_t> map(8, 0); // count (8 bytes), then each client's MAC and node id
    uint64_t count = 0;
    for (uint32_t i = 1; i < MAX_NODES; i++)
        if (a.nodes[i].here) put(map, a.nodes[i].mac.data(), 6), put16le(map, uint16_t(i + 1)), count++;
    std::memcpy(map.data(), &count, 8);
    send(a, FrameType::NodeMap, room::BROADCAST_MAC, std::move(map));
    send(a, FrameType::Data, room::BROADCAST_MAC, std::move(f));
}

void forget_network(Air &a, uint32_t why) {
    a.impl->session++;
    a.changed_nodes = a.node_bitmask();
    a.nodes = {};
    a.network_info.clear();
    a.impl->knocking.clear(), a.impl->node_map.clear();
    a.host = {};
    if (a.join_state == Join::Joining) a.join_state = Join::Failed;
    for (auto &[id, b] : a.impl->binds) b.packets.clear(), b.queued = 0;
    a.status = NOT_CONNECTED, a.node_id = 0, a.reason = why;
    a.connection_event->signal();
}

void remove_node(Air &a, uint32_t i) {
    LOG("uds: node %u (%s) left", i + 1, mac_text(a.nodes[i].mac).c_str());
    a.impl->knocking.erase(a.nodes[i].mac);
    a.nodes[i] = {};
    a.changed_nodes |= uint16_t(1u << i);
    a.network_info[0x1C] = a.total_nodes();
    send_nodes(a, {}, 0);
    a.connection_event->signal();
}

// ---- host ----

void handle_authentication(Air &a, const WifiPacket &w) {
    if (a.status != CONNECTED_AS_HOST || w.data.size() < 6 || le16(w.data.data() + 2) != 1) return;
    for (uint32_t i = 1; i < MAX_NODES; i++)
        if (a.nodes[i].here && a.nodes[i].mac == w.transmitter) {
            LOG("uds: %s joins again", mac_text(w.transmitter).c_str());
            a.nodes[i] = {}, a.changed_nodes |= uint16_t(1u << i), a.network_info[0x1C] = a.total_nodes();
        }
    // not letting players in yet: no answer, and the player asks again. Letting one in early left
    // the host's game half set up
    if (a.attributes() & ATTR_NO_NEW_PLAYERS) {
        if (!a.impl->join_deferred) LOG("uds: %s asked to join; not letting players in yet", mac_text(w.transmitter).c_str());
        a.impl->join_deferred = true;
        return;
    }
    a.impl->join_deferred = false;
    a.impl->knocking[w.transmitter] = true;
    send(a, FrameType::Authentication, w.transmitter, authentication(2));
    send(a, FrameType::AssociationResponse, w.transmitter, association_response(1, a.network_id()));
}

void handle_eapol_start(Air &a, const WifiPacket &w) {
    if (a.status != CONNECTED_AS_HOST || !a.impl->knocking.count(w.transmitter) || w.data.size() < LLC_SIZE + 0x30) return;
    const uint8_t *p = w.data.data() + LLC_SIZE;
    const uint8_t type = p[4];
    NodeInfo info = node_from_be(p + 8, false);
    a.impl->knocking.erase(w.transmitter);
    if (type == SPECTATOR) { // hears the network, isn't a node
        LOG("uds: %s listens as a spectator", mac_text(w.transmitter).c_str());
        send_nodes(a, w.transmitter, 0);
        return;
    }
    int id = 0;
    for (uint32_t i = 1; i < a.max_nodes(); i++)
        if (!a.nodes[i].here) {
            id = int(i + 1);
            break;
        }
    if (!id) {
        LOG("uds: %s can't join: the network is full", mac_text(w.transmitter).c_str());
        return;
    }
    info[0x20] = uint8_t(id), info[0x21] = 0;
    Node &n = a.nodes[id - 1];
    n.here = true, n.mac = w.transmitter, n.info = info;
    a.changed_nodes |= uint16_t(1u << (id - 1));
    a.network_info[0x1C] = a.total_nodes();
    LOG("uds: %s joined as node %d", mac_text(w.transmitter).c_str(), id);
    send_nodes(a, w.transmitter, uint16_t(id));
    a.reason = CONNECTION_ESTABLISHED;
    a.connection_event->signal();
}

void handle_deauthentication(Air &a, const WifiPacket &w) {
    if (a.status == CONNECTED_AS_HOST) {
        a.impl->knocking.erase(w.transmitter);
        for (uint32_t i = 1; i < MAX_NODES; i++)
            if (a.nodes[i].here && a.nodes[i].mac == w.transmitter) remove_node(a, i);
    } else if ((a.status == CONNECTED_AS_CLIENT || a.status == CONNECTED_AS_SPECTATOR) && w.transmitter == a.host) {
        LOG("uds: the host closed the network");
        forget_network(a, CONNECTION_LOST);
    }
}

// ---- client ----

void handle_association(Air &a, const WifiPacket &w) {
    if (a.join_state != Join::Joining || w.transmitter != a.host || w.data.size() < 6 || a.impl->associated) return;
    if (le16(w.data.data() + 2) != 0) {
        LOG("uds: the host refused us (%u)", le16(w.data.data() + 2));
        return;
    }
    const uint16_t association_id = uint16_t(le16(w.data.data() + 4) & 0x3FFF);
    a.impl->associated = true;
    std::vector<uint8_t> f = llc(ETHER_EAPOL);
    put16be(f, EAPOL_START);
    put16be(f, association_id);
    f.push_back(a.impl->connection_type);
    f.insert(f.end(), 3, 0);
    NodeInfo mine = a.my_info;
    mine[0x20] = mine[0x21] = 0;
    put_node_be(f, mine, false);
    send(a, FrameType::Data, a.host, std::move(f));
    // a spectator is in once it is let in: a console's host (3DS Link, like Azahar) sends spectators
    // no node list (one of these windows does, and it updates the nodes when it comes)
    if (a.impl->connection_type == SPECTATOR) {
        a.join_state = Join::Joined;
        a.impl->host_seen = Clock::now();
        a.status = CONNECTED_AS_SPECTATOR;
        a.reason = CONNECTION_ESTABLISHED;
        a.impl->session++;
        LOG("uds: joined %s as spectator (let in)", mac_text(a.host).c_str());
    }
}

// the host's node list: our node id when joining, the nodes now on the network
void handle_logoff(Air &a, const WifiPacket &w) {
    const bool joining_now = a.join_state == Join::Joining;
    if (w.transmitter != a.host || w.data.size() < LLC_SIZE + 24) {
        if (joining_now) LOG("uds: a node list from %s (%zu bytes) while joining %s: not the host's or too short",
                             mac_text(w.transmitter).c_str(), w.data.size(), mac_text(a.host).c_str());
        return;
    }
    const uint8_t *p = w.data.data() + LLC_SIZE;
    Mac about;
    std::memcpy(about.data(), p + 6, 6);
    const uint16_t assigned = be16(p + 4);
    // the nodes it carries (a console's host may send fewer than 16)
    const uint32_t listed = uint32_t(std::min<size_t>(MAX_NODES, (w.data.size() - LLC_SIZE - 24) / NODE_INFO_SIZE));
    if (joining_now)
        LOG("uds: node list while joining: %zu bytes, %u nodes, about %s (we are %s), node %u%s", w.data.size(), listed,
            mac_text(about).c_str(), mac_text(a.me).c_str(), assigned, a.impl->associated ? "" : ", not associated yet");
    std::array<Node, MAX_NODES> now{};
    bool still_in = false;
    for (uint32_t i = 0; i < listed; i++) {
        NodeInfo n = node_from_be(p + 24 + i * NODE_INFO_SIZE, false);
        const uint16_t id = le16(n.data() + 0x20);
        if (id < 1 || id > MAX_NODES) continue;
        now[id - 1].here = true, now[id - 1].info = n;
        if (id == HOST_NODE) now[0].mac = a.host;
        if (id == a.node_id) still_in = true;
    }
    const bool joining = a.join_state == Join::Joining;
    if (joining) {
        // a console's host (3DS Link, like Azahar) leaves the MAC empty: the list was sent to us
        if ((about != a.me && about != Mac{}) || !a.impl->associated) return;
        a.node_id = assigned;
        if (a.network_info.size() == NETWORK_INFO_SIZE) a.network_info[0x1D] = p[19];
    } else if (a.status == CONNECTED_AS_CLIENT && !still_in) {
        LOG("uds: the host removed us");
        forget_network(a, CONNECTION_LOST);
        return;
    } else if (a.status != CONNECTED_AS_CLIENT && a.status != CONNECTED_AS_SPECTATOR) {
        return;
    }
    for (auto &[mac, id] : a.impl->node_map)
        if (id >= 1 && id <= MAX_NODES && now[id - 1].here) now[id - 1].mac = mac;
    const uint16_t old = a.node_bitmask();
    a.nodes = now;
    if (a.network_info.size() == NETWORK_INFO_SIZE) a.network_info[0x1C] = a.total_nodes();
    if (const uint16_t diff = uint16_t(old ^ a.node_bitmask())) {
        a.changed_nodes |= diff;
        if (!joining) a.connection_event->signal();
    }
    if (joining) { // in
        a.join_state = Join::Joined;
        a.impl->host_seen = Clock::now();
        a.changed_nodes |= a.node_bitmask();
        a.status = a.impl->connection_type == SPECTATOR ? CONNECTED_AS_SPECTATOR : CONNECTED_AS_CLIENT;
        a.reason = CONNECTION_ESTABLISHED;
        a.impl->session++;
        LOG("uds: joined %s as %s %u", mac_text(a.host).c_str(), a.impl->connection_type == SPECTATOR ? "spectator" : "node", a.node_id);
    }
}

void handle_node_map(Air &a, const WifiPacket &w) {
    if (a.status == CONNECTED_AS_HOST || w.transmitter != a.host || w.data.size() < 8) return;
    uint64_t count = 0;
    std::memcpy(&count, w.data.data(), 8);
    a.impl->node_map.clear();
    for (size_t i = 0, at = 8; i < count && at + 8 <= w.data.size(); i++, at += 8) {
        Mac mac;
        std::memcpy(mac.data(), w.data.data() + at, 6);
        const uint16_t id = le16(w.data.data() + at + 6);
        a.impl->node_map[mac] = id;
        if (id >= 1 && id <= MAX_NODES) a.nodes[id - 1].mac = mac;
    }
}

// ---- data ----

// The first data packets in and out, whole, in <data>/uds_packets.log (to compare a game's traffic
// between two windows with the traffic with a real console). HOME_UDS_PACKETS=<n> packets, 0 = none.
void dump_packet(char direction, uint16_t from, uint16_t to, uint8_t data_channel, const uint8_t *data, size_t size) {
    static std::mutex lock;
    static FILE *file = nullptr;
    static int left = -1;
    static const Clock::time_point start = Clock::now();
    std::lock_guard<std::mutex> hold(lock);
    if (left < 0) {
        const char *n = std::getenv("HOME_UDS_PACKETS");
        left = n && *n ? std::atoi(n) : 4000;
        if (left <= 0) return;
        const char *data_dir = std::getenv("HOME_DATA_DIR");
        std::filesystem::path dir;
        if (data_dir && *data_dir) dir = std::filesystem::u8path(data_dir);
        else {
            wchar_t exe[MAX_PATH];
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            dir = std::filesystem::path(exe).parent_path() / "userdata" / "home-menu";
        }
        file = _wfopen((dir / "uds_packets.log").c_str(), L"w");
    }
    if (!file || left <= 0) return;
    left--;
    std::fprintf(file, "%9.3f %c %u>%x ch%u %zu:", std::chrono::duration<double>(Clock::now() - start).count(), direction, from,
                 to, data_channel, size);
    for (size_t i = 0; i < size; i++) std::fprintf(file, "%s%02x", i % 4 ? "" : " ", data[i]);
    std::fputc(10, file);
    if (!left || left % 50 == 0) std::fflush(file);
}

void handle_secure_data(Air &a, const WifiPacket &w) {
    if (a.status != CONNECTED_AS_HOST && a.status != CONNECTED_AS_CLIENT && a.status != CONNECTED_AS_SPECTATOR) return;
    if (w.data.size() < LLC_SIZE + SECURE_HEADER) return;
    const uint8_t *h = w.data.data() + LLC_SIZE;
    const uint16_t size = be16(h), to = be16(h + 10), from = be16(h + 12);
    const uint8_t data_channel = h[7];
    if (size < SECURE_HEADER || LLC_SIZE + size > w.data.size() || (from == a.node_id && a.node_id)) return;
    if (to != a.node_id && to != BROADCAST) {
        // to another node, through us (the host passes it on)
        if (a.status == CONNECTED_AS_HOST && w.destination == a.me) {
            const Mac target = to >= 1 && to <= MAX_NODES && a.nodes[to - 1].here ? a.nodes[to - 1].mac : room::BROADCAST_MAC;
            WifiPacket out = w;
            out.transmitter = a.me, out.destination = target;
            room::client_send(std::move(out));
        }
        return;
    }
    const uint8_t *payload = h + SECURE_HEADER;
    const uint32_t n = size - SECURE_HEADER;
    auto &traffic = a.impl->traffic;
    // tests: HOME_UDS_LOSS=<percent> drops that share of the data packets that come in (a lossy link)
    static const int loss = [] {
        const char *v = std::getenv("HOME_UDS_LOSS");
        return v ? std::atoi(v) : 0;
    }();
    static std::mt19937 dice{12345};
    if (loss > 0 && int(dice() % 100) < loss) return;
    traffic.in++;
    dump_packet('<', from, to, data_channel, payload, n);
    bool bound = false;
    for (auto &[id, b] : a.impl->binds) {
        if (b.channel != data_channel || (b.from != BROADCAST && b.from != from)) continue;
        bound = true;
        if (b.queued + n > b.capacity) { // its receive buffer is full: dropped, as on hardware
            traffic.full++;
            continue;
        }
        traffic.delivered++;
        b.packets.push_back({from, std::vector<uint8_t>(payload, payload + n)});
        b.queued += n;
        if (b.event) b.event->signal();
        if (a.impl->received++ < 3) LOG("uds: packet from node %u to %#x, channel %u, %u bytes", from, to, data_channel, n);
    }
    if (!bound) traffic.unbound++;
}

void receive(Air &a, const WifiPacket &w) {
    if (w.transmitter == a.me) return;
    if ((a.status == CONNECTED_AS_CLIENT || a.status == CONNECTED_AS_SPECTATOR) && w.transmitter == a.host)
        a.impl->host_seen = Clock::now();
    switch (w.type) {
    case FrameType::Beacon: {
        Beacon &b = a.impl->beacons[w.transmitter];
        b.mac = w.transmitter, b.channel = w.channel, b.body = w.data, b.when = Clock::now();
        read_beacon(b);
        break;
    }
    case FrameType::Authentication: handle_authentication(a, w); break;
    case FrameType::AssociationResponse: handle_association(a, w); break;
    case FrameType::Deauthentication: handle_deauthentication(a, w); break;
    case FrameType::NodeMap: handle_node_map(a, w); break;
    case FrameType::Data:
        if (a.join_state == Join::Joining && a.impl->associated && w.transmitter == a.host) {
            static int told = 0;
            if (told++ < 20)
                LOG("uds: while joining, data from the host: %zu bytes, type %04x%s", w.data.size(), ether_type(w.data),
                    w.data.size() >= LLC_SIZE + 2 ? (be16(w.data.data() + LLC_SIZE) == EAPOL_LOGOFF ? " (node list)" : "") : "");
        }
        if (ether_type(w.data) == ETHER_SECURE_DATA) handle_secure_data(a, w);
        else if (ether_type(w.data) == ETHER_EAPOL && w.data.size() >= LLC_SIZE + 2) {
            const uint16_t magic = be16(w.data.data() + LLC_SIZE);
            if (magic == EAPOL_START) handle_eapol_start(a, w);
            else if (magic == EAPOL_LOGOFF) handle_logoff(a, w);
        }
        break;
    }
}

} // namespace

void Air::poll() {
    WifiPacket w;
    for (int i = 0; i < 512 && room::client_recv(w); i++) receive(*this, w);
    if (ms_since(impl->traffic_since) >= 5000) {
        auto &t = impl->traffic;
        const uint32_t in = t.in.exchange(0), delivered = t.delivered.exchange(0), full = t.full.exchange(0),
                       unbound = t.unbound.exchange(0), out = t.out.exchange(0), out_bytes = t.out_bytes.exchange(0);
        if (in || out)
            LOG("uds: last 5 s: received %u (delivered %u, dropped: buffer full %u, no bind %u), sent %u (%u bytes)", in,
                delivered, full, unbound, out, out_bytes);
        impl->traffic_since = Clock::now();
    }
    uint32_t version = 0;
    const auto members = room::client_members(&version);
    const bool members_changed = version != impl->members_version;
    impl->members_version = version;
    auto in_room = [&](const Mac &m) { return std::find(members.begin(), members.end(), m) != members.end(); };
    if (status == CONNECTED_AS_HOST) {
        if (ms_since(impl->last_beacon) >= BEACON_MS) send_beacon(*this);
        if (members_changed && room::client_joined())
            for (uint32_t i = 1; i < MAX_NODES; i++)
                if (nodes[i].here && !in_room(nodes[i].mac)) remove_node(*this, i); // left the room
    } else if (status == CONNECTED_AS_CLIENT || status == CONNECTED_AS_SPECTATOR) {
        if (ms_since(impl->host_seen) > GONE_MS || (members_changed && !in_room(host))) {
            LOG("uds: lost the host");
            forget_network(*this, CONNECTION_LOST);
        }
    }
    if (join_state == Join::Joining) {
        if (ms_since(impl->join_started) > CONNECT_MS) {
            LOG("uds: %s", impl->associated ? "the host let us in but didn't send its node list" : "no answer from the host");
            join_state = Join::Failed;
            host = {}, nodes = {}, network_info.clear();
        } else if (!impl->associated && ms_since(impl->last_ask) >= ASK_MS) {
            send(*this, FrameType::Authentication, host, authentication(1));
            impl->last_ask = Clock::now();
        }
    }
    for (auto &tick : tickers) tick();
}

void Air::init(const NodeInfo &info, Request *req, int wait_ms) {
    my_info = info;
    Mac console;
    std::memcpy(console.data(), mem::ptr(mem::SHARED_PAGE + 0x60), 6);
    if (!impl->started) {
        impl->started = true;
        std::string nickname;
        for (int i = 0; i < 10; i++) {
            const uint16_t c = le16(info.data() + 8 + i * 2);
            if (!c) break;
            if (c < 0x80) nickname += char(c);
            else if (c < 0x800) nickname += char(0xC0 | c >> 6), nickname += char(0x80 | (c & 0x3F));
            else nickname += char(0xE0 | c >> 12), nickname += char(0x80 | (c >> 6 & 0x3F)), nickname += char(0x80 | (c & 0x3F));
        }
        char name[32];
        std::snprintf(name, sizeof name, "%016llx", (unsigned long long)dump().program_id());
        room::client_start(nickname, console, dump().program_id(), name);
    }
    if (!room::client_joined() && req) wait_unlocked(*req, wait_ms, [] { return room::client_joined(); });
    if (!room::client_joined(&me)) {
        me = console;
        LOG("uds: not in a room (yet): nobody will see this console until it is");
    }
    if (!impl->polling) {
        impl->polling = true;
        kernel::schedule_periodic(POLL_NS, [this] { poll(); });
    }
    status = NOT_CONNECTED, node_id = 0, reason = NO_REASON, join_state = Join::None;
    connection_event->clear();
}

void Air::shutdown() {
    if (status == CONNECTED_AS_CLIENT || status == CONNECTED_AS_SPECTATOR) send(*this, FrameType::Deauthentication, host, {});
    if (status == CONNECTED_AS_HOST) send(*this, FrameType::Deauthentication, room::BROADCAST_MAC, {});
    nodes = {}, network_info.clear(), host = {}, impl->knocking.clear(), impl->node_map.clear();
    status = NOT_CONNECTED, node_id = 0, join_state = Join::None;
    impl->binds.clear();
}

void Air::host_network(const std::vector<uint8_t> &info) {
    network_info = info;
    network_info.resize(NETWORK_INFO_SIZE, 0);
    room::client_joined(&me);
    std::memcpy(network_info.data(), me.data(), 6);
    if (!network_info[6]) network_info[6] = DEFAULT_CHANNEL; // the program leaves it to the system
    network_info[8] = 1;                                     // initialized
    std::memcpy(network_info.data() + 0xC, OUI, 3);
    network_info[0xF] = 21; // the network info tag
    network_info[0x1C] = 1; // nodes: just the host
    nodes = {}, impl->knocking.clear(), impl->node_map.clear();
    nodes[0].here = true, nodes[0].mac = me, nodes[0].info = my_info;
    nodes[0].info[0x20] = 1, nodes[0].info[0x21] = 0;
    host = me;
    LOG("uds: hosting as %s: channel %u, max %u players, attributes %#x, network %08x, communication id %08x", mac_text(me).c_str(),
        channel(), max_nodes(), attributes(), network_id(), be32(network_info.data() + 0x10));
    changed_nodes = 1;
    status = CONNECTED_AS_HOST, node_id = 1, reason = CONNECTION_ESTABLISHED, join_state = Join::None;
    impl->session++;
    send_beacon(*this);
}

void Air::join(const std::vector<uint8_t> &info, uint8_t type) {
    room::client_joined(&me);
    network_info = info;
    network_info.resize(NETWORK_INFO_SIZE, 0);
    std::memcpy(host.data(), network_info.data(), 6);
    LOG("uds: joining %s (as %s)", mac_text(host).c_str(), type == SPECTATOR ? "spectator" : "client");
    impl->connection_type = type;
    impl->associated = false;
    impl->join_started = Clock::now();
    impl->last_ask = {};
    join_state = Join::Joining;
    node_id = 0;
    nodes = {}, impl->node_map.clear();
}

void Air::leave(uint32_t why) {
    if (status == CONNECTED_AS_HOST) send(*this, FrameType::Deauthentication, room::BROADCAST_MAC, {});
    else if (status != NOT_CONNECTED || join_state == Join::Joining) send(*this, FrameType::Deauthentication, host, {});
    join_state = Join::None;
    forget_network(*this, why);
}

void Air::eject(uint16_t id) {
    if (status != CONNECTED_AS_HOST) return;
    for (uint32_t i = 1; i < MAX_NODES; i++)
        if (nodes[i].here && (id == BROADCAST || id == i + 1)) {
            send(*this, FrameType::Deauthentication, nodes[i].mac, {});
            remove_node(*this, i);
        }
}

void Air::set_attributes(uint16_t bits, bool set) {
    if (network_info.size() != NETWORK_INFO_SIZE) return;
    uint16_t a = attributes();
    a = set ? a | bits : a & ~bits;
    network_info[0x16] = uint8_t(a >> 8), network_info[0x17] = uint8_t(a);
}

void Air::set_application_data(const uint8_t *data, uint32_t size) {
    if (network_info.size() != NETWORK_INFO_SIZE) return;
    size = std::min<uint32_t>(size, 0xC8);
    network_info[0x3F] = uint8_t(size);
    std::memcpy(network_info.data() + 0x40, data, size);
}

void Air::bind(uint32_t id, uint32_t capacity, uint8_t channel, uint16_t from, std::shared_ptr<kernel::Event> event) {
    Impl::Binding &b = impl->binds[id];
    b = {};
    b.capacity = capacity, b.channel = channel, b.from = from, b.event = std::move(event);
}

void Air::unbind(uint32_t id) { impl->binds.erase(id); }

bool Air::pull(uint32_t id, Packet &packet) {
    auto it = impl->binds.find(id);
    if (it == impl->binds.end() || it->second.packets.empty()) return false;
    packet = std::move(it->second.packets.front());
    it->second.packets.pop_front();
    it->second.queued -= uint32_t(packet.data.size());
    return true;
}

void Air::send_to(uint16_t to, uint8_t data_channel, const uint8_t *data, size_t size, uint8_t flags) {
    if (status == NOT_CONNECTED || size > 0x3C00) return;
    std::vector<uint8_t> f = llc(ETHER_SECURE_DATA);
    put16be(f, uint16_t(size + SECURE_HEADER));
    f.insert(f.end(), 2, 0);
    put16be(f, uint16_t(size + SECURE_HEADER - 4));
    f.push_back(0); // not management
    f.push_back(data_channel);
    put16be(f, impl->sequence++);
    put16be(f, to);
    put16be(f, node_id);
    put(f, data, size);
    dump_packet('>', node_id, to, data_channel, data, size);
    Mac mac;
    if ((flags & 2) || to == BROADCAST) mac = room::BROADCAST_MAC;
    else if (to == HOST_NODE && status != CONNECTED_AS_HOST) mac = host;
    else if (to >= 1 && to <= MAX_NODES && nodes[to - 1].here && nodes[to - 1].mac != Mac{}) mac = nodes[to - 1].mac;
    else mac = status == CONNECTED_AS_HOST ? room::BROADCAST_MAC : host; // unknown: the host passes it on
    send(*this, FrameType::Data, mac, std::move(f));
}

std::vector<const Beacon *> Air::beacons(int max_age_ms) const {
    std::vector<const Beacon *> list;
    for (auto &[mac, b] : impl->beacons)
        if (mac != me && ms_since(b.when) <= max_age_ms) list.push_back(&b);
    return list;
}

// ---- helpers for services ----

void wait_unlocked(Request &req, int ms, const std::function<bool()> &done) {
    kernel::Thread *self = kernel::current_thread();
    kernel::release_cpu();
    req.lock->unlock();
    const auto start = Clock::now();
    while (ms_since(start) < ms) {
        req.lock->lock();
        const bool ready = done();
        req.lock->unlock();
        if (ready) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    req.lock->lock();
    kernel::reacquire_cpu(*req.lock, self);
}

std::vector<kernel::Handle> request_handles(const Request &req) {
    std::vector<kernel::Handle> out;
    const uint32_t translates = req.header() & 0x3F;
    uint32_t at = 1 + req.normal_count();
    const uint32_t end = at + translates;
    while (at < end && at < 64) {
        const uint32_t d = req.in[at];
        if ((d & 0xE) == 0) { // handles
            const uint32_t n = (d >> 26) + 1;
            for (uint32_t i = 0; i < n && at + 1 + i < 64; i++) out.push_back(req.in[at + 1 + i]);
            at += 1 + n;
        } else {
            at += 2;
        }
    }
    return out;
}

bool request_static(const Request &req, int n, uint32_t &addr, uint32_t &size) {
    const uint32_t translates = req.header() & 0x3F;
    uint32_t at = 1 + req.normal_count();
    const uint32_t end = at + translates;
    for (int found = 0; at < end && at + 1 < 64;) {
        const uint32_t d = req.in[at];
        if ((d & 0xF) == 0x2) {
            if (found++ == n) {
                size = d >> 14, addr = req.in[at + 1];
                return true;
            }
            at += 2;
        } else if ((d & 0xE) == 0) {
            at += (d >> 26) + 2;
        } else {
            at += 2;
        }
    }
    return false;
}

bool request_mapped(const Request &req, uint32_t &addr, uint32_t &size) {
    const uint32_t translates = req.header() & 0x3F;
    uint32_t at = 1 + req.normal_count();
    const uint32_t end = at + translates;
    while (at < end && at + 1 < 64) {
        const uint32_t d = req.in[at];
        if ((d & 0x8) == 0x8) { // mapped buffer (read, write or both)
            size = d >> 4, addr = req.in[at + 1];
            return true;
        }
        if ((d & 0xE) == 0) at += (d >> 26) + 2;
        else at += 2;
    }
    return false;
}

// ---- nwm::UDS, the program's own calls ----

namespace {

struct Uds : Service {
    std::set<uint32_t> seen_commands;
    std::array<uint32_t, 5> last_status{};
    int sent = 0;
    constexpr static int SCAN_MS = 1000; // how long a scan listens, as on hardware (roughly)
    constexpr static int ROOM_WAIT_MS = 2000;
    constexpr static uint32_t ERR_NOT_FOUND = 0xC86113F2;

    Uds() : Service("nwm::UDS") {}

    void log_call(const Request &req, const char *what) {
        std::string args;
        for (uint32_t i = 0; i < std::min<uint32_t>(req.normal_count(), 8); i++) {
            char buf[12];
            std::snprintf(buf, sizeof buf, " %08x", req.arg(int(i)));
            args += buf;
        }
        LOG("uds: %s (%#06x)%s", what, req.id(), args.c_str());
    }

    void handle(Request &req) override {
        Air &a = air();
        if (seen_commands.insert(req.id()).second) LOG("uds: first call of %#06x", req.id());
        switch (req.id()) {
        case 0x0001:   // Initialize (deprecated)
        case 0x001B: { // InitializeWithVersion(shared memory size, node info, version, shared memory)
            log_call(req, "Initialize");
            NodeInfo info{};
            for (uint32_t i = 0; i < NODE_INFO_SIZE / 4; i++) {
                const uint32_t w = req.arg(1 + int(i));
                std::memcpy(info.data() + i * 4, &w, 4);
            }
            a.init(info, &req, ROOM_WAIT_MS);
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(a.connection_event)});
            break;
        }
        case 0x0003: // Shutdown
            log_call(req, "Shutdown");
            a.shutdown();
            req.reply(1, 0);
            break;
        case 0x000B: { // GetConnectionStatus -> 0x30 bytes (3dbrew: ConnectionStatus)
            const uint16_t mask = a.status == NOT_CONNECTED ? 0 : a.node_bitmask();
            auto r = req.reply(13, 0);
            r.push(a.status);
            r.push(a.reason);
            r.push(a.node_id | uint32_t(a.changed_nodes) << 16);
            for (uint32_t i = 0; i < MAX_NODES; i += 2)
                r.push((mask >> i & 1 ? i + 1 : 0) | (mask >> (i + 1) & 1 ? i + 2 : 0) << 16);
            const uint32_t total = uint32_t(std::popcount(mask));
            r.push(total | uint32_t(a.max_nodes()) << 8 | uint32_t(mask) << 16);
            std::array<uint32_t, 5> now{a.status, a.reason, a.node_id, a.changed_nodes, mask};
            if (now != last_status)
                LOG("uds: status read: %u, reason %u, node %u, changed %#x, nodes %#x (%u of %u)", a.status, a.reason, a.node_id,
                    a.changed_nodes, mask, total, a.max_nodes());
            last_status = now;
            a.changed_nodes = 0;
            break;
        }
        case 0x0022:   // ScanOnConnection: the same from inside a network, with what has been heard already
        case 0x000F: { // RecvBeaconBroadcastData(out size, scan filter, ...) -> the networks around
            log_call(req, "Scan");
            if (req.id() == 0x0022) {
            } else if (!a.in_room()) wait_unlocked(req, ROOM_WAIT_MS, [] { return room::client_joined(); });
            room::client_joined(&a.me);
            if (req.id() == 0x000F) wait_unlocked(req, SCAN_MS, [] { return false; });
            uint32_t addr = 0, size = 0;
            if (request_mapped(req, addr, size) && size >= 12) {
                uint8_t *out = mem::ptr(addr);
                uint32_t used = 12, entries = 0;
                for (const Beacon *b : a.beacons(SCAN_MS + 2000)) {
                    const uint32_t entry = 0x1C + uint32_t(b->body.size());
                    if (used + entry > size) break;
                    uint8_t header[0x1C] = {}; // 3dbrew: BeaconEntryHeader
                    std::memcpy(header, &entry, 4);
                    header[5] = b->channel;
                    std::memcpy(header + 8, b->mac.data(), 6);
                    std::memcpy(header + 0x14, &entry, 4);
                    const uint32_t header_size = 0x1C;
                    std::memcpy(header + 0x18, &header_size, 4);
                    std::memcpy(out + used, header, 0x1C);
                    std::memcpy(out + used + 0x1C, b->body.data(), b->body.size());
                    used += entry, entries++;
                }
                const uint32_t reply_header[3] = {size, used, entries};
                std::memcpy(out, reply_header, sizeof reply_header);
                if (entries) LOG("uds: found %u network(s)", entries);
            }
            auto r = req.reply(1, 2);
            r.push((size << 4) | 0xC);
            r.push(addr);
            break;
        }
        case 0x001F: { // DecryptBeaconData(network info, node list tags from their OUI) -> 16 node infos
            uint32_t addr[3] = {}, size[3] = {};
            for (int i = 0; i < 3; i++) request_static(req, i, addr[i], size[i]);
            std::vector<uint8_t> out(MAX_NODES * NODE_INFO_SIZE, 0);
            if (addr[0] && size[0] >= NETWORK_INFO_SIZE) {
                std::vector<uint8_t> info(mem::ptr(addr[0]), mem::ptr(addr[0]) + NETWORK_INFO_SIZE);
                std::vector<uint8_t> list;
                for (int t = 1; t < 3; t++)
                    if (addr[t] && size[t] > 4) put(list, mem::ptr(addr[t]) + 4, size[t] - 4);
                beacon_crypt(info, list.data(), list.size());
                const uint32_t count = std::min<uint32_t>(info[0x1D], MAX_NODES);
                for (uint32_t i = 0; i < count && 18 + (i + 1) * 0x1E <= list.size(); i++) {
                    const NodeInfo n = node_from_be(list.data() + 18 + i * 0x1E, true);
                    std::memcpy(out.data() + i * NODE_INFO_SIZE, n.data(), NODE_INFO_SIZE);
                }
            }
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, out.data(), uint32_t(out.size()));
            break;
        }
        case 0x0010: { // SetApplicationData(size, static buffer): shown in the beacon
            log_call(req, "SetApplicationData");
            uint32_t addr = 0, size = 0;
            request_static(req, 0, addr, size);
            if (addr) a.set_application_data(mem::ptr(addr), std::min(req.arg(0), size));
            req.reply(1, 0);
            break;
        }
        case 0x0011: { // GetApplicationData(size) -> size, static buffer
            const uint32_t size = a.network_info.size() == NETWORK_INFO_SIZE ? std::min<uint32_t>(a.network_info[0x3F], req.arg(0)) : 0;
            auto r = req.reply(2, 2);
            r.push(size);
            req.push_static_buffer(r, 0, size ? a.network_info.data() + 0x40 : nullptr, size);
            break;
        }
        case 0x0012: { // Bind(bind node id, receive buffer size, data channel, network node id) -> event
            log_call(req, "Bind");
            auto event = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "UDS bind");
            a.bind(req.arg(0), req.arg(1), uint8_t(req.arg(2)), uint16_t(req.arg(3)), event);
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(event)});
            break;
        }
        case 0x0013: { // Unbind(bind node id)
            log_call(req, "Unbind");
            a.unbind(req.arg(0));
            auto r = req.reply(5, 0);
            r.push(req.arg(0));
            r.push(0), r.push(0), r.push(0);
            break;
        }
        case 0x0014: { // PullPacket(bind node id, max size in words, max size) -> size, source node
            const uint32_t room_left = mem::read32(req.ctx->tls + 0x180) >> 14;
            auto r = req.reply(3, 2);
            Packet p;
            if (!a.pull(req.arg(0), p)) {
                r.push(0), r.push(0);
                req.push_static_buffer(r, 0, nullptr, 0);
                break;
            }
            const uint32_t n = std::min<uint32_t>(uint32_t(p.data.size()), room_left);
            r.push(n);
            r.push(p.from);
            req.push_static_buffer(r, 0, p.data.data(), n);
            break;
        }
        case 0x0017: { // SendTo(?, destination node, data channel, size in words, size, flags, data)
            uint32_t addr = 0, size = 0;
            request_static(req, 0, addr, size);
            size = std::min(size, req.arg(4));
            const uint16_t to = uint16_t(req.arg(1));
            const uint8_t data_channel = uint8_t(req.arg(2)), flags = uint8_t(req.arg(5));
            if (sent++ < 3) LOG("uds: SendTo node %#x, channel %u, %u bytes, flags %#x", to, data_channel, size, flags);
            if (addr && size <= 1500) {
                a.send_to(to, data_channel, mem::ptr(addr), size, flags);
                a.impl->traffic.out++, a.impl->traffic.out_bytes += size;
            }
            req.reply(1, 0);
            break;
        }
        case 0x001A: { // GetChannel
            auto r = req.reply(2, 0);
            r.push(a.status == NOT_CONNECTED ? 0 : a.channel());
            break;
        }
        case 0x001D: { // BeginHostingNetwork(passphrase size, network info, passphrase): we're host, node 1
            log_call(req, "BeginHostingNetwork");
            if (std::getenv("HOME_UDS_TRACE")) { // the guest's calls are the host's: which program functions led here
                void *frames[48];
                const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
                HMODULE self = nullptr;
                GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(&air), &self);
                std::string text;
                for (USHORT i = 0; i < n; i++) {
                    char one[24];
                    std::snprintf(one, sizeof one, " %llx", (unsigned long long)(uintptr_t(frames[i]) - uintptr_t(self)));
                    text += one;
                }
                LOG("uds: BeginHostingNetwork from (module offsets):%s", text.c_str());
            }
            uint32_t addr = 0, size = 0;
            std::vector<uint8_t> info(NETWORK_INFO_SIZE, 0);
            if (request_static(req, 0, addr, size) && size >= NETWORK_INFO_SIZE) std::memcpy(info.data(), mem::ptr(addr), NETWORK_INFO_SIZE);
            a.host_network(info);
            a.signal_after_reply();
            req.reply(1, 0);
            break;
        }
        case 0x0005: // EjectClient(node id)
            log_call(req, "EjectClient");
            a.eject(uint16_t(req.arg(0)));
            req.reply(1, 0);
            break;
        case 0x0007: // UpdateNetworkAttribute(bits, set): sets or clears attribute bits (shown in the beacon)
            log_call(req, "UpdateNetworkAttribute");
            a.set_attributes(uint16_t(req.arg(0)), req.arg(1) & 0xFF);
            req.reply(1, 0);
            break;
        case 0x0008: // DestroyNetwork
        case 0x000A: // DisconnectNetwork
            log_call(req, req.id() == 0x0008 ? "DestroyNetwork" : "DisconnectNetwork");
            a.leave();
            req.reply(1, 0);
            break;
        case 0x000D: { // GetNodeInformation(node id) -> 0x28 bytes
            const uint16_t id = uint16_t(req.arg(0));
            NodeInfo info{};
            if (const NodeInfo *n = a.node(id)) info = *n;
            else LOG("uds: GetNodeInformation(%u): no such node", id);
            auto r = req.reply(11, 0);
            for (uint32_t i = 0; i < NODE_INFO_SIZE; i += 4) {
                uint32_t w;
                std::memcpy(&w, info.data() + i, 4);
                r.push(w);
            }
            break;
        }
        case 0x001E: { // ConnectToNetwork(connection type, passphrase size, network info, passphrase)
            log_call(req, "ConnectToNetwork");
            uint32_t addr = 0, size = 0;
            std::vector<uint8_t> info(NETWORK_INFO_SIZE, 0);
            if (request_static(req, 0, addr, size) && size >= NETWORK_INFO_SIZE) std::memcpy(info.data(), mem::ptr(addr), NETWORK_INFO_SIZE);
            a.join(info, uint8_t(req.arg(0)));
            wait_unlocked(req, 6000, [&a] { return a.join_state != Join::Joining; });
            if (a.join_state != Join::Joined) {
                a.join_state = Join::None;
                req.reply(1, 0, ERR_NOT_FOUND);
                break;
            }
            // joining finishes in the background on hardware: "connected" comes after the call
            a.signal_after_reply();
            req.reply(1, 0);
            break;
        }
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace
} // namespace hle::air

namespace hle {
void register_download_play(); // download_play.cpp
void register_local_play() {
    register_service({"nwm::UDS"}, std::make_shared<air::Uds>());
    register_download_play();
}
} // namespace hle
