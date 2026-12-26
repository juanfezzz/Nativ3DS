#pragma once
// The online friends client (friends.cpp): NASC + NEX friends server, for frd (friends_service.cpp).
#include "friends_api.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace friends {

enum class State { Offline, Connecting, Online, Failed };

struct Friend {
    uint32_t pid = 0;
    uint64_t local_friend_code = 0;
    uint8_t relationship = 0; // 0: not yet mutual, 1: friends, 2: no such account
    bool online = false;
    uint64_t playing = 0;     // the title the friend is playing
    std::string name;         // UTF-8, from their Mii
    std::vector<uint8_t> mii; // the Mii data the server keeps (0x60 bytes)
    // from their card: profile, favorite title and comment (UTF-8)
    uint8_t region = 0, country = 0, area = 0, language = 0, platform = 0;
    uint64_t favorite = 0;
    uint16_t favorite_version = 0;
    std::string comment;
};

// a 3DS friend code: the PID and, above it, the first byte of SHA-1(PID) >> 1
uint64_t friend_code(uint32_t pid);

void start(); // logs in on its own thread (once)
void stop();  // before the module's threads stop
State state();
uint32_t pid();
uint32_t last_error();
std::vector<Friend> list();
void add(uint32_t pid);
constexpr uint32_t ADD_PENDING = 1; // HOME_FRIENDS_ADD_PENDING
uint32_t add_result(uint32_t pid);   // ADD_PENDING until the server answers, then 0 or frd's error
void remove(uint32_t pid);
std::string password();
void game_login(const HomeFriendsGame &game);
bool game_answer(HomeFriendsGameAnswer &out); // false while it is on its way
void on_change(std::function<void()> f); // from the client's thread

} // namespace friends
