// A module's way to the online friends client: HomeFriends.dll (friends.cpp), loaded once in the
// process and never unloaded, so its session outlives the menu, the applets and the titles. The
// module only subscribes to its changes, and unsubscribes when it stops (friends::stop).
#include <windows.h>

#include "friends.h"
#include "friends_api.h"

#include "hle/service.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <mutex>
#include <string>

namespace hle {
bool own_mii(uint8_t *checksummed);
bool own_mii_name(char16_t name[11]);
} // namespace hle

namespace friends {
namespace {

const HomeFriendsApi *api() {
    static const HomeFriendsApi *found = [] () -> const HomeFriendsApi * {
        // the program's folder (dist): applets and titles are in folders below it
        std::string dir = SDL_GetBasePath() ? SDL_GetBasePath() : "";
        HMODULE dll = LoadLibraryA((dir + "HomeFriends.dll").c_str());
        auto get = dll ? reinterpret_cast<const HomeFriendsApi *(*)()>(GetProcAddress(dll, "home_friends_api")) : nullptr;
        const HomeFriendsApi *a = get ? get() : nullptr;
        if (!a || a->version != HOME_FRIENDS_VERSION) {
            LOG("friends: no HomeFriends.dll (version %u) next to the program: offline", HOME_FRIENDS_VERSION);
            return nullptr;
        }
        return a;
    }();
    return found;
}

std::mutex lock;
std::function<void()> callback;
uint32_t subscription = 0;

void changed(void *) {
    std::function<void()> f;
    {
        std::lock_guard lk(lock);
        f = callback;
    }
    if (f) f();
}

} // namespace

uint64_t friend_code(uint32_t pid) { return api() ? api()->friend_code(pid) : pid; }

void start() {
    const HomeFriendsApi *a = api();
    if (!a) return;
    HomeFriendsIdentity id{};
    const hle::ConsoleIdentity &console = hle::console_identity();
    id.language = console.language;
    id.region = console.region;
    id.country = console.country;
    id.has_mii = hle::own_mii(id.mii);
    hle::own_mii_name(id.name);
    {
        std::lock_guard lk(lock);
        if (!subscription) subscription = a->subscribe(changed, nullptr);
    }
    a->start(&id);
}

void stop() {
    const HomeFriendsApi *a = api();
    uint32_t id;
    {
        std::lock_guard lk(lock);
        id = subscription;
        subscription = 0;
        callback = nullptr;
    }
    // the session goes on: only this module stops hearing of it
    if (a && id) a->unsubscribe(id);
}

State state() { return api() ? State(api()->state()) : State::Offline; }
uint32_t pid() { return api() ? api()->pid() : 0; }
uint32_t last_error() { return api() ? api()->last_error() : 0; }

std::vector<Friend> list() {
    std::vector<Friend> out;
    const HomeFriendsApi *a = api();
    if (!a) return out;
    std::vector<HomeFriendsEntry> entries(a->list(nullptr, 0) + 8);
    entries.resize(std::min<size_t>(entries.size(), a->list(entries.data(), uint32_t(entries.size()))));
    for (const HomeFriendsEntry &e : entries) {
        Friend f;
        f.pid = e.pid;
        f.local_friend_code = e.local_friend_code;
        f.relationship = e.relationship;
        f.online = e.online;
        f.playing = e.playing;
        f.name = e.name;
        f.mii.assign(e.mii, e.mii + e.mii_size);
        f.region = e.region, f.country = e.country, f.area = e.area, f.language = e.language;
        f.platform = e.platform, f.favorite = e.favorite, f.favorite_version = e.favorite_version;
        f.comment = e.comment;
        out.push_back(std::move(f));
    }
    return out;
}

void add(uint32_t pid) {
    if (api()) api()->add(pid);
}
uint32_t add_result(uint32_t pid) { return api() ? api()->add_result(pid) : 0xC8A0F000u; }
void remove(uint32_t pid) {
    if (api()) api()->remove(pid);
}
std::string password() {
    char text[64] = {};
    if (api()) api()->password(text, sizeof text);
    return text;
}
void game_login(const HomeFriendsGame &game) {
    if (api()) api()->game_login(&game);
}
bool game_answer(HomeFriendsGameAnswer &out) {
    if (api()) return api()->game_answer(&out);
    out = {};
    return true;
}
void on_change(std::function<void()> f) {
    std::lock_guard lk(lock);
    callback = std::move(f);
}

} // namespace friends
