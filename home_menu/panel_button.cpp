// The button of the port's own settings in the HOME Menu's settings panel (menu_hooks.py), the first one. It
// is one of the menu's: the one for Nintendo 3DS Image Share, which closed in 2018, moved up in the panel's
// layout, with another text and a gear for its picture. It opens Settings at the port's page
// (settings_port.cpp).
#include "log.h"
#include "native_build.h"

#include "recomp.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

extern "C" {
void f_0022a4a0(Ctx *);
void f_001ee3d8(Ctx *);
void f_001d5984(Ctx *);
void f_001d5fd0(Ctx *);
void home_panel_begin(Ctx *);
int home_panel_button(Ctx *);
int home_panel_press(Ctx *);
void home_open_settings(Ctx *);
}

namespace {

constexpr uint32_t IMAGE_SHARE = 4;   // the panel's button
constexpr uint32_t CLOSE = 0x114;     // its way out, in the panel
bool open_settings = false;
constexpr float ROOM = 62;            // it and the space under it
constexpr uint32_t MESSAGES = 0x003095b8, PANES[] = {0x001ee75c, 0x001ee768}; // the buttons' messages; "T_Btn_00", "T_Btn_01"

// a file of the panel's archive, in the menu's memory (0: there is none)
uint32_t resource(Ctx *ctx, uint32_t accessor, const char *name) {
    const Ctx before = *ctx;
    ctx->r[13] = (ctx->r[13] - 0x80) & ~7u;
    const uint32_t text = ctx->r[13] + 0x20;
    for (uint32_t i = 0; i <= std::strlen(name); i++) wr8(text + i, uint8_t(name[i]));
    ctx->r[0] = accessor, ctx->r[1] = 0, ctx->r[2] = text, ctx->r[3] = 0;
    recomp_call_indirect(ctx, rd32(rd32(accessor) + 8));
    const uint32_t found = ctx->r[0];
    *ctx = before;
    return found;
}

float rdf(uint32_t a) { const uint32_t v = rd32(a); float f; std::memcpy(&f, &v, 4); return f; }
void wrf(uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); wr32(a, v); }

std::string name_at(uint32_t a) {
    std::string s;
    for (uint32_t i = 0; i < 16 && rd8(a + i); i++) s += char(rd8(a + i));
    return s;
}

// the button's section of the layout goes before the first button's, and those between them, lower
void move_up(uint32_t layout) {
    if (rd32(layout) != 0x54594c43) return; // CLYT
    uint32_t at = layout + rd16(layout + 6), first = 0, mine = 0, length = 0;
    for (uint32_t n = rd16(layout + 0x10); n--; at += rd32(at + 4)) {
        if (rd32(at) != 0x316e6170) continue; // pan1
        const std::string name = name_at(at + 12);
        if (!first && name.rfind("N_Btn", 0) == 0) first = at;
        if (name == "N_BtnImgShr_00") mine = at, length = rd32(at + 4) + rd32(at + rd32(at + 4) + 4); // with its user data
    }
    if (!mine || !first || mine <= first) return; // it is there already
    constexpr uint32_t Y = 0x28;
    const float top = rdf(first + Y) + 38 - 24; // the first one is 76 high, and this one 48
    for (at = first; at < mine; at += rd32(at + 4)) {
        const std::string name = rd32(at) == 0x316e6170 ? name_at(at + 12) : "";
        if (name.rfind("N_Btn", 0) == 0 || name.rfind("N_Line", 0) == 0) wrf(at + Y, rdf(at + Y) - ROOM);
    }
    wrf(mine + Y, top);
    std::vector<uint8_t> all(mine + length - first);
    for (uint32_t i = 0; i < all.size(); i++) all[i] = rd8(first + i);
    std::rotate(all.begin(), all.end() - length, all.end());
    for (uint32_t i = 0; i < all.size(); i++) wr8(first + i, all[i]);
}

// a gear in the manner of the panel's pictures: a white edge, and inside the button's own colour. LA4, 8x8 tiles
void draw_gear(uint32_t texture) {
    constexpr int SIZE = 24, HIGH = 32;
    const auto inside = [](float x, float y, float grow) {
        const float r = std::hypot(x, y), a = std::atan2(y, x);
        const float tooth = std::cos(a * 8) > -0.1f ? 9.2f : 6.8f;
        return r < tooth + grow && r > 3.4f - grow;
    };
    for (int y = 0; y < SIZE; y++)
        for (int x = 0; x < SIZE; x++) {
            int edge = 0, fill = 0;
            for (int i = 0; i < 16; i++) {
                const float px = float(x) + (float(i % 4) + 0.5f) / 4 - 12, py = float(y) + (float(i / 4) + 0.5f) / 4 - 12;
                edge += inside(px, py, 1.7f), fill += inside(px, py, 0);
            }
            const uint32_t light = edge ? 15 - std::min(15, fill * 15 / edge) : 15, alpha = uint32_t(edge * 15 / 16);
            uint32_t in = 0;
            for (int b = 0; b < 3; b++) in |= uint32_t(x >> b & 1) << (2 * b) | uint32_t(y >> b & 1) << (2 * b + 1);
            wr8(texture + uint32_t(y / 8 * (HIGH / 8) + x / 8) * 64 + in, uint8_t(light << 4 | alpha));
        }
}

bool spanish() {
    std::ifstream f(native_build::dist() / "userdata" / "settings.ini");
    for (std::string line; std::getline(f, line);)
        if (line.rfind("language=", 0) == 0) return std::atoi(line.c_str() + 9) == 5;
    return true;
}

} // namespace

// the panel is about to be built: (the panel, ...)
void home_panel_begin(Ctx *ctx) {
    const uint32_t accessor = rd32(ctx->r[0] + 0xc);
    if (!accessor) return;
    static const char *const layouts[] = {"PtDlgCnt_KTR.bclyt", "PtDlgCnt_CTR.bclyt", "PtDlgCnt_FTR.bclyt", "PtDlgCnt_JAN.bclyt"};
    for (const char *name : layouts)
        if (const uint32_t layout = resource(ctx, accessor, name)) move_up(layout);
    if (const uint32_t picture = resource(ctx, accessor, "IllustImageShare_01.bclim")) draw_gear(picture);
}

// a button of the panel: (the panel, the content, its number, ...). Afterwards, this one's text
int home_panel_button(Ctx *ctx) {
    static bool inside = false;
    if (inside) return 0;
    const uint32_t panel = ctx->r[0], number = ctx->r[2];
    inside = true;
    f_001ee3d8(ctx);
    inside = false;
    const uint32_t layout = number == IMAGE_SHARE ? rd32(panel + 0x84 + 4 * number) : 0;
    if (!layout) return 1;
    const Ctx before = *ctx;
    const uint32_t sp = (ctx->r[13] - 0x100) & ~7u;
    const std::string text = spanish() ? "Opciones del port" : "Port settings";
    for (const uint32_t pane : PANES) {
        for (uint32_t i = 0; i < 0x20; i += 4) wr32(sp + i, 0);
        for (uint32_t i = 0; i <= text.size(); i++) wr16(sp + 0x20 + 2 * i, uint8_t(text.c_str()[i]));
        ctx->r[13] = sp;
        ctx->r[0] = layout, ctx->r[1] = rd32(MESSAGES + 4 * number), ctx->r[2] = pane, ctx->r[3] = sp + 0x20;
        f_0022a4a0(ctx);
    }
    *ctx = before;
    return 1;
}

// a button is pressed: (the panel, the button, 1: with the A button). This one closes the panel, as the panel's
// own way out does, and the grid opens Settings (home_open_settings)
int home_panel_press(Ctx *ctx) {
    const uint32_t panel = ctx->r[0], button = ctx->r[1];
    if (!button || button != rd32(panel + 0x118 + 4 * IMAGE_SHARE)) return 0;
    LOG("home: the port's settings");
    open_settings = true;
    ctx->r[1] = rd32(panel + CLOSE);
    return 0;
}

// every frame of the grid with nothing over it (home_dialog_over): Settings is chosen, and opened as when the
// player does it: (the menu's scene, ...)
void home_open_settings(Ctx *ctx) {
    if (!open_settings) return;
    open_settings = false;
    constexpr uint32_t LISTS = 0x3aac, POSITIONS = 0x44508, COUNT = 0x1810, OPEN_NOW = 0x3a8a;
    const uint32_t scene = ctx->r[0];
    const Ctx before = *ctx;
    ctx->r[2] = 0x00021000, ctx->r[3] = 0x00040010; // whatever its region
    f_001d5984(ctx);
    const auto title = int16_t(ctx->r[0]);
    *ctx = before;
    const uint32_t positions = rd32(rd32(scene + LISTS) + POSITIONS), count = rd32(scene + COUNT);
    for (uint32_t i = 0; title >= 0 && positions && i < count && i < 360; i++) {
        if (int16_t(rd16(positions + 2 * i)) != title) continue;
        ctx->r[0] = scene, ctx->r[1] = i;
        f_001d5fd0(ctx);
        *ctx = before;
        wr8(scene + OPEN_NOW, 1);
        SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.port_page", Sint64(SDL_GetTicks()));
        return;
    }
    LOG("home: Settings isn't in the grid (title %d)", title);
}
