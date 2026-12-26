"""A taller upper screen, only for the Android app held upright (home_menu/android; the property "home.tall_screen", or
HOME_TALL for tests; 0, as on the PC, changes nothing): the menu's 240x400 targets get `tall` more columns at each
side (the console draws the screen lying on its side, so a column is a line of the picture). The viewport grows with
them, the menu's own background is drawn bigger, the status bar and the tabs go to the new edges, and the rest
keeps its size and place: nothing is stretched. The last edit of prepare_runtime.py."""


def tall_screen(edit):
    edit("video/gpu/gpu.cpp",
         ("    int scale, margin;\n    uint32_t tw, th; // texture size",
          "    int scale, margin;\n    int tall = 0; // columns more at each side (tall_screen.py)\n    uint32_t tw, th; // texture size"),
         ("Surface *get_surface(uint32_t addr, uint32_t w, uint32_t h, uint32_t format, bool depth) {\n",
          """float tall_grown = 0; // of the draw in course: the console's part of the taller view; 0: not one
int tall_columns() {
    static const int asked = [] {
        const char *e = std::getenv("HOME_TALL");
        return std::clamp(e ? std::atoi(e) : int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.tall_screen", 0)), 0, 400) & ~7;
    }();
    return asked;
}

Surface *get_surface(uint32_t addr, uint32_t w, uint32_t h, uint32_t format, bool depth) {
"""),
         ("    s->tw = w * uint32_t(scale), s->th =",
          "    if (w == 240 && h == 400) s->tall = tall_columns();\n    s->tw = (w + 2 * uint32_t(s->tall)) * uint32_t(scale), s->th ="),
         ("    blit.source.y = uint32_t(s->margin * s->scale);\n    blit.source.w = s->tw, blit.source.h",
          "    blit.source.y = uint32_t(s->margin * s->scale), blit.source.x = uint32_t(s->tall * s->scale);\n    blit.source.w = w * uint32_t(s->scale), blit.source.h"),
         ("        blit.destination.x = 0, blit.destination.y = uint32_t(s->margin * s->scale);\n        blit.destination.w = s->tw,",
          "        blit.destination.x = uint32_t(s->tall * s->scale), blit.destination.y = uint32_t(s->margin * s->scale);\n        blit.destination.w = s->width * uint32_t(s->scale),"),
         ("    blit.source.y = (uint32_t(src->margin) + row) * uint32_t(src->scale);\n",
          "    blit.source.y = (uint32_t(src->margin) + row) * uint32_t(src->scale), blit.source.x = uint32_t(src->tall * src->scale);\n"),
         ("    if (!fit_viewport(d)) return; // nothing of it is on the target\n",
          """    const float tall = float(d.color->tall);
    // a view of all the upper screen grows (the lower one, 320 lines, may be drawn in the same buffer)
    const bool whole = tall > 0 && vx <= 0 && vx + 2 * hw >= float(w) && 2 * hh >= 400;
    tall_grown = whole ? 2 * hw / (2 * hw + 2 * tall) : 0;
    const float grown = whole ? tall_grown : 1;
    if (whole) {
        d.viewport.w += 2 * tall * float(s);
        if (sx0 <= 0 && sx1 >= int(w) - 1) d.scissor.w += 2 * int(tall) * s;
        else d.scissor.x += int(tall) * s;
    } else if (tall > 0) {
        d.viewport.x += tall * float(s), d.scissor.x += int(tall) * s;
    }
    if (!fit_viewport(d)) return; // nothing of it is on the target
    if (whole) {
        if (!cur_refit) refit_ax = 1, refit_bx = 0, refit_ay = 1, refit_by = 0;
        refit_ax *= grown, cur_refit = true;
    }
"""),
         ("void end_draw() {\n    if (cur_skip) return;\n    cur.count = uint32_t(vertices.size()) - cur.first;\n",
          """// The console's upper screen in the taller one: x is a line of the picture (-1 the lowest)
void place_tall() {
    const float g = tall_grown;
    GpuVertex *const v = &vertices[cur.first];
    float lo[4] = {1e9f, 1e9f, 1e9f, 1e9f}, hi[4] = {-1e9f, -1e9f, -1e9f, -1e9f};
    for (uint32_t i = 0; i < cur.count; i++)
        for (int c = 0; c < 4; c++) {
            const float *p = v[i].pos, q = c == 3 ? p[3] : c == 0 ? p[0] / (g * p[3]) : p[c] / p[3];
            lo[c] = std::min(lo[c], q), hi[c] = std::max(hi[c], q);
        }
    static uint64_t menu_seen = 0; // when the menu's own background was last drawn: its bars belong at the edges
    const bool flat = hi[3] - lo[3] < 1e-3f, wide = lo[1] <= -0.99f && hi[1] >= 0.99f;
    if (wide && lo[0] <= -0.99f && hi[0] >= 0.99f && !flat) {
        // the curved background: bigger, both ways the same, until its edges are out of sight
        float up = 0, down = 0;
        for (uint32_t i = 0; i < cur.count; i++)
            if (std::fabs(v[i].pos[1]) < 0.3f * v[i].pos[3]) {
                const float x = v[i].pos[0] / (g * v[i].pos[3]);
                up = std::max(up, x), down = std::max(down, -x);
            }
        const float reach = std::min(up, down), zoom = reach > 0.5f ? std::max(1.0f, 1.02f / (g * reach)) : 1.0f / g;
        for (uint32_t i = 0; i < cur.count; i++) v[i].pos[0] *= zoom, v[i].pos[1] *= zoom;
        menu_seen = use_clock;
    } else if (wide && flat && lo[0] <= -0.99f && hi[0] >= 0.99f) {
        // over all the screen (a fade, a picture): it goes on past the edges, its texture with it
        if (cur.count == 6 && hi[1] >= 1.01f) menu_seen = use_clock; // the flat background of the themes and the layouts
        if (cur.count == 6) {
            const GpuVertex *a = nullptr, *b = nullptr; // one at each end of a side
            for (int i = 0; i < 6; i++)
                for (int j = 0; j < 6; j++)
                    if (v[i].pos[0] - v[j].pos[0] > g * v[i].pos[3] && std::fabs(v[i].pos[1] - v[j].pos[1]) < 1e-3f) a = &v[i], b = &v[j];
            if (a) {
                float du[4], dv[2];
                for (int c = 0; c < 4; c++) du[c] = a->tc01[c] - b->tc01[c];
                for (int c = 0; c < 2; c++) dv[c] = a->tc2w[c] - b->tc2w[c];
                const float middle = (a->pos[0] + b->pos[0]) / 2, more = (1 / g - 1) / 2;
                for (int i = 0; i < 6; i++) {
                    const float side = v[i].pos[0] > middle ? more : -more;
                    for (int c = 0; c < 4; c++) v[i].tc01[c] += side * du[c];
                    for (int c = 0; c < 2; c++) v[i].tc2w[c] += side * dv[c];
                }
            }
        }
        for (uint32_t i = 0; i < cur.count; i++) v[i].pos[0] /= g;
    } else if (flat && use_clock - menu_seen <= 1) {
        float shift = 0;
        const float hole = float(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.tall_hole", 0)) * 0.4f;
        const float under = 1 - g - 2 * hole * g / 240;
        if (wide && lo[0] >= 0.7f && hi[0] >= 0.99f) { // the strip behind the status bar: from the edge to below the bar
            const float middle = (lo[0] + hi[0]) / 2;
            for (uint32_t i = 0; i < cur.count; i++)
                v[i].pos[0] += (v[i].pos[0] > middle * g * v[i].pos[3] ? 1 - g : under) * v[i].pos[3];
        } else if (lo[0] >= 0.8f) { // the status bar: at the top, under the phone's camera
            shift = under;
        } else if (hi[0] <= -0.6f && lo[0] <= -0.78f) shift = g - 1; // the tabs at the foot
        if (shift != 0)
            for (uint32_t i = 0; i < cur.count; i++) v[i].pos[0] += shift * v[i].pos[3];
    }
}

void end_draw() {
    if (cur_skip) return;
    cur.count = uint32_t(vertices.size()) - cur.first;
    if (cur.count && tall_grown > 0) place_tall();
"""),
         ("    // the LCDs take linear RGB output; other transfers",
          """    if (src && src->tall && !cols && rows && out_h < 400) cols = 240; // the lower screen: only the console's part
    if (src && src->tall && cols) first_col += uint32_t(src->tall);
    // the LCDs take linear RGB output; other transfers"""))
    # a finger's quick tap: kept for eight of the menu's pictures, where the finger was last: it doesn't notice a
    # shorter one, and a slow menu lost most of them
    edit("frontend/sdl.cpp",
         ("        if (const auto touch = uint64_t(SDL_GetNumberProperty(SDL_GetGlobalProperties(), \"home.phone_touch\", 0)); touch >> 32) {\n",
          """        if (home::SplitView::tall()) {
            static uint64_t until = 0;
            static uint16_t at_x = 0, at_y = 0;
            const uint64_t reads = frontend::touch_frames;
            float tx, ty;
            if (tapped && view.touch_at(tap_x, tap_y, tx, ty)) until = reads + 8, at_x = uint16_t(tx), at_y = uint16_t(ty);
            tapped = false;
            if (in.touching) at_x = in.touch_x, at_y = in.touch_y;
            else if (reads < until) in.touching = true, in.touch_x = at_x, in.touch_y = at_y;
        }
        if (const auto touch = uint64_t(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.phone_touch", 0)); touch >> 32) {
"""),
         ("            fresh |= e.type < SDL_EVENT_MOUSE_MOTION ||",
          """            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT)
                tapped = true, SDL_RenderCoordinatesFromWindow(renderer, e.button.x, e.button.y, &tap_x, &tap_y);
            fresh |= e.type < SDL_EVENT_MOUSE_MOTION ||"""),
         ("    home::SplitView view;\n", "    home::SplitView view;\n    bool tapped = false; // since the last turn (tall_screen.py)\n    float tap_x = 0, tap_y = 0;\n"))
