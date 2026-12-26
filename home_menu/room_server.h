#pragma once
// The local wireless room HomeMenu3DS opens (room_protocol.h): the programs in this window, other
// windows, emulators and real consoles with the 3DS Link plugin join it, and it passes their
// wireless frames along, the way the air carries a frame to every console in range.
#include <cstdint>
#include <string>

namespace room {

struct ServerSettings {
    uint16_t port = 24872;
    std::string name = "HomeMenu3DS";
    std::string password;
    uint32_t slots = 16;
};

// false if the port is taken (another window opened the room: then this one is just a member)
bool server_start(const ServerSettings &settings, void (*log)(const char *line));
void server_stop();

} // namespace room
