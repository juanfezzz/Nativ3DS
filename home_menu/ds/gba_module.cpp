// titles/GBAGame.dll: a Game Boy Advance game in the HOME Menu's window, from the Virtual Console (its NCCH,
// home_menu/agb.h). mGBA (MPL-2.0) runs it, with its own replacement of the
// GBA's BIOS. The picture is what a 3DS shows as a GBA (AGB_FIRM): on the upper screen, 240x160 enlarged to
// 360x240 (Start or Select held while it opens: at its own size), with the colours and the traces of the picture
// before that the title asks for; the lower one is black. HOME can't suspend it: the console asks whether to
// close it, over the game's darkened picture. SPDX-License-Identifier: GPL-3.0-or-later
#include "agb.h"
#include "ds_module.h"
#include "home_dialog.h"
#include "split_view.h"
#include "window.h"

extern "C" {
#include <mgba/flags.h>
#include <mgba/core/blip_buf.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/gba/core.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/savedata.h>
#include <mgba-util/vfs.h>
}

#include <atomic>
#include <cmath>
#include <mutex>

namespace ds {
namespace {
constexpr int STRIDE = 256, LINES = 256, RATE = 48000, DRAWN = 4;

std::filesystem::path save_file;
agb::Game game;
mCore *core = nullptr;
int width = 240, height = 160;
SDL_Thread *thread = nullptr;
SDL_AudioStream *audio = nullptr, *dialog_audio = nullptr;
std::atomic<bool> ending{false}, paused{false}, close_asked{false}, asking{false}, leaving{false};
std::atomic<uint32_t> keys{0}, pictures{0};
std::mutex picture_lock;
std::vector<uint32_t> drawn, picture; // the core's, and the one to show
std::vector<uint8_t> saved;           // as it is in the file
uint32_t shown = 0, let_go = 0;
bool pixel_perfect = false, redraw = true, home_pressed = false;
int64_t asked_frames = 0;
int language = 5;
SDL_Texture *raw = nullptr, *screen[2];
home::SplitView view;
home::Backdrop *backdrop = nullptr;
home::Picture *in_window = nullptr;
mRumble vibration{};
HomeDialog dialog;

void quiet(mLogger *, int category, mLogLevel level, const char *format, va_list args) {
    if (!(level & (mLOG_ERROR | mLOG_FATAL))) return;
    char text[256];
    std::vsnprintf(text, sizeof text, format, args);
    log("gba: %s: %s", mLogCategoryName(category), text);
}
mLogger logger{};

// ---- the save data: written once the game has left it alone for a moment ----

std::vector<uint8_t> save_now() {
    void *data = nullptr;
    const size_t size = core->savedataClone(core, &data);
    std::vector<uint8_t> out;
    if (data && size) out.assign(static_cast<uint8_t *>(data), static_cast<uint8_t *>(data) + size);
    std::free(data);
    return out;
}
void write_save(const std::vector<uint8_t> &data) {
    if (data.empty() || data == saved) return;
    std::error_code ec;
    std::filesystem::create_directories(save_file.parent_path(), ec);
    std::filesystem::path made = save_file;
    made += ".new";
    bool ok;
    {
        std::ofstream f(made, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
        f.flush();
        ok = bool(f);
    }
    if (ok) std::filesystem::rename(made, save_file, ec);
    if (ok && !ec) saved = data;
    log(ok && !ec ? "gba: saved (%zu bytes)" : "gba: the save data (%zu bytes) COULD NOT be written", data.size());
}

bool make_core(const std::filesystem::path &file, std::string &why) {
    game = {};
    if (!agb::read(file, game, why)) return false;
    char id[17];
    std::snprintf(id, sizeof id, "%016llx", (unsigned long long)game.title);
    save_file = data_directory() / "games" / id / "gba.sav";
    mLogSetDefaultLogger((logger.log = quiet, &logger));
    VFile *rom = VFileMemChunk(game.rom.data(), game.rom.size());
    if (!rom || !(core = mCoreFindVF(rom)) || !core->init(core)) return why = "its ROM isn't a Game Boy Advance game", core = nullptr, false;
    mCoreInitConfig(core, nullptr);
    mCoreOptions options{};
    options.skipBios = true, options.useBios = false, options.volume = 0x100, options.audioBuffers = 2048, options.sampleRate = RATE;
    mCoreConfigLoadDefaults(&core->config, &options);
    mCoreConfigMap(&core->config, &core->opts);
    core->loadConfig(core, &core->config);
    drawn.assign(STRIDE * LINES, 0);
    core->setVideoBuffer(core, reinterpret_cast<color_t *>(drawn.data()), STRIDE);
    core->setAudioBufferSize(core, 2048);
    if (!core->loadROM(core, rom)) return why = "it can't be started", false;
    saved = whole(save_file);
    core->loadSave(core, VFileMemChunk(saved.empty() ? nullptr : saved.data(), saved.size()));
    vibration.setRumble = [](mRumble *, int on) { // a cartridge's motor: told when it changes, perhaps hundreds of times a second
        static bool turning = false;
        if (on || turning) shake_for(on ? 1000 : 20);
        turning = on;
    };
    core->setPeripheral(core, mPERIPH_RUMBLE, &vibration);
    core->reset(core);
    const bool gba = core->platform(core) == mPLATFORM_GBA;
    if (gba && game.save_kind >= 0) { // the title knows it: no guessing
        const SavedataType kinds[16] = {SAVEDATA_EEPROM512, SAVEDATA_EEPROM512, SAVEDATA_EEPROM, SAVEDATA_EEPROM, SAVEDATA_FLASH512, SAVEDATA_FLASH512,
            SAVEDATA_FLASH512, SAVEDATA_FLASH512, SAVEDATA_FLASH512, SAVEDATA_FLASH512, SAVEDATA_FLASH1M, SAVEDATA_FLASH1M, SAVEDATA_FLASH1M,
            SAVEDATA_FLASH1M, SAVEDATA_SRAM, SAVEDATA_FORCE_NONE};
        GBASavedataForceType(&static_cast<GBA *>(core->board)->memory.savedata, kinds[game.save_kind]);
    }
    unsigned w = 240, h = 160;
    core->desiredVideoDimensions(core, &w, &h);
    width = int(std::min<unsigned>(w, STRIDE)), height = int(std::min<unsigned>(h, LINES));
    picture.assign(STRIDE * LINES, 0xFF000000);
    for (int side = 0; side < 2; side++) blip_set_rates(core->getAudioChannel(core, side), core->frequency(core), RATE);
    char title[32] = {};
    core->getGameTitle(core, title);
    log("gba: %s, %dx%d, save kind %d, traces %d%s", title, width, height, game.save_kind, game.ghosting, game.colours.empty() ? "" : ", its own colours");
    return true;
}

// the picture as the console's screen gets it; false if it is the one before
bool show_picture() {
    std::lock_guard lk(picture_lock);
    const uint8_t *table = game.colours.empty() ? nullptr : game.colours.data();
    const int now = game.ghosting + 1, before = 256 - now;
    bool fresh = false;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++) {
            const uint32_t c = drawn[size_t(y * STRIDE + x)];
            uint32_t &out = picture[size_t(y * STRIDE + x)], made = 0xFF000000;
            for (int k = 0; k < 3; k++) {
                int v = int(c >> (8 * k) & 0xFF); // red is the lowest
                if (table) v = table[v * 3 + k];
                if (before) {
                    const int old = int(out >> (8 * k) & 0xFF);
                    v = (v * now + old * before + (v > old ? 255 : 0)) >> 8; // it gets there
                }
                made |= uint32_t(v) << (8 * k);
            }
            fresh |= made != out;
            out = made;
        }
    pictures++;
    return fresh;
}

int run(void *) {
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    const uint64_t step = uint64_t(core->frameCycles(core)) * 1000000000ull / uint64_t(core->frequency(core));
    uint64_t due = SDL_GetTicksNS(), second = due, count = 0, seen = 0, busy = 0;
    std::vector<int16_t> sound(4096 * 2);
    std::vector<uint8_t> last = saved;
    bool muted = true; // the first sound, and what follows a pause, comes in softly
    int since_look = 0;
    while (!ending) {
        if (leaving) {
            write_save(save_now());
            log("gba: closed from its HOME button");
            host.exited(0);
            break;
        }
        if (paused || asking) {
            write_save(save_now());
            if (!muted) SDL_ClearAudioStream(audio), muted = true;
            SDL_Delay(5);
            due = SDL_GetTicksNS(), second = due, count = seen = busy = 0;
            continue;
        }
        core->setKeys(core, keys);
        const uint64_t began = SDL_GetTicksNS();
        core->runFrame(core);
        if (show_picture()) seen++;
        busy += SDL_GetTicksNS() - began;
        blip_t *left = core->getAudioChannel(core, 0), *right = core->getAudioChannel(core, 1);
        const int n = std::min(blip_samples_avail(left), int(sound.size() / 2));
        if (n > 0) {
            blip_read_samples(left, sound.data(), n, 1);
            blip_read_samples(right, sound.data() + 1, n, 1);
            if (audio) {
                if (muted) {
                    for (int i = 0; i < n * 2; i++) sound[size_t(i)] = int16_t(int(sound[size_t(i)]) * (i / 2) / n);
                    const std::vector<int16_t> silence(size_t(RATE) / 25 * 2, 0); // 40 ms ahead
                    SDL_PutAudioStreamData(audio, silence.data(), int(silence.size() * 2));
                    muted = false;
                }
                SDL_PutAudioStreamData(audio, sound.data(), n * 4);
                const float queued = float(SDL_GetAudioStreamQueued(audio)) / float(RATE * 4);
                SDL_SetAudioStreamFrequencyRatio(audio, std::clamp(1.0f + (queued - 0.045f) * 0.1f, 0.995f, 1.005f));
                if (queued > 0.25f) SDL_ClearAudioStream(audio);
            }
        }
        if (++since_look >= 30) { // twice a second: changed, and the same as half a second ago
            since_look = 0;
            auto data = save_now();
            if (data == last) write_save(data);
            last = std::move(data);
        }
        const uint64_t now = SDL_GetTicksNS();
        count++;
        if (now - second >= 1000000000) {
            SDL_SetNumberProperty(shared(), "home.game_fps", Sint64((seen * 1000000000 + (now - second) / 2) / (now - second)));
            if (std::getenv("HOME_FPS"))
                log("fps: %llu frames, %llu new pictures, %.1f ms each, %.0f ms of sound", (unsigned long long)count, (unsigned long long)seen,
                    double(busy) / 1e6 / double(count), audio ? SDL_GetAudioStreamQueued(audio) * 1000.0 / (RATE * 4) : 0.0);
            second = now, count = seen = busy = 0;
        }
        due += step;
        if (now < due) SDL_DelayPrecise(due - now);
        else if (now - due > 100000000) due = now;
    }
    write_save(save_now());
    if (close_asked && !ending) host.exited(0);
    return 0;
}

int console_language() { // the console's (cfg block 0x000A0002)
    std::ifstream f(data_directory() / "cfg_blocks.bin", std::ios::binary);
    uint32_t head[2];
    while (f.read(reinterpret_cast<char *>(head), sizeof head) && head[1] && head[1] <= 0x10000) {
        std::vector<char> data(head[1]);
        if (!f.read(data.data(), std::streamsize(data.size()))) break;
        if (head[0] == 0x000A0002) return uint8_t(data[0]);
    }
    return 5;
}

bool start(const ModuleHost *given) {
    host = *given;
    ending = paused = close_asked = asking = leaving = false;
    home_pressed = false, let_go = 0, asked_frames = 0;
    read_settings();
    script.begin();
    language = console_language();
    const auto file = std::filesystem::u8path(host.image);
    std::string why;
    if (!make_core(file, why)) return log("gba: %s: %s", text_of(file.filename()).c_str(), why.c_str()), false;
    open_pads();
    pixel_perfect = !script && (pressed_now() & (1u << 2 | 1u << 3));
    raw = SDL_CreateTexture(host.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, width, height);
    for (int i = 0; i < 2; i++) screen[i] = make_texture((i ? 320 : 400) * DRAWN, 240 * DRAWN, true);
    if (!raw || !screen[0] || !screen[1]) return log("gba: no textures: %s", SDL_GetError()), false;
    SDL_SetTextureScaleMode(raw, SDL_SCALEMODE_PIXELART), SDL_SetTextureBlendMode(raw, SDL_BLENDMODE_NONE);
    backdrop = new home::Backdrop, in_window = new home::Picture;
    if (!(audio = open_sound(RATE))) log("gba: no sound: %s", SDL_GetError());
    dialog_audio = open_sound(48000);
    thread = SDL_CreateThread(run, "game boy advance", nullptr);
    redraw = true;
    return thread != nullptr;
}

void event(const SDL_Event *e) {
    redraw = true;
    window_event(e, {audio, dialog_audio});
}

bool frame() {
    SDL_Renderer *r = host.renderer;
    int ow = 0, oh = 0;
    SDL_GetCurrentRenderOutputSize(r, &ow, &oh);
    view.update(ow, oh, split, SDL_GetBooleanProperty(shared(), "home.phone_screen", false));
    uint32_t held = script ? script.held : pressed_now();
    const uint32_t really_held = held;
    if (std::exchange(home_pressed, false)) {
        if (dialog.open()) dialog.cancel();
        else asking = true, dialog.show(r, language, dialog_audio);
    }
    if (dialog.open()) {
        bool touching = script && script.touch;
        float px = float(script.touch & 0xFFFF), py = float(script.touch >> 16 & 0x7FFF);
        if (!script) {
            float mx, my, lx, ly, tx = -1, ty = -1;
            if (SDL_GetMouseState(&mx, &my) & SDL_BUTTON_LMASK) {
                SDL_RenderCoordinatesFromWindow(r, mx, my, &lx, &ly);
                if (view.touch_at(lx, ly, tx, ty)) touching = true, px = tx, py = ty;
            }
            if (const auto t = uint64_t(SDL_GetNumberProperty(shared(), "home.phone_touch", 0)); t >> 32)
                touching = true, px = float(uint16_t(t)), py = float(uint16_t(t >> 16));
        }
        const HomeDialog::Answer answer = dialog.update(held & 3, touching, px, py);
        if (answer == HomeDialog::Close) leaving = true;
        if (answer == HomeDialog::Cancel) asking = false, redraw = true, let_go = held;
        if (dialog.fresh() || answer != HomeDialog::None) redraw = true;
        static uint64_t last = 0;
        if (const uint64_t now = SDL_GetTicks() * 60 / 1000; script && now != last) last = now, asked_frames++, redraw = true;
        held = 0;
    }
    let_go &= really_held;
    keys = held & ~let_go & 0x3FF; // A, B, Select, Start, right, left, up, down, R, L: in this order on both
    update_shaking();
    const bool asked = SDL_GetBooleanProperty(shared(), "home.redraw", false);
    if (pictures == shown && !redraw && !asked) return false;
    redraw = false;
    {
        std::lock_guard lk(picture_lock);
        shown = pictures;
        SDL_UpdateTexture(raw, nullptr, picture.data(), STRIDE * 4);
    }
    SDL_Texture *const target = SDL_GetRenderTarget(r);
    for (int i = 0; i < 2; i++) {
        SDL_SetRenderTarget(r, screen[i]);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        if (i && dialog.open()) dialog.draw(float(DRAWN));
        if (i || leaving) continue;
        const float k = float(DRAWN) * (pixel_perfect ? 1.0f : 240.0f / float(height)), w = float(width) * k, h = float(height) * k;
        const SDL_FRect at{(400 * DRAWN - w) / 2, (240 * DRAWN - h) / 2, w, h};
        SDL_RenderTexture(r, raw, nullptr, &at);
        if (dialog.open()) {
            SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(r, 0, 0, 0, 128);
            SDL_RenderFillRect(r, nullptr);
            SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        }
    }
    SDL_SetRenderTarget(r, target);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    backdrop->draw(r, view, screen[0], screen[1]);
    backdrop->screens(view, [&](int i) { in_window->draw(r, screen[i], i, view.rect[i]); });
    char rects[160];
    std::snprintf(rects, sizeof rects, "%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f", view.rect[0].x, view.rect[0].y, view.rect[0].w,
                  view.rect[0].h, view.rect[1].x, view.rect[1].y, view.rect[1].w, view.rect[1].h);
    SDL_SetStringProperty(shared(), "home.screen_rects", rects);
    SDL_SetPointerProperty(shared(), "home.top_screen", screen[0]);
    SDL_SetPointerProperty(shared(), "home.bottom_screen", screen[1]);
    if (script) script.tick(int64_t(shown) + asked_frames, r);
    return true;
}

void pause(bool on) { paused = on, redraw = true; }

void notify(ModuleNotice what) {
    if (what == ModuleNotice::HomeButton) home_pressed = true, redraw = true;
    else if (what == ModuleNotice::ApplicationResumed) redraw = true;
    else if (what == ModuleNotice::OrderToClose) {
        close_asked = true, ending = true;
        if (thread) SDL_WaitThread(thread, nullptr), thread = nullptr;
        host.exited(0);
    }
}

void dump() { log("gba: frame %u", unsigned(pictures)); }
void fault(const void *) { dump(); }

void stop() {
    ending = true;
    if (thread) SDL_WaitThread(thread, nullptr), thread = nullptr;
    SDL_SetPointerProperty(shared(), "home.top_screen", nullptr);
    SDL_SetPointerProperty(shared(), "home.bottom_screen", nullptr);
    if (core) mCoreConfigDeinit(&core->config), core->deinit(core), core = nullptr;
    game = {};
    if (audio) SDL_DestroyAudioStream(audio), audio = nullptr;
    if (dialog_audio) SDL_DestroyAudioStream(dialog_audio), dialog_audio = nullptr;
    delete backdrop, backdrop = nullptr;
    delete in_window, in_window = nullptr;
    dialog.forget();
    for (SDL_Texture **t : {&raw, &screen[0], &screen[1]})
        if (*t) SDL_DestroyTexture(*t), *t = nullptr;
    close_pads();
}

void capture(const uint8_t *, const uint8_t *) {}
void library_result(const LibraryApplet *) {}
void library_message(const LibraryApplet *) {}

const ModuleApi api{MODULE_VERSION, start, event, frame, pause, notify, dump, fault, stop, capture, library_result, library_message};
} // namespace
} // namespace ds

MODULE_EXPORT const ModuleApi *module_api() { return &ds::api; }
