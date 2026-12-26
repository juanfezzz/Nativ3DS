#pragma once
// The launcher's letters: Windows' own (Segoe UI), drawn by DirectWrite at the size they are seen, each line kept as a picture.
#include <SDL3/SDL.h>
#include <d2d1.h>
#include <dwrite_3.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace type {
inline SDL_Renderer *R;
inline float scale = 1; // screen pixels to one of the page's
inline uint64_t frame = 0;
inline ID2D1Factory *d2d = nullptr;
inline IDWriteFactory *write = nullptr;
inline IWICImagingFactory *wic = nullptr;
inline std::wstring large = L"Segoe UI", small = L"Segoe UI", signs = L"Segoe MDL2 Assets", edges;
inline std::map<std::pair<int, bool>, IDWriteTextFormat *> formats;
using Key = std::tuple<std::string, int, bool>;
struct Line { SDL_Texture *t = nullptr; float w = 0, h = 0; uint64_t used = 0; };
inline std::map<Key, Line> lines;
inline std::map<Key, float> widths;

// one of the small pictures: they are written with Windows' own numbers (E700 on) and drawn with Phosphor's
inline bool sign_in(const std::string &s) { return s.size() == 3 && ((uint8_t(s[0]) == 0xEE && uint8_t(s[1]) >= 0x9C) || (uint8_t(s[0]) == 0xEF && uint8_t(s[1]) < 0xA4)); }
inline wchar_t phosphor(wchar_t c) {
    static const std::map<wchar_t, wchar_t> to{{0xE70D, 0xE136}, {0xE70E, 0xE13C}, {0xE70F, 0xE3B4}, {0xE712, 0xE1FE}, {0xE713, 0xE272}, {0xE718, 0xE3E2}, {0xE71B, 0xE2E6}, {0xE721, 0xE30C}, {0xE722, 0xE10E}, {0xE72B, 0xE058}, {0xE73E, 0xE182}, {0xE74E, 0xE248}, {0xE767, 0xE44A}, {0xE76C, 0xE13A}, {0xE77A, 0xE3E4}, {0xE7F4, 0xE32E}, {0xE7FC, 0xE26E}, {0xE80F, 0xE2C2}, {0xE81C, 0xE1A0}, {0xE840, 0xE3E2}, {0xE8B7, 0xE256}, {0xE8B9, 0xE836}, {0xE8CB, 0xE098}, {0xE8EA, 0xE1E0}, {0xE8EC, 0xE478}, {0xE90F, 0xE5D4}, {0xE946, 0xE2CE}, {0xECA5, 0xE464}, {0xF5B0, 0xE3D0}, {0xF01B, 0xE138}, {0xF01C, 0xE4C2}, {0xF01D, 0xE33C}, {0xF01E, 0xE1CA}, {0xF01F, 0xE094}, {0xF020, 0xE0E6}, {0xF021, 0xE61A}, {0xF022, 0xE4D6}, {0xF000, 0xE6D6}, {0xF001, 0xE83C}, {0xF002, 0xE392}, {0xF003, 0xE6A2}, {0xF004, 0xE6B6}, {0xF005, 0xE1DA}, {0xF006, 0xEDF2}, {0xF007, 0xE19A}, {0xF008, 0xE1D6}, {0xF009, 0xE4D8}, {0xF00A, 0xE0A2}, {0xF00C, 0xE434}, {0xF00D, 0xE6C8}, {0xF00E, 0xE2CA}, {0xF010, 0xE2D6}, {0xF011, 0xE628}, {0xF012, 0xE340}, {0xF013, 0xE08A}, {0xF014, 0xE2D8}, {0xF015, 0xE5DE}, {0xF016, 0xE4A6}, {0xF017, 0xE2A0}, {0xF018, 0xE3D4}, {0xF019, 0xE68E}, {0xF01A, 0xE2C8}, {0xF023, 0xE0E2}, {0xF024, 0xE67E}, {0xF025, 0xE4FC}};
    const auto i = to.find(c);
    return i == to.end() ? L'?' : i->second;
}
inline bool stroke(const std::string &s) { // the ones that are lines: filled, they would come inside a square
    for (const char *c : {"\uE70D", "\uE70E", "\uE712", "\uE71B", "\uE721", "\uE72B", "\uE73E", "\uE76C", "\uE8CB", "\uE81C", "\uF018", "\uF01F", "\uF01B", "\uF001", "\uF00A", "\uF013", "\uF015"}) if (s == c) return true;
    return false;
}
// Plus Jakarta Sans (SIL Open Font License) and Phosphor (MIT), in fonts/ and in the program itself: the same in every PC
inline IDWriteFontCollection *own = nullptr;
inline void take_letters() {
    IDWriteFactory5 *f = nullptr;
    IDWriteInMemoryFontFileLoader *memory = nullptr;
    IDWriteFontSetBuilder1 *all = nullptr;
    IDWriteFontSet *set = nullptr;
    IDWriteFontCollection1 *made = nullptr;
    if (FAILED(write->QueryInterface(__uuidof(IDWriteFactory5), reinterpret_cast<void **>(&f))) || FAILED(f->CreateInMemoryFontFileLoader(&memory)) ||
        FAILED(f->RegisterFontFileLoader(memory)) || FAILED(f->CreateFontSetBuilder(&all))) return;
    for (const wchar_t *name : {L"LETTERS", L"BOLD", L"LARGE", L"SIGNS", L"STROKES"}) {
        const HRSRC r = FindResourceW(nullptr, name, MAKEINTRESOURCEW(10));
        IDWriteFontFile *file = nullptr;
        if (!r || FAILED(memory->CreateInMemoryFontFileReference(f, LockResource(LoadResource(nullptr, r)), SizeofResource(nullptr, r), nullptr, &file)) || FAILED(all->AddFontFile(file))) return;
    }
    if (SUCCEEDED(all->CreateFontSet(&set)) && SUCCEEDED(f->CreateFontCollectionFromFontSet(set, &made))) own = made, large = small = L"Plus Jakarta Sans", signs = L"Phosphor-Fill";
    for (UINT32 i = 0; own && i < own->GetFontFamilyCount(); i++) { // Windows takes "Bold" out of the name of the other one
        IDWriteFontFamily *f_ = nullptr;
        IDWriteLocalizedStrings *n = nullptr;
        wchar_t name[64] = {};
        if (SUCCEEDED(own->GetFontFamily(i, &f_)) && SUCCEEDED(f_->GetFamilyNames(&n))) n->GetString(0, name, 64);
        if (!std::wcsncmp(name, L"Phosphor", 8) && signs != name) edges = name;
        if (n) n->Release();
        if (f_) f_->Release();
    }
}

inline bool start() {
    if (write) return true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void **>(&d2d))) ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&write)))) return false;
    IDWriteFontCollection *all = nullptr;
    if (SUCCEEDED(write->GetSystemFontCollection(&all))) { // Windows 11 has a newer cut of it
        UINT32 at;
        BOOL there = FALSE;
        if (SUCCEEDED(all->FindFamilyName(L"Segoe UI Variable Display", &at, &there)) && there) large = L"Segoe UI Variable Display", small = L"Segoe UI Variable Text";
        if (SUCCEEDED(all->FindFamilyName(L"Segoe Fluent Icons", &at, &there)) && there) signs = L"Segoe Fluent Icons";
        all->Release();
    }
    take_letters();
    return true;
}
inline IDWriteTextLayout *layout(const std::string &s, int px, bool bold) {
    if (!start()) return nullptr;
    const bool sign = sign_in(s), lines_ = sign && own && (bold || stroke(s));
    IDWriteTextFormat *&f = formats[{sign ? -px : px, sign ? lines_ : bold}];
    if (!f) {
        if (FAILED(write->CreateTextFormat((lines_ ? edges : sign ? signs : px >= 24 ? large : small).c_str(), own, lines_ ? DWRITE_FONT_WEIGHT_BOLD : sign ? DWRITE_FONT_WEIGHT_NORMAL : bold ? px >= 24 * scale ? DWRITE_FONT_WEIGHT_EXTRA_BOLD : DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, float(px), L"", &f))) return nullptr;
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, float(px) * 1.4f, float(px) * 1.1f);
    }
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()));
    if (sign && own) w.assign(1, phosphor(w[0]));
    IDWriteTextLayout *l = nullptr;
    return SUCCEEDED(write->CreateTextLayout(w.c_str(), UINT32(w.size()), f, 1e5f, 1e4f, &l)) ? l : nullptr;
}
inline int pixels(float size) { return std::max(6, int(std::lround(size * scale))); }
inline float width(const std::string &s, float size, bool bold) {
    if (widths.size() > 6000) widths.clear();
    const auto [at, fresh] = widths.try_emplace(Key{s, pixels(size), bold}, 0.f);
    if (fresh)
        if (IDWriteTextLayout *l = layout(s, pixels(size), bold)) {
            DWRITE_TEXT_METRICS m{};
            l->GetMetrics(&m), at->second = m.widthIncludingTrailingWhitespace, l->Release();
        }
    return at->second / scale;
}
inline const Line &line(const std::string &s, float size, bool bold) {
    const int px = pixels(size);
    const auto [at, fresh] = lines.try_emplace(Key{s, px, bold});
    Line &o = at->second;
    o.used = frame;
    if (!fresh) return o;
    IDWriteTextLayout *l = layout(s, px, bold);
    if (!l) return o;
    const UINT w = UINT(std::ceil(width(s, size, bold) * scale)) + 6, h = UINT(std::ceil(float(px) * 1.4f)) + 4;
    IWICBitmap *b = nullptr;
    ID2D1RenderTarget *t = nullptr;
    ID2D1SolidColorBrush *white = nullptr;
    const D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (w < 8000 && SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &b)) && SUCCEEDED(d2d->CreateWicBitmapRenderTarget(b, p, &t)) &&
        SUCCEEDED(t->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &white))) {
        t->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        t->BeginDraw(), t->Clear(D2D1::ColorF(0, 0, 0, 0)), t->DrawTextLayout(D2D1::Point2F(3, 2), l, white), t->EndDraw();
        std::vector<uint8_t> v(size_t(w) * h * 4);
        if (SUCCEEDED(b->CopyPixels(nullptr, w * 4, UINT(v.size()), v.data()))) {
            for (size_t i = 0; i < v.size(); i += 4) v[i] = v[i + 1] = v[i + 2] = 255; // only how much of each: the colour comes when it is drawn
            o.t = SDL_CreateTexture(R, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_STATIC, int(w), int(h));
            SDL_UpdateTexture(o.t, nullptr, v.data(), int(w * 4)), SDL_SetTextureBlendMode(o.t, SDL_BLENDMODE_BLEND);
            o.w = float(w), o.h = float(h);
        }
    }
    for (IUnknown *u : {static_cast<IUnknown *>(white), static_cast<IUnknown *>(t), static_cast<IUnknown *>(b), static_cast<IUnknown *>(l)}) if (u) u->Release();
    return o;
}
inline void next_frame() {
    frame++;
    if (lines.size() < 500) return;
    for (auto i = lines.begin(); i != lines.end();) if (i->second.used + 60 < frame) SDL_DestroyTexture(i->second.t), i = lines.erase(i); else ++i;
}
inline void forget() {
    for (auto &[k, l] : lines) SDL_DestroyTexture(l.t);
    lines.clear(), widths.clear();
}
} // namespace type
