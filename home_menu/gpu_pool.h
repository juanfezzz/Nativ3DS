// What a module leaves for the next one (src/sdl_track.h: Pool), kept by the host: Windows' and Android's
#pragma once

#ifndef SDL_TRACK_IMPLEMENTATION
#define SDL_TRACK_IMPLEMENTATION // only its types: the host calls SDL's own functions
#endif
#include "sdl_track.h"

#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace home {
inline SDL_Renderer *pool_renderer = nullptr;
inline SDL_GPUDevice *pool_device = nullptr;

struct Kept {
    void *object;
    uint64_t bytes;
    uint32_t since; // unload_count when it was left
};
inline std::map<std::pair<int, std::string>, std::vector<Kept>> kept_objects;
inline std::mutex kept_lock;
inline uint64_t kept_bytes = 0;
inline uint32_t unload_count = 0, kept_taken = 0;
constexpr uint64_t KEPT_LIMIT = 192ull << 20; // of video memory
constexpr uint32_t KEPT_UNLOADS = 4;          // not taken by as many modules: released

inline void *take_kept(int kind, const void *key, size_t size) {
    std::lock_guard lk(kept_lock);
    auto it = kept_objects.find({kind, std::string(static_cast<const char *>(key), size)});
    if (it == kept_objects.end() || it->second.empty()) return nullptr;
    const Kept k = it->second.back();
    it->second.pop_back();
    kept_bytes -= k.bytes, kept_taken++;
    if (kind == sdl_track::TEXTURE) { // as new
        auto *t = static_cast<SDL_Texture *>(k.object);
        SDL_SetTextureColorMod(t, 255, 255, 255);
        SDL_SetTextureAlphaMod(t, 255);
        SDL_SetTextureBlendMode(t, SDL_ISPIXELFORMAT_ALPHA(t->format) ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    }
    return k.object;
}

inline bool give_kept(int kind, const void *key, size_t size, uint64_t bytes, void *object) {
    std::lock_guard lk(kept_lock);
    if (kept_bytes + bytes > KEPT_LIMIT) return false;
    if (kind == sdl_track::TEXTURE && SDL_GetRenderTarget(pool_renderer) == object) SDL_SetRenderTarget(pool_renderer, nullptr);
    kept_objects[{kind, std::string(static_cast<const char *>(key), size)}].push_back({object, bytes, unload_count});
    kept_bytes += bytes;
    return true;
}

// after a module's end: what the last ones had no use for
inline void trim_kept() {
    std::lock_guard lk(kept_lock);
    unload_count++;
    size_t left = 0, released = 0;
    for (auto it = kept_objects.begin(); it != kept_objects.end();) {
        std::erase_if(it->second, [&](const Kept &k) {
            // a pipeline is known by its shaders' addresses: those stay (each module has the same few)
            if (unload_count - k.since <= KEPT_UNLOADS || it->first.first == sdl_track::GPU_SHADER) return left++, false;
            switch (it->first.first) {
            case sdl_track::TEXTURE: SDL_DestroyTexture(static_cast<SDL_Texture *>(k.object)); break;
            case sdl_track::GPU_PIPELINE: SDL_ReleaseGPUGraphicsPipeline(pool_device, static_cast<SDL_GPUGraphicsPipeline *>(k.object)); break;
            case sdl_track::GPU_SAMPLER: SDL_ReleaseGPUSampler(pool_device, static_cast<SDL_GPUSampler *>(k.object)); break;
            case sdl_track::GPU_TEXTURE: SDL_ReleaseGPUTexture(pool_device, static_cast<SDL_GPUTexture *>(k.object)); break;
            case sdl_track::GPU_BUFFER: SDL_ReleaseGPUBuffer(pool_device, static_cast<SDL_GPUBuffer *>(k.object)); break;
            case sdl_track::GPU_TRANSFER: SDL_ReleaseGPUTransferBuffer(pool_device, static_cast<SDL_GPUTransferBuffer *>(k.object)); break;
            }
            kept_bytes -= k.bytes, released++;
            return true;
        });
        it = it->second.empty() ? kept_objects.erase(it) : std::next(it);
    }
    std::fprintf(stderr, "host: for the next module: %zu graphics objects (%llu MB); %u were taken, %zu released\n", left,
        (unsigned long long)(kept_bytes >> 20), kept_taken, released);
    kept_taken = 0;
}

inline const sdl_track::Pool gpu_pool{take_kept, give_kept};

inline void open_pool(SDL_Renderer *renderer, SDL_GPUDevice *device) {
    pool_renderer = renderer, pool_device = device;
    SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.gpu_pool", const_cast<sdl_track::Pool *>(&gpu_pool));
}
} // namespace home
