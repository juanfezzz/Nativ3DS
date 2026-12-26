#pragma once
// While a game opens from the launcher: a thin light that goes from side to side at the foot of the picture. The launcher and
// the console draw it alike, by the same clock, so that nothing jumps when one window takes the other's place.
#include <SDL3/SDL.h>
#include <windows.h>

#include <algorithm>
#include <cmath>

namespace launch_splash {

constexpr const wchar_t *SHOWN = L"Local\\Nativ3DS-shown"; // set by the console once its window has the picture

// w, h: the window, in pixels
inline void light(SDL_Renderer *r, float w, float h, float strength) {
    const float unit = std::max(1.f, std::round(h / 720)), whole = 150 * unit, high = 3 * unit, x = std::round((w - whole) / 2), y = std::round(h * 0.86f);
    const float t = float(GetTickCount64() % 1700) / 1700, at = (0.5f - 0.5f * std::cos(t * 6.2832f)) * (whole + 40 * unit) - 20 * unit;
    SDL_BlendMode before;
    SDL_GetRenderDrawBlendMode(r, &before);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    for (float i = 0; i < whole; i += unit) {
        const float far_ = std::fabs(i - at) / (34 * unit), a = 0.13f + 0.75f * std::max(0.f, 1 - far_ * far_), end = std::min({1.f, (i + unit) / (6 * unit), (whole - i) / (6 * unit)});
        SDL_SetRenderDrawColorFloat(r, 1, 1, 1, a * end * strength);
        const SDL_FRect f{x + i, y, unit, high};
        SDL_RenderFillRect(r, &f);
    }
    SDL_SetRenderDrawBlendMode(r, before);
}
// a new window appears at once, without Windows' own animation
inline void no_animation(SDL_Window *w) {
    const HWND h = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    static const auto set = reinterpret_cast<HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD)>(reinterpret_cast<void *>(GetProcAddress(LoadLibraryW(L"dwmapi.dll"), "DwmSetWindowAttribute")));
    const BOOL off = TRUE;
    if (h && set) set(h, 3, &off, sizeof off); // DWMWA_TRANSITIONS_FORCEDISABLED
}

} // namespace launch_splash
