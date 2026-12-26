#pragma once
// A program's place in the local wireless room (room_protocol.h): local_play.cpp (nwm::UDS) puts
// its frames on the air through it. One per module; its thread keeps the ENet connection.
// The room: room_address= in userdata/settings.ini (host or host:port; HOME_ROOM overrides it),
// by default the one this PC's HomeMenu3DS opens (127.0.0.1:24872); room_password=, room_nickname=.
#include "room_protocol.h"

#include <string>
#include <vector>

namespace room {

// starts joining in the background (again every few seconds while it can't); `preferred` is the
// console's MAC, kept if nobody in the room has it
void client_start(const std::string &nickname, const Mac &preferred, uint64_t game_id, const std::string &game_name);
void client_stop();
// in the room, and the MAC it gave us (the transmitter of every frame we send)
bool client_joined(Mac *mac = nullptr);
void client_send(WifiPacket packet);
bool client_recv(WifiPacket &packet);
// the MACs of everyone in the room now, and a number that changes whenever they do
std::vector<Mac> client_members(uint32_t *version = nullptr);

} // namespace room
