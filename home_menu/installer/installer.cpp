// Nativ3DS' installer (make_installer.ps1). It carries nothing of the console's: what it draws and plays are the
// layouts, letters and sounds of Settings, from the user's own files (looks.py, sequence.h), at the console's
// resolution and three times as large, as the port does. work.h does the installing.
//
//     --capturas <folder> [0-3]   its pages as pictures, in one of the four languages
//     NATIV3DS_TEST=<folder>      it clicks through all of itself and installs there, without links and without starting it;
//                                 with NATIV3DS_TEST_PAGES=1 it leaves before installing
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "../split_view.h"
#define NOMINMAX
#include "sequence.h"
#include "work.h"
#include "words.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>

namespace {

constexpr float K = 3; // internal resolution
SDL_Renderer *R;
std::string folder;
std::vector<SDL_Texture *> textures;
std::vector<int> wraps;

struct Quad { int tex; float x, y, w, h, uv[8]; SDL_FColor c[4]; float a; };
struct Text { std::string name; float x, y, w, h; int org, align; float sx, sy, ls; SDL_FColor c; float a; };
struct Item { int kind, at; };
struct Layout { std::vector<Item> items; std::vector<Quad> quads; std::vector<Text> texts; std::vector<SDL_FRect> bounds; };
std::map<std::string, Layout> layouts;
struct Glyph { int x, y, left, wide, advance; };
std::map<int, Glyph> glyphs;
std::map<std::string, int> named;
int font_w = 1, font_h = 1;

SDL_FColor colour(const std::string &s) {
    const unsigned v = unsigned(std::stoul(s.size() == 6 ? s + "ff" : s, nullptr, 16));
    return {float(v >> 24) / 255, float(v >> 16 & 255) / 255, float(v >> 8 & 255) / 255, float(v & 255) / 255};
}

bool load() {
    std::ifstream in(std::filesystem::u8path(folder + "screens.txt"));
    std::string line, kind;
    Layout *l = nullptr;
    int count = 0;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        s >> kind;
        if (kind == "L") { s >> kind; l = &layouts[kind]; }
        else if (kind == "Q") {
            Quad q; std::string c;
            s >> q.tex >> q.x >> q.y >> q.w >> q.h;
            for (float &v : q.uv) s >> v;
            for (SDL_FColor &v : q.c) s >> c, v = colour(c);
            s >> q.a;
            count = std::max(count, q.tex + 1);
            l->items.push_back({0, int(l->quads.size())}), l->quads.push_back(q);
        } else if (kind == "T") {
            Text t; std::string c;
            s >> t.name >> t.x >> t.y >> t.w >> t.h >> t.org >> t.align >> t.sx >> t.sy >> t.ls >> c >> t.a;
            t.c = colour(c);
            l->items.push_back({1, int(l->texts.size())}), l->texts.push_back(t);
        } else if (kind == "B") { SDL_FRect r; s >> r.x >> r.y >> r.w >> r.h; l->bounds.push_back(r); }
        else if (kind == "G") { int c; Glyph g; s >> c >> g.x >> g.y >> g.left >> g.wide >> g.advance; glyphs[c] = g; }
        else if (kind == "N") { std::string n; int t; s >> n >> t; named[n] = t, count = std::max(count, t + 1); }
    }
    for (int i = 0; i < count; i++) {
        size_t size = 0;
        auto *d = static_cast<uint8_t *>(SDL_LoadFile((folder + "t" + std::to_string(i) + ".rgba").c_str(), &size));
        if (!d) return false;
        const int w = d[0] | d[1] << 8, h = d[2] | d[3] << 8;
        SDL_Texture *t = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
        SDL_UpdateTexture(t, nullptr, d + 8, w * 4);
        SDL_SetTextureBlendMode(t, d[4] & 16 ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND), SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
        textures.push_back(t), wraps.push_back(d[4] & 15);
        if (named.count("font") && named["font"] == i) font_w = w, font_h = h;
        SDL_free(d);
    }
    return !layouts.empty();
}

// what is drawn: a layout's middle (in the console's pixels), its opacity
struct At { float x, y, a; };

float zoom = 1; // about the middle of the touch screen: a notice comes and goes a little smaller or larger

void quad(int tex, const SDL_FPoint (&p)[4], const float *uv, const SDL_FColor (&c)[4], float a) {
    SDL_Vertex v[4];
    for (int i = 0; i < 4; i++) v[i] = {{((p[i].x - 160) * zoom + 160) * K, ((p[i].y - 120) * zoom + 120) * K}, {c[i].r, c[i].g, c[i].b, c[i].a * a}, {uv[2 * i], uv[2 * i + 1]}};
    const int index[] = {0, 1, 2, 2, 1, 3};
    const auto mode = [](int w) { return w ? SDL_TEXTURE_ADDRESS_WRAP : SDL_TEXTURE_ADDRESS_CLAMP; };
    SDL_SetRenderTextureAddressMode(R, mode(wraps[size_t(tex)] & 3), mode(wraps[size_t(tex)] >> 2));
    SDL_RenderGeometry(R, textures[size_t(tex)], v, 4, index, 6);
}

void picture(int tex, float x, float y, float w, float h, SDL_FRect uv, float a) {
    const SDL_FColor c[4] = {{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}};
    const float t[8] = {uv.x, uv.y, uv.x + uv.w, uv.y, uv.x, uv.y + uv.h, uv.x + uv.w, uv.y + uv.h};
    quad(tex, {{x, y}, {x + w, y}, {x, y + h}, {x + w, y + h}}, t, c, a);
}

std::vector<int> decode(const std::string &s) {
    std::vector<int> r;
    const char *p = s.c_str();
    while (const Uint32 c = SDL_StepUTF8(&p, nullptr)) r.push_back(int(c));
    return r;
}

float advance(int c, float sx) { const auto g = glyphs.find(c); return g == glyphs.end() ? 0 : float(g->second.advance) * sx / 25; }

float width(const std::vector<int> &s, float sx) { float w = 0; for (int c : s) w += advance(c, sx); return w; }

// one text as the console's library sets it: `org` its place in the box (0-8), `align` its lines' (0: as org)
void write(const std::string &spanish, float x, float y, float w, float h, int org, int align, float sx, float sy, float ls, SDL_FColor c, float a) {
    const std::string &text = tr(spanish);
    std::vector<std::vector<int>> lines(1);
    for (int ch : decode(text)) if (ch == '\n') lines.emplace_back(); else lines.back().push_back(ch);
    float widest = 0;
    for (const auto &l : lines) widest = std::max(widest, width(l, sx));
    const float squeeze = widest > w && w > 0 ? w / widest : 1; // never outside its box
    sx *= squeeze, widest *= squeeze;
    const float tall = float(lines.size()) * sy + float(lines.size() - 1) * ls;
    const float left = x - w / 2 + (w - widest) * float(org % 3) / 2;
    float top = y - h / 2 + (h - tall) * float(org / 3) / 2;
    const int each = align ? align - 1 : org % 3;
    const float kx = sx / 25, font_w = float(::font_w), font_h = float(::font_h);
    const SDL_FColor cs[4] = {c, c, c, c};
    for (const auto &l : lines) {
        float at = left + (widest - width(l, sx)) * float(each) / 2;
        for (int ch : l) {
            const auto g = glyphs.find(ch);
            if (g == glyphs.end()) continue;
            const Glyph &q = g->second;
            if (q.wide) {
                const float gx = at + float(q.left) * kx, gw = float(q.wide) * kx, u = float(q.x), v = float(q.y);
                const float uv[8] = {u / font_w, v / font_h, (u + float(q.wide)) / font_w, v / font_h,
                                     u / font_w, (v + 30) / font_h, (u + float(q.wide)) / font_w, (v + 30) / font_h};
                quad(named["font"], {{gx, top}, {gx + gw, top}, {gx, top + sy}, {gx + gw, top + sy}}, uv, cs, a);
            }
            at += float(q.advance) * kx;
        }
        top += sy + ls;
    }
}

using Words = std::map<std::string, std::string>; // what each of a layout's texts says
void draw(const std::string &name, At at, const Words &words = {}) {
    const Layout &l = layouts[name];
    for (const Item &i : l.items) {
        if (!i.kind) {
            const Quad &q = l.quads[size_t(i.at)];
            const float x = at.x + q.x, y = at.y + q.y;
            quad(q.tex, {{x, y}, {x + q.w, y}, {x, y + q.h}, {x + q.w, y + q.h}}, q.uv, q.c, q.a * at.a);
        } else {
            const Text &t = l.texts[size_t(i.at)];
            const auto w = words.find(t.name);
            if (w != words.end()) write(w->second, at.x + t.x, at.y + t.y, t.w, t.h, t.org, t.align, t.sx, t.sy, t.ls, t.c, t.a * at.a);
        }
    }
}

// ---- sound: the console's own, from the user's files

SDL_AudioDeviceID device;
struct Sound { std::vector<int16_t> pcm; SDL_AudioStream *stream = nullptr; };
std::map<std::string, Sound> sounds;
std::vector<int16_t> music; size_t music_again = 0; SDL_AudioStream *music_stream; float music_volume = 0;

void load_sounds() {
    device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
    if (!device) return;
    std::ifstream in(std::filesystem::u8path(folder + "sounds.bcsar"), std::ios::binary);
    sequence::Archive archive;
    if (!archive.open({std::istreambuf_iterator<char>(in), {}})) return;
    const SDL_AudioSpec spec{SDL_AUDIO_S16LE, 2, sequence::RATE};
    static const std::pair<const char *, const char *> all[] = {{"touch", "SE_CTR_COMMON_TOUCH"}, {"touch-in", "SE_CTR_COMMON_TOUCHIN"}, {"touch-out", "SE_CTR_COMMON_TOUCHOUT"},
        {"toggle", "SE_CTR_COMMON_TOGGLE"}, {"button", "SE_CTR_COMMON_BUTTON"}, {"cancel", "SE_CTR_COMMON_CANCEL"}, {"wait-end", "SE_CTR_COMMON_WAIT_END"}};
    for (const auto &[n, name] : all) {
        Sound s{archive.play(name, 4), SDL_CreateAudioStream(&spec, nullptr)};
        SDL_BindAudioStream(device, s.stream);
        sounds[n] = std::move(s);
    }
    music = archive.play("BGM_CTR_MSET_FIRST", 200, &music_again, sequence::FIRST_SETUP);
    sequence::first_setup_filter(music);
    if (!music.empty() && (music_stream = SDL_CreateAudioStream(&spec, nullptr))) SDL_SetAudioStreamGain(music_stream, 0), SDL_BindAudioStream(device, music_stream);
}
void play(const char *n) {
    const auto s = sounds.find(n);
    if (s == sounds.end()) return;
    SDL_ClearAudioStream(s->second.stream);
    SDL_PutAudioStreamData(s->second.stream, s->second.pcm.data(), int(s->second.pcm.size() * 2));
    SDL_FlushAudioStream(s->second.stream);
}
void feed_music(bool on) {
    if (!music_stream) return;
    static bool first = true;
    if (SDL_GetAudioStreamQueued(music_stream) < 4 * sequence::RATE) {
        const size_t from = first ? 0 : music_again * 2;
        SDL_PutAudioStreamData(music_stream, music.data() + from, int((music.size() - from) * 2)), first = false;
    }
    music_volume += ((on ? 1.0f : 0.0f) - music_volume) * 0.05f;
    SDL_SetAudioStreamGain(music_stream, music_volume);
}

// ---- the pages

enum Page { BOOT, LANGUAGE, WELCOME, FILES, FBI, HANDHELD, WHERE, ACCOUNT, ACCOUNT_FILES, PREPARE, READY, PAGES };
int page = BOOT, to = -1, way = 1; // to: the page that comes next, while this one leaves
int frames = 0, change = 0;        // change: frames since the page began to come, or to leave
int came_from = BOOT;
bool running = true, mine = false; // mine: with the identity of the player's own console
int notice = 0, notice_frame = 0;  // 0: none, 1: it comes or it is there, 2: it leaves (accepted), 3: it leaves (cancelled)
int held = -1, decided = -1, decide_frame = 0, picked = 100; // picked: frames since a choice of a list was made
int lit = -1;                      // the button that led to the next page: it stays lit while the page leaves
std::string where;                 // the folder it goes to
bool where_chosen = false;
enum Ask { INSTALL, SPACE, WRITE, FAILED, LONG, LEAVE, NO_FBI } ask = INSTALL; // what the notice is about
bool finished = false;             // "Start": the console is started and this ends
constexpr float NEEDED = 8;        // GB, while it installs
Installation installation;
HandheldFiles handheld; // of a DS and a DSi
fs::path fbi; // the user's FBI.cia: it isn't in here
Identity identity;
SDL_Window *window;
ConsoleFiles files;


// the times and curves of the console's own animations (Settings: SceneIn, Slide, Dialog's FadeIn and FadeOut)
constexpr int MOVE = 20, EMPTY = 8;
float curve(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); }
float shown_at(float f) { return curve(f / MOVE); }                    // how much of a page is seen
float away_at(float f) { return 60 * (1 - curve((MOVE + f) / 40)); }   // and how far from its place it is
float notice_at(float f) { const float t = std::clamp(f / MOVE, 0.0f, 1.0f); return t + t * t - t * t * t; }

struct Button { std::string layout, label; float x, y; std::function<void()> action; const char *sound; bool set = false; };
bool at_foot(const Button &b) { return b.layout[0] == 'F'; }
bool still() { return to < 0 && change >= (page == PREPARE ? 0 : MOVE); }

void arrive(int p) { came_from = page, page = p, to = -1, change = 0, held = decided = lit = -1, picked = 100; }
void go(int p) { lit = decided; if (page == BOOT) arrive(p); else to = p, way = p > page ? 1 : -1, change = 0, held = -1; }
void choose() { picked = 0; }

void open_notice(Ask a) { ask = a, notice = 1, notice_frame = 0, held = decided = -1; }

// the folder chosen, and in it one of its own, unless it is empty or already has the console
void SDLCALL chosen(void *, const char *const *list, int) {
    if (!list || !list[0]) return;
    SDL_RunOnMainThread([](void *p) {
        auto *t = static_cast<std::string *>(p);
        std::error_code e;
        fs::path f = fs::u8path(*t);
        delete t;
        if (!fs::is_empty(f, e) && !fs::exists(f / "Nativ3DS.exe", e)) f /= "Nativ3DS";
        where = utf8(f.make_preferred()), where_chosen = true;
    }, new std::string(list[0]), false);
}
void SDLCALL identity_chosen(void *, const char *const *list, int) {
    if (!list || !list[0]) return;
    SDL_RunOnMainThread([](void *p) {
        auto *t = static_cast<std::string *>(p);
        Identity found; // what is there first, the rest as it was
        found.look_in(fs::u8path(*t));
        delete t;
        for (const auto part : {&Identity::seed, &Identity::serial, &Identity::certificate, &Identity::otp, &Identity::mac}) if (!(found.*part).empty()) identity.*part = found.*part;
    }, new std::string(list[0]), false);
}
void look_for_fbi() { // beside the installer or among the downloads
    const wchar_t *home = _wgetenv(L"USERPROFILE");
    const char *beside = SDL_GetBasePath();
    for (const fs::path &f : {beside ? fs::u8path(beside) / "FBI.cia" : fs::path(), home ? fs::path(home) / "Downloads/FBI.cia" : fs::path()})
        if (fbi.empty() && is_fbi(f)) fbi = f;
}
void SDLCALL fbi_chosen(void *, const char *const *list, int) {
    if (!list || !list[0]) return;
    SDL_RunOnMainThread([](void *p) {
        auto *t = static_cast<std::string *>(p);
        if (const fs::path f = fs::u8path(*t); is_fbi(f)) fbi = f;
        else open_notice(NO_FBI);
        delete t;
    }, new std::string(list[0]), false);
}
void SDLCALL handheld_chosen(void *, const char *const *list, int) {
    if (!list || !list[0]) return;
    SDL_RunOnMainThread([](void *p) {
        auto *t = static_cast<std::string *>(p);
        handheld.look_in(fs::u8path(*t));
        delete t;
    }, new std::string(list[0]), false);
}
void choose_fbi() {
    static const SDL_DialogFileFilter kind[] = {{"FBI.cia", "cia"}};
    SDL_ShowOpenFileDialog(fbi_chosen, nullptr, window, kind, 1, nullptr, false);
}
void default_folder() {
    if (where_chosen) return;
    const wchar_t *drive = _wgetenv(L"SystemDrive");
    const wchar_t *const names[] = {L"Juegos", L"Games", L"Jeux", L"Jogos"};
    where = utf8(fs::path(std::wstring(drive ? drive : L"C:") + L"\\") / names[language] / L"Nativ3DS");
}

// Whether it can be installed there: 0, or the notice that says why not
int trouble() {
    std::error_code e;
    const fs::path to = fs::u8path(where);
    if (to.wstring().size() > 80) return LONG;
    fs::path there = to;
    while (!fs::exists(there, e) && there.has_relative_path()) there = there.parent_path();
    const auto space = fs::space(there, e);
    if (!fs::exists(to / "Nativ3DS.exe", e) && !e && double(space.available) < double(NEEDED) * 1e9) return SPACE;
    const bool had = fs::exists(to, e);
    fs::create_directories(to, e);
    const HANDLE t = CreateFileW((to / "nativ3ds.tmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (t != INVALID_HANDLE_VALUE) CloseHandle(t);
    if (!had) for (fs::path f = to; f != there && fs::remove(f, e); f = f.parent_path()) {} // only what this made, and empty
    return t == INVALID_HANDLE_VALUE ? WRITE : 0;
}

std::string shortened(const std::string &s) { return s.size() <= 34 ? s : s.substr(0, 3) + "..." + s.substr(s.size() - 28); }

std::vector<Button> buttons(int p) {
    std::vector<Button> b;
    const auto back = [&](int to) { b.push_back({"Foot.left", "Atrás", 160, 120, [to] { go(to); }, "cancel"}); };
    const auto next = [&](std::function<void()> f) { b.push_back({"Foot.right", "Seguir", 160, 120, std::move(f), "button"}); };
    if (p == WELCOME) { back(LANGUAGE); next([] { go(FILES); }); }
    if (p == LANGUAGE) {
        static const std::pair<const char *, int> names[] = {{"English", 1}, {"Français", 2}, {"Español", 0}, {"Português", 3}}; // the wizard's order and places
        for (int i = 0; i < 4; i++) b.push_back({"T_OnOff", names[i].first, 160, 30.5f + 48 * float(i), [i] { language = names[i].second, choose(); }, "toggle", language == names[i].second});
        b.push_back({"Foot.whole", "Aceptar", 160, 120, [] { go(WELCOME); }, "button"});
    }
    if (p == FILES) { back(WELCOME); next([] { look_for_fbi(), go(FBI); }); }
    if (p == FBI) {
        b.push_back({"T_OnOff", "Página de FBI", 160, 134, [] { SDL_OpenURL("https://github.com/Steveice10/FBI/releases"); }, "button"});
        b.push_back({"T_OnOff", "Elegir archivo", 160, 181, [] { choose_fbi(); }, "button"});
        back(FILES); next([] { look_for_fbi(); if (fbi.empty()) open_notice(NO_FBI); else go(HANDHELD); });
    }
    if (p == HANDHELD) {
        b.push_back({"T_OnOff", "Elegir carpeta", 160, 183, [] { SDL_ShowOpenFolderDialog(handheld_chosen, nullptr, window, nullptr, false); }, "button"});
        back(FBI); next([] { go(WHERE); });
    }
    if (p == WHERE) {
        b.push_back({"B_L", "Cambiar carpeta", 160, 150, [] { SDL_ShowOpenFolderDialog(chosen, nullptr, window, nullptr, false); }, "button"});
        back(HANDHELD); next([] { if (const int t = trouble()) open_notice(Ask(t)); else go(ACCOUNT); });
    }
    if (p == ACCOUNT) {
        b.push_back({"T_OnOff", "Usar mis datos", 160, 134, [] { mine = true, choose(); }, "toggle", mine});
        b.push_back({"T_OnOff", "Ahora no", 160, 181, [] { mine = false, choose(); }, "toggle", !mine});
        back(WHERE); next([] { if (mine) go(ACCOUNT_FILES); else open_notice(INSTALL); });
    }
    if (p == ACCOUNT_FILES) {
        b.push_back({"T_OnOff", identity.any() ? "Cambiar carpeta" : "Elegir carpeta", 160, 183, [] { SDL_ShowOpenFolderDialog(identity_chosen, nullptr, window, nullptr, false); }, "button"});
        back(ACCOUNT); next([] { open_notice(INSTALL); });
    }
    if (p == READY) b.push_back({"Foot.whole", "Empezar", 160, 120, [] { finished = true; }, "button"});
    return b;
}
std::vector<Button> dialog_buttons() {
    static const char *const no[] = {"Cancelar", "Atrás", "Atrás", "Salir", "Atrás", "Atrás", "Atrás"}, *const yes[] = {"Instalar", "Cambiar carpeta", "Cambiar carpeta", "Reintentar", "Cambiar carpeta", "Salir", "Elegir archivo"};
    return {{"", no[ask], 160, 120, [] { notice = 3, notice_frame = 0; }, "cancel"}, {"", yes[ask], 160, 120, [] { notice = 2, notice_frame = 0; }, "button"}};
}
std::string notice_text() {
    if (ask == INSTALL) return "¿Quieres instalar la consola?\n\nEsto puede tardar entre 10 y 40\nminutos, según tu PC.";
    if (ask == SPACE) return "No hay espacio suficiente\nen ese disco.\n\nHacen falta 8 GB libres.";
    if (ask == WRITE) return "No se puede guardar en\nesa carpeta.\n\nElige otra.";
    if (ask == LONG) return "La ruta de la carpeta es\ndemasiado larga.\n\nElige otra más corta.";
    if (ask == LEAVE) return "¿Quieres salir?\n\nAl abrir otra vez el instalador\nseguirá donde estaba.";
    if (ask == NO_FBI) return "Falta el archivo FBI.cia.\n\nDescárgalo de su página\no elígelo si ya lo tienes.";
    if (installation.why == "space") return "La instalación se ha detenido:\nno queda espacio en el disco.\n\nLibera espacio y reinténtalo.";
    return tr("La instalación se ha detenido.\n\nLos detalles están en install.log,\ndentro de la carpeta elegida.");
}
void answered(bool yes) { // the notice has left
    if (ask == INSTALL && yes) {
        installation.start(fs::u8path(where), files, mine ? identity : Identity(), handheld, fbi, language, !std::getenv("NATIV3DS_TEST"));
        go(PREPARE);
    } else if (ask == FAILED && yes) installation.start(fs::u8path(where), files, mine ? identity : Identity(), handheld, fbi, language, !std::getenv("NATIV3DS_TEST"));
    else if (ask == FAILED || (ask == LEAVE && yes)) running = false;
    else if (ask == NO_FBI) { if (yes) choose_fbi(); }
    else if (yes) SDL_ShowOpenFolderDialog(chosen, nullptr, window, nullptr, false);
}
SDL_FRect area(const Button &b, int i, bool dialog) {
    SDL_FRect r = layouts[dialog ? "Dialog_D_02" : b.layout].bounds[dialog ? size_t(i) : 0];
    return {r.x + b.x, r.y + b.y, r.w, r.h};
}

SDL_FColor ink = {99 / 255.f, 89 / 255.f, 63 / 255.f, 1}, green = {50 / 255.f, 150 / 255.f, 90 / 255.f, 1}, orange = {233 / 255.f, 137 / 255.f, 14 / 255.f, 1};

void lower(int p, At at) {
    const auto message = [&](const std::string &s) { draw("Btn2Text_D_00", {at.x, at.y - 60, at.a}, {{"TextBoxTitle_00", s}}); };
    if (p == WELCOME) draw("MessageOnly_D_00", {at.x, at.y - 66, at.a}, {{"TextBoxTitle_00", "Vamos a instalar la consola\nen este PC.\n\nToca \"Seguir\" para empezar."}});
    const auto list = [&](const std::string &title, const std::vector<std::pair<std::string, bool>> &names) {
        write(title, at.x, at.y - 87, 300, 50, 4, 2, 18.75f, 22.5f, 0, ink, at.a);
        for (size_t i = 0; i < names.size(); i++) {
            const float y = at.y - 44 + 23.0f * float(i);
            write(names[i].first, at.x - 30, y, 200, 24, 3, 0, 17.5f, 21, 0, ink, at.a);
            write(names[i].second ? "Encontrado" : "No está", at.x + 70, y, 130, 24, 5, 0, 17.5f, 21, 0, names[i].second ? green : orange, at.a);
        }
    };
    static const std::vector<std::pair<std::string, bool>> found = {{"Menú HOME", files.menu()}, {"Configuración", files.settings()}, {"Letra y sonidos", files.font()}, {"Editor de Mii", files.mii()}, {"Applets", files.applets()}};
    if (p == FILES) list(tr("Se han encontrado los\narchivos de tu consola."), found);
    if (p == FBI) {
        write("FBI instala tus juegos en la consola.\nEs un programa libre y gratuito:\ndescarga FBI.cia de su página.", at.x, at.y - 74, 306, 70, 4, 2, 17.5f, 21, 0, ink, at.a);
        write("FBI.cia", at.x - 30, at.y - 21, 200, 24, 3, 0, 17.5f, 21, 0, ink, at.a);
        write(fbi.empty() ? "No está" : "Encontrado", at.x + 70, at.y - 21, 130, 24, 5, 0, 17.5f, 21, 0, fbi.empty() ? orange : green, at.a);
    }
    if (p == HANDHELD) {
        write("Opcional: los juegos de Nintendo DS\nfuncionan sin ellos. Los que son solo\npara Nintendo DSi los necesitan.", at.x, at.y - 74, 306, 70, 4, 2, 17.5f, 21, 0, ink, at.a);
        const std::pair<const char *, bool> have[] = {{"BIOS de Nintendo DS", handheld.ds()}, {"Archivos de DSi", handheld.dsi()}};
        for (int i = 0; i < 2; i++) {
            write(have[i].first, at.x - 30, at.y - 14 + 23.0f * float(i), 200, 24, 3, 0, 17.5f, 21, 0, ink, at.a);
            write(have[i].second ? "Encontrado" : "No está", at.x + 70, at.y - 14 + 23.0f * float(i), 130, 24, 5, 0, 17.5f, 21, 0, have[i].second ? green : orange, at.a);
        }
    }
    if (p == WHERE) message(tr("La consola se instalará en:") + "\n\n" + shortened(where) + "\n\n");
    if (p == WHERE) write("Espacio necesario: 8 GB", at.x, at.y - 28, 300, 24, 4, 0, 17.5f, 21, 0, orange, at.a);
    if (p == ACCOUNT) write("Opcional: usa los datos de tu\npropia Nintendo 3DS para la Lista\nde amigos y tu Nintendo Network ID.\nPuedes añadirlos más tarde.", at.x, at.y - 58, 306, 100, 4, 2, 17.5f, 21, 0, ink, at.a);
    if (p == ACCOUNT_FILES) list("Datos de tu consola", {{"Clave de amigo", !identity.seed.empty()}, {"Número de serie", !identity.serial.empty()}, {"Certificado", !identity.certificate.empty() || !identity.otp.empty()}, {"Identificador (OTP)", !identity.otp.empty()}});
    if (p == READY) write("La consola ya está lista.\n\nJuegos de 3DS: ponlos en sdmc\\cias\ny ábrelos con FBI.\nJuegos de DS: ponlos en\nsdmc\\roms\\nds.", at.x, at.y - 22, 306, 150, 4, 2, 18.75f, 22.5f, 0, ink, at.a);
    const auto all = buttons(p);
    for (size_t i = 0; i < all.size(); i++) {
        const Button &b = all[i];
        if (at_foot(b)) continue; // apart: the foot has its own movements
        std::string look = b.layout;
        if (b.set && held != int(i)) look += ".set" + std::to_string(std::min(picked + 1, 15));
        else if (held == int(i) || (decided == int(i) && decide_frame < 5)) look += ".on";
        else if (decided == int(i) || lit == int(i)) look += ".lit";
        Words w;
        for (const Text &t : layouts[look].texts) w[t.name] = b.label;
        draw(look, {at.x - 160 + b.x, at.y - 120 + b.y, at.a}, w);
    }
}

// the buttons at the foot of a page
void foot(int p, float down, float a, bool plain) {
    const auto all = buttons(p);
    for (size_t i = 0; i < all.size(); i++) {
        const Button &b = all[i];
        if (!at_foot(b)) continue;
        const bool on = !plain && (held == int(i) || (decided == int(i) && decide_frame < 5));
        const std::string look = b.layout + (on ? ".on" : !plain && (decided == int(i) || lit == int(i)) ? ".lit" : "");
        Words w;
        for (const Text &t : layouts[look].texts) w[t.name] = b.label;
        draw(look, {160, 120 + down, a}, w);
    }
}
std::string foot_kind(int p) { std::string s; for (const Button &b : buttons(p)) if (at_foot(b)) s += b.layout; return s; }

void bar(float x, float y, float a) { // the console's progress bar and its waiting sign
    picture(named["empty"], x - 106, y - 8, 192, 16, {0, 0, 1, 1}, a);
    const float part = std::clamp(installation.part.load(), 0.0f, 1.0f), phase = float(frames / 2 % 16) / 16;
    picture(named["bar"], x - 106, y - 8, 192 * part, 16, {0, phase, part, 1.0f / 16}, a);
    picture(named["wait"], x + 94, y - 8, 16, 16, {0, float(frames / 2 % 16) / 16, 1, 1.0f / 16}, a);
}

void progress_notice(float a, float size) {
    draw("DlgMask_D_00", {160, 120, a});
    zoom = size;
    draw("Dialog_D_05", {160, 120, a});
    static const char *const steps[] = {"Copiando los archivos...", "Leyendo los archivos...", "Preparando el menú HOME...", "Preparando los programas...", "Instalando FBI..."};
    const int left = installation.left;
    const std::string time = left < 0 ? tr("Calculando el tiempo...") : left > 90 ? tr("Minutos restantes: ") + std::to_string((left + 30) / 60) : tr("Menos de dos minutos");
    char s[256];
    std::snprintf(s, sizeof s, "%s\n%s\n\n%d %%\n%s", tr(steps[installation.step]).c_str(), tr("No apagues el PC.").c_str(), int(installation.part * 100), time.c_str());
    write(s, 160, 92, 290, 140, 4, 2, 17.5f, 21, 1, {20 / 255.f, 20 / 255.f, 20 / 255.f, 1}, a);
    bar(160, 200, a);
    zoom = 1;
}

void lower_screen() {
    draw("Bg_D_00", {160, 120, 1});
    if (page == BOOT) return;
    const float f = float(std::min(change, MOVE)), g = float(MOVE) - f; // g: the same animation played back
    if (page == PREPARE) {
        if (to < 0) progress_notice(notice_at(f), 0.95f + 0.05f * curve(f / MOVE));
        else progress_notice(1 - notice_at(f), 1 + 0.05f * curve(f / MOVE));
    }
    // the old page leaves the way it goes; the new one comes from the other side
    if (page == PREPARE) {}
    else if (to < 0) lower(page, {160, 120 + float(way) * away_at(f), shown_at(f)});
    else if (g > 0) lower(page, {160, 120 - float(way) * away_at(g), shown_at(g)});
    const std::string kind = foot_kind(page);
    if (page == PREPARE) {}
    else if (to < 0) {
        const bool stayed = came_from != BOOT && came_from != PREPARE && foot_kind(came_from) == kind;
        foot(page, stayed ? 0 : away_at(f), stayed ? 1 : shown_at(f), false);
    } else if (foot_kind(to) == kind) foot(page, 0, 1, false), foot(to, 0, curve(float(change) / float(MOVE + EMPTY)), true); // the same buttons: only what they say changes
    else if (g > 0) foot(page, away_at(g), shown_at(g), false);
    if (notice) {
        const float n = float(std::min(notice_frame, MOVE));
        const float o = notice == 1 ? notice_at(n) : 1 - notice_at(n);
        draw("DlgMask_D_00", {160, 120, o});
        zoom = notice == 1 ? 0.95f + 0.05f * curve(n / MOVE) : notice == 2 ? 1 + 0.05f * curve(n / MOVE) : 1 - 0.05f * curve(n / MOVE);
        const auto b = dialog_buttons();
        const int dark = held >= 0 ? held : decided >= 0 && decide_frame < 5 ? decided : -1;
        draw(dark < 0 ? "Dialog_D_02" : "Dialog_D_02." + std::to_string(dark), {160, 120, o}, {{"TextBoxDialog_00", notice_text()}, {"TextBox_00", b[0].label}, {"TextBoxShdw_00", b[0].label}, {"TextBox_01", b[1].label}, {"TextBoxShdw_01", b[1].label}});
        zoom = 1;
    }
}

// the upper screen: a heading that stays while its pages last, and what they say
struct Heading { const char *title, *icon; };
Heading heading(int p) {
    if (p == FILES) return {"Archivos de la consola", "IconAbout"};
    if (p == FBI) return {"Programa FBI", "IconTrans"};
    if (p == HANDHELD) return {"Nintendo DS y DSi", "IconTrans"};
    if (p == WHERE) return {"Carpeta", "IconTrans"};
    if (p == ACCOUNT || p == ACCOUNT_FILES) return {"Amigos y NNID", "IconUser"};
    if (p == PREPARE) return {"Preparación", "IconUpdate"};
    return {nullptr, nullptr};
}
void upper_heading(int p, float a) {
    const Heading h = heading(p);
    if (!h.title) return;
    // icon and title in the middle, together, as the console sets them
    const Text &t = layouts["CommonBG_U_00"].texts[0];
    const float wide = std::min(320.0f, width(decode(tr(h.title)), t.sx)), left = 200 - (wide + 40) / 2;
    draw("CommonBG_U_00", {200, 120, a});
    draw(h.icon, {left + 16, 120 + t.y, a});
    write(h.title, left + 40 + wide / 2, 120 + t.y, wide + 1, t.h, 3, 0, t.sx, t.sy, 0, layouts[h.icon].quads.back().c[3], a);
}
void upper(int p, float a) {
    if (p == LANGUAGE) {
        static const char *const lines[] = {"Select a language.", "Choisissez la langue.", "Elige un idioma.", "Escolha um idioma."};
        for (int i = 0; i < 4; i++) write(lines[i], 253, 41.5f + 52 * float(i), 300, 30, 3, 0, 18.75f, 22.5f, 0, ink, a);
        return;
    }
    if (p == WELCOME || p == READY) {
        draw("TopText_U_00", {200, 120, a}, {{"TextBoxTitle_00", p == WELCOME ? "Instalación de Nativ3DS" : "Instalación terminada"}});
        const int shine = to < 0 ? change % 385 - 359 : -1; // now and then a light crosses the icon
        if (shine >= 0) picture(named["shine"], 160, 63, 80, 80, {0, float(shine) / 26, 1, 1.0f / 26}, a);
        return;
    }
    static const std::map<int, const char *> says = {{FILES, "La consola se prepara con los\narchivos que ya tienes en este PC."},
        {FBI, "Con FBI podrás instalar\nlos juegos que ya tienes."},
        {HANDHELD, "Tus archivos de una\nNintendo DS o Nintendo DSi."},
        {WHERE, "Aquí se guardarán tus juegos,\npartidas y fotos."},
        {ACCOUNT, "Solo se usan para conectarte\ncon los servicios de Nintendo."}, {ACCOUNT_FILES, "Solo se usan para conectarte\ncon los servicios de Nintendo."},
        {PREPARE, "La consola se está preparando.\nEspera un momento."}};
    draw("TextBG_U_00", {200, 120, a});
    picture(named["console"], 200 - 124 * 0.36f, 72, 124 * 0.72f, 128 * 0.72f, {0, 0, 1, 1}, a);
    write(says.at(p), 200, 192, 362, 50, 4, 2, 17.5f, 21, 0, ink, a);
}

void upper_screen() {
    draw("Bg_U_00", {200, 120, 1});
    if (page == BOOT) return;
    const auto same = [](int a, int b) { const char *x = heading(a).title, *y = heading(b).title; return x && y && std::string(x) == y; };
    const float a = to < 0 ? shown_at(float(change)) : shown_at(float(MOVE - change));
    upper_heading(page, same(page, to < 0 ? came_from : to) ? 1 : a);
    if (a > 0) upper(page, a);
}

float black() { // over both screens: the console starting, and starting again
    if (page == BOOT) return 1;
    if (page == LANGUAGE && to < 0 && came_from == BOOT) return std::max(0.0f, 1 - float(change) / 30);
    return 0;
}

void press(int i) { // a button let go over it, as the console does: it stays lit for a moment
    const auto all = notice ? dialog_buttons() : buttons(page);
    if (i < 0 || i >= int(all.size())) return;
    play(all[size_t(i)].sound), decided = i, decide_frame = 0, held = -1;
}
int button_named(const char *label) {
    const auto all = notice ? dialog_buttons() : buttons(page);
    for (size_t i = 0; i < all.size(); i++) if (all[i].label == label || (all[i].layout == label)) return int(i);
    return -1;
}
void accept() { press(notice ? 1 : std::max({button_named("Foot.right"), button_named("Foot.whole")})); }
void cancel() { press(notice ? 0 : button_named("Foot.left")); }

} // namespace

int main(int argc, char **argv) {
    SDL_SetMainReady();
    language = windows_language();
    const std::string option = argc > 1 ? argv[1] : "";
    const char *shots = argc > 2 && option == "--capturas" ? argv[2] : nullptr; // each page into a picture
    const wchar_t *const test = _wgetenv(L"NATIV3DS_TEST");
    if (auto f = find_console_files()) files = *f;
    else if (auto chosen_files = ask_for_console_files(language)) files = *chosen_files;
    else return 0;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) return 1;
    window = SDL_CreateWindow("Nativ3DS", 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    R = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    if (!R) return 1;
    SDL_SetRenderVSync(R, 1);
    Looks looks; // meanwhile, a console being turned on: black
    looks.start(files);
    std::thread search; // the user's own console's identity, if the emulator has it
    search = std::thread([] { Identity i; for (fs::path f = files.titles; f.has_relative_path(); f = f.parent_path()) if (fs::exists(f / "sysdata")) { i.look_in(f); break; }
        SDL_RunOnMainThread([](void *p) { auto *x = static_cast<Identity *>(p); if (!identity.any()) identity = *x; delete x; }, new Identity(i), false); });
    search.detach();
    if (test) where = utf8(fs::path(test)), where_chosen = true;
    int shot = 0;
    if (!shots && !SDL_GPUSupportsShaderFormats(SDL_GPU_SHADERFORMAT_SPIRV, "vulkan")) { // nothing would open afterwards
        static const char *const says[] = {"Hace falta una tarjeta gráfica con Vulkan. Actualiza su controlador y vuelve a abrir el instalador.",
            "A graphics card with Vulkan is needed. Update its driver and open the installer again.",
            "Une carte graphique avec Vulkan est nécessaire. Mettez à jour son pilote, puis rouvrez l'installateur.",
            "É necessária uma placa de vídeo com Vulkan. Atualize o driver e abra o instalador novamente."};
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Nativ3DS", says[windows_language()], window);
        return 1;
    }
    size_t step = 0; int waited = 0, shown_page = -1;
    std::ofstream said;
    if (test) said.open(fs::path(std::wstring(test) + L".txt"));
    SDL_Texture *screen[2];
    for (int i = 0; i < 2; i++) screen[i] = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, int((i ? 320 : 400) * K), int(240 * K)), SDL_SetTextureBlendMode(screen[i], SDL_BLENDMODE_NONE);
    home::SplitView view; home::Backdrop backdrop; home::Picture shown;
    Uint64 last = SDL_GetTicksNS(), owed = 0;
    const auto can_touch = [] { return decided < 0 && (notice ? notice == 1 && notice_frame >= MOVE : still()); };
    const auto touch = [&](float x, float y) {
        float ox, oy, tx, ty;
        SDL_RenderCoordinatesFromWindow(R, x, y, &ox, &oy);
        if (!view.touch_at(ox, oy, tx, ty) || !can_touch()) return -1;
        const auto all = notice ? dialog_buttons() : buttons(page);
        for (size_t i = 0; i < all.size(); i++) { const SDL_FRect r = area(all[i], int(i), notice); if (tx >= r.x && tx < r.x + r.w && ty >= r.y && ty < r.y + r.h) return int(i); }
        return -1;
    };
    int down = -1;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            const bool ready = can_touch();
            if (e.type == SDL_EVENT_QUIT) { if (page == PREPARE && installation.state == 1 && !notice) open_notice(LEAVE); else if (page != PREPARE || installation.state != 1) running = false; }
            else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) { down = held = touch(e.button.x, e.button.y); if (held >= 0) play("touch"); }
            else if (e.type == SDL_EVENT_MOUSE_MOTION && down >= 0) { const int now = touch(e.motion.x, e.motion.y) == down ? down : -1; if (now != held) play(now < 0 ? "touch-out" : "touch-in"); held = now; }
            else if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_LEFT) { if (down >= 0 && held == down) press(down); down = held = -1; }
            else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                if (e.key.key == SDLK_F11) SDL_SetWindowFullscreen(window, !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
                else if (ready && (e.key.key == SDLK_RETURN || e.key.key == SDLK_SPACE)) accept();
                else if (ready && (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_BACKSPACE)) cancel();
                else if (ready && page == ACCOUNT && !notice && (e.key.key == SDLK_UP || e.key.key == SDLK_DOWN)) press(mine ? 1 : 0);
            } else if (e.type == SDL_EVENT_GAMEPAD_ADDED) SDL_OpenGamepad(e.gdevice.which);
            else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && ready) {
                const SDL_GamepadButtonLabel l = SDL_GetGamepadButtonLabel(SDL_GetGamepadFromID(e.gbutton.which), SDL_GamepadButton(e.gbutton.button));
                if (l == SDL_GAMEPAD_BUTTON_LABEL_A || l == SDL_GAMEPAD_BUTTON_LABEL_CROSS || e.gbutton.button == SDL_GAMEPAD_BUTTON_START) accept();
                else if (l == SDL_GAMEPAD_BUTTON_LABEL_B || l == SDL_GAMEPAD_BUTTON_LABEL_CIRCLE) cancel();
                else if (page == ACCOUNT && !notice && (e.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_UP || e.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_DOWN)) press(mine ? 1 : 0);
            }
        }
        const Uint64 now = SDL_GetTicksNS();
        owed = std::min<Uint64>(owed + (now - last), 200'000'000), last = now;
        for (; owed >= 16'666'667; owed -= 16'666'667) { // the console's 60 frames a second, whatever the monitor's
            frames++, change++;
            if (picked < 100) picked++;
            if (page == BOOT && change >= 70 && looks.state) {
                folder = utf8(looks.folder / "looks") + "/";
                if (looks.state == 1 && load()) load_sounds(), go(LANGUAGE);
                else {
                    static const char *const sorry[] = {"No se han podido leer los archivos de tu Nintendo 3DS.", "The files of your Nintendo 3DS could not be read.", "Impossible de lire les fichiers de votre Nintendo 3DS.", "Não foi possível ler os arquivos do seu Nintendo 3DS."};
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Nativ3DS", (std::string(sorry[language]) + "\n\n" + looks.why).c_str(), window);
                    return 1;
                }
            }
            if (!where_chosen) default_folder();
            if (notice && ++notice_frame > MOVE && notice != 1) { const bool yes = notice == 2; notice = 0; answered(yes); }
            if (to >= 0 && change >= MOVE + EMPTY) arrive(to);
            if (page == PREPARE && to < 0 && change > 40 && notice == 0) {
                if (installation.state == 2) play("wait-end"), go(READY);
                if (installation.state == 3) open_notice(FAILED);
            }
            if (finished && decided < 0) running = false;
            if (decided >= 0) {
                const auto all = notice ? dialog_buttons() : buttons(page);
                const Button &b = all[size_t(decided)];
                if (++decide_frame >= (b.layout == "T_OnOff" ? 1 : 6)) { const auto action = b.action; action(); decided = -1; }
            }
            if (test && page != shown_page) said << frames << " page " << (shown_page = page) << std::endl;
            if (test && ++waited == 40) {
                static const std::vector<const char *> labels = {"Français", "Español", "Aceptar", "Seguir", "Atrás", "Seguir", "Seguir", "Seguir", "Seguir", "Seguir", "Seguir", "Cancelar", "Usar mis datos", "Seguir", "Atrás", "Seguir", "Seguir", "Instalar", "Empezar"};
                const auto all = notice ? dialog_buttons() : buttons(page);
                const char *const wanted = step < labels.size() ? labels[step] : "";
                waited = 0;
                if (step == labels.size() || (std::string(wanted) == "Instalar" && notice && std::getenv("NATIV3DS_TEST_PAGES"))) running = false;
                else for (size_t i = 0; i < all.size(); i++) if (all[i].label == wanted && can_touch()) {
                    const SDL_FRect a = area(all[i], int(i), notice);
                    SDL_Event ev{};
                    float x, y;
                    SDL_RenderCoordinatesToWindow(R, view.rect[1].x + (a.x + a.w / 2) * view.rect[1].w / 320, view.rect[1].y + (a.y + a.h / 2) * view.rect[1].h / 240, &x, &y);
                    ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN, ev.button.button = SDL_BUTTON_LEFT, ev.button.x = x, ev.button.y = y;
                    SDL_PushEvent(&ev), ev.type = SDL_EVENT_MOUSE_BUTTON_UP, SDL_PushEvent(&ev);
                    step++, said << "  click " << wanted << (mine ? " (con sus datos)" : "") << std::endl;
                    break;
                }
            }
            feed_music(page != BOOT);
        }
        if (shots && page != BOOT) { // pages still, one after the other
            static const int order[] = {WELCOME, FILES, WHERE, ACCOUNT, ACCOUNT_FILES, ACCOUNT, PREPARE, READY, LANGUAGE, FBI, HANDHELD};
            if (shot >= 11) break;
            page = came_from = order[shot], to = -1, change = shot ? 100 : 372, notice = shot == 5, notice_frame = MOVE, installation.part = 0.42f, installation.left = 754, installation.step = 3, held = shot == 2 ? 0 : -1;
            if (argc > 3) language = std::atoi(argv[3]);
        }
        int w, h;
        SDL_GetRenderOutputSize(R, &w, &h);
        view.update(w, h, true, false);
        for (int i = 0; i < 2; i++) {
            SDL_SetRenderTarget(R, screen[i]);
            i ? lower_screen() : upper_screen();
            if (const float b = black(); b > 0) {
                SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColorFloat(R, 0, 0, 0, b), SDL_RenderFillRect(R, nullptr);
            }
        }
        SDL_SetRenderTarget(R, nullptr);
        SDL_SetRenderDrawColor(R, 0, 0, 0, 255), SDL_RenderClear(R);
        backdrop.draw(R, view, screen[0], screen[1]);
        home::Backdrop::screens(view, [&](int i) { shown.draw(R, screen[i], i, view.rect[i]); });
        if (shots && page != BOOT) {
            SDL_Surface *s = SDL_RenderReadPixels(R, nullptr);
            SDL_SavePNG(s, (std::string(shots) + "/p" + std::to_string(shot++) + ".png").c_str());
            SDL_DestroySurface(s);
        }
        SDL_RenderPresent(R);
    }
    installation.stop = true;
    SDL_HideWindow(window);
    if (installation.state == 1) TerminateProcess(GetCurrentProcess(), 0); // what it started ends with it; the next time goes on from there
    if (installation.thread.joinable()) installation.thread.join();
    if (finished && !test) {
        const fs::path program = fs::u8path(where) / "Nativ3DS.exe";
        STARTUPINFOW s{};
        s.cb = sizeof s;
        PROCESS_INFORMATION p{};
        if (CreateProcessW(program.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, fs::u8path(where).c_str(), &s, &p)) CloseHandle(p.hProcess), CloseHandle(p.hThread);
    }
    SDL_Quit();
    return 0;
}
