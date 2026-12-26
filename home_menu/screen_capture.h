// One of the console's screens, from the texture a module publishes (home.top_screen, home.bottom_screen), at the
// console's size: `width` x 240 RGBA, the middle of a larger, wider or taller one. For both hosts (Windows, Android).
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <vector>

namespace home {
inline bool capture_texture(SDL_Renderer *renderer, SDL_Texture *screen, std::vector<uint8_t> &out, int width) {
    if (!screen || screen->w <= 0 || screen->h <= 0) return false;
    out.resize(size_t(width) * 240 * 4);
    SDL_Texture *target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, width,
                                            240);
    if (!target) return false;
    SDL_FRect from{0, 0, float(screen->w), float(screen->h)};
    if (screen->w * 240 > screen->h * width) from.w = float(screen->h * width / 240);
    else from.h = float(screen->w * 240 / width);
    from.x = (float(screen->w) - from.w) / 2, from.y = (float(screen->h) - from.h) / 2;
    SDL_Texture *previous = SDL_GetRenderTarget(renderer);
    SDL_Rect viewport, clip;
    // set only if it was: a viewport left at this size cuts the picture when the layout changes later
    const bool clipped = SDL_RenderClipEnabled(renderer), has_viewport = SDL_RenderViewportSet(renderer);
    SDL_GetRenderViewport(renderer, &viewport);
    SDL_GetRenderClipRect(renderer, &clip);
    SDL_SetRenderTarget(renderer, target);
    SDL_SetRenderViewport(renderer, nullptr);
    SDL_SetRenderClipRect(renderer, nullptr);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    float alpha = 1;
    SDL_BlendMode blend = SDL_BLENDMODE_NONE;
    SDL_ScaleMode scale = SDL_SCALEMODE_LINEAR;
    SDL_GetTextureAlphaModFloat(screen, &alpha);
    SDL_GetTextureBlendMode(screen, &blend);
    SDL_GetTextureScaleMode(screen, &scale);
    SDL_SetTextureAlphaModFloat(screen, 1);
    SDL_SetTextureBlendMode(screen, SDL_BLENDMODE_NONE);
    SDL_SetTextureScaleMode(screen, SDL_SCALEMODE_LINEAR);
    const SDL_FRect whole{0, 0, float(width), float(240)};
    SDL_RenderTexture(renderer, screen, &from, &whole);
    SDL_SetTextureAlphaModFloat(screen, alpha);
    SDL_SetTextureBlendMode(screen, blend);
    SDL_SetTextureScaleMode(screen, scale);
    bool done = false;
    if (SDL_Surface *shot = SDL_RenderReadPixels(renderer, nullptr)) {
        if (SDL_Surface *rgba = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_RGBA32)) {
            for (int y = 0; y < 240 && y < rgba->h; y++) {
                const uint8_t *row = static_cast<const uint8_t *>(rgba->pixels) + size_t(y) * rgba->pitch;
                for (int x = 0; x < width && x < rgba->w; x++) {
                    uint8_t *to = &out[(size_t(y) * width + x) * 4];
                    to[0] = row[x * 4], to[1] = row[x * 4 + 1], to[2] = row[x * 4 + 2], to[3] = 255;
                }
            }
            done = rgba->w >= width && rgba->h >= 240;
            SDL_DestroySurface(rgba);
        }
        SDL_DestroySurface(shot);
    }
    SDL_SetRenderTarget(renderer, previous);
    SDL_SetRenderViewport(renderer, has_viewport ? &viewport : nullptr);
    SDL_SetRenderClipRect(renderer, clipped ? &clip : nullptr);
    SDL_DestroyTexture(target);
    return done;
}
} // namespace home
