#pragma once
// The console's local wireless module, on the room (room_client.h): what nwm::UDS (local_play.cpp)
// and download play (download_play.cpp) share, as both are clients of the one wireless module on
// the console. Its state is only touched with the kernel lock held: from the services' handlers,
// and from its poll on the kernel's timer thread (which also runs the tickers, download play's
// state machines).
#include "room_protocol.h"

#include "hle/service.h"
#include "kernel/kernel.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace hle::air {

constexpr uint16_t BROADCAST = 0xFFFF, HOST_NODE = 1;
constexpr uint32_t NETWORK_INFO_SIZE = 0x108, NODE_INFO_SIZE = 0x28, MAX_NODES = 16;
constexpr uint8_t DEFAULT_CHANNEL = 11;

enum NetworkStatus : uint32_t { NOT_CONNECTED = 3, CONNECTED_AS_HOST = 6, CONNECTED_AS_CLIENT = 9, CONNECTED_AS_SPECTATOR = 10 };
enum ChangeReason : uint32_t { NO_REASON = 0, CONNECTION_ESTABLISHED = 1, CONNECTION_LOST = 4 };
enum ConnectionType : uint8_t { CLIENT = 1, SPECTATOR = 2 };

using Mac = room::Mac;
using NodeInfo = std::array<uint8_t, NODE_INFO_SIZE>; // 3dbrew: NodeInfo (little-endian; node id at 0x20)
using Clock = std::chrono::steady_clock;

struct Packet {
    uint16_t from;
    std::vector<uint8_t> data;
};

// a network someone announces: its beacon, and what it says
struct Beacon {
    Mac mac{};
    uint8_t channel = 0;
    std::vector<uint8_t> body;    // the beacon frame's body, as a scan returns it
    std::vector<uint8_t> info;    // its network info (0x108 bytes; empty if the beacon had none)
    std::vector<NodeInfo> nodes;  // its node list (decrypted)
    Clock::time_point when;
};

struct Node {
    bool here = false;
    Mac mac{};
    NodeInfo info{};
};

enum class Join { None, Joining, Joined, Failed };

class Air {
public:
    Mac me{};
    NodeInfo my_info{};
    uint32_t status = NOT_CONNECTED, reason = NO_REASON;
    uint16_t node_id = 0;
    uint16_t changed_nodes = 0; // since the game last read the status (bitmask)
    std::array<Node, MAX_NODES> nodes{};
    Mac host{};
    std::vector<uint8_t> network_info; // the network we're on (3dbrew: NetworkInfo)
    Join join_state = Join::None;
    std::shared_ptr<kernel::Event> connection_event =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "UDS connection status");
    // run on every poll (kernel lock held): download play's state machines
    std::vector<std::function<void()>> tickers;

    // the wireless module in use (a program's nwm::UDS Initialize, or download play's): joins the
    // room with this node info (user name, friend code seed); waits for the room up to wait_ms
    void init(const NodeInfo &info, Request *req, int wait_ms);
    void shutdown();
    // host a network (info: the program's NetworkInfo; we're node 1)
    void host_network(const std::vector<uint8_t> &info);
    // join one in the background (join_state: Joining, then Joined or Failed)
    void join(const std::vector<uint8_t> &info, uint8_t type);
    // leave the network (a host closes it): deauthentication, then not connected
    void leave(uint32_t why = NO_REASON);
    void eject(uint16_t id);
    void set_attributes(uint16_t bits, bool set);
    void set_application_data(const uint8_t *data, uint32_t size);
    // data channels
    void bind(uint32_t id, uint32_t capacity, uint8_t channel, uint16_t from, std::shared_ptr<kernel::Event> event);
    void unbind(uint32_t id);
    bool pull(uint32_t id, Packet &packet);
    void send_to(uint16_t to, uint8_t channel, const uint8_t *data, size_t size, uint8_t flags);
    // the networks heard lately (not ours)
    std::vector<const Beacon *> beacons(int max_age_ms) const;
    uint16_t node_bitmask() const;
    uint8_t max_nodes() const;
    uint8_t total_nodes() const;
    uint8_t channel() const;
    uint16_t attributes() const;
    uint32_t network_id() const;
    const NodeInfo *node(uint16_t id) const;
    bool in_room() const;
    // signal the status change once the current call has returned, as on hardware
    void signal_after_reply();

    Air();
    void poll();
    struct Impl;
    std::unique_ptr<Impl> impl;
};

Air &air();

// lets the program's other threads run while this one waits for `done` (up to `ms`)
void wait_unlocked(Request &req, int ms, const std::function<bool()> &done);
// handles a request passed after its normal words (copy/move descriptors), in order
std::vector<kernel::Handle> request_handles(const Request &req);
// the static buffer number `n` the request passed (address and size)
bool request_static(const Request &req, int n, uint32_t &addr, uint32_t &size);
// the mapped buffer it passed (address and size)
bool request_mapped(const Request &req, uint32_t &addr, uint32_t &size);

} // namespace hle::air
