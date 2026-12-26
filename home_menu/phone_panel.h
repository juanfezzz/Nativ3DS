#pragma once
// F2: the notice over the window about the phone (phone_screen.h), written with Windows' own fonts
// (SDL's debug text has no accents). Drawn once per change, kept in a texture.
#include <SDL3/SDL.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace phone_panel {

struct Line {
    std::string text;
    int size = 20;             // at a window 720 pixels high
    uint32_t colour = 0xFFFFFF; // RGB
    bool bold = false;
};

inline SDL_Texture *draw(SDL_Renderer *renderer, const std::vector<Line> &lines, float scale) {
    static SDL_Texture *texture = nullptr;
    static std::string shown;
    std::string key = std::to_string(scale);
    for (const auto &l : lines) key += "\n" + l.text + std::to_string(l.size) + std::to_string(l.colour);
    if (texture && key == shown) return texture;
    shown = key;
    if (texture) SDL_DestroyTexture(texture), texture = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    auto wide = [](const std::string &s) {
        std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), 0);
        MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()));
        return w;
    };
    const int margin = int(26 * scale), gap = int(8 * scale);
    std::vector<HFONT> fonts;
    std::vector<SIZE> sizes;
    int width = 0, height = margin;
    for (const auto &l : lines) {
        fonts.push_back(CreateFontW(-int(float(l.size) * scale), 0, 0, 0, l.bold ? FW_SEMIBOLD : FW_NORMAL, 0, 0, 0,
                                    DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI"));
        SelectObject(dc, fonts.back());
        const std::wstring w = wide(l.text);
        SIZE s{};
        GetTextExtentPoint32W(dc, w.empty() ? L" " : w.c_str(), std::max(1, int(w.size())), &s);
        sizes.push_back(s);
        width = std::max(width, int(s.cx)), height += s.cy + gap;
    }
    width += 2 * margin, height += margin - gap;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void *bits = nullptr;
    if (HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
        const HGDIOBJ before = SelectObject(dc, bitmap);
        SetBkMode(dc, TRANSPARENT);
        // white text first: how much of each pixel it covers; then its colour over the panel's
        std::vector<uint32_t> out(size_t(width) * height, 0xF0201812u); // RGBA in memory: 12 18 20 F0
        int y = margin;
        for (size_t i = 0; i < lines.size(); i++) {
            std::fill_n(static_cast<uint32_t *>(bits), size_t(width) * height, 0u);
            SelectObject(dc, fonts[i]);
            SetTextColor(dc, RGB(255, 255, 255));
            const std::wstring w = wide(lines[i].text);
            TextOutW(dc, (width - sizes[i].cx) / 2, y, w.c_str(), int(w.size()));
            GdiFlush();
            for (size_t p = size_t(y) * width, end = std::min(out.size(), size_t(y + sizes[i].cy) * width); p < end; p++) {
                const uint32_t a = static_cast<uint32_t *>(bits)[p] & 255;
                if (!a) continue;
                uint8_t *to = reinterpret_cast<uint8_t *>(&out[p]);
                for (int k = 0; k < 3; k++) to[k] = uint8_t((((lines[i].colour >> (16 - 8 * k)) & 255) * a + to[k] * (255 - a)) / 255);
                to[3] = uint8_t(std::max<uint32_t>(to[3], a));
            }
            y += sizes[i].cy + gap;
        }
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
        if (texture) SDL_UpdateTexture(texture, nullptr, out.data(), width * 4), SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        SelectObject(dc, before);
        DeleteObject(bitmap);
    }
    for (HFONT f : fonts) DeleteObject(f);
    DeleteDC(dc);
    return texture;
}

} // namespace phone_panel
