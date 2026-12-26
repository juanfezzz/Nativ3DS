#pragma once
// HOME in a DS game. A 3DS can't suspend one: it runs on the console's DS hardware, with nothing of the 3DS's
// system behind it but a small program (TWL_FIRM's TwlBg) that stops the DS, blackens both screens and asks on
// the lower one whether to close the software, losing what isn't saved, and return to the HOME Menu. OK: the
// console starts again in its HOME Menu; Cancel, B or HOME: the game goes on.
// The pictures are that program's own, from the user's TWL_FIRM (home_menu/make_ds_dialog.py: <dist>/ds-dialog),
// placed and animated as its layout says (DsDlg_A_D_02), and so are its sounds: when each one is heard is what
// that program does. Without them, a plain window with the same words, in silence.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace ds {

class HomeDialog {
public:
    enum Answer { None, Cancel, Close };
    bool open() const { return phase_ != Shut; }

    // `sound`: 16-bit stereo at 48 kHz, for the question's sounds
    void show(SDL_Renderer *r, int language, SDL_AudioStream *sound) {
        if (phase_ != Shut) return;
        sound_ = sound, rung_ = false;
        if (renderer_ != r || language_ != language) forget();
        renderer_ = r, language_ = language;
        go(Opening);
        pressed_ = -1, before_ = ~0u, touched_ = true;
        drawn_ = -1;
    }
    void cancel() { // HOME again: it leaves at once, with no button pressed
        if (phase_ == Waiting) play("return"), pressed_ = -1, go(Closing);
    }
    // the buttons held (bit 0 A, bit 1 B) and the stylus, on the 320x240 screen; the answer, once
    Answer update(uint32_t held, bool touching, float x, float y) {
        const uint32_t now = held & ~before_;
        before_ = held;
        if (phase_ == Waiting) {
            const int on = touching && y >= 180 && y < 220 && x >= 20 && x < 300 ? x >= 160 : -1;
            if (now & 1) choose(1);
            else if (now & 2) choose(0);
            else if (touching) {
                if (!touched_) started_ = on;
                const int before = pressed_;
                pressed_ = on == started_ ? on : -1;
                if (pressed_ != before) play(!touched_ ? "touch" : pressed_ < 0 ? "touch-out" : "touch-in");
            } else if (touched_ && pressed_ >= 0) choose(pressed_);
            else pressed_ = -1;
        }
        touched_ = touching;
        if (phase_ == Opening && frame() >= 10 && !rung_) rung_ = true, play("home");
        if (phase_ == Opening && frame() >= 30) go(Waiting);
        else if (phase_ == Chosen && frame() >= 6) go(Closing);
        else if (phase_ == Closing && frame() >= 20) {
            if (pressed_ == 1) return go(Gone), Close; // black until the module is unloaded
            return go(Shut), Cancel;
        }
        return None;
    }
    bool fresh() const { return frame() != drawn_ || before_phase_ != phase_ || before_pressed_ != pressed_; }

    // onto the render target, which is the lower screen, `k` pixels for each of the 3DS's
    void draw(float k) {
        drawn_ = frame(), before_phase_ = phase_, before_pressed_ = pressed_;
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
        SDL_RenderClear(renderer_);
        if (phase_ == Gone || phase_ == Shut) return;
        float black = 0, scale = 1;
        const float f = float(drawn_);
        if (phase_ == Opening) black = curve(f, 10, 30, 1, 0, -0.05f, 0), scale = curve(f, 10, 30, 0.95f, 1, 0, 0);
        if (phase_ == Closing) black = curve(f, 0, 20, 0, 1, 0.05f, 0), scale = curve(f, 0, 20, 1, pressed_ == 1 ? 1.05f : 0.95f, 0, 0);
        k_ = k, zoom_ = scale;
        const std::string words = std::to_string(language_) + "-";
        if (SDL_Texture *window = picture("window")) {
            place(window, 0, 0, 280, 200);
            for (int side = 0; side < 2; side++) {
                const int state = side != pressed_ ? 0 : phase_ == Waiting || (phase_ == Chosen && f < 5) ? 1 : 2;
                place(picture(state == 0 ? "button-idle" : state == 1 ? "button-held" : "button-chosen"), side ? 70.0f : -70.0f, -80, 140, 40, side == 1);
                if (side == 1) place(picture("line"), 0, -79, 280, 42);
            }
            for (int side = 0; side < 2; side++) {
                const bool held = side == pressed_ && (phase_ == Waiting || (phase_ == Chosen && f < 5));
                SDL_Texture *t = picture(words + (side ? "dlg_home" : "dlg_cancel"));
                place(t, side ? 68.0f : -68.0f, -81, 124, 25, false, held ? 20 : 255); // its edge, and the words
                place(t, side ? 68.0f : -68.0f, -79, 124, 25, false, held ? 255 : 20);
            }
            place(picture(words + "dlg00"), 0, 51, 264, 82, false, 20);
            place(picture(words + "dlg01"), 0, -25, 264, 62, false, 60);
        } else plain();
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColorFloat(renderer_, 0, 0, 0, std::clamp(black, 0.0f, 1.0f));
        SDL_RenderFillRect(renderer_, nullptr);
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);
    }
    void forget() {
        for (auto &[name, t] : pictures_)
            if (t) SDL_DestroyTexture(t);
        pictures_.clear();
        phase_ = Shut;
    }

private:
    enum Phase { Shut, Opening, Waiting, Chosen, Closing, Gone };
    Phase phase_ = Shut, before_phase_ = Shut;
    SDL_Renderer *renderer_ = nullptr;
    std::map<std::string, SDL_Texture *> pictures_;
    int language_ = -1, pressed_ = -1, before_pressed_ = -1, started_ = -1, drawn_ = -1; // 0 Cancel, 1 OK
    uint64_t since_ = 0;
    uint32_t before_ = 0;
    bool touched_ = false, rung_ = false;
    SDL_AudioStream *sound_ = nullptr;
    std::map<std::string, std::vector<uint8_t>> sounds_;
    float k_ = 1, zoom_ = 1;

    void go(Phase p) { phase_ = p, since_ = SDL_GetTicksNS(); }
    void choose(int which) { play(which ? "button" : "cancel"), pressed_ = which, go(Chosen); }
    void play(const char *name) { // in place of the one before, which has died away or is about to
        if (!sound_) return;
        auto it = sounds_.find(name);
        if (it == sounds_.end()) {
            it = sounds_.emplace(name, std::vector<uint8_t>{}).first;
            SDL_AudioSpec spec{};
            uint8_t *data = nullptr;
            uint32_t size = 0;
            if (SDL_LoadWAV(reinterpret_cast<const char *>(file(std::string("sound-") + name + ".wav").u8string().c_str()), &spec, &data, &size)) {
                if (spec.format == SDL_AUDIO_S16 && spec.channels == 2 && spec.freq == 48000) it->second.assign(data, data + size);
                SDL_free(data);
            }
        }
        if (it->second.empty()) return;
        SDL_ClearAudioStream(sound_);
        SDL_PutAudioStreamData(sound_, it->second.data(), int(it->second.size()));
        SDL_FlushAudioStream(sound_);
    }
    static std::filesystem::path file(const std::string &name) {
        const char *base = SDL_GetBasePath();
        return std::filesystem::u8path(base ? base : ".") / "ds-dialog" / name;
    }
    int frame() const { return phase_ == Waiting || phase_ == Gone ? 0 : int((SDL_GetTicksNS() - since_) * 60 / 1000000000); }

    // the layout's curve between two keys (Hermite: value and slope at each)
    static float curve(float f, float f0, float f1, float a, float b, float sa, float sb) {
        const float d = f1 - f0, t = std::clamp((f - f0) / d, 0.0f, 1.0f), t2 = t * t, t3 = t2 * t;
        return (2 * t3 - 3 * t2 + 1) * a + (3 * t2 - 2 * t3) * b + (t3 - 2 * t2 + t) * d * sa + (t3 - t2) * d * sb;
    }
    SDL_Texture *picture(const std::string &name) {
        if (const auto it = pictures_.find(name); it != pictures_.end()) return it->second;
        SDL_Texture *t = nullptr;
        if (SDL_Surface *s = SDL_LoadPNG(reinterpret_cast<const char *>(file(name + ".png").u8string().c_str()))) {
            if ((t = SDL_CreateTextureFromSurface(renderer_, s))) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND), SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
            SDL_DestroySurface(s);
        }
        return pictures_[name] = t;
    }
    SDL_FRect at(float x, float y, float w, float h) const { // the centre, up from the screen's
        const float z = k_ * zoom_;
        return {160 * k_ + (x - w / 2) * z, 120 * k_ - (y + h / 2) * z, w * z, h * z};
    }
    void place(SDL_Texture *t, float x, float y, float w, float h, bool mirrored = false, uint8_t grey = 255) {
        if (!t) return;
        const SDL_FRect to = at(x, y, w, h);
        SDL_SetTextureColorMod(t, grey, grey, grey);
        SDL_RenderTextureRotated(renderer_, t, nullptr, &to, 0, nullptr, mirrored ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE);
    }
    void plain() {
        const bool spanish = language_ == 5;
        auto box = [&](float x, float y, float w, float h, uint8_t grey) {
            const SDL_FRect r = at(x, y, w, h);
            SDL_SetRenderDrawColor(renderer_, grey, grey, grey, 255);
            SDL_RenderFillRect(renderer_, &r);
        };
        auto say = [&](const char *text, float y, float x = 0) {
            const float z = k_ * zoom_, w = 8.0f * float(SDL_strlen(text));
            SDL_SetRenderScale(renderer_, z, z);
            SDL_SetRenderDrawColor(renderer_, 20, 20, 20, 255);
            SDL_RenderDebugText(renderer_, 160 / zoom_ + x - w / 2, 120 / zoom_ - y - 4, text);
            SDL_SetRenderScale(renderer_, 1, 1);
        };
        box(0, 0, 280, 200, 240);
        for (int side = 0; side < 2; side++) box(side ? 70.0f : -70.0f, -80, 138, 38, side == pressed_ ? 255 : 215);
        say(spanish ? "Quieres cerrar este programa" : "Close this software and return", 50);
        say(spanish ? "y volver al menu HOME?" : "to the HOME Menu?", 38);
        say(spanish ? "(Se perderan los datos" : "(You will lose any", 0);
        say(spanish ? "no guardados.)" : "unsaved data.)", -12);
        say(spanish ? "B Cancelar" : "B Cancel", -80, -70);
        say(spanish ? "A Aceptar" : "A OK", -80, 70);
    }
};

} // namespace ds
