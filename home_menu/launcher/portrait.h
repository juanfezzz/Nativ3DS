#pragma once
// The player's own Mii, drawn by the console itself: its Mii selector runs once with no window, over a copy of the few files it
// needs, and the picture of the first Mii is kept in <data>/cache/mii.bmp until that Mii changes. Nothing of the player's is written.
#include "library.h"

#include <SDL3/SDL.h>
#include <windows.h>

namespace portrait {
namespace fs = std::filesystem;
constexpr size_t AT = 8, SIZE = 0x5C, SUM = 0xC81E; // CFL_DB.dat: a hundred Miis, and the check of all of it

inline fs::path file() { return library::data() / "cache" / "mii.bmp"; }
inline std::vector<uint8_t> database() {
    auto b = library::bytes_of(library::data() / "extdata" / "shared" / "f000000b" / "CFL_DB.dat");
    if (b.size() < SUM + 2 || b[AT] != 3) b.clear();
    return b;
}
inline std::string mark(const std::vector<uint8_t> &b) { // which Mii it is
    uint64_t h = 14695981039346656037ull;
    for (size_t i = AT; i < AT + SIZE; i++) h = (h ^ b[i]) * 1099511628211ull;
    return native_build::hex(h);
}

struct Face { uint32_t pid; std::vector<uint8_t> mii; };
inline fs::path file_of(const Face &f) { // another Mii, another file
    uint64_t h = 14695981039346656037ull;
    for (const uint8_t b : f.mii) h = (h ^ b) * 1099511628211ull;
    return library::data() / "cache" / "faces" / (std::to_string(f.pid) + "-" + native_build::hex(h) + ".bmp");
}

class Maker {
public:
    std::vector<Face> friends; // whose faces are wanted too
    void start() {
        if (process_ || SDL_GetTicks() < next_) return;
        next_ = SDL_GetTicks() + 20000;
        std::error_code ec;
        auto b = database();
        if (b.empty() || !fs::exists(native_build::dist() / "applets" / "000400300000c902.dll", ec)) return;
        mark_ = mark(b);
        now_.clear();
        if (fs::exists(file(), ec) && library::kept("mii") == mark_) {
            for (const Face &f : friends) if (now_.size() < 9 && f.mii.size() == SIZE && !missed_.count(f.pid) && !fs::exists(file_of(f), ec)) now_.push_back(f), missed_.insert(f.pid);
            if (now_.empty()) return;
        } else if (tried_) return;
        else tried_ = true;
        // its copies fill the first page: the selector's cursor stands on the last one, and the first is seen whole
        for (size_t i = 1; i < 10; i++) {
            std::copy_n(b.begin() + AT, SIZE, b.begin() + std::ptrdiff_t(AT + i * SIZE));
            b[AT + i * SIZE + 0xF] ^= uint8_t(0x50 + i);
        }
        for (size_t i = 0; i < now_.size(); i++) std::copy(now_[i].mii.begin(), now_[i].mii.end(), b.begin() + std::ptrdiff_t(AT + i * SIZE));
        uint16_t c = 0;
        for (size_t i = 0; i < SUM; i++) {
            c = uint16_t(c ^ b[i] << 8);
            for (int k = 0; k < 8; k++) c = uint16_t(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1);
        }
        b[SUM] = uint8_t(c >> 8), b[SUM + 1] = uint8_t(c);
        const fs::path shared = work() / "extdata" / "shared" / "f000000b";
        pc::seed(work());
        std::ofstream(shared / "CFL_DB.dat", std::ios::binary).write(reinterpret_cast<const char *>(b.data()), std::streamsize(b.size()));
        std::ofstream(work() / "settings.ini") << "layout=4\nswap=1\ninternal_scale=3\n"; // only the lower screen
        process_ = pc::hidden(work(), L"", {{L"HOME_KEYS_DIR", work().wstring()}, {L"HOME_TEST_LIBRARY", L"402:104@2"}, {L"HOME_KEYS", L"4.5:shot,7:shot,11:shot,16:shot"},
                                            {L"HOME_RUN_SECONDS", L"18"}, {L"SDL_AUDIO_DRIVER", L"dummy"}}), shot_ = 1;
    }
    // now and then: true once the picture is there
    bool look() {
        if (!process_) return false;
        const bool ended = WaitForSingleObject(process_, 0) == WAIT_OBJECT_0;
        const fs::path next = work() / ("key" + std::to_string(shot_) + ".bmp");
        std::error_code ec;
        if (fs::exists(next, ec))
            if (SDL_Surface *s = SDL_LoadBMP(native_build::utf8(next).c_str())) { // whole: it can be read
                shot_++;
                bool good = true;
                if (now_.empty()) good = cut(s, 0, file());
                for (size_t i = 0; i < now_.size(); i++) good = (fs::exists(file_of(now_[i]), ec) || cut(s, int(i), file_of(now_[i]))) && good;
                SDL_DestroySurface(s);
                if (good && now_.empty()) library::keep("mii", mark_);
                if (good) return stop(), next_ = 0, true;
            }
        if (ended) stop();
        return false;
    }
    void stop() { // also when a game is opened meanwhile; it is tried again the next time
        if (!process_) return;
        TerminateProcess(process_, 0), WaitForSingleObject(process_, 3000), CloseHandle(process_), process_ = nullptr;
        std::error_code ec;
        fs::remove_all(work(), ec);
    }
    bool busy() const { return process_ != nullptr; }
    void again() { tried_ = false, next_ = 0, missed_.clear(); }

private:
    HANDLE process_ = nullptr;
    bool tried_ = false;
    int shot_ = 1;
    uint64_t next_ = 0;
    std::string mark_;
    std::vector<Face> now_;
    std::set<uint32_t> missed_; // once each time the launcher opens
    static fs::path work() { return library::data() / "cache" / "mii-work"; }
    static bool cut(SDL_Surface *s, int place, const fs::path &to) { // a place of the selector's page, in a 4:3 picture as tall as the window
        const float h = float(s->h), w = h * 4 / 3, x = (float(s->w) - w) / 2;
        const int side = int(w * 0.143f);
        const SDL_Rect from{int(x + w * (0.0915f + 0.1687f * float(place % 5))), int(h * (0.322f + 0.2511f * float(place / 5))), side, side};
        SDL_Surface *o = SDL_CreateSurface(side, side, SDL_PIXELFORMAT_RGBA32);
        SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_NONE);
        bool good = SDL_BlitSurface(s, &from, o, nullptr);
        int light = 0, face = 0, edge = 0;
        for (int i = 0; good && i < side * side; i++) {
            const uint8_t *p = static_cast<uint8_t *>(o->pixels) + i / side * o->pitch + i % side * 4;
            const bool l = p[0] > 215 && p[1] > 220 && p[2] > 210;
            if (i % side < side / 12 && i / side < side / 2) edge++, light += l;
            else if (i % side > side / 4 && i % side < side * 3 / 4) face += !l;
        }
        good = good && light > edge * 8 / 10 && face > side * side / 6;
        std::error_code ec;
        fs::create_directories(to.parent_path(), ec);
        good = good && SDL_SaveBMP(o, native_build::utf8(to).c_str());
        SDL_DestroySurface(o);
        return good;
    }
};

} // namespace portrait
