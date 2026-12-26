// (in a module, every file has sdl_track.h first: here its names lead back to themselves, harmlessly)
#define SDL_TRACK_IMPLEMENTATION
#include "sdl_track.h"
// SDL's own, which the functions below call (its macros are on when the header was included before)
#undef SDL_CreateGPUShader
#undef SDL_CreateGPUGraphicsPipeline

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef __ANDROID__
void home_mobile_shader(SDL_GPUShaderCreateInfo *info); // home_menu/android/shaders.cpp
#endif

namespace sdl_track {
namespace {
std::mutex lock;
struct Object {
    Kind kind;
    std::string key; // what it was made with; empty: the pool can't keep it
    uint64_t bytes;
};
std::unordered_map<void *, Object> objects;

const Pool *pool() {
    return static_cast<const Pool *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), "home.gpu_pool", nullptr));
}
}

void *take(Kind kind, const void *key, size_t size) {
    const Pool *p = pool();
    return p ? p->take(kind, key, size) : nullptr;
}

void add(Kind kind, void *object, const void *key, size_t size, uint64_t bytes) {
    std::lock_guard lk(lock);
    objects[object] = {kind, std::string(static_cast<const char *>(key), key ? size : 0), bytes};
}

// these are described through pointers: what they point to is the key
template <typename T> void append(std::string &key, const T *p, size_t n = 1) {
    if (p) key.append(reinterpret_cast<const char *>(p), n * sizeof(T));
}

SDL_GPUShader *CreateGPUShader(SDL_GPUDevice *d, const SDL_GPUShaderCreateInfo *i) {
#ifdef __ANDROID__ // a GPU without clip distances
    SDL_GPUShaderCreateInfo mobile = *i;
    if (SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.no_clip_distance", false)) home_mobile_shader(&mobile), i = &mobile;
#endif
    if (i->props) return added(GPU_SHADER, SDL_CreateGPUShader(d, i));
    std::string key;
    SDL_GPUShaderCreateInfo plain = *i;
    plain.code = nullptr, plain.entrypoint = nullptr;
    append(key, &plain);
    append(key, i->code, i->code_size);
    if (i->entrypoint) key += i->entrypoint;
    auto *o = static_cast<SDL_GPUShader *>(take(GPU_SHADER, key.data(), key.size()));
    if (!o) o = SDL_CreateGPUShader(d, i);
    if (o) add(GPU_SHADER, o, key.data(), key.size());
    return o;
}

// (its shaders by their address: the host never lets go of the ones it keeps)
SDL_GPUGraphicsPipeline *CreateGPUGraphicsPipeline(SDL_GPUDevice *d, const SDL_GPUGraphicsPipelineCreateInfo *i) {
#ifdef __ANDROID__ // a GPU without depth clamping (home_menu/android/host.cpp)
    SDL_GPUGraphicsPipelineCreateInfo clipped = *i;
    if (SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.no_depth_clamp", false))
        clipped.rasterizer_state.enable_depth_clip = true, i = &clipped;
#endif
    if (i->props) return added(GPU_PIPELINE, SDL_CreateGPUGraphicsPipeline(d, i));
    std::string key;
    SDL_GPUGraphicsPipelineCreateInfo plain = *i;
    plain.vertex_input_state.vertex_buffer_descriptions = nullptr;
    plain.vertex_input_state.vertex_attributes = nullptr;
    plain.target_info.color_target_descriptions = nullptr;
    append(key, &plain);
    append(key, i->vertex_input_state.vertex_buffer_descriptions, i->vertex_input_state.num_vertex_buffers);
    append(key, i->vertex_input_state.vertex_attributes, i->vertex_input_state.num_vertex_attributes);
    append(key, i->target_info.color_target_descriptions, i->target_info.num_color_targets);
    auto *o = static_cast<SDL_GPUGraphicsPipeline *>(take(GPU_PIPELINE, key.data(), key.size()));
    if (!o) o = SDL_CreateGPUGraphicsPipeline(d, i);
    if (o) add(GPU_PIPELINE, o, key.data(), key.size());
    return o;
}

void forget(void *object) {
    std::lock_guard lk(lock);
    objects.erase(object);
}

void release_all(SDL_GPUDevice *device) {
    if (device) SDL_WaitForGPUIdle(device);
    std::vector<std::pair<Kind, void *>> all;
    {
        std::lock_guard lk(lock);
        const Pool *p = pool();
        for (auto &[object, o] : objects)
            if (!p || o.key.empty() || !p->give(o.kind, o.key.data(), o.key.size(), o.bytes, object))
                all.push_back({o.kind, object});
        objects.clear();
    }
    std::sort(all.begin(), all.end());
    for (auto [kind, o] : all) switch (kind) {
        case TEXTURE: SDL_DestroyTexture(static_cast<SDL_Texture *>(o)); break;
        case STREAM: SDL_DestroyAudioStream(static_cast<SDL_AudioStream *>(o)); break;
        case GAMEPAD: SDL_CloseGamepad(static_cast<SDL_Gamepad *>(o)); break;
        case GPU_PIPELINE: SDL_ReleaseGPUGraphicsPipeline(device, static_cast<SDL_GPUGraphicsPipeline *>(o)); break;
        case GPU_SHADER: SDL_ReleaseGPUShader(device, static_cast<SDL_GPUShader *>(o)); break;
        case GPU_SAMPLER: SDL_ReleaseGPUSampler(device, static_cast<SDL_GPUSampler *>(o)); break;
        case GPU_TEXTURE: SDL_ReleaseGPUTexture(device, static_cast<SDL_GPUTexture *>(o)); break;
        case GPU_BUFFER: SDL_ReleaseGPUBuffer(device, static_cast<SDL_GPUBuffer *>(o)); break;
        case GPU_TRANSFER: SDL_ReleaseGPUTransferBuffer(device, static_cast<SDL_GPUTransferBuffer *>(o)); break;
        }
    if (device) SDL_WaitForGPUIdle(device); // releases are deferred until the GPU is done
}

} // namespace sdl_track
