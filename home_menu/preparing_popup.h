#pragma once
// The notice while a program is made native (native_build.h), over the picture of what was there: the HOME
// Menu's own dialog, with its progress bar and its button, which goes back to the HOME Menu
// while the work goes on by itself. Only where the menu isn't there to show it (title_dialog.cpp does, inside
// it): an applet that isn't ready yet, a title that another one starts, a .3dsx. Its pictures and letters are
// the user's (preparing-dialog/, which installer/looks.py makes from their HOME Menu).
#include "console_looks.h"
#include "native_build.h"
#include "preparing_time.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>

namespace preparing {

class Popup {
public:
    void show(uint64_t id, int language, bool first_time) {
        spanish_ = language == 5, first_time_ = first_time;
        how_far_.start(id), shown_at_ = SDL_GetTicks(), ready_at_ = failed_at_ = leaving_at_ = 0;
        percent_ = 0, bar_ = 0, pressed_ = false;
        forget();
    }
    void fail(std::string why = "") {
        if (!failed_at_) failed_at_ = SDL_GetTicks(), why_ = std::move(why);
    }
    // the program is there: the full bar is seen for a moment; true once it may start
    bool ready() {
        if (!ready_at_) ready_at_ = SDL_GetTicks();
        if (SDL_GetTicks() - ready_at_ >= 700) leave();
        return gone();
    }
    void leave() { if (!leaving_at_) leaving_at_ = SDL_GetTicks(); } // it fades out, and what was behind lights up
    bool done() const { return ready_at_ != 0; }
    bool leaving() const { return leaving_at_ != 0; }
    bool gone() const { return leaving_at_ && SDL_GetTicks() - leaving_at_ >= OUT_MS; }
    // true: back to the HOME Menu (the button, B or A). HOME is the host's
    bool event(const SDL_Event &e, SDL_Renderer *r) {
        if (SDL_GetTicks() - shown_at_ < 600 || ready_at_ || leaving_at_) return false;
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            return !e.key.repeat && (e.key.scancode == SDL_SCANCODE_J || e.key.scancode == SDL_SCANCODE_K || e.key.scancode == SDL_SCANCODE_ESCAPE);
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: return e.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH || e.gbutton.button == SDL_GAMEPAD_BUTTON_EAST;
        case SDL_EVENT_MOUSE_MOTION: pressed_ = pressed_ && over(r, e.motion.x, e.motion.y); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: pressed_ = e.button.button == SDL_BUTTON_LEFT && over(r, e.button.x, e.button.y); break;
        case SDL_EVENT_MOUSE_BUTTON_UP: return std::exchange(pressed_, false) && over(r, e.button.x, e.button.y);
        default: break;
        }
        return false;
    }
    // the whole window: `behind` darker, and the dialog in the middle
    void draw(SDL_Renderer *r, SDL_Texture *behind) {
        namespace look = console_looks;
        const uint64_t now = SDL_GetTicks();
        float in = std::min(1.0f, float(now - shown_at_) / 220.0f);
        in = 1 - (1 - in) * (1 - in) * (1 - in);
        if (leaving_at_) in *= 1 - std::min(1.0f, float(now - leaving_at_) / OUT_MS);
        SDL_SetRenderLogicalPresentation(r, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
        SDL_SetRenderScale(r, 1, 1), SDL_SetRenderViewport(r, nullptr), SDL_SetRenderClipRect(r, nullptr);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        if (behind) {
            const uint8_t light = uint8_t(255 - 140 * in);
            SDL_SetTextureColorMod(behind, light, light, light);
            SDL_RenderTexture(r, behind, nullptr, nullptr);
            SDL_SetTextureColorMod(behind, 255, 255, 255);
        }
        advance(now);
        if (look::R != r || look::textures.empty()) {
            forget();
            look::R = r;
            const std::u8string at = (native_build::dist() / "preparing-dialog").u8string();
            look::folder = std::string(at.begin(), at.end()) + "/";
            if (!look::load()) return;
        }
        int w = 0, h = 0;
        SDL_GetCurrentRenderOutputSize(r, &w, &h);
        look::scale = scale(w, h), look::origin = {std::round((w - 320 * look::scale) / 2), std::round((h - 240 * look::scale) / 2)};
        look::zoom = 0.95f + 0.05f * in;
        const look::At middle{160, 120, in};
        const std::string back = std::string("\xEE\x80\x81 ") + say("Volver al menú HOME", "Back to the HOME Menu");
        look::draw(pressed_ ? "window.on" : "window", middle, {{"TextBox_00", back}, {"TextBox_01", back}});
        const look::Layout &l = look::layouts["progress"];
        if (!l.texts.empty()) {
            const look::Text &t = l.texts[0]; // its letters and place, over the bar
            constexpr SDL_FColor INK{50 / 255.0f, 50 / 255.0f, 50 / 255.0f, 1}; // which the menu gives them
            look::write(failed_at_ ? failure(t.sx) : text(), 160, 120 + t.y, t.w, t.h, 4, 0, t.sx, t.sy, t.ls, INK, in);
        }
        if (!failed_at_) {
            const float part = std::clamp(bar_ / 100, 0.0f, 1.0f), phase = float(now / 33 % 16) / 16; // as the console's: every two frames
            look::picture(look::named["empty"], 54, 156, 192, 16, {0, 0, 1, 1}, in);
            look::picture(look::named["bar"], 54, 156, 192 * part, 16, {0, phase, part, 1.0f / 16}, in);
            look::picture(look::named["wait"], 254, 156, 16, 16, {0, phase, 1, 1.0f / 16}, in);
        }
        look::zoom = 1;
        SDL_SetRenderTextureAddressMode(r, SDL_TEXTURE_ADDRESS_AUTO, SDL_TEXTURE_ADDRESS_AUTO);
    }
    void forget() { // its pictures belong to the renderer
        console_looks::forget();
    }

private:
    static constexpr uint64_t OUT_MS = 160;

    static float scale(int w, int h) { return std::max(1.0f, std::min(h / 240.0f, w / 320.0f) * 0.8f); }
    bool over(SDL_Renderer *r, float x, float y) const { // the button: 280x40 at the foot of the window
        int w = 0, h = 0, ow = 0, oh = 0;
        SDL_GetWindowSize(SDL_GetRenderWindow(r), &w, &h), SDL_GetCurrentRenderOutputSize(r, &ow, &oh);
        const float k = scale(ow, oh);
        const SDL_FPoint p{w ? x * ow / w : x, h ? y * oh / h : y};
        const SDL_FRect button{ow / 2.0f - 140 * k, oh / 2.0f + 60 * k, 280 * k, 40 * k};
        return SDL_PointInRectFloat(&p, &button);
    }
    void advance(uint64_t now) {
        const float dt = moved_at_ && now - moved_at_ < 500 ? (now - moved_at_) / 1000.0f : 0;
        moved_at_ = now;
        if (failed_at_) return;
        how_far_.advance(now);
        percent_ = ready_at_ ? 100 : how_far_.percent;
        bar_ += (percent_ - bar_) * std::min(1.0f, dt * (ready_at_ ? 9.0f : 2.5f));
        if (percent_ - bar_ < 0.05f) bar_ = percent_;
    }
    const char *say(const char *es, const char *en) const { return spanish_ ? es : en; }
    std::string text() const { // the same words as title_dialog.cpp
        if (ready_at_) return say("¡Listo!\nAbriendo el programa...", "Ready!\nOpening the program...");
        if (how_far_.is.waiting) return say("Esperando a que termine\nde prepararse otro programa...", "Waiting for another program\nto be prepared...");
        std::string s = first_time_ ? say("Preparando el programa...", "Preparing the program...") : say("Actualizando el programa...", "Updating the program...");
        const std::string left = how_far_.time_left(spanish_);
        if (!left.empty()) s += "\n" + std::to_string(int(bar_ + 0.5f)) + " %   " + left;
        return s;
    }
    std::string failure(float size) const { // in lines that fit
        std::istringstream words(why_.empty() ? say("No se ha podido preparar el programa. Ábrelo otra vez para volver a intentarlo.",
                                                    "The program could not be prepared. Open it again to retry.") : why_);
        std::string out, line;
        for (std::string word; words >> word;) {
            if (!line.empty() && console_looks::width(console_looks::decode(line + " " + word), size) > 260) out += line + "\n", line.clear();
            line += (line.empty() ? "" : " ") + word;
        }
        return out + line;
    }

    uint64_t shown_at_ = 0, moved_at_ = 0, ready_at_ = 0, failed_at_ = 0, leaving_at_ = 0;
    bool spanish_ = true, first_time_ = true, pressed_ = false;
    float percent_ = 0, bar_ = 0;
    Progress how_far_;
    std::string why_;
};

} // namespace preparing
