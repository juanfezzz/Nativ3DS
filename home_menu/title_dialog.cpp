// A title that has to be made native before it runs (native_build.h), in the HOME Menu's own dialog on the
// touch screen: "Descargando...", with its bar and its button, the one a console shows while it downloads an
// update before opening a game. The menu opens it because APT's IsTitleAllowed answers no
// (patches/home-menu.txt), asks nim:u how far it is, and opens the title when it is done; "Cancelar" goes back
// to the grid, and the work goes on by itself. Here: what nim:u answers and what the dialog says.
#include "title_dialog.h"

#include "hbldr.h"
#include "ds_titles.h"
#include "launch.h"
#include "log.h"
#include "memory.h"
#include "native_build.h"
#include "preparing_time.h"
#include "title_download.h"

#include "recomp.h"

#include <SDL3/SDL.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

extern "C" {
void f_0022a4a0(Ctx *);
void f_002292ec(Ctx *);
void f_002d2574(Ctx *);
void home_dialog_begin(Ctx *);
int home_dialog_start(Ctx *);
void home_dialog_over(Ctx *);
void home_open_settings(Ctx *); // panel_button.cpp
void home_dialog_frame(Ctx *);
void home_dialog_failed(Ctx *);
}

namespace title_dialog {
namespace {

constexpr uint32_t FAILED = 0xC8A0D041; // nim's "too many titles": the menu says it in a text of its own (sd_full_ctr)
constexpr uint32_t PANE = 0x002dd9a0, TEXT = 0x002dd9a8, FAILED_TEXT = 0x002ddf68; // "T_00", "lau_dlg_fgdl0", "lau_dlg_bgdl_sd_full_ctr"

// all on the menu's main thread, but for home_dialog_start
uint64_t title = 0;
preparing::Progress how_far;
bool first_time = true, finished = false, failed = false;
uint64_t checked_at = 0;
std::string shown;

bool spanish() {
    std::ifstream f(native_build::dist() / "userdata" / "settings.ini");
    for (std::string line; std::getline(f, line);)
        if (line.rfind("language=", 0) == 0) return std::atoi(line.c_str() + 9) == 5;
    return true;
}
bool in_spanish = true;

bool native(uint64_t id) { // as the host's module_for sees it
    std::error_code ec;
    if (!native_build::built_in(id)) return native_build::has_program(id);
    return std::filesystem::exists(native_build::dist() / "titles" / (native_build::hex(id) + ".dll"), ec) && native_build::same_update(id);
}

hle::TitleDownload progress() {
    hle::TitleDownload p;
    if (!title) return p; // stopped
    const uint64_t now = SDL_GetTicks();
    how_far.advance(now);
    if (!finished && !failed && now - checked_at > 250) {
        checked_at = now;
        if (!native_build::building(title)) {
            native_build::take_new(title);
            (native(title) ? finished : failed) = true;
            LOG("home: %016llx %s", (unsigned long long)title, finished ? "is ready" : "could not be prepared: see nand/import/<id>.build.log");
        }
    }
    p.state = finished ? 7 : 3;
    p.total = 1000;
    p.done = finished ? 1000 : uint64_t(how_far.percent * 10);
    if (failed) p.result = FAILED;
    return p;
}

std::string text() {
    const auto say = [](const char *es, const char *en) { return std::string(in_spanish ? es : en); };
    if (finished) return say("¡Listo!\nAbriendo el programa...", "Ready!\nOpening the program...");
    if (how_far.is.waiting) return say("Esperando a que termine\nde prepararse otro programa...", "Waiting for another program\nto be prepared...");
    std::string s = first_time ? say("Preparando el programa...", "Preparing the program...")
                               : say("Actualizando el programa...", "Updating the program...");
    const std::string left = how_far.time_left(in_spanish);
    if (!left.empty()) s += "\n" + std::to_string(int(how_far.percent + 0.5f)) + " %   " + left;
    return s;
}

// UTF-16 at `address`, with its end; at most `room` units
void put(uint32_t address, const std::string &s, size_t room) {
    size_t n = 0;
    const char *p = s.c_str();
    for (size_t left = s.size(); left && n + 1 < room;) wr16(address + uint32_t(n++) * 2, uint16_t(SDL_StepUTF8(&p, &left)));
    wr16(address + uint32_t(n) * 2, 0);
}

} // namespace

bool prepare(uint64_t id) {
    title = 0;
    if (id == hbldr::LAUNCHER || ds_titles::is_ds(id) || uint32_t(id >> 32) != 0x00040000 && !native_build::built_in(id)) return false;
    if (native_build::hex(id) == SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.hb_title", "")) return false;
    if (!launch::active()) native_build::take_new(id);
    if (native(id)) return false;
    std::error_code ec;
    first_time = !std::filesystem::exists(native_build::dist() / "titles" / (native_build::hex(id) + ".dll"), ec);
    std::string why;
    if (!native_build::start(id, why)) return false; // the menu goes on, and the host says why
    LOG("home: %016llx is prepared before it opens: %s", (unsigned long long)id, why.c_str());
    title = id;
    how_far.start(id);
    finished = failed = false;
    checked_at = SDL_GetTicks();
    shown.clear();
    in_spanish = spanish();
    return true;
}

void attach() {
    hle::title_download_progress = progress;
    hle::title_download_stop = [] { title = 0; }; // the work goes on in the background
}

} // namespace title_dialog

// The menu stops its queue of background jobs when a title is about to open; the download is one of them. It
// goes on, as where the menu itself opens this dialog (0x2bfd84)
void home_dialog_begin(Ctx *ctx) {
    if (!title_dialog::title) return;
    title_dialog::shown.clear();
    const Ctx before = *ctx;
    f_002d2574(ctx);
    *ctx = before;
}

// connected (on the menu's worker thread): it would look the title up in its list of downloads, which isn't
// there, and start it. (object, result): the dialog follows nim:u's progress from now on
int home_dialog_start(Ctx *ctx) {
    constexpr uint32_t DOWNLOADS = 0x0032ede8; // +7: one is running; +10: given up
    if (!title_dialog::title || rd8(DOWNLOADS + 10)) return 0;
    wr8(DOWNLOADS + 7, 1);
    wr32(ctx->r[0] + 0x88, 2);
    return 1;
}

// back in the grid after the download: the menu would say that the title has been updated and stay there. It
// is told to open the selected title instead, which it does by itself (0x29698c)
void home_dialog_over(Ctx *ctx) {
    home_open_settings(ctx);
    constexpr uint32_t UPDATED = 0x0032edf8, OPEN_NOW = 0x3a8a; // the second, in the scene
    if (!title_dialog::title || !title_dialog::finished || !rd8(UPDATED)) return;
    title_dialog::title = 0;
    wr8(UPDATED, 0);
    wr8(ctx->r[0] + OPEN_NOW, 1);
}

// every frame of the dialog: its text, when it changes
void home_dialog_frame(Ctx *ctx) {
    using namespace title_dialog;
    if (!title) return;
    const uint32_t layout = rd32(ctx->r[0] + 0x74);
    if (!layout) return;
    const std::string now = text();
    if (now == shown) return;
    shown = now;
    const Ctx before = *ctx;
    const uint32_t sp = (ctx->r[13] - 0x200) & ~7u;
    for (uint32_t i = 0; i < 0x20; i += 4) wr32(sp + i, 0);
    put(sp + 0x20, now, 0xE0);
    ctx->r[13] = sp;
    ctx->r[0] = layout, ctx->r[1] = TEXT, ctx->r[2] = PANE, ctx->r[3] = sp + 0x20;
    f_0022a4a0(ctx); // (layout, the message whose style it has, the pane, the text itself)
    *ctx = before;
}

// the menu's text for this failure, in its memory, becomes ours
void home_dialog_failed(Ctx *ctx) {
    using namespace title_dialog;
    if (!title || !failed) return;
    const Ctx before = *ctx;
    ctx->r[13] = (ctx->r[13] - 0x40) & ~7u;
    ctx->r[0] = FAILED_TEXT, ctx->r[1] = 0;
    f_002292ec(ctx);
    const uint32_t message = ctx->r[0];
    *ctx = before;
    if (!message) return;
    size_t room = 1;
    while (rd16(message + uint32_t(room - 1) * 2)) room++;
    put(message, in_spanish ? "No se ha podido preparar\nel programa.\nÁbrelo otra vez para\nvolver a intentarlo." : "The program could not\nbe prepared. Open it\nagain to retry.", room);
}
