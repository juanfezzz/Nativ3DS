#pragma once
// HomeFriends.dll: the online friends client (friends.cpp), one per process, like the console's
// friends module: it keeps its session while the menu, the applets and the titles (each a module
// that is loaded and unloaded) come and go. The modules reach it through this C interface
// (friends_link.cpp): each module links the C++ runtime statically, so nothing of C++ crosses.
#include <cstdint>

extern "C" {

struct HomeFriendsIdentity {
    uint8_t language, region, country, has_mii;
    uint8_t mii[0x60];   // the console's own Mii, with its CRC (hle::own_mii)
    char16_t name[11];   // its nickname
};

struct HomeFriendsEntry {
    uint32_t pid;
    uint8_t relationship, online, padding[2];
    uint64_t local_friend_code, playing;
    char name[64];       // UTF-8
    uint32_t mii_size;
    uint8_t mii[0x60];
    uint8_t region, country, area, language, platform, padding2;
    uint16_t favorite_version;
    uint64_t favorite;
    char comment[64];    // UTF-8
};

typedef void (*HomeFriendsCallback)(void *user);

// what a game asks of NASC before it goes to its server (frd 0x28 RequestGameAuthentication, action
// LOGIN) or for a service's token (0x2A RequestServiceLocator, action SVCLOC)
struct HomeFriendsGame {
    uint64_t title;
    uint32_t server;         // the game's NEX server id
    uint16_t version;        // the title's
    uint8_t locator, sdk_major, sdk_minor, media;
    char code[5];            // the product code's last four letters
    char16_t name[12];       // ingamesn
    char keyhash[13], svc[9];
};
struct HomeFriendsGameAnswer {
    uint32_t result;         // NASC's returncd (1: success, 110: the server is no longer available)
    uint32_t http;           // the HTTP status, 0 if it wasn't reached
    char host[128];          // the game server's address, or the service's host
    uint16_t port;
    uint8_t statusdata;
    char token[256];
    uint64_t time;           // NEX date and time
};

struct HomeFriendsApi {
    uint32_t version;    // HOME_FRIENDS_VERSION
    // logs in on its own thread, the first time (and again a while after a failure); the
    // identity is the latest the caller has (it can change: a new Mii)
    void (*start)(const HomeFriendsIdentity *identity);
    int (*state)();      // friends::State
    uint32_t (*pid)();
    uint32_t (*last_error)();
    uint32_t (*list)(HomeFriendsEntry *out, uint32_t max); // how many there are
    void (*add)(uint32_t pid);
    void (*remove)(uint32_t pid);
    // called from the client's thread when something changes; after unsubscribe returns, the
    // callback is never called again (a module unsubscribes before it is unloaded)
    uint32_t (*subscribe)(HomeFriendsCallback callback, void *user);
    void (*unsubscribe)(uint32_t id);
    uint64_t (*friend_code)(uint32_t pid);
    // how the last add of this PID went: HOME_FRIENDS_ADD_PENDING while the server hasn't answered,
    // then 0 or frd's result code
    uint32_t (*add_result)(uint32_t pid);
    void (*password)(char *out, uint32_t size); // the account's, empty without one
    // asks NASC on a thread of its own; the callbacks are called when game_answer has it
    void (*game_login)(const HomeFriendsGame *game);
    bool (*game_answer)(HomeFriendsGameAnswer *out); // false while it is on its way
};

#define HOME_FRIENDS_ADD_PENDING 1u

#define HOME_FRIENDS_VERSION 4u

__declspec(dllexport) const HomeFriendsApi *home_friends_api();
}
