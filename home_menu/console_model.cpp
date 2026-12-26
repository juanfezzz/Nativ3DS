// Which 3DS this is, for the programs (cfg GetSystemModel, APT CheckNew3DS, ptm CheckNew3DS, the
// memory of a New 3DS game, the C-stick, ZL and ZR of ir:rst, NFC). userdata/settings.ini:
//   system_model=3ds | 3dsxl | 2ds | new3ds | new3dsxl | new2dsxl   (or the number 0-5)
//   new3ds=1 is the same as system_model=new3dsxl
// HOME_SYSTEM_MODEL overrides it (for tests). Without either: a 3DS, as before.
//
// Only what the programs see: the account server (act_server.cpp) and the friends server keep
// presenting the console whose identity is in system_dumps/identity (console_model= there), or the
// linked NNID would see another console.
#include "console_model.h"

#include "log.h"

#include <SDL3/SDL.h>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace console_model {
namespace {

int parse(std::string v) {
    for (auto &c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
    static const char *const names[] = {"3ds", "3dsxl", "new3ds", "2ds", "new3dsxl", "new2dsxl"};
    for (int i = 0; i < 6; i++)
        if (v == names[i]) return i;
    if (v.size() == 1 && v[0] >= '0' && v[0] <= '5') return v[0] - '0';
    return -1;
}

int read_model() {
    if (const char *e = std::getenv("HOME_SYSTEM_MODEL"); e && *e) {
        const int m = parse(e);
        if (m >= 0) return m;
    }
    const char *base = SDL_GetBasePath();
    std::string dir = base ? base : ".";
    while (dir.size() > 1 && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    std::ifstream in(std::filesystem::u8path(dir) / "userdata" / "settings.ini");
    int model = MODEL_3DS;
    bool explicit_model = false;
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "system_model") {
            const int m = parse(value);
            if (m >= 0) model = m, explicit_model = true;
        } else if (key == "new3ds" && !explicit_model) {
            model = value == "1" ? MODEL_NEW3DSXL : MODEL_3DS;
        }
    }
    return model;
}

} // namespace

int model() {
    static const int m = [] {
        const int v = read_model();
        static const char *const names[] = {"3DS", "3DS XL", "New 3DS", "2DS", "New 3DS XL", "New 2DS XL"};
        LOG("console: the programs see a %s", names[v]);
        return v;
    }();
    return m;
}

bool is_new() {
    const int m = model();
    return m == MODEL_NEW3DS || m == MODEL_NEW3DSXL || m == MODEL_NEW2DSXL;
}

} // namespace console_model

namespace hle {
int system_model() { return console_model::model(); }
bool new_3ds() { return console_model::is_new(); }
} // namespace hle
