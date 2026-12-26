#pragma once
// Included before everything else in a module: remembers what the module has open in SDL, which
// outlives it, so that all of it can be released when the module ends.
#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>

namespace sdl_track {

// What a module leaves when it ends, kept by the host for the next one (host_main.cpp, the global
// property "home.gpu_pool"; without it everything is released). Making hundreds of textures again at
// each change of module left the graphics driver's memory in pieces: some 20 MB more every time.
// An object is known by its kind and what it was made with
struct Pool {
    void *(*take)(int kind, const void *key, size_t size); // null: none like that
    bool (*give)(int kind, const void *key, size_t size, uint64_t bytes, void *object); // false: not kept
};

// in the order of release
enum Kind { TEXTURE, STREAM, GAMEPAD, GPU_PIPELINE, GPU_SHADER, GPU_SAMPLER, GPU_TEXTURE, GPU_BUFFER, GPU_TRANSFER };

void add(Kind kind, void *object, const void *key = nullptr, size_t size = 0, uint64_t bytes = 0);
void *take(Kind kind, const void *key, size_t size);
void forget(void *object);
void release_all(SDL_GPUDevice *device);

template <typename T> T *added(Kind kind, T *object) {
    if (object) add(kind, object);
    return object;
}

inline SDL_Texture *CreateTexture(SDL_Renderer *r, SDL_PixelFormat f, SDL_TextureAccess a, int w, int h) {
    const int32_t key[4] = {int32_t(f), int32_t(a), w, h};
    SDL_Texture *t = static_cast<SDL_Texture *>(take(TEXTURE, key, sizeof key));
    if (!t) t = SDL_CreateTexture(r, f, a, w, h);
    if (t) add(TEXTURE, t, key, sizeof key, uint64_t(w) * uint64_t(h) * 4);
    return t;
}
inline SDL_Texture *CreateTextureWithProperties(SDL_Renderer *r, SDL_PropertiesID p) {
    return added(TEXTURE, SDL_CreateTextureWithProperties(r, p));
}
inline void DestroyTexture(SDL_Texture *t) { forget(t), SDL_DestroyTexture(t); }
inline SDL_AudioStream *OpenAudioDeviceStream(SDL_AudioDeviceID d, const SDL_AudioSpec *s, SDL_AudioStreamCallback c,
                                              void *u) {
    if (d == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) { // Rosalina's audio routing, in the HOME Menu
        if (const auto chosen = SDL_AudioDeviceID(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.audio_device", 0)))
            if (SDL_AudioStream *t = SDL_OpenAudioDeviceStream(chosen, s, c, u)) return added(STREAM, t);
    }
    return added(STREAM, SDL_OpenAudioDeviceStream(d, s, c, u));
}
inline SDL_Gamepad *OpenGamepad(SDL_JoystickID id) { return added(GAMEPAD, SDL_OpenGamepad(id)); }
inline void CloseGamepad(SDL_Gamepad *g) { forget(g), SDL_CloseGamepad(g); }

SDL_GPUShader *CreateGPUShader(SDL_GPUDevice *d, const SDL_GPUShaderCreateInfo *i);
SDL_GPUGraphicsPipeline *CreateGPUGraphicsPipeline(SDL_GPUDevice *d, const SDL_GPUGraphicsPipelineCreateInfo *i);
inline void ReleaseGPUShader(SDL_GPUDevice *d, SDL_GPUShader *o) { forget(o), SDL_ReleaseGPUShader(d, o); }
inline void ReleaseGPUGraphicsPipeline(SDL_GPUDevice *d, SDL_GPUGraphicsPipeline *o) {
    forget(o), SDL_ReleaseGPUGraphicsPipeline(d, o);
}

// those that a plain structure describes whole, which the pool keeps
#define SDL_TRACK_GPU(Name, KIND, BYTES)                                                                               \
    inline SDL_GPU##Name *CreateGPU##Name(SDL_GPUDevice *d, const SDL_GPU##Name##CreateInfo *i) {                      \
        if (i->props) return added(KIND, SDL_CreateGPU##Name(d, i));                                                   \
        auto *o = static_cast<SDL_GPU##Name *>(take(KIND, i, sizeof *i));                                              \
        if (!o) o = SDL_CreateGPU##Name(d, i);                                                                         \
        if (o) add(KIND, o, i, sizeof *i, BYTES);                                                                      \
        return o;                                                                                                      \
    }                                                                                                                  \
    inline void ReleaseGPU##Name(SDL_GPUDevice *d, SDL_GPU##Name *o) { forget(o), SDL_ReleaseGPU##Name(d, o); }
SDL_TRACK_GPU(Sampler, GPU_SAMPLER, 0)
SDL_TRACK_GPU(Texture, GPU_TEXTURE, uint64_t(i->width) * i->height * 4 * i->layer_count_or_depth)
SDL_TRACK_GPU(Buffer, GPU_BUFFER, i->size)
SDL_TRACK_GPU(TransferBuffer, GPU_TRANSFER, i->size)
#undef SDL_TRACK_GPU

} // namespace sdl_track

#ifndef SDL_TRACK_IMPLEMENTATION
#define SDL_CreateTexture sdl_track::CreateTexture
#define SDL_CreateTextureWithProperties sdl_track::CreateTextureWithProperties
#define SDL_DestroyTexture sdl_track::DestroyTexture
#define SDL_OpenAudioDeviceStream sdl_track::OpenAudioDeviceStream
#define SDL_OpenGamepad sdl_track::OpenGamepad
#define SDL_CloseGamepad sdl_track::CloseGamepad
#define SDL_CreateGPUShader sdl_track::CreateGPUShader
#define SDL_ReleaseGPUShader sdl_track::ReleaseGPUShader
#define SDL_CreateGPUSampler sdl_track::CreateGPUSampler
#define SDL_ReleaseGPUSampler sdl_track::ReleaseGPUSampler
#define SDL_CreateGPUTexture sdl_track::CreateGPUTexture
#define SDL_ReleaseGPUTexture sdl_track::ReleaseGPUTexture
#define SDL_CreateGPUBuffer sdl_track::CreateGPUBuffer
#define SDL_ReleaseGPUBuffer sdl_track::ReleaseGPUBuffer
#define SDL_CreateGPUTransferBuffer sdl_track::CreateGPUTransferBuffer
#define SDL_ReleaseGPUTransferBuffer sdl_track::ReleaseGPUTransferBuffer
#define SDL_CreateGPUGraphicsPipeline sdl_track::CreateGPUGraphicsPipeline
#define SDL_ReleaseGPUGraphicsPipeline sdl_track::ReleaseGPUGraphicsPipeline
#endif
