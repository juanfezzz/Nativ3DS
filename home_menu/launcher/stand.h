#pragma once
// The chosen game's own banner, as the HOME Menu shows it (banner.h), drawn by a thread of its own: the page only shows the
// last picture made, and none is made that nobody looks at.
#include "banner.h"

#include <SDL3/SDL.h>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace stand {

class Stand {
public:
    // the picture of `id` as it is now, or nullptr until there is one; fresh ones come while it goes on being asked for
    SDL_Texture *of(SDL_Renderer *r, uint64_t id, const std::filesystem::path &file, int language, int most, bool go_on) {
        std::lock_guard lk(lock_);
        if (!thread_.joinable()) thread_ = std::thread([this] { work(); });
        if (fresh_ && made_ != id) fresh_ = false; // of the one before: the worker waits until it is taken
        id_ = id, file_ = file, language_ = language, most_ = most, asked_ = go_on || shown_ != id;
        change_.notify_one();
        if (fresh_ && made_ == id) {
            fresh_ = false;
            if (texture_ && (w_ != tw_ || h_ != th_)) SDL_DestroyTexture(texture_), texture_ = nullptr;
            if (!texture_) {
                texture_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, tw_ = w_, th_ = h_);
                SDL_SetTextureBlendMode(texture_, SDL_BLENDMODE_BLEND_PREMULTIPLIED), SDL_SetTextureScaleMode(texture_, SDL_SCALEMODE_LINEAR);
            }
            if (texture_) SDL_UpdateTexture(texture_, nullptr, picture_.data(), w_ * 4), shown_ = id;
            if (since_of != id) since_of = id, since = SDL_GetTicks();
        }
        return shown_ == id ? texture_ : nullptr;
    }
    bool fresh() { std::lock_guard lk(lock_); return fresh_; }
    void stop() { // the window goes
        { std::lock_guard lk(lock_); quit_ = true; }
        change_.notify_one();
        if (thread_.joinable()) thread_.join();
        SDL_DestroyTexture(texture_), texture_ = nullptr, shown_ = made_ = since_of = 0, quit_ = fresh_ = asked_ = false;
    }
    uint64_t since = 0; // when it was first seen
    float shape = 1.6f;

private:
    std::thread thread_;
    std::mutex lock_;
    std::condition_variable change_;
    std::filesystem::path file_;
    std::vector<uint8_t> picture_;
    SDL_Texture *texture_ = nullptr;
    uint64_t id_ = 0, made_ = 0, shown_ = 0, since_of = 0;
    int language_ = 1, most_ = 300, w_ = 0, h_ = 0, tw_ = 0, th_ = 0;
    bool asked_ = false, fresh_ = false, quit_ = false;

    void work() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::unique_ptr<banner::Banner> b;
        uint64_t open = 0, from = 0, last = 0;
        std::unique_lock lk(lock_);
        while (true) {
            change_.wait(lk, [&] { return quit_ || (asked_ && !fresh_); });
            if (quit_) return;
            asked_ = false;
            const uint64_t id = id_;
            const auto file = file_;
            const int language = language_, most = most_;
            lk.unlock();
            if (open != id) {
                open = id, from = SDL_GetTicks(), b = std::make_unique<banner::Banner>();
                if (!b->open(file, language)) b.reset();
            }
            std::vector<uint8_t> p;
            int h = 0;
            if (b) {
                if (const uint64_t now = SDL_GetTicks(); now < last + 33) SDL_Delay(Uint32(last + 33 - now)); // 30 a second
                last = SDL_GetTicks(), h = std::max(1, int(float(most) / b->shape()));
                p = b->draw(most, h, float(last - from) * 0.06f);
            }
            lk.lock();
            if (!p.empty() && id == id_) picture_ = std::move(p), w_ = most, h_ = h, made_ = id, shape = b->shape(), fresh_ = true;
        }
    }
};

} // namespace stand
