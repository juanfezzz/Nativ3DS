// Nativ3DS Launcher: every game in one window, over the colours of the one that is chosen, with the console's icons and sounds. It starts the console
// (Nativ3DS.exe) with the game chosen and meanwhile gives back its window and all its pictures; it returns when the
// console closes. Its pieces are in <dist>/launcher (installer/looks.py --launcher makes them from the user's files).
#include "../installer/sequence.h"
#include "pc.h"
#include "art.h"
#include "mods.h"
#include "saves.h"
#include "portrait.h"
#include "people.h"
#include "qr.h"
#include "../launch_splash.h"
#include "recorder.h"
#include "stand.h"
#include "tune.h"
#include "ui.h"
#include "../installer/handheld_files.h"
#include "../installer/identity.h"
#include "../port_settings.h"
#include "../preparing_time.h"

#include "../discord_presence.h"
#include <SDL3/SDL_main.h>

#include <future>
#include <regex>

namespace {
using library::Game;
using namespace ui;

enum Page { HOME, LIBRARY, PROGRAMS, PHONE, SETTINGS, TABS_, SCREENS = TABS_, PAGES, DETAIL = PAGES }; // the screens' page is reached from the settings and from each game
enum Dialog { NONE, PICTURES, KEYS, SHOTS, SHOT, SIDE_MENU, SIDE_MODS, SIDE_SAVES, SIDE_ACTIVITY, SIDE_INFO, SIDE_SONGS, SIDE_ME, SIDE_FRIENDS } dialog = NONE, closing = NONE; // closing: the side panel that is going away
bool on_side(Dialog d) { return d >= SIDE_MENU; }
bool of_people(Dialog d) { return d >= SIDE_ME; }

std::vector<Game> games;
int language = 5;
bool spanish = true;
std::string tr(const char *es, const char *en) { return spanish ? es : en; }

SDL_Window *window = nullptr;
SDL_Texture *logo = nullptr, *mark = nullptr;
std::map<uint64_t, SDL_Texture *> icons;
SDL_Gamepad *pad = nullptr;
enum Device { KEYBOARD, XBOX, PLAYSTATION, NINTENDO } device = KEYBOARD;

int page = HOME;
uint64_t page_since = 0, selected = 0, asked = 0; // asked: the title to play; ~0: the HOME Menu
bool quit = false, dirty = true;
std::string search, *typed = &search; // typed: what the keyboard on the screen writes
int sorting = 0;
float drift = 0, awake = 0, heading = 0; // what moves slowly behind; heading: to which side the choice went
float scroll[PAGES + 3] = {}, scroll_to[PAGES + 3] = {}, longest[PAGES + 3] = {}; // the last: the gallery and the side panel
uint64_t detail = 0, detail_since = 0, dialog_since = 0, touched = 0, opened_at = 0, aimed = 0, came_detail = 0; // aimed: whose panel it is; detail: the game whose page is open
int came_page = SETTINGS;
uint64_t part_since = 0;
size_t shot = 0;
bool swapped = false;
SDL_Texture *mii = nullptr;
uint64_t face_at = 0; // when it was last looked for
art::Finder finder;
art::Thumbs thumbs;
int picture_kind = 0, went = 1; // went: the page came from the left or from the right
uint64_t dialog_tab = 0;
portrait::Maker painter;
recorder::Recorder listener;
stand::Stand banners;
bool manual_ = false; // what is asked for is its manual
uint64_t wake_at = 0; // something is to change by itself then
people::Friends friends;
info::Book book;
std::string shown_name;
bool name_known = false;
void open_people(Dialog d);
void measure();
void set_page(int p);
void next_page(int d);
void back();
void options();
void game_page();
void open_side(Dialog d, const Game &g);
void open_screens(uint64_t id);
void clock_and_face();
std::string notice;
uint64_t notice_until = 0, scanned_at = 0, scope = 0; // scope: whose settings the screens' page shows, 0: all
pc::Installer installer;
pc::PhoneApp phone_app;
std::map<uint64_t, preparing::Progress> progress;

Game *find(uint64_t id) {
    for (Game &g : games) if (g.id == id) return &g;
    return nullptr;
}
void say(const std::string &s, int ms = 4000) { notice = s, notice_until = SDL_GetTicks() + uint64_t(ms), dirty = true; }
bool on(const char *key, bool first = true) { return library::kept(key, first ? "1" : "0") == "1"; }
std::filesystem::path settings_file() { return library::data() / "settings.ini"; }
std::filesystem::path own_file(uint64_t id) { return library::data() / "per-game" / (native_build::hex(id) + ".ini"); }
bool has_own(uint64_t id) { std::error_code ec; return id && std::filesystem::exists(own_file(id), ec); }

// ---- sounds: the HOME Menu's ----

sequence::Archive archive;
constexpr int VOICES = 5;
SDL_AudioStream *voices[VOICES] = {};
std::map<std::string, std::vector<int16_t>> heard;
bool sounds_on = true;
float loud = 0.6f;
struct Player { // some music that goes on, and comes and goes little by little
    SDL_AudioStream *voice = nullptr;
    std::string playing, making; // what it is
    tune::Tune tune;
    std::future<tune::Tune> next;
    float now = 0;
    bool begun = false, over = false, quick = false; // quick: heard at once, and gone at once
    uint64_t last = 0, ends = 0; // ends: when what sounds once will have been heard whole
};
Player base, song, logo_sound; // the launcher's own, that of the game whose page is open, and what its logo sounds like
uint64_t song_since = 0;
void set_volume() {
    const float all[] = {0.28f, 0.6f, 1.f};
    loud = all[std::clamp(std::atoi(library::kept("volume", "1").c_str()), 0, 2)];
}
void play_sound(const char *name, float soft = 1) {
    if (!sounds_on || !voices[0]) return;
    auto s = heard.find(name);
    if (s == heard.end()) {
        s = heard.emplace(name, archive.play(name, 2)).first;
        int most = 0; // the HOME Menu turns some of them up itself: here all are heard
        for (const int16_t v : s->second) most = std::max(most, std::abs(int(v)));
        if (const float k = most ? std::min(12.f, 6500.f / float(most)) : 1; k > 1) for (int16_t &v : s->second) v = int16_t(float(v) * k);
    }
    if (s->second.empty()) return;
    static const std::vector<int16_t> *in[VOICES] = {};
    static int next = 0;
    int at = -1;
    for (int i = 0; i < VOICES; i++) if (in[i] == &s->second) at = i; // the same one begins again; the others go on
    for (int i = 0; i < VOICES && at < 0; i++) if (!SDL_GetAudioStreamQueued(voices[i])) at = i;
    if (at < 0) at = next++ % VOICES;
    in[at] = &s->second;
    SDL_ClearAudioStream(voices[at]), SDL_SetAudioStreamGain(voices[at], loud * soft);
    SDL_PutAudioStreamData(voices[at], s->second.data(), int(s->second.size() * 2));
}
// wanted: what is to be heard, "" for nothing; make: how it is made, in a thread of its own
void feed(Player &p, const std::string &wanted, float volume, const std::function<tune::Tune()> &make, bool hold = false) { // hold: ready, but not yet
    if (!p.voice) return;
    if (p.next.valid() && p.next.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        tune::Tune t = p.next.get();
        if (p.making == wanted) p.tune = std::move(t), p.playing = p.making, p.begun = p.over = false, SDL_ClearAudioStream(p.voice), dirty = true;
    }
    if (!wanted.empty() && wanted != p.playing && p.now < 0.002f && !p.next.valid()) p.making = wanted, p.playing.clear(), p.next = std::async(std::launch::async, make);
    const bool sounds = !wanted.empty() && wanted == p.playing && !p.tune.all.empty() && !p.over && !hold;
    const float to = sounds ? volume : 0, k = 1 - std::exp(-float(std::min<uint64_t>(SDL_GetTicks() - std::exchange(p.last, SDL_GetTicks()), 100)) / (p.quick ? 70.f : sounds ? 700.f : 260.f));
    if (p.quick && sounds && !p.begun) p.now = to;
    p.now = std::fabs(to - p.now) > 0.003f ? p.now + (to - p.now) * k : to;
    SDL_SetAudioStreamGain(p.voice, p.now);
    if (!sounds && p.now == 0) { if (p.playing != wanted) p.playing.clear(); SDL_PauseAudioStreamDevice(p.voice); return; }
    if (p.playing.empty() || p.tune.all.empty()) return;
    SDL_ResumeAudioStreamDevice(p.voice);
    if (p.begun && p.tune.once) { p.over = SDL_GetTicks() > p.ends; return; } // (by the clock: SDL always keeps a little of it queued)
    if (SDL_GetAudioStreamQueued(p.voice) >= 8 * p.tune.rate) return;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, p.tune.rate};
    if (!p.begun) SDL_SetAudioStreamFormat(p.voice, &spec, nullptr);
    const size_t from = p.begun ? std::min(p.tune.again * 2, p.tune.all.size() / 2) : 0;
    SDL_PutAudioStreamData(p.voice, p.tune.all.data() + from, int((p.tune.all.size() - from) * 2)), p.begun = true;
    if (p.tune.once) SDL_FlushAudioStream(p.voice), p.ends = SDL_GetTicks() + p.tune.all.size() / 2 * 1000 / uint64_t(p.tune.rate) + 120;
}
int own_music() { return std::clamp(std::atoi(library::kept("tune", "2").c_str()), 0, 2); }
bool program_id(uint64_t id);
std::string song_key(uint64_t id) { return "song_" + native_build::hex(id); }
void feed_music() {
    const bool here = SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS;
    static uint64_t of = 0, shown = 0; // shown: shop themes heard so far
    const uint64_t now_of = detail ? detail : page == HOME && !program_id(selected) ? selected : 0; // also in Home, once the choice rests on one
    if (of != now_of) of = now_of, song_since = SDL_GetTicks();
    const Game *g = now_of && on("songs") ? find(now_of) : nullptr;
    const std::string kept_ = g ? library::kept(song_key(g->id)) : "";
    std::string wanted;
    if (g && here && kept_ != "none" && SDL_GetTicks() - song_since > (detail ? 450 : 900)) wanted = native_build::hex(g->id) + kept_;
    else if (g && here && kept_ != "none" && song.playing == native_build::hex(g->id) + kept_) wanted = song.playing; // from Home to its page it goes on
    // as in the HOME Menu: first its logo sounds, and then its song comes
    const std::string its = g && here && SDL_GetTicks() - song_since > 300 ? native_build::hex(g->id) : g && here && logo_sound.playing == native_build::hex(g->id) ? logo_sound.playing : "";
    feed(logo_sound, its, loud * 0.8f, [g = g ? *g : Game{}] { return tune::of_logo(g); });
    const bool sounding = g && here && !(logo_sound.playing == native_build::hex(g->id) && (logo_sound.tune.all.empty() || logo_sound.over));
    feed(song, wanted, loud * 0.42f, [g = g ? *g : Game{}, kept_] { return tune::of_game(g, kept_); }, sounding);
    const bool has = g && !its.empty() && sounding || g && !wanted.empty() && (song.playing != wanted || (!song.tune.all.empty() && !song.over)); // it gives way to a game's
    const int which = own_music();
    if (which == 2 && base.over) shown++; // that one ended: another
    static std::string last;
    if (!base.tune.name.empty()) last = base.tune.name;
    feed(base, which && here && !has ? std::to_string(which) + (which == 2 ? "." + std::to_string(shown) : "") : "", loud * 0.30f, [which, before = last] { return tune::of_console(which, before); });
}

// ---- the list ----

// a program that was being prepared is there, or a new one: its shortcut goes to the desktop, once
void look_for_art() { // all of them, one after another, once there is a key
    if (library::kept("steamgriddb").empty()) return;
    for (const Game &g : games) if (g.kind != library::SYSTEM && g.kind != library::HOMEBREW) finder.ask(g.id, art::names_of(g));
}
void look_for_new() {
    std::set<uint64_t> known = library::kept_ids("known");
    const bool first = library::kept("known").empty(); // what there was before the launcher gets none
    bool changed = first;
    for (const Game &g : games) {
        if (g.kind == library::SYSTEM || known.count(g.id)) continue;
        if (first) { known.insert(g.id); continue; }
        std::string why;
        if (!g.ready && !g.building) native_build::start(g.id, why);
        if (!g.ready) continue;
        known.insert(g.id), changed = true;
        const bool link = on("shortcuts") && pc::make_shortcut(g);
        say(g.name + (link ? tr(" ya está listo. Su acceso directo está en el escritorio.", " is ready. Its shortcut is on the desktop.") : tr(" ya está listo.", " is ready.")), 7000);
    }
    if (changed) library::keep_ids("known", known);
}
void rescan() {
    games = library::scan(language);
    scanned_at = SDL_GetTicks();
    look_for_new(), look_for_art();
    for (Game &g : games)
        if (!g.ready && native_build::building(g.id)) {
            g.building = true;
            if (!progress.count(g.id)) progress[g.id].start(g.id);
        }
    if (!find(selected)) selected = 0;
    dirty = true;
}
std::string lower(std::string s) {
    static const std::pair<const char *, char> plain[] = {{"á", 'a'}, {"é", 'e'}, {"í", 'i'}, {"ó", 'o'}, {"ú", 'u'}, {"ü", 'u'}, {"ñ", 'n'}, {"Á", 'a'}, {"É", 'e'}, {"Í", 'i'}, {"Ó", 'o'}, {"Ú", 'u'}, {"Ñ", 'n'}};
    for (const auto &[from, to] : plain)
        for (size_t p; (p = s.find(from)) != std::string::npos;) s.replace(p, std::strlen(from), 1, to);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return c < 128 ? char(std::tolower(c)) : char(c); });
    return s;
}
bool program_id(uint64_t id) { const Game *g = find(id); return !g || g->kind == library::SYSTEM || g->kind == library::HOMEBREW; }
bool program(const Game &g) { return g.kind == library::SYSTEM || g.kind == library::HOMEBREW; }
std::vector<Game *> shown() {
    std::vector<Game *> v;
    const std::string want = page == LIBRARY ? lower(search) : "";
    for (Game &g : games) {
        if (program(g) != (page == PROGRAMS)) continue;
        if (!want.empty() && lower(g.name).find(want) == std::string::npos && native_build::hex(g.id).find(want) == std::string::npos) continue;
        v.push_back(&g);
    }
    std::stable_sort(v.begin(), v.end(), [](const Game *a, const Game *b) { return lower(a->name) < lower(b->name); });
    if (page == PROGRAMS) std::stable_sort(v.begin(), v.end(), [](const Game *a, const Game *b) { return a->favourite != b->favourite ? a->favourite : a->kind < b->kind; }); // the homebrew before the console's
    if (page == LIBRARY && sorting)
        std::stable_sort(v.begin(), v.end(), [](const Game *a, const Game *b) {
            return sorting == 1 ? a->last > b->last : sorting == 2 ? a->favourite > b->favourite : sorting == 3 ? a->minutes > b->minutes : a->size > b->size;
        });
    return v;
}

// ---- words ----

std::string played_for(uint32_t minutes, bool any = false) {
    if (!minutes) return any ? tr("Menos de 1 min", "Under 1 min") : tr("Sin jugar", "Not played");
    return minutes < 60 ? std::to_string(minutes) + " min" : std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min";
}
std::string last_time(uint32_t last) {
    if (!last) return "";
    const uint32_t days = play_history::minutes_since_2000() / 1440 - std::min(play_history::minutes_since_2000(), last) / 1440;
    if (days == 0) return tr("Hoy", "Today");
    if (days == 1) return tr("Ayer", "Yesterday");
    return days < 60 ? spanish ? "Hace " + std::to_string(days) + " días" : std::to_string(days) + " days ago" : tr("Hace meses", "Months ago");
}
std::string size_text(uint64_t n) {
    char t[32];
    if (n >= 1u << 30) std::snprintf(t, sizeof t, "%.2f GB", double(n) / (1u << 30));
    else std::snprintf(t, sizeof t, "%.0f MB", std::max(1.0, double(n) / (1 << 20)));
    return t;
}
std::string tag_name(int t) {
    const char *es[] = {"Sin etiqueta", "Jugando", "Completado", "Pendiente", "Al 100 %"}, *en[] = {"No label", "Playing", "Completed", "To play", "100 %"};
    return tr(es[t], en[t]);
}

// the console's 48x48 icon, four times as large and smooth
SDL_Surface *enlarged(const std::vector<uint8_t> &b) {
    constexpr int N = 48, K = 4;
    float cubic[K][4];
    for (int i = 0; i < K; i++) {
        const float t = (float(i) + 0.5f) / K - 0.5f, f = t - std::floor(t), a = -0.6f;
        auto w = [&](float x) { x = std::fabs(x); return x < 1 ? ((a + 2) * x - (a + 3)) * x * x + 1 : x < 2 ? ((a * x - 5 * a) * x + 8 * a) * x - 4 * a : 0; };
        for (int j = 0; j < 4; j++) cubic[i][j] = w(f - float(j - 1));
    }
    std::vector<float> wide(size_t(N * K * N * 3));
    auto start = [](int i) { return i / K + (i % K < K / 2 ? -1 : 0); };
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N * K; x++)
            for (int c = 0; c < 3; c++) {
                float v = 0;
                for (int j = 0; j < 4; j++) v += cubic[x % K][j] * float(b[size_t((y * N + std::clamp(start(x) + j - 1, 0, N - 1)) * 4 + c)]);
                wide[size_t((y * N * K + x) * 3 + c)] = v;
            }
    SDL_Surface *s = SDL_CreateSurface(N * K, N * K, SDL_PIXELFORMAT_RGBA32);
    for (int y = 0; y < N * K; y++) {
        auto *p = static_cast<uint8_t *>(s->pixels) + y * s->pitch;
        for (int x = 0; x < N * K; x++, p += 4) {
            for (int c = 0; c < 3; c++) {
                float v = 0;
                for (int j = 0; j < 4; j++) v += cubic[y % K][j] * wide[size_t((std::clamp(start(y) + j - 1, 0, N - 1) * N * K + x) * 3 + c)];
                p[c] = uint8_t(std::clamp(v, 0.f, 255.f));
            }
            p[3] = 255;
        }
    }
    return s;
}
SDL_Texture *icon_of(const Game &g) {
    const auto t = icons.find(g.id);
    if (t != icons.end()) return t->second;
    SDL_Texture *x = nullptr;
    if (g.icon.size() == 48 * 48 * 4) {
        SDL_Surface *s = enlarged(g.icon);
        x = SDL_CreateTextureFromSurface(R, s), SDL_SetTextureScaleMode(x, SDL_SCALEMODE_LINEAR), SDL_DestroySurface(s);
    }
    return icons[g.id] = x;
}
// the colour that is seen most in a game's icon, bright enough to shine
Colour accent_of(const Game &g) {
    static std::map<uint64_t, Colour> all;
    const auto [at, fresh] = all.try_emplace(g.id, rgb(0xFF4553));
    if (!fresh || g.icon.size() != 48 * 48 * 4) return at->second;
    float sum[12][4] = {};
    for (size_t i = 0; i < g.icon.size(); i += 4) {
        const float r = float(g.icon[i]) / 255, gr = float(g.icon[i + 1]) / 255, b = float(g.icon[i + 2]) / 255, hi = std::max({r, gr, b}), lo = std::min({r, gr, b}), d = hi - lo;
        if (hi < 0.2f || d < 0.18f) continue;
        const float h = hi == r ? std::fmod((gr - b) / d + 6, 6.f) : hi == gr ? (b - r) / d + 2 : (r - gr) / d + 4, w = d * d;
        float *s = sum[int(h * 2) % 12];
        s[0] += r * w, s[1] += gr * w, s[2] += b * w, s[3] += w;
    }
    const auto *best = std::max_element(std::begin(sum), std::end(sum), [](const auto &a, const auto &b) { return a[3] < b[3]; });
    if ((*best)[3] < 12) return at->second = rgb(0xDDE3EE);
    Colour c{(*best)[0] / (*best)[3], (*best)[1] / (*best)[3], (*best)[2] / (*best)[3], 1};
    const float k = 1 / std::max({c.r, c.g, c.b});
    c = {c.r * k, c.g * k, c.b * k, 1};
    return at->second = mixed(c, WHITE, 0.18f);
}

void play(const Game &g) {
    if (g.ready) { play_sound("SE_CTR_HOME_START"); asked = g.id; return; }
    std::string why;
    if (native_build::start(g.id, why)) progress[g.id].start(g.id), find(g.id)->building = true, say(tr("Preparando ", "Preparing ") + g.name + tr(". Puedes seguir usando el launcher.", ". You can go on using the launcher."));
    else say(tr("No se puede preparar: falta su instalación.", "It can't be prepared: its files are missing."));
}

// ---- pages ----

constexpr float DOCK = 60;
constexpr int GALLERY = PAGES + 1, SIDE = PAGES + 2;
SDL_FRect seen{}; // the part of the window that scrolls
float margin() { return W < 1000 ? 32 : 60; }

int slot() { return dialog == PICTURES || dialog == SHOTS ? GALLERY : on_side(dialog) ? SIDE : detail ? DETAIL : page; }
void scroller(int p, SDL_FRect view, float tall) {
    seen = view, longest[p] = std::max(0.f, tall - view.h);
    scroll_to[p] = std::clamp(scroll_to[p], 0.f, longest[p]);
    scroll[p] += (scroll_to[p] - scroll[p]) * (1 - std::exp(-12 * float(frame_ms) / 1000));
    if (std::fabs(scroll_to[p] - scroll[p]) < 0.4f) scroll[p] = scroll_to[p];
    else moving = true;
    const float shown_ = ease(-1400 - p, longest[p] > 0 && std::fabs(scroll_to[p] - scroll[p]) > 0.5f ? 1.f : 0.25f, 5); // it steps back once it rests
    if (longest[p] <= 0) return;
    const float h = std::max(40.f, view.h * view.h / tall);
    box({view.x + view.w - 4, view.y + (view.h - h) * scroll[p] / longest[p], 4, h}, 2, rgb(0xFFFFFF, 0.45f * shown_));
}
void begin_clip(SDL_FRect r) {
    const SDL_Rect c{int(r.x), int(r.y), int(r.w), int(r.h)};
    SDL_SetRenderClipRect(R, &c), clip = r;
}
void end_clip() { SDL_SetRenderClipRect(R, nullptr), clip = {0, 0, 1e6f, 1e6f}; }
float edge(SDL_FRect r, SDL_FRect view) { // what leaves the page goes out little by little
    const float over = std::clamp((r.y + r.h * 0.55f - view.y) / (r.h * 0.55f), 0.f, 1.f), under = std::clamp((view.y + view.h - r.y) / r.h, 0.f, 1.f);
    return std::min(over, under * under);
}
float out(float t) { t = std::clamp(t, 0.f, 1.f); return 1 - (1 - t) * (1 - t) * (1 - t); }
float since(uint64_t from, float ms) { // 0 to 1, slower at its end
    const float t = float(SDL_GetTicks() - from) / ms;
    if (t < 1) moving = true;
    return out(t);
}
float arrive(int n, uint64_t from) { // how far the line n has come, each a little after the one before
    const float t = out((float(SDL_GetTicks() - from) - 28.f * float(n)) / 380);
    if (t < 1) moving = true;
    return t;
}
int card_id(uint64_t id) { return 100000 + int(id * 2654435761u >> 8 & 0x3FFFFF); }
struct Under { Dialog d; int focus; float at; };
std::vector<Under> under; // what each window was opened over
void open_dialog(Dialog d, int first = 401) {
    if (on_side(d) && dialog == NONE) put(-1603, 0), closing = NONE;
    under.push_back({dialog, focus, scroll[SIDE]});
    dialog = d, focus = first, dialog_since = SDL_GetTicks();
    if (on_side(d)) scroll[SIDE] = scroll_to[SIDE] = 0;
}

// ---- pictures read in a thread of their own ----

struct Picture { std::future<SDL_Surface *> coming; SDL_Texture *t = nullptr, *soft = nullptr; uint64_t since = 0, used = 0; size_t bytes = 0; bool none = false; };
std::map<std::string, Picture> pictures;
struct Layer { SDL_Texture *t; uint64_t at; float from = 0; };
std::vector<Layer> layers; // what is behind everything, each over the one before
constexpr int SW = 96, SH = 54;
SDL_Surface *softened(SDL_Surface *s, const Colour *tint = nullptr, bool wide = false) { // small and very blurred, never so bright that white letters are lost over it
    const int SW = wide ? 320 : ::SW, SH = wide ? 180 : ::SH, reach = wide ? 3 : 6; // wide: what is in the picture can still be guessed
    SDL_Surface *c = SDL_CreateSurface(SW, SH, SDL_PIXELFORMAT_RGBA32);
    const float k = std::max(float(SW) / float(s->w), float(SH) / float(s->h));
    const SDL_Rect from{int((float(s->w) - SW / k) / 2), int((float(s->h) - SH / k) / 2), int(SW / k), int(SH / k)};
    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND), SDL_FillSurfaceRect(c, nullptr, 0xFF1A1816);
    SDL_BlitSurfaceScaled(s, &from, c, nullptr, SDL_SCALEMODE_LINEAR);
    std::vector<float> a(size_t(SW * SH * 3)), b(a.size());
    for (int i = 0; i < SW * SH; i++)
        for (int q = 0; q < 3; q++) a[size_t(i * 3 + q)] = float(static_cast<uint8_t *>(c->pixels)[i / SW * c->pitch + i % SW * 4 + q]) / 255;
    for (int pass = 0; pass < 6; pass++) {
        const bool across = pass % 2;
        for (int y = 0; y < SH; y++)
            for (int x = 0; x < SW; x++)
                for (int q = 0; q < 3; q++) {
                    float sum = 0;
                    for (int o = -reach; o <= reach; o++) sum += a[size_t(((across ? y : std::clamp(y + o, 0, SH - 1)) * SW + (across ? std::clamp(x + o, 0, SW - 1) : x)) * 3 + q)];
                    b[size_t((y * SW + x) * 3 + q)] = sum / float(2 * reach + 1);
                }
        std::swap(a, b);
    }
    if (tint) // an icon is often white or black: its own colour is given to all of it, stronger at one side
        for (int i = 0; i < SW * SH; i++) {
            float *p = &a[size_t(i * 3)];
            const float x = float(i % SW) / SW, y = float(i / SW) / SH, l = 0.25f + 0.75f * (p[0] * 0.3f + p[1] * 0.59f + p[2] * 0.11f), t = 0.42f + 0.30f * (0.6f * x + 0.4f * (1 - y));
            const float c_[3] = {tint->r, tint->g, tint->b};
            for (int q = 0; q < 3; q++) p[q] += (c_[q] * l - p[q]) * t;
        }
    float mean = 0;
    for (int i = 0; i < SW * SH; i++) mean += (a[size_t(i * 3)] * 0.3f + a[size_t(i * 3 + 1)] * 0.59f + a[size_t(i * 3 + 2)] * 0.11f) / (SW * SH);
    const float dim = std::min(1.25f, (wide ? 0.42f : 0.36f) / std::max(0.02f, mean));
    for (int i = 0; i < SW * SH; i++) {
        const float *p = &a[size_t(i * 3)], l = p[0] * 0.3f + p[1] * 0.59f + p[2] * 0.11f;
        for (int q = 0; q < 3; q++) static_cast<uint8_t *>(c->pixels)[i / SW * c->pitch + i % SW * 4 + q] = uint8_t(255 * std::clamp((l + (p[q] - l) * (wide ? 1.45f : tint ? 0.75f : 1.7f)) * dim, 0.f, wide ? 0.88f : 0.72f));
    }
    return c;
}
void drop(Picture &p) {
    std::erase_if(layers, [&](const Layer &l) { return p.soft && l.t == p.soft; });
    SDL_DestroyTexture(p.t), SDL_DestroyTexture(p.soft);
}
Picture *picture_at(const std::filesystem::path &file, UINT most, bool soft = false) { // soft: only its colours
    const std::string name = native_build::utf8(file) + "|" + std::to_string(most);
    const auto [at, fresh] = pictures.try_emplace(name);
    Picture &p = at->second;
    p.used = SDL_GetTicks();
    if (fresh) p.coming = std::async(std::launch::async, [file, most]() -> SDL_Surface * {
        std::error_code ec;
        if (!std::filesystem::exists(file, ec)) return nullptr;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SDL_Surface *s = art::decode(file, most);
        CoUninitialize();
        return s;
    });
    if (p.coming.valid()) {
        if (p.coming.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return moving = true, nullptr;
        if (SDL_Surface *s = p.coming.get()) {
            if (soft) { SDL_Surface *x = softened(s, nullptr, most == 640); p.soft = SDL_CreateTextureFromSurface(R, x), SDL_SetTextureScaleMode(p.soft, SDL_SCALEMODE_LINEAR), SDL_DestroySurface(x); }
            else p.t = SDL_CreateTextureFromSurface(R, s), SDL_SetTextureScaleMode(p.t, SDL_SCALEMODE_LINEAR), p.bytes = size_t(s->w) * size_t(s->h) * 4;
            SDL_DestroySurface(s);
        }
        p.none = !p.t && !p.soft, p.since = SDL_GetTicks();
    }
    return p.none ? nullptr : &p;
}
void forget_pictures(const std::string &under = "") {
    for (auto i = pictures.begin(); i != pictures.end();) {
        if (!under.empty() && i->first.rfind(under, 0) != 0) { ++i; continue; }
        if (i->second.coming.valid()) if (SDL_Surface *s = i->second.coming.get()) SDL_DestroySurface(s);
        drop(i->second), i = pictures.erase(i);
    }
}
void trim_pictures() { // the ones not seen for longest go first
    size_t all = 0;
    for (const auto &[k, p] : pictures) all += p.bytes;
    while (all > (160u << 20)) {
        auto old = pictures.end();
        for (auto i = pictures.begin(); i != pictures.end(); ++i) if (i->second.bytes && i->second.used + 3000 < SDL_GetTicks() && (old == pictures.end() || i->second.used < old->second.used)) old = i;
        if (old == pictures.end()) return;
        all -= old->second.bytes, drop(old->second), pictures.erase(old);
    }
}
SDL_FRect filling(SDL_Texture *t, SDL_FRect r) { // the part of it that fills r
    float w, h;
    SDL_GetTextureSize(t, &w, &h);
    const float k = std::max(r.w / w, r.h / h);
    return {(w - r.w / k) / 2, (h - r.h / k) / 2, r.w / k, r.h / k};
}
// a program's icon, edge to edge
void cover(const Game &g, SDL_FRect b, float radius, Colour c = {1, 1, 1, 1}) {
    if (SDL_Texture *t = icon_of(g)) image(t, b, radius, c);
    else box(b, radius, rgb(0x2A2D35, c.a)), icon("library", b.x + b.w / 2, b.y + b.h / 2, b.w * 0.4f, faded(GREY, c.a));
}

// ---- behind everything: the chosen game's colours, that drift slowly ----

std::map<uint64_t, SDL_Texture *> soft_icons;
SDL_Texture *vignette = nullptr, *grain = nullptr;
SDL_Texture *soft_icon(const Game &g) {
    const auto [at, fresh] = soft_icons.try_emplace(g.id);
    if (fresh && g.icon.size() == 48 * 48 * 4) {
        const Colour main_ = accent_of(g), tint = std::max({main_.r, main_.g, main_.b}) - std::min({main_.r, main_.g, main_.b}) < 0.15f ? rgb(0x5A78E0) : main_;
        SDL_Surface *s = SDL_CreateSurfaceFrom(48, 48, SDL_PIXELFORMAT_RGBA32, const_cast<uint8_t *>(g.icon.data()), 48 * 4), *b = softened(s, &tint);
        at->second = SDL_CreateTextureFromSurface(R, b), SDL_SetTextureScaleMode(at->second, SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(s), SDL_DestroySurface(b);
    }
    return at->second;
}
SDL_Texture *soft_of(const Game &g) { // its cover's colours, on its own page its wide picture's; its icon's when it has none
    if (g.kind != library::SYSTEM)
        for (const auto &[f, most] : {std::pair{detail || page == HOME ? "hero.img" : "grid.img", !detail && page == HOME ? 640 : 320}, std::pair{detail || page == HOME ? "grid.img" : "hero.img", 320}}) {
            const auto file = art::folder_of(g.id) / f;
            if (const Picture *p = picture_at(file, UINT(most), true); p && p->soft) return p->soft;
            if (pictures[native_build::utf8(file) + "|" + std::to_string(most)].coming.valid()) return nullptr; // it is coming
        }
    return soft_icon(g);
}
// a tall cover: SteamGridDB's, or the console's icon over its own colours
void plain_poster(const Game &g, SDL_FRect b, float radius, Colour c = {1, 1, 1, 1}) {
    const SDL_FRect from{30, 0, 36, 54};
    if (SDL_Texture *t = soft_icon(g)) image(t, b, radius, {std::min(1.f, c.r * 1.25f), std::min(1.f, c.g * 1.25f), std::min(1.f, c.b * 1.25f), c.a}, &from);
    else box(b, radius, rgb(0x2A2D35, c.a));
    box(b, radius, rgb(0xFFFFFF, 0.10f * c.a), rgb(0, 0.28f * c.a));
    const float s = b.w * 0.62f;
    const SDL_FRect i{b.x + (b.w - s) / 2, b.y + (b.h - s) / 2, s, s};
    shadow(i, s * 0.17f, s * 0.2f, 0.42f * c.a, s * 0.05f), cover(g, i, s * 0.17f, c);
}
void poster(const Game &g, SDL_FRect b, float radius, Colour c = {1, 1, 1, 1}) {
    const Picture *p = picture_at(art::folder_of(g.id) / "grid.img", 720);
    const float a = p ? since(p->since, 300) : 0;
    if (a < 1) plain_poster(g, b, radius, c);
    if (p) { const SDL_FRect from = filling(p->t, b); image(p->t, b, radius, faded(c, a), &from); }
}
void make_shades() {
    std::vector<uint32_t> v(128 * 72), n(128 * 128);
    for (int y = 0; y < 72; y++)
        for (int x = 0; x < 128; x++) {
            const float dx = (float(x) - 63.5f) / 64, dy = (float(y) - 33.f) / 40, d = std::sqrt(dx * dx * 0.7f + dy * dy), t = std::clamp((d - 0.35f) / 0.95f, 0.f, 1.f);
            v[size_t(y * 128 + x)] = uint32_t(255 * (0.10f + 0.62f * t * t * (3 - 2 * t))) << 24;
        }
    uint32_t seed = 1;
    for (auto &p : n) seed = seed * 1664525 + 1013904223, p = (seed >> 24) % 4 << 24 | (seed >> 20 & 1 ? 0xFFFFFF : 0); // no bands in the dark colours
    for (auto [t, d, w, h] : {std::tuple{&vignette, &v, 128, 72}, std::tuple{&grain, &n, 128, 128}}) {
        *t = SDL_CreateTexture(R, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
        SDL_UpdateTexture(*t, nullptr, d->data(), w * 4), SDL_SetTextureBlendMode(*t, SDL_BLENDMODE_BLEND), SDL_SetTextureScaleMode(*t, SDL_SCALEMODE_LINEAR);
    }
}
void backdrop(bool again = false) { // again: over the page
    const Game *g = find(detail ? detail : scope ? scope : selected);
    static uint64_t wanted = 0, wanted_since = 0; // only the one where the mouse rests, not all that it passes over
    if (g && g->id != wanted) wanted = g->id, wanted_since = SDL_GetTicks();
    const bool passing = !layers.empty() && !detail && SDL_GetTicks() - wanted_since < 140;
    if (passing) moving = true;
    if (SDL_Texture *t = g && !passing ? soft_of(*g) : nullptr; t && (layers.empty() || layers.back().t != t)) layers.push_back({t, SDL_GetTicks(), page == HOME && !detail ? heading : 0});
    if (layers.size() > 6) layers.erase(layers.begin());
    float &phase = drift; // it drifts while somebody is there, and slows down to a rest
    awake = ease(-1500, SDL_GetTicks() - touched < 12000 ? 1.f : 0.f, 0.8f);
    if (!again) phase += awake * float(frame_ms) / 1000;
    if (awake > 0) moving = true;
    const float dx = std::sin(phase * 0.21f) * W * 0.05f, dy = std::cos(phase * 0.16f) * H * 0.05f;
    size_t whole = 0;
    for (size_t i = 0; i < layers.size(); i++) if (SDL_GetTicks() - layers[i].at > 750) whole = i;
    layers.erase(layers.begin(), layers.begin() + std::ptrdiff_t(whole));
    if (again) fill({0, 0, W, H}, ui::BACK);
    for (const Layer &l : layers) {
        const float t = std::clamp(float(SDL_GetTicks() - l.at) / 750, 0.f, 1.f), a = t * t * (3 - 2 * t);
        if (t < 1) moving = true;
        picture(l.t, {-W * 0.08f + dx + l.from * W * 0.035f * (1 - out(t)), -H * 0.08f + dy, W * 1.16f, H * 1.16f}, {1, 1, 1, a});
    }
    const float calm = ease(-1501, detail ? 0.18f : page == HOME ? 0.10f : page == PROGRAMS ? 0.36f : page == LIBRARY ? 0.18f : 0.38f, 6);
    fill({0, 0, W, H}, rgb(0x08090C, calm));
    picture(vignette, {0, 0, W, H}, {1, 1, 1, page == HOME && !detail ? 0.55f : 0.85f});
    if (const float low = ease(-1502, page == HOME && !detail ? 1.f : 0.f, 6); low > 0.01f) box({0, H * 0.45f, W, H * 0.55f}, 0, rgb(0x08090C, 0), rgb(0x08090C, 0.80f * low));
    const SDL_FRect all{0, 0, W, H};
    SDL_SetTextureAlphaModFloat(grain, opacity), SDL_RenderTextureTiled(R, grain, nullptr, 1 / type::scale, &all);
}
// a sheet of rows and columns, each corner with its own strength
void sheet(SDL_Texture *t, SDL_FRect r, SDL_FRect from, const std::vector<float> &xs, const std::vector<float> &ys, Colour c, const std::function<float(float, float)> &strength) {
    std::vector<SDL_Vertex> v;
    std::vector<int> o;
    float tw = 1, th = 1;
    if (t) SDL_GetTextureSize(t, &tw, &th), SDL_SetTextureColorModFloat(t, 1, 1, 1), SDL_SetTextureAlphaModFloat(t, 1);
    for (const float y : ys) for (const float x : xs) v.push_back({{r.x + r.w * x, r.y + r.h * y}, {c.r, c.g, c.b, c.a * opacity * strength(x, y)}, {(from.x + from.w * x) / tw, (from.y + from.h * y) / th}});
    const int n = int(xs.size());
    for (int y = 0; y + 1 < int(ys.size()); y++) for (int x = 0; x + 1 < n; x++) for (const int q : {0, 1, n + 1, 0, n + 1, n}) o.push_back(y * n + x + q);
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND), SDL_RenderGeometry(R, t, v.data(), int(v.size()), o.data(), int(o.size()));
}

// ---- the buttons' own pictures ----

enum Does { ACCEPT, PAGE, OPTIONS, TABS, MENU, BACK, FILTERS };
float sign_of(int what, float x, float y, bool drawn = true, int half = 0, bool dark = false) { // half: the left or the right one of two; -> its width
    std::string s;
    if (device == KEYBOARD) s = what == ACCEPT ? tr("Intro", "Enter") : what == PAGE ? "F2" : what == OPTIONS ? "F3" : what == TABS ? "Tab" : what == MENU ? "F1" : what == BACK ? "Esc" : half == 1 ? tr("RePág", "PgUp") : tr("AvPág", "PgDn");
    else if (what == TABS || what == FILTERS) {
        const char *l[] = {"LB", "L1", "L", "LT", "L2", "ZL"}, *r[] = {"RB", "R1", "R", "RT", "R2", "ZR"};
        s = (half == 1 ? l : r)[(what == FILTERS ? 3 : 0) + (device == PLAYSTATION ? 1 : device == NINTENDO ? 2 : 0)];
    } else if (what == MENU) s = device == PLAYSTATION ? "Options" : device == NINTENDO ? "+" : "Menu";
    else {
        const int at = what == ACCEPT ? 0 : what == BACK ? 1 : what == PAGE ? 3 : 2; // south, east, west, north on a PC's
        const bool east = (device == NINTENDO) != swapped;
        const int place = east ? at ^ 1 : at;
        const char *xbox[] = {"A", "B", "X", "Y"}, *ps[] = {"\u00D7", "\u25CB", "\u25A1", "\u25B3"}, *ni[] = {"\uE001", "\uE000", "\uE003", "\uE002"};
        s = device == XBOX ? xbox[place] : device == PLAYSTATION ? ps[place] : ni[place];
    }
    const bool glyph = of_the_console(s);
    const float w = glyph ? 22 : std::max(24.f, width(s, 11.5f, true) + 14);
    if (drawn) {
        (void)dark;
        if (!glyph) box({x, y - 12, w, 24}, 7, rgb(0xFFFFFF, 0.16f));
        text(s, x + w / 2, y, glyph ? 23 : 11.5f, WHITE, 0.5f, !glyph);
    }
    return w;
}
// a page's name and what goes with it; it comes in again when it changes
void headline(const std::string &title, const std::string &about, float x, float y, float w, bool star = false) {
    static std::string was;
    static uint64_t at = 0, changed = 0;
    if (title != was) { // changing fast, it stays still
        if (SDL_GetTicks() - changed > 250) at = SDL_GetTicks();
        was = title, changed = SDL_GetTicks();
    }
    const float t = since(at, 320), before_ = opacity, size = W < 1000 ? 30 : 36;
    opacity *= t;
    const std::string s = fit(title, size, w - 40, true);
    const float tw = text(s, x - 14 * (1 - t), y, size, WHITE, 0, true);
    if (star) text("\uE840", x + tw + 14, y + 1, 20, GOLD);
    text(fit(about, 14, w), x - 8 * (1 - t), y + size * 0.62f + 14, 14, GREY);
    opacity = before_;
}

// ---- a game in the grid ----

SDL_FRect cursor_to{};
Colour cursor_colour = WHITE;
void set_favourite(Game &g) {
    g.favourite = !g.favourite, play_sound(g.favourite ? "SE_CTR_HOME_ICON_GRAB" : "SE_CTR_HOME_ICON_RELEASE");
    std::set<uint64_t> f = library::kept_ids("favourites");
    g.favourite ? void(f.insert(g.id)) : void(f.erase(g.id));
    library::keep_ids("favourites", f);
}
void open_detail(Game &g) {
    detail = selected = g.id, detail_since = SDL_GetTicks(), focus = 300, scroll[DETAIL] = scroll_to[DETAIL] = 0;
    finder.ask(g.id, art::names_of(g), true);
    play_sound("SE_CTR_HOME_OPEN_FOLDER");
}
constexpr float ROUND = 18;
void marks(const Game &g, SDL_FRect b) { // over its cover: pinned, being prepared, and which console it is for
    if (g.favourite) box({b.x + 8, b.y + 8, 24, 24}, 12, rgb(0x0B0C10, 0.66f)), text("\uE840", b.x + 20, b.y + 20, 12, GOLD, 0.5f);
    if (g.building) {
        const float t = std::max(6.f, (b.w - 28) * float(progress[g.id].percent) / 100);
        box({b.x + 14, b.y + b.h - 20, b.w - 28, 6}, 3, rgb(0, 0.55f)), box({b.x + 14, b.y + b.h - 20, t, 6}, 3, WHITE);
    }
}
void cell(Game &g, SDL_FRect r, float appear, SDL_FRect view) {
    const int id = card_id(g.id);
    const bool hit = item(id, r, true);
    const bool is = selected == g.id;
    const float h = std::max(0.f, spring(id * 4 + 1, is ? 1.f : 0.f)), p = ease(id * 4 + 2, pressed_on == id ? 1.f : 0.f, 30), was = opacity;
    if (is) cursor_to = r, cursor_colour = accent_of(g);
    opacity *= std::clamp(appear, 0.f, 1.f) * edge(r, view);
    if (opacity > 0.003f) {
        SDL_FRect b = grown(r, 1 + 0.09f * h - 0.05f * p - 0.16f * (1 - appear));
        b.y -= 5 * h - 22 * (1 - appear);
        const float round = ROUND * b.w / r.w;
        shadow(b, round, 20 + 14 * h, 0.34f + 0.14f * h, 5 + 9 * h);
        const float lit = g.ready ? 1.f : 0.45f;
        g.kind == library::SYSTEM ? cover(g, b, round, {lit, lit, lit, 1}) : poster(g, b, round, {lit, lit, lit, 1});
        if (h > 0.01f) box({b.x, b.y, b.w, b.h * 0.55f}, round, rgb(0xFFFFFF, 0.20f * std::min(1.f, h)), rgb(0xFFFFFF, 0)); // light from above
        marks(g, b);
    }
    opacity = was;
    if (!hit) return;
    if (g.kind == library::SYSTEM) play(g);
    else open_detail(g);
}
void grid(SDL_FRect view) { // the cards begin at the page's margin; what is around them is for their light
    const auto list = shown();
    const float gap = W < 1000 ? 20 : 26, w = view.w, least = W < 1000 ? 108 : 126, room = 34;
    const int columns = std::max(1, int((w + gap) / (least + gap)));
    const float cw = (w - gap * float(columns - 1)) / float(columns), ch = cw + gap, hh = cw * 1.5f, rh = hh + gap;
    const int rows = (int(list.size()) + columns - 1) / columns;
    const SDL_FRect in{view.x - room, view.y, view.w + 2 * room, view.h};
    static uint64_t placed = 0;
    if (placed != opened_at) { // it opens where the chosen one is
        placed = opened_at;
        for (size_t i = 0; i < list.size(); i++)
            if (const float y = float(int(i) / columns) * rh; list[i]->id == selected && y + hh + 40 > view.h) scroll[page] = scroll_to[page] = std::min(y - rh * 0.3f, float(rows) * rh - gap + 56 - view.h);
    }
    scroller(page, in, float(rows) * rh - gap + 56);
    begin_clip(in);
    const float t = float(SDL_GetTicks() - page_since);
    if (t < 900) moving = true;
    cursor_to = {};
    int chosen_one = -1;
    auto put_ = [&](size_t i) {
        const int c = int(i) % columns, l = int(i) / columns;
        cell(*list[i], {view.x + float(c) * ch, view.y + 24 + float(l) * rh - scroll[page], cw, hh}, out((t - 24.f * float(c + 2 * std::max(0, l - int(scroll[page] / rh)))) / 380), in);
    };
    for (size_t i = 0; i < list.size(); i++) { // which one it is, before any is drawn: a fast mouse changes it at every frame
        const int id = card_id(list[i]->id);
        const SDL_FRect r{view.x + float(int(i) % columns) * ch, view.y + 24 + float(int(i) / columns) * rh - scroll[page], cw, hh};
        if (by_mouse && !off && inside(r, mouse) && inside(clip, mouse)) focus = id;
    }
    for (const Game *g : list) if (chosen(card_id(g->id))) selected = g->id;
    for (size_t i = 0; i < list.size(); i++) if (list[i]->id == selected) chosen_one = int(i); else put_(i);
    if (cursor_to.w <= 0 && chosen_one >= 0) { // its light goes from one to the next, under it
        const int c = chosen_one % columns, l = chosen_one / columns;
        const SDL_FRect to{view.x + float(c) * ch, view.y + 24 + float(l) * rh - scroll[page], cw, hh};
        static uint64_t of = 0;
        if (of != page_since || t < 60) of = page_since, put(-1301, to.x), put(-1302, to.y + scroll[page]);
        const float x = spring(-1301, to.x, 420, 32), y = spring(-1302, to.y + scroll[page], 420, 32) - scroll[page], was = opacity;
        const bool awake = ::awake > 0; // it breathes for a while, and then rests
        const float beat = awake ? 0.5f + 0.5f * std::sin(float(SDL_GetTicks() - touched) / 420) : 0.5f;
        SDL_FRect b = grown({x, y, cw, hh}, 1.09f);
        b.y -= 5;
        const Colour a = accent_of(*list[size_t(chosen_one)]);
        cursor_colour = {ease(-1303, a.r, 9), ease(-1304, a.g, 9), ease(-1305, a.b, 9), 1};
        opacity *= std::min(edge(to, in), out((t - 150) / 400));
        (void)beat;
        put_(size_t(chosen_one));
        outline({b.x - 6, b.y - 6, b.w + 12, b.h + 12}, ROUND * 1.09f + 6, 3, WHITE);
        opacity = was;
    }
    end_clip();
    if (list.empty()) {
        const float y = view.y + view.h * 0.42f;
        icon("folder", W / 2, y - 34, 76, DIM);
        text(!search.empty() ? tr("No hay nada con ese nombre", "Nothing has that name") : tr("Arrastra aquí tu primer juego", "Drop your first game here"), W / 2, y + 32, 22, WHITE, 0.5f, true);
        if (search.empty()) text(tr("Archivos .cia, .nds, .dsi y .3dsx", ".cia, .nds, .dsi and .3dsx files"), W / 2, y + 62, 14, GREY, 0.5f);
    }
}
std::string about(const Game &g, bool long_ = false) {
    std::string s = library::KIND_NAMES[g.kind];
    if (g.building) return s + "   \u00B7   " + tr("Preparando ", "Preparing ") + std::to_string(int(progress[g.id].percent)) + " %";
    if (g.last) s += "   \u00B7   " + last_time(g.last) + "   \u00B7   " + played_for(g.minutes, true);
    else s += "   \u00B7   " + tr("Sin jugar", "Not played");
    if (g.tag) s += "   \u00B7   " + tag_name(g.tag);
    if (long_) s += "   \u00B7   " + size_text(g.size);
    return s;
}
// words in a line, the chosen one white over a mark that glides; -> the one that was taken, or -1
int words(int first, int mark_id, const std::vector<std::pair<int, std::string>> &all, int now, float x, float y, float end, bool on_focus = false) {
    int taken = -1;
    SDL_FRect mark_at{};
    for (size_t i = 0; i < all.size(); i++) {
        const auto &[k, s] = all[i];
        const float w = width(s, 15, k == now), full = width(s, 15, true);
        if (x + full > end) break;
        const SDL_FRect b{x - 12, y - 17, full + 24, 34};
        const int id = first + k;
        if (item(id, b) || (on_focus && !by_mouse && focus == id && now != k)) taken = int(i);
        const float h = ease(id * 4 + 1, chosen(id) ? 1.f : 0.f, 18);
        box(b, 17, rgb(0xFFFFFF, 0.10f * h));
        text(s, x + (full - w) / 2, y, 15, k == now ? WHITE : mixed(GREY, WHITE, h), 0, k == now);
        if (k == now) mark_at = {x, y + 17, full, 3};
        x += full + 30;
    }
    if (mark_at.w > 0) box({spring(mark_id, mark_at.x, 420, 32), mark_at.y, spring(mark_id - 1, mark_at.w, 420, 32), 3}, 1.5f, RED);
    return taken;
}
// ---- pieces of the pages ----

// a button of the page: with the pad's own button, or a small picture
float act_width(const std::string &label, int, const char *glyph) { return width(label, 16, true) + 52 + (glyph ? 28 : 0); }
bool act(int id, SDL_FRect r, const std::string &label, bool main_ = false, int = -1, const char *glyph = nullptr) {
    const bool hit = item(id, r);
    const float h = ease(id * 4 + 1, chosen(id) ? 1.f : 0.f, 20), g = spring(id * 4 + 1, chosen(id) ? 1.f : 0.f, 420, 20), p = ease(id * 4 + 2, pressed_on == id ? 1.f : 0.f, 30);
    const SDL_FRect b = grown(r, 1 + std::min(0.06f, 9 / r.w) * g - 0.04f * p);
    const float round = b.h / 2;
    if (h > 0.01f) shadow(b, round, 22, 0.30f * h, 8);
    if (main_) {
        box(b, round, mixed(RED, rgb(0xFF1F33), h));
        if (h > 0.01f) outline({b.x - 4, b.y - 4, b.w + 8, b.h + 8}, round + 4, 2.4f, rgb(0xFFFFFF, h));
    } else box(b, round, mixed(rgb(0xFFFFFF, 0.17f), rgb(0xFFFFFF, 1), h));
    const Colour ink = main_ ? WHITE : mixed(WHITE, INK, h);
    const float in = glyph ? 28 : 0, w = width(label, 16, true) + in, x = b.x + (b.w - w) / 2, y = b.y + b.h / 2;
    if (glyph) text(glyph, x + 8 - 2.5f * g, y, 20, ink, 0.5f);
    text(label, x + in, y, 16, ink, 0, true);
    static std::map<int, uint64_t> hits;
    if (hit) hits[id] = SDL_GetTicks();
    if (const auto i = hits.find(id); i != hits.end())
        if (const float t = float(SDL_GetTicks() - i->second) / 420; t < 1) {
            const float o = 16 * out(t);
            moving = true, outline({b.x - o, b.y - o, b.w + 2 * o, b.h + 2 * o}, round + o, 3 * (1 - t) + 0.5f, faded(main_ ? rgb(0xFF5060) : WHITE, 0.7f * (1 - t)));
        }
    if (hit) play_sound("SE_CTR_COMMON_BUTTON");
    return hit;
}
// the logo of a game standing on `bottom`, or its name in large letters; -> where it begins
float name_plate(const Game &g, float x, float bottom, float w, float h, uint64_t from) {
    const Picture *p = picture_at(art::folder_of(g.id) / "logo.img", 900);
    const float t = since(p ? std::max(from, p->since) : from, 420), was = opacity;
    opacity *= t;
    float top;
    if (p) {
        float lw, lh;
        SDL_GetTextureSize(p->t, &lw, &lh);
        const float k = std::min({w / lw, h / lh, 1.2f});
        top = bottom - lh * k;
        const SDL_FRect at{x - 16 * (1 - t), top, lw * k, lh * k};
        for (const float o : {9.f, 5.f, 2.f}) picture(p->t, {at.x - o / 2, at.y + o, at.w + o, at.h}, {0, 0, 0, 0.17f});
        picture(p->t, at);
    } else {
        const float size = W < 1000 ? 34 : 44;
        const auto lines = wrap(g.name, size, w * 1.35f, h > 100 ? 2 : 1);
        top = bottom - float(lines.size()) * size * 1.16f;
        for (size_t i = 0; i < lines.size(); i++) text(lines[i], x - 16 * (1 - t), top + (float(i) + 0.5f) * size * 1.16f, size, WHITE, 0, true);
    }
    opacity = was;
    return top;
}
const library::Played &played_of(uint64_t id) {
    static std::map<uint64_t, library::Played> all;
    static uint64_t at = ~0ull;
    static const library::Played none;
    if (at != scanned_at) at = scanned_at, all = library::played();
    const auto i = all.find(id);
    return i == all.end() ? none : i->second;
}
std::string this_week(const Game &g) {
    const uint32_t now = play_history::minutes_since_2000();
    uint32_t n = 0;
    bool any = false;
    for (const auto &[when, how] : played_of(g.id).sessions) if (when + 7 * 1440 > now) n += how, any = true;
    std::string s = any ? tr("Jugado esta semana: ", "Played this week: ") + (n ? played_for(n) : "1 min") : "";
    if (!g.last) return any ? s : tr("Sin jugar todavía", "Not played yet");
    return s + (any ? "    \u00B7    " : "") + tr("Última partida: ", "Last played: ") + lower(last_time(g.last));
}

void open_shots(const Game &g);
// ---- Home: the chosen game in the middle, and what is being played in a row under it ----

std::vector<Game *> on_home() { // the pinned ones first, then the last played, and the rest if they are few
    std::vector<Game *> v;
    for (Game &g : games) if (!program(g)) v.push_back(&g);
    std::stable_sort(v.begin(), v.end(), [](const Game *a, const Game *b) { return a->favourite != b->favourite ? a->favourite : a->last != b->last ? a->last > b->last : lower(a->name) < lower(b->name); });
    size_t n = 0;
    while (n < v.size() && (n < 10 || ((v[n]->favourite || v[n]->last) && n < 24))) n++;
    v.resize(n);
    return v;
}
void shine(SDL_FRect b, uint64_t from) {
    const float t = (float(SDL_GetTicks() - from) - 160) / 750;
    if (t >= 1) return;
    moving = true;
    if (t <= 0) return;
    const float at = -0.5f + 2.2f * (t * t * (3 - 2 * t));
    std::vector<float> xs, ys;
    for (int i = 0; i <= 20; i++) xs.push_back(float(i) / 20);
    for (int i = 0; i <= 12; i++) ys.push_back(float(i) / 12);
    sheet(nullptr, b, {}, xs, ys, WHITE, [&](float x, float y) {
        const float d = std::fabs(x + 0.45f * y - at) / 0.24f, ex = std::min({x, 1 - x, 0.12f}) / 0.12f, ey = std::min({y, 1 - y, 0.09f}) / 0.09f;
        return d >= 1 ? 0.f : 0.34f * (1 - d) * (1 - d) * std::min(1.f, ex + ey);
    });
}
struct Stage { float logo, buttons, h, w; }; // the middle of the logo's place, where the buttons begin, and the logo's room
// its logo, its name and what is known, each a little after the one before; leaving: the one that goes away
void hero(const Game &g, const Stage &at, uint64_t from, float dir, bool leaving) {
    const float ms = float(SDL_GetTicks() - from), was = opacity;
    auto step = [&](int k) { return leaving ? 1 - out(ms / 190) : out((ms - 55.f * float(k)) / 480); };
    auto aside = [&](float t) { return dir * (leaving ? -34.f : 46.f) * (1 - t); };
    if (ms < 700) moving = true;
    const Picture *p = picture_at(art::folder_of(g.id) / "logo.img", 900);
    const float a = step(0) * (p ? since(p->since, 300) : 1.f), float_ = std::sin(drift * 0.9f) * 3 * awake;
    opacity = was * a;
    if (p) {
        float lw, lh;
        SDL_GetTextureSize(p->t, &lw, &lh);
        const float k = std::min({at.w / lw, at.h / lh, 1.4f}) * (leaving ? 1 : 0.92f + 0.08f * a), w = lw * k, h = lh * k;
        const SDL_FRect r{W / 2 - w / 2 + aside(a), at.logo - h / 2 + float_, w, h};
        for (const float o : {10.f, 5.f, 2.f}) picture(p->t, {r.x - o / 2, r.y + o, r.w + o, r.h}, {0, 0, 0, 0.15f});
        picture(p->t, r);
    } else {
        const float size = W < 1000 ? 38 : 52;
        const auto lines = wrap(g.name, size, std::min(W - 160, 900.f), at.h > 110 ? 2 : 1);
        for (size_t i = 0; i < lines.size(); i++) text(lines[i], W / 2 + aside(a), at.logo + float_ + (float(i) - float(lines.size() - 1) / 2) * size * 1.12f, size, WHITE, 0.5f, true);
    }
    // the console, and its name when the logo doesn't say it in letters
    const float b = step(1), c = step(2), y = at.buttons - 66;
    opacity = was * b;
    const char *const console = library::KIND_NAMES[g.kind];
    const std::string name = p ? fit(g.name, 17, at.w - 40, true) : "";
    const float cw = width(console, 11.5f, true) + 20, nw = name.empty() ? 0 : width(name, 17, true) + 12;
    const float x = W / 2 - (cw + nw) / 2 + aside(b);
    box({x, y - 11, cw, 22}, 11, rgb(0xFFFFFF, 0.14f)), text(console, x + cw / 2, y, 11.5f, WHITE, 0.5f, true);
    if (!name.empty()) text(name, x + cw + 12, y, 17, WHITE, 0, true);
    opacity = was * c, text(this_week(g), W / 2 + aside(c), y + 30, 14, SOFT, 0.5f);
    opacity = was;
}
void home_page() {
    const auto list = on_home();
    const float side = margin();
    if (list.empty()) {
        icon("folder", W / 2, H * 0.42f - 34, 76, DIM);
        text(tr("Arrastra aquí tu primer juego", "Drop your first game here"), W / 2, H * 0.42f + 32, 24, WHITE, 0.5f, true);
        text(tr("Archivos .cia, .nds, .dsi y .3dsx", ".cia, .nds, .dsi and .3dsx files"), W / 2, H * 0.42f + 64, 14, GREY, 0.5f);
        return;
    }
    if (std::none_of(list.begin(), list.end(), [](const Game *g) { return g->id == selected; })) selected = list[0]->id;
    const float ch = std::clamp(H * 0.25f, 140.f, 290.f), cw = std::round(ch / 1.5f), gap = 18, y = H - DOCK - 32 - ch;
    const float all = float(list.size()) * (cw + gap) - gap, start = side + std::max(0.f, (W - 2 * side - all) / 2); // a few stand in the middle
    longest[HOME] = std::max(0.f, all - (W - 2 * side));
    scroll_to[HOME] = std::clamp(scroll_to[HOME], 0.f, longest[HOME]);
    static uint64_t placed = 0;
    // which one it is, before any is drawn
    float shift = spring(-1700, scroll_to[HOME], 170, 25);
    auto place = [&](size_t i) { return SDL_FRect{start + float(i) * (cw + gap) - shift, y, cw, ch}; };
    for (size_t i = 0; i < list.size(); i++) if (by_mouse && !off && inside(place(i), mouse)) focus = card_id(list[i]->id);
    for (const Game *g : list) if (chosen(card_id(g->id))) selected = g->id;
    size_t at = 0;
    for (size_t i = 0; i < list.size(); i++) if (list[i]->id == selected) at = i;
    if (!by_mouse || placed != opened_at) { // it is always seen whole, with some of the next one
        const float x = float(at) * (cw + gap), room = W - 2 * side - cw;
        scroll_to[HOME] = std::clamp(scroll_to[HOME], std::max(0.f, x - room + cw * 0.6f), std::max(0.f, std::min(x, x - cw * 0.6f)));
        scroll_to[HOME] = std::clamp(scroll_to[HOME], 0.f, longest[HOME]);
        if (placed != opened_at) placed = opened_at, put(-1700, shift = scroll_to[HOME]);
        if (std::fabs(scroll_to[HOME] - shift) > 0.5f) moving = true;
    }
    Game &g = *list[at];

    // the one in the middle changes once the choice rests: the old one leaves to a side and the new one comes from the other
    static uint64_t shows = 0, came = 0, left = 0, left_at = 0, wanted = 0, wanted_at = 0, page_ = 0;
    static size_t shows_at = 0;
    const uint64_t now = SDL_GetTicks();
    if (wanted != g.id) wanted = g.id, wanted_at = now;
    if (page_ != page_since) page_ = page_since, shows = g.id, shows_at = at, came = now, left = 0, heading = 0;
    if (shows != g.id) {
        moving = true;
        if (now - wanted_at > 90) heading = at > shows_at ? 1.f : -1.f, left = shows, left_at = now, shows = g.id, shows_at = at, came = now + 70;
    }
    const float label = y - 50, from = 96, end = label - 26;
    const float lh = std::clamp((end - from) - 182, 56.f, 200.f), block = lh + 44 + 58 + 52, top = from + std::max(0.f, (end - from - block) / 2);
    const float aside_w = W >= 1180 ? std::clamp(W * 0.285f, 290.f, 580.f) : 0; // the console's banner at the left, the user's pictures at the right
    const Stage s{top + lh / 2, top + lh + 44 + 58, lh, std::min({W * 0.62f, 620.f, W - 2 * (side + aside_w + 22)})};
    if (const Game *l = find(left); l && now - left_at < 190) hero(*l, s, left_at, heading, true);
    if (const Game *n = find(shows)) hero(*n, s, std::min(came, now), heading, false);

    const float in = out((float(now - page_since) - 160) / 420), was = opacity;
    if (in < 1) moving = true;
    opacity *= in;
    const std::string second = tr("Página del juego", "Game page"), first = g.ready ? tr("Jugar", "Play") : tr("Preparar", "Prepare");
    const float bw = act_width(second, PAGE, "i"), aw = g.building ? 240 : act_width(first, ACCEPT, "i") + 24, by = s.buttons + 14 * (1 - in);
    float x = W / 2 - (aw + 14 + bw) / 2;
    if (g.building) {
        auto &p = progress[g.id];
        text(tr("Preparando ", "Preparing ") + std::to_string(int(p.percent)) + " %", x, by + 16, 15, WHITE, 0, true), text(p.time_left(spanish), x + aw, by + 16, 13, GREY, 1);
        box({x, by + 36, aw, 6}, 3, GLASS), box({x, by + 36, std::max(6.f, aw * float(p.percent) / 100), 6}, 3, WHITE);
    } else if (act(320, {x, by, aw, 52}, first, true, ACCEPT, "\uF5B0")) play(g);
    if (act(321, {x + aw + 14, by, bw, 52}, second, false, PAGE, "\uE946")) open_detail(g);
    static uint64_t taken_of = 0, taken_at = 0, turned = 0;
    static std::vector<std::filesystem::path> taken;
    static size_t turn = 0;
    if (taken_of != shows || taken_at != scanned_at) { if (taken_of != shows) turn = 0, turned = now; taken_of = shows, taken_at = scanned_at, taken = mods::pictures(shows); if (taken.size() > 8) taken.resize(8); }
    if (const Game *of_ = find(shows); of_ && !taken.empty() && W >= 1180) { // its own pictures, at a side, one after another
        if (taken.size() > 1 && now - turned > 4500) turn = (turn + 1) % taken.size(), turned = now;
        if (taken.size() > 1) wake_at = turned + 4510;
        turn = std::min(turn, taken.size() - 1);
        const float pw = std::clamp(W * 0.17f, 200.f, 330.f), ph = pw * 0.6f, t = out((float(now - came) - 260) / 460), was_o = opacity;
        const SDL_FRect r{W - side - pw + 40 * (1 - t), (s.logo + s.buttons) / 2 - ph / 2, pw, ph};
        const bool hit = item(322, r);
        const float h = spring(322 * 4 + 1, chosen(322) ? 1.f : 0.f, 300, 22);
        const SDL_FRect b = grown(r, 1 + 0.05f * h);
        if (t < 1) moving = true;
        opacity *= t, shadow(b, 16, 24, 0.42f, 8), box(b, 16, rgb(0x14161D));
        const float turn_t = out(float(now - turned) / 500);
        for (const auto &[i, a] : {std::pair{(turn + taken.size() - 1) % taken.size(), 1.f}, std::pair{turn, turn_t}})
            if (const Picture *p = a > 0 && (i == turn || turn_t < 1) ? picture_at(taken[i], 520) : nullptr) {
                float tw, th;
                SDL_GetTextureSize(p->t, &tw, &th);
                const SDL_FRect from{0, 0, tw, std::min(th, tw * 0.6f)}; // the upper screen
                image(p->t, b, 16, {1, 1, 1, a * since(p->since, 260)}, &from);
            }
        if (turn_t < 1) moving = true;
        outline(b, 16, chosen(322) ? 2.6f : 1.2f, chosen(322) ? WHITE : rgb(0xFFFFFF, 0.25f));
        text("\uE722", b.x + 9, b.y + b.h + 18, 15, SOFT, 0.5f), text(tr("Tus capturas", "Your pictures"), b.x + 24, b.y + b.h + 18, 13, SOFT, 0, true);
        for (size_t i = 0; taken.size() > 1 && i < taken.size(); i++) box({b.x + b.w - float(taken.size() - i) * 11, b.y + b.h + 15, 6, 6}, 3, i == turn ? WHITE : rgb(0xFFFFFF, 0.3f));
        opacity = was_o;
        if (hit) open_shots(*of_);
    }
    if (const Game *of_ = find(shows); of_ && aside_w > 0 && of_->kind != library::NDS && of_->kind != library::HOMEBREW) {
        const bool here = std::getenv("NATIV3DS_LAUNCHER_TEST") || SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS;
        if (SDL_Texture *t3 = banners.of(R, of_->id, tune::folder_of(*of_) / "banner.bin", language, int(std::min(aside_w * 1.15f / pixel, 620.f)), here)) {
            const float a = out((float(now) - float(std::max(came, banners.since))) / 420), o = opacity * a, room = label - 14 - 84, bw_ = std::min(aside_w, room * banners.shape), bh_ = bw_ / banners.shape; // under the pages, over the covers
            if (a < 1) moving = true;
            SDL_SetTextureColorModFloat(t3, o, o, o), SDL_SetTextureAlphaModFloat(t3, o);
            const SDL_FRect r{side + (aside_w - bw_) / 2 - 40 * (1 - a), std::clamp((s.logo + s.buttons) / 2 - bh_ / 2, 84.f, std::max(84.f, label - 14 - bh_)), bw_, bh_};
            SDL_RenderTexture(R, t3, nullptr, &r);
        }
    }
    text(tr("Seguir jugando", "Keep playing"), start, label + 6, 17, WHITE, 0, true);
    opacity = was;

    auto card = [&](size_t i) {
        Game &c = *list[i];
        const int id = card_id(c.id);
        const SDL_FRect r = place(i);
        const bool hit = item(id, r, true);
        const float h = std::max(0.f, spring(id * 4 + 1, i == at ? 1.f : 0.f, 300, 21)), p = ease(id * 4 + 2, pressed_on == id ? 1.f : 0.f, 30);
        if (r.x < W + 60 && r.x + r.w > -60) {
            const float t = out((float(SDL_GetTicks() - page_since) - 120 - 40.f * std::max(0.f, (r.x - start) / (cw + gap))) / 520), before_ = opacity;
            if (t < 1) moving = true;
            opacity *= t;
            SDL_FRect b = grown(r, (1 + 0.10f * h - 0.04f * p) * (0.9f + 0.1f * t));
            b.y -= 6 * h - 56 * (1 - t), b.x += spring(id * 4 + 3, i < at ? -9.f : i > at ? 9.f : 0.f, 260, 24); // the others make room for it
            const float round = 14 * b.w / r.w, lit = c.ready ? 0.90f + 0.10f * std::min(1.f, h) : 0.45f;
            shadow(b, round, 18 + 16 * h, 0.32f + 0.14f * h, 5 + 9 * h);
            poster(c, b, round, {lit, lit, lit, 1});
            if (i == at) shine(b, wanted_at);
            marks(c, b);
            opacity = before_;
        }
        if (hit) by_mouse ? open_detail(c) : play(c);
    };
    for (size_t i = 0; i < list.size() && !detail; i++) if (i != at) card(i);
    if (detail) return;
    card(at);
    // one frame, that goes from cover to cover
    static uint64_t of = 0;
    const float to = float(at) * (cw + gap);
    if (of != page_since) of = page_since, put(-1710, to);
    const float rx = spring(-1710, to, 380, 29), far_ = std::min(1.f, std::fabs(to - rx) / (cw + gap)), t = out((float(SDL_GetTicks() - page_since) - 420) / 300), was_ = opacity;
    SDL_FRect f = grown({start + rx - shift, y, cw, ch}, 1.10f - 0.05f * far_);
    f.y -= 6, opacity *= t;
    outline({f.x - 6, f.y - 6, f.w + 12, f.h + 12}, 14 * 1.1f + 6, 3, WHITE), opacity = was_;
}

std::filesystem::path console_settings() { return native_build::dist() / "userdata" / "settings.ini"; }

// ---- Discord: what is being done here ----

void discord_now(bool changed = false) {
    static uint64_t seen_ = ~0ull;
    static int64_t from = int64_t(std::time(nullptr));
    static bool started = false;
    if (std::getenv("NATIV3DS_LAUNCHER_TEST")) return;
    if (changed || !started) {
        const bool wanted = library::line_of(console_settings(), "discord") != "0";
        if (!started && !wanted) return;
        if (!std::exchange(started, true)) discord_presence::start("1579937398182121667", nullptr); // Nativ3DS' (host_main.cpp)
        discord_presence::show(wanted), seen_ = ~0ull;
    }
    const uint64_t now = detail ? detail : uint64_t(page) + 1;
    if (now == seen_) return;
    seen_ = now;
    discord_presence::Activity a;
    const Game *g = find(detail);
    a.details = g ? tr("Mirando ", "Looking at ") + g->name : page == PROGRAMS ? tr("En sus programas", "In the programs") : page == SETTINGS || page == SCREENS ? tr("En los ajustes", "In the settings") : tr("Eligiendo un juego", "Choosing a game");
    a.name = a.large_text = "Nativ3DS Launcher", a.large_image = discord_presence::LOGO, a.started = from;
    discord_presence::set(a);
}

// ---- the files of the user's own console, for its friends and its account: into Nativ3DS' folder, and nowhere else ----

std::filesystem::path identity_folder() {
    if (const char *t = std::getenv("NATIV3DS_IDENTITY"); t && *t) return std::filesystem::u8path(t); // tests
    const std::string own = library::line_of(console_settings(), "identity_dir");
    return own.empty() ? places::identity() : std::filesystem::u8path(own);
}
void keep_mac(const std::string &all) {
    std::string mac;
    for (const char c : all) if (std::isxdigit(static_cast<unsigned char>(c))) mac += char(std::tolower(static_cast<unsigned char>(c)));
    if (mac.size() < 12) return;
    if (std::getenv("NATIV3DS_IDENTITY")) return;
    library::write_line(console_settings(), "console_mac", mac.substr(0, 12));
}
std::atomic<bool> taking{false};
void take_friend_files(const std::filesystem::path &from) { // a folder, or one of the files
    if (taking.exchange(true)) return;
    say(tr("Buscando los archivos de tu consola…", "Looking for your console's files…"), 20000);
    std::thread([from, to = identity_folder()] {
        std::error_code ec;
        friend_files::Identity found;
        found.look_in(std::filesystem::is_directory(from, ec) ? from : from.parent_path());
        const bool any = found.any() || !found.mac.empty(), copied = any && found.copy_into(to);
        std::string mac;
        if (copied && !found.mac.empty()) { std::ifstream f(found.mac, std::ios::binary); std::getline(f, mac); }
        if (copied && !found.otp.empty()) { // the certificate is inside it: opened here, with the user's own keys
            const auto root = places::source_tree(native_build::dist());
            const auto python = root / "build/p/python/python.exe";
            std::filesystem::path keys;
            for (const auto &k : places::keys("aes_keys.txt", "HOME_AES_KEYS")) if (keys.empty() && std::filesystem::exists(k, ec)) keys = k;
            for (const auto &[script, source] : {std::pair{"decrypt_otp.py", "otp.mem"}, std::pair{"ctcert.py", "otp.bin"}}) {
                if (keys.empty() || !std::filesystem::exists(python, ec) || !std::filesystem::exists(to / source, ec)) break;
                if (script == std::string("ctcert.py") && !found.certificate.empty()) break; // it was given
                if (const HANDLE h = pc::run(L"\"" + python.wstring() + L"\" \"" + (root / "tools" / script).wstring() + L"\" \"" + (to / source).wstring() + L"\" --keys \"" + keys.wstring() + L"\"", CREATE_NO_WINDOW))
                    WaitForSingleObject(h, 60000), CloseHandle(h);
            }
        }
        struct Said { bool any, copied; std::string mac; };
        SDL_RunOnMainThread([](void *p) {
            const std::unique_ptr<Said> s(static_cast<Said *>(p));
            taking = false, dirty = true;
            if (!s->mac.empty()) keep_mac(s->mac);
            play_sound(s->copied ? "SE_CTR_COMMON_OK" : "SE_CTR_COMMON_ERROR");
            say(s->copied ? tr("Archivos añadidos. Se usarán la próxima vez que abras la consola.", "Files added. They will be used the next time the console opens.")
                : s->any  ? tr("No se pudieron copiar los archivos.", "The files could not be copied.")
                          : tr("En esa carpeta no hay archivos de tu consola.", "That folder has none of your console's files."), 7000);
        }, new Said{any, copied, mac}, false);
    }).detach();
}
// ---- the BIOSes of a DS and a DSi and the DSi's NAND: DS games run without them, those of a DSi don't ----

HandheldFiles bioses;
void look_for_bioses() { // where a DS game looks (ds/dsi_mode.h): the folders with "bios" in their name; the first one's stay
    std::vector<std::filesystem::path> all;
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator(native_build::dist(), ec)) {
        std::wstring n = e.path().filename().wstring();
        for (wchar_t &c : n) c = wchar_t(std::towlower(c));
        if (std::error_code e2; n.find(L"bios") != n.npos && e.is_directory(e2)) all.push_back(e.path());
    }
    std::sort(all.rbegin(), all.rend());
    bioses = {};
    for (const auto &f : all) bioses.look_in(f);
}
void take_bioses(const std::filesystem::path &from) { // a folder, or one of the files
    if (taking.exchange(true)) return;
    say(tr("Buscando los archivos de DS y DSi…", "Looking for the DS and DSi files…"), 60000);
    std::thread([from, had = bioses] {
        std::error_code ec;
        HandheldFiles found;
        found.look_in(std::filesystem::is_directory(from, ec) ? from : from.parent_path());
        const bool any = found.any();
        const auto to = native_build::dist() / "bios";
        if (std::filesystem::equivalent(from, to, ec)) found = {}; // they are there already
        bool copied = any && found.copy_to(native_build::dist());
        if (copied && !found.nand.empty() && !had.nand.empty()) { // another DSi's: DS games work on a copy, which is made again; the one before is kept beside it
            const auto day = std::to_string(std::time(nullptr));
            for (const char *n : {"dsi-nand.bin", "dsi-nand-2.bin"})
                if (const auto old = library::data() / "ds" / n; std::filesystem::exists(old, ec)) std::filesystem::rename(old, old.string() + ".before-" + day, ec);
        }
        SDL_RunOnMainThread([](void *p) {
            const int how = int(reinterpret_cast<intptr_t>(p));
            taking = false, dirty = true, look_for_bioses();
            play_sound(how == 2 ? "SE_CTR_COMMON_OK" : "SE_CTR_COMMON_ERROR");
            say(how == 2 ? tr("Archivos añadidos. Se usarán en el próximo juego de DS.", "Files added. The next DS game will use them.") : how == 1 ? tr("No se pudieron copiar los archivos.", "The files could not be copied.")
                         : tr("En esa carpeta no hay BIOS de DS ni de DSi.", "That folder has no BIOS of a DS or a DSi."), 7000);
        }, reinterpret_cast<void *>(intptr_t(copied ? 2 : any ? 1 : 0)), false);
    }).detach();
}
void ask_for_bioses() {
    SDL_ShowOpenFolderDialog([](void *, const char *const *list, int) {
        if (list && list[0]) SDL_RunOnMainThread([](void *p) { const std::unique_ptr<std::string> s(static_cast<std::string *>(p)); take_bioses(std::filesystem::u8path(*s)); }, new std::string(list[0]), false);
    }, nullptr, window, nullptr, false);
}

void ask_for_folder() {
    SDL_ShowOpenFolderDialog([](void *, const char *const *list, int) {
        if (list && list[0]) SDL_RunOnMainThread([](void *p) { const std::unique_ptr<std::string> s(static_cast<std::string *>(p)); take_friend_files(std::filesystem::u8path(*s)); }, new std::string(list[0]), false);
    }, nullptr, window, nullptr, false);
}

// ---- installing: chosen from a window, or dropped on this one ----

void install_these(const std::vector<std::filesystem::path> &all) {
    int n = 0;
    std::string name;
    for (const auto &f : all) if (pc::Installer::takes(f)) installer.add(f), n++, name = native_build::utf8(f.filename());
    if (n) play_sound("SE_CTR_HOME_NEWAPP_DIALOG"), say(n == 1 ? tr("Instalando ", "Installing ") + name : tr("Instalando ", "Installing ") + std::to_string(n) + tr(" archivos", " files"));
    else play_sound("SE_CTR_COMMON_ERROR"), say(tr("Solo se instalan archivos .cia, .nds, .dsi y .3dsx.", "Only .cia, .nds, .dsi and .3dsx files can be installed."));
}
void ask_for_games() {
    static const SDL_DialogFileFilter kinds[] = {{"Nintendo 3DS / DS (.cia, .3dsx, .nds, .dsi)", "cia;3dsx;nds;dsi"}};
    SDL_ShowOpenFileDialog([](void *, const char *const *list, int) {
        if (!list || !list[0]) return;
        auto *all = new std::vector<std::filesystem::path>;
        for (; *list; list++) all->push_back(std::filesystem::u8path(*list));
        SDL_RunOnMainThread([](void *p) { const std::unique_ptr<std::vector<std::filesystem::path>> v(static_cast<std::vector<std::filesystem::path> *>(p)); install_these(*v); }, all, false);
    }, nullptr, window, kinds, 1, nullptr, true);
}
float install_width() { return width(tr("Instalar", "Install"), 14, true) + 62; }
void install_button(float x, float y) { // at the head of the games and of the programs
    const SDL_FRect b{x, y - 20, install_width(), 40};
    const bool hit = item(32, b);
    const float h = ease(32 * 4 + 1, chosen(32) ? 1.f : 0.f, 18), g = spring(32 * 4 + 2, chosen(32) ? 1.f : 0.f, 420, 18);
    const SDL_FRect big = grown(b, 1 + 0.04f * g);
    box(big, 20, mixed(rgb(0xFFFFFF, 0.92f), WHITE, h));
    if (h > 0.01f) outline({big.x - 4, big.y - 4, big.w + 8, big.h + 8}, 24, 2.4f, rgb(0xFFFFFF, h));
    text("\uF018", big.x + 25, y, 17, RED, 0.5f), text(tr("Instalar", "Install"), big.x + 42, y, 14, INK, 0, true);
    if (hit) play_sound("SE_CTR_COMMON_BUTTON"), ask_for_games();
}

// what can be done with all of them: look for one, and their order
void library_page(SDL_FRect r) {
    const char *es[] = {"Nombre", "Recientes", "Favoritos", "Más jugados", "Espacio"}, *en[] = {"Name", "Recent", "Favourites", "Most played", "Size"};
    const auto list = shown();
    if (!list.empty() && std::none_of(list.begin(), list.end(), [](const Game *g) { return g->id == selected; })) selected = list[0]->id;
    const Game *g = list.empty() ? nullptr : find(selected);
    const std::string order = tr(es[sorting], en[sorting]);
    const float y = r.y + 20, sw = width(order, 14, true) + 60, search_w = search.empty() ? 0 : std::min(200.f, width(search, 14) + 16);
    headline(g ? g->name : tr("Biblioteca", "Library"), g ? about(*g) : tr("Tus juegos", "Your games"), r.x, y, r.w - sw - search_w - install_width() - 100, g && g->favourite);
    install_button(r.x + r.w - install_width(), y);
    const SDL_FRect s{r.x + r.w - sw - install_width() - 10, y - 20, sw, 40}, f{s.x - 54 - search_w, y - 20, 44 + search_w, 40};
    if (item(31, s)) sorting = (sorting + 1) % 5, library::keep("sort", std::to_string(sorting)), scroll_to[LIBRARY] = 0, page_since = SDL_GetTicks(), play_sound("SE_CTR_COMMON_TOGGLE");
    if (item(30, f)) typed = &search, open_dialog(KEYS, 411), play_sound("SE_CTR_COMMON_BUTTON");
    for (const auto &[id, b] : {std::pair{31, s}, std::pair{30, f}}) {
        const float h = ease(id * 4 + 1, chosen(id) ? 1.f : 0.f, 18);
        const SDL_FRect big = grown(b, 1 + 0.03f * spring(id * 4 + 1, chosen(id) ? 1.f : 0.f));
        box(big, 20, rgb(0xFFFFFF, 0.14f + 0.16f * h));
    }
    text("\uE8CB", s.x + 24, y, 15, SOFT, 0.5f), text(order, s.x + 42, y, 14, WHITE, 0, true);
    text("\uE721", f.x + 22, y, 15, SOFT, 0.5f);
    if (!search.empty()) text(fit(search, 14, search_w - 8), f.x + 40, y, 14);
    grid({r.x, r.y + 84, r.w, r.h - 84});
}

// ---- Programs: the homebrew and the console's own, and what each one is ----

struct Said { std::string about, maker; }; // by its own icon file
const Said &said_by(const Game &g) {
    static std::map<uint64_t, Said> all;
    const auto [at, fresh] = all.try_emplace(g.id);
    if (!fresh) return at->second;
    const auto s = library::bytes_of((g.kind == library::SYSTEM ? native_build::dist() / "system-apps" / native_build::hex(g.id) : native_build::title_folder(g.id)) / "icon.bin");
    if (s.size() < 0x2008) return at->second;
    auto words_ = [&](size_t from, int n) {
        std::string t;
        for (const int l : {language, 1}) {
            uint16_t u[0x80];
            std::memcpy(u, s.data() + 8 + size_t(l & 15) * 0x200 + from, size_t(n) * 2);
            if (t.empty()) t = title_identity::utf8_of(u, n);
        }
        for (char &c : t) if (c == '\n' || c == '\r') c = ' ';
        return t;
    };
    at->second = {words_(0x80, 0x80), words_(0x180, 0x40)};
    if (lower(at->second.about) == lower(g.name)) at->second.about.clear();
    return at->second;
}
void programs_page(SDL_FRect r) {
    const auto list = shown();
    const float pw = W < 1000 ? 250 : 320, gap = W < 1000 ? 14 : 18, w = r.w - pw - 34;
    headline(tr("Programas", "Programs"), tr("Homebrew y aplicaciones de la consola", "Homebrew and the console's own applications"), r.x, r.y + 20, w - install_width() - 20);
    install_button(r.x + w - install_width(), r.y + 20);
    if (list.empty()) return;
    if (std::none_of(list.begin(), list.end(), [](const Game *g) { return g->id == selected; })) selected = list[0]->id;
    const int columns = std::max(2, int((w + gap) / ((W < 1000 ? 118 : 138) + gap)));
    const float cw = (w - gap * float(columns - 1)) / float(columns), ch = cw * 1.10f, ms = float(SDL_GetTicks() - page_since);
    const SDL_FRect view{r.x - 24, r.y + 84, w + 48, r.h - 84};
    scroller(PROGRAMS, {view.x, view.y, view.w - 6, view.h}, float((int(list.size()) + columns - 1) / columns) * (ch + gap) + 40);
    begin_clip(view);
    if (ms < 1200) moving = true;
    for (size_t i = 0; i < list.size(); i++) {
        Game &g = *list[i];
        const int id = card_id(g.id), c = int(i) % columns, l = int(i) / columns;
        const SDL_FRect b{r.x + float(c) * (cw + gap), view.y + 18 + float(l) * (ch + gap) - scroll[PROGRAMS], cw, ch};
        const bool hit = item(id, b, true);
        if (!by_mouse && chosen(id)) selected = g.id; // the mouse passes over others on its way to the panel: it chooses with a press
        const bool is = selected == g.id;
        if (hit) { if (is) play(g); else selected = g.id, play_sound("SE_CTR_COMMON_SCROLL_LIST"); }
        if (b.y > view.y + view.h || b.y + b.h < view.y) continue;
        const float t = out((ms - 26.f * float(c + 2 * l)) / 420), h = std::max(0.f, spring(id * 4 + 1, is ? 1.f : 0.f, 320, 20)), o = ease(id * 4 + 3, chosen(id) ? 1.f : 0.f, 18), p = ease(id * 4 + 2, pressed_on == id ? 1.f : 0.f, 30), was = opacity;
        opacity *= t * edge(b, view);
        SDL_FRect big = grown(b, (1 + 0.04f * h - 0.04f * p) * (0.92f + 0.08f * t));
        big.y += 24 * (1 - t);
        const float s = cw * 0.70f * (1 + 0.07f * h);
        const SDL_FRect pic{big.x + (big.w - s) / 2, big.y + cw * 0.42f - s / 2 - 3 * h, s, s};
        const float lit = g.ready ? 1.f : 0.45f;
        shadow(pic, s * 0.22f, 16 + 12 * h, 0.32f + 0.12f * h, 5 + 6 * h), cover(g, pic, s * 0.22f, {lit, lit, lit, 1});
        if (o > 0.01f && !is) outline({pic.x - 5, pic.y - 5, pic.w + 10, pic.h + 10}, s * 0.22f + 5, 2.4f, rgb(0xFFFFFF, 0.5f * o));
        if (h > 0.02f) outline({pic.x - 6, pic.y - 6, pic.w + 12, pic.h + 12}, s * 0.22f + 6, 3, rgb(0xFFFFFF, std::min(1.f, h)));
        const auto lines = wrap(g.name, 13.5f, big.w - 4, 2);
        for (size_t k = 0; k < lines.size(); k++) text(lines[k], big.x + big.w / 2, big.y + cw * 0.93f + float(k) * 17, 13.5f, mixed(rgb(0xFFFFFF, 0.78f), WHITE, h), 0.5f, true);
        if (g.favourite) box({pic.x + pic.w - 16, pic.y - 8, 24, 24}, 12, WHITE), text("\uE840", pic.x + pic.w - 4, pic.y + 4, 11, INK, 0.5f);
        if (g.building) box({big.x + 14, big.y + big.h - 10, std::max(6.f, (big.w - 28) * float(progress[g.id].percent) / 100), 4}, 2, WHITE);
        opacity = was;
    }
    end_clip();

    // the chosen one
    Game &g = *find(selected);
    static uint64_t of = 0, at = 0;
    if (of != g.id) of = g.id, at = SDL_GetTicks();
    const float in = out((ms - 80) / 460), t = since(at, 360), was = opacity;
    const SDL_FRect b{r.x + r.w - pw + 40 * (1 - in), r.y, pw, r.h - 24};
    opacity *= in;
    box(b, 26, rgb(0x0A0B10, 0.42f));
    const float s = std::min(118.f, b.h * 0.24f), x = b.x + 26, iw = pw - 52, before_ = opacity;
    float y = b.y + 28 + s / 2;
    opacity *= t;
    const float z = s * (0.86f + 0.14f * std::max(0.f, spring(-1750, 1, 260, 17)));
    if (SDL_GetTicks() - at < 20) put(-1750, 0);
    const SDL_FRect pic{b.x + (pw - z) / 2, y - z / 2, z, z};
    shadow(pic, z * 0.2f, 24, 0.4f, 8), cover(g, pic, z * 0.2f);
    y += s / 2 + 32;
    for (const auto &l : wrap(g.name, 21, iw, 2)) text(l, b.x + pw / 2 + 12 * (1 - t), y, 21, WHITE, 0.5f, true), y += 26;
    text(g.kind == library::SYSTEM ? tr("Aplicación de la consola", "The console's application") : "Homebrew", b.x + pw / 2, y, 13, GREY, 0.5f), y += 30;
    const Said &said = said_by(g);
    const float buttons = b.y + b.h - 26 - 50 - 12 - 50;
    if (!said.about.empty() && y + 40 < buttons - 90) for (const auto &l : wrap(said.about, 14, iw, 2)) text(l, b.x + pw / 2, y, 14, SOFT, 0.5f), y += 20;
    float line = buttons - 26;
    auto fact = [&](const std::string &what, const std::string &value) {
        if (value.empty() || line < y + 6) return;
        text(what, x, line, 13, GREY), text(fit(value, 13, iw - width(what, 13) - 16, true), x + iw, line, 13, WHITE, 1, true), line -= 27;
    };
    fact(tr("Última vez", "Last time"), g.last ? last_time(g.last) : tr("Sin abrir", "Never")), fact(tr("Tamaño", "Size"), size_text(g.size)), fact(tr("Autor", "Author"), said.maker);
    opacity = before_;
    if (act(330, {x, buttons, iw, 50}, g.ready ? tr("Abrir", "Open") : g.building ? tr("Preparando ", "Preparing ") + std::to_string(int(progress[g.id].percent)) + " %" : tr("Preparar", "Prepare"), true, ACCEPT, "\uF5B0") && !g.building) play(g);
    if (act(331, {x, buttons + 62, iw, 50}, tr("Opciones", "Options"), false, OPTIONS, "\uE712")) options();
    opacity = was;
}

// ---- a game's own page ----

std::string day_of(uint32_t minutes) { // since 2000
    const time_t t = time_t(946684800) + time_t(minutes) * 60;
    const tm *d = std::gmtime(&t); // the console's own clock is already local
    const char *es[] = {"ene", "feb", "mar", "abr", "may", "jun", "jul", "ago", "sep", "oct", "nov", "dic"}, *en[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char s[48];
    std::snprintf(s, sizeof s, "%d %s %d", d->tm_mday, spanish ? es[d->tm_mon] : en[d->tm_mon], d->tm_year + 1900);
    return s;
}
bool folder_opened(const std::filesystem::path &p) {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return INT_PTR(ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}
bool modded(const Game &g) { return g.kind != library::NDS && g.kind != library::GBA && g.kind != library::HOMEBREW; }
std::vector<std::filesystem::path> shots;

// what there is to know of the game
struct Fact { std::string what, value; int check = -1; };
std::string date_text(const std::string &d) { // 2011-12-4
    int y = 0, m = 0, day = 0;
    std::sscanf(d.c_str(), "%d-%d-%d", &y, &m, &day);
    static const char *es[] = {"ene", "feb", "mar", "abr", "may", "jun", "jul", "ago", "sep", "oct", "nov", "dic"}, *en[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (m < 1 || m > 12) return y ? std::to_string(y) : "";
    return (day ? std::to_string(day) + " " : "") + tr(es[m - 1], en[m - 1]) + " " + std::to_string(y);
}
struct Records { uint32_t longest = 0, best = 0, best_day = 0, streak = 0, first = 0; }; // minutes and days
Records records_of(uint64_t id) {
    Records r;
    std::map<uint32_t, uint32_t> days;
    for (const auto &[when, how] : played_of(id).sessions) days[when / 1440] += std::max(1u, how), r.longest = std::max(r.longest, how), r.first = r.first ? std::min(r.first, when) : when;
    uint32_t last = 0, run = 0;
    for (const auto &[day, how] : days) {
        run = last && day == last + 1 ? run + 1 : 1, last = day, r.streak = std::max(r.streak, run);
        if (how > r.best) r.best = how, r.best_day = day;
    }
    return r;
}
// what is known of it: the seven that say the most, or all
std::vector<Fact> known_of(const Game &g, bool all) {
    std::vector<Fact> r;
    const info::Facts *x = on("game_info") ? book.of(g.code) : nullptr;
    const auto put_ = [&](const char *es, const char *en, const std::string &v) { if (!v.empty()) r.push_back({tr(es, en), v}); };
    if (x) {
        put_("Género", "Genre", info::genres(x->genre, spanish, all ? 5 : 2)), put_("Estudio", "Developer", x->developer);
        if (all || x->publisher != x->developer) put_("Editor", "Publisher", x->publisher);
        put_("Lanzamiento", "Released", date_text(x->date));
        if (x->players) put_("Jugadores", "Players", x->players > 1 ? "1 - " + std::to_string(x->players) : "1");
        if (all && x->online) put_("En línea", "Online", tr("hasta ", "up to ") + std::to_string(x->online));
        put_("Clasificación", "Rating", x->rating);
    }
    put_("Tamaño", "Size", size_text(g.size));
    if (all || r.size() < 7) put_("Tiempo de juego total", "Total play time", g.last && !g.minutes ? "< 1 min" : played_for(g.minutes, g.last));
    if (modded(g) && (all || r.size() < 7)) r.push_back({"Mods LayeredFS", tr("Sin mods", "No mods"), mods::parts(g.id)[0].on});
    if (all || !x) {
        std::string id = native_build::hex(g.id);
        for (char &c : id) c = char(std::toupper(static_cast<unsigned char>(c)));
        put_("Consola", "Console", library::KIND_NAMES[g.kind]), put_("Código", "Code", g.code), put_("Title ID", "Title ID", id);
        r.push_back({g.kind == library::NDS || g.kind == library::GBA ? tr("Copia del juego", "Copy of the game") : tr("Copia recompilada", "Recompiled copy"), tr("Falta", "Missing"), g.ready});
    }
    if (!all && r.size() > 7) r.resize(7);
    return r;
}
void open_shots(const Game &g) {
    aimed = g.id, shots = mods::pictures(g.id), scroll[GALLERY] = scroll_to[GALLERY] = 0, dialog_tab = SDL_GetTicks();
    open_dialog(SHOTS, shots.empty() ? 481 : 600);
}
bool has_manual(const Game &g) {
    static std::map<uint64_t, bool> known;
    const auto [i, first] = known.try_emplace(g.id, false);
    std::error_code ec;
    if (first) i->second = (g.kind != library::NDS && g.kind != library::HOMEBREW) && std::filesystem::exists(tune::folder_of(g) / "manual.cfa", ec);
    return i->second;
}
void detail_page() {
    Game *g = find(detail);
    if (!g) { detail = 0; return; }
    const float in = since(detail_since, 460), side = margin();
    if (const Picture *hero = picture_at(art::folder_of(g->id) / "hero.img", 1920)) { // the wide picture is the whole page
        const SDL_FRect all{0, 0, W, H};
        SDL_FRect from = filling(hero->t, all);
        const float z = 1 + 0.07f * (1 - since(std::max(detail_since, hero->since), 1500));
        from = {from.x + from.w * (1 - 1 / z) / 2, from.y + from.h * (1 - 1 / z) / 2, from.w / z, from.h / z};
        opacity = in * since(hero->since, 450);
        sheet(hero->t, all, from, {0, 1}, {0, 1}, WHITE, [](float, float) { return 1.f; });
        sheet(nullptr, all, {}, {0, 0.2f, 0.4f, 0.6f, 0.8f, 1}, {0, 0.12f, 0.3f, 0.5f, 0.7f, 0.85f, 1}, rgb(0x080A10), [](float x, float y) {
            const float left = std::max(0.f, 1 - x / 0.8f), low = std::clamp((y - 0.25f) / 0.6f, 0.f, 1.f);
            return std::min(0.95f, 0.14f + 0.62f * left + 0.72f * low * low + 0.45f * std::max(0.f, 1 - y / 0.14f));
        });
    }
    opacity = in;
    if (act(305, {side, 22, act_width(tr("Atrás", "Back"), BACK, "i"), 44}, tr("Atrás", "Back"), false, BACK, "\uE72B")) { opacity = 1; back(); return; }
    clock_and_face();

    const float slide = 34 * (1 - in);

    // from the bottom up: the buttons, what is known, and the logo
    const float full = W - 2 * side, bh = 50, gap = 12;
    struct Button { int id; std::string label; int sign; const char *glyph; };
    std::vector<Button> all{{300, g->ready ? tr("Jugar", "Play") : g->building ? tr("Preparando ", "Preparing ") + std::to_string(int(progress[g->id].percent)) + " %" : tr("Preparar", "Prepare"), ACCEPT, "\uF5B0"}};
    if (modded(*g)) all.push_back({301, tr("Mods y trucos", "Mods and cheats"), -1, "\uE90F"});
    all.push_back({303, tr("Configuración del juego", "Game settings"), -1, "\uE713"});
    all.push_back({304, tr("Opciones", "Options"), OPTIONS, "\uE712"});
    const info::Facts *told = on("game_info") ? book.of(g->code) : nullptr;
    std::vector<SDL_FRect> at;
    float x = 0, y = 0;
    for (const Button &b : all) {
        const float w = act_width(b.label, b.sign, b.glyph) + (b.id == 300 ? 16 : 0);
        if (x > 0 && x + w > full) x = 0, y += bh + gap;
        at.push_back({x, y, w, bh}), x += w + gap;
    }
    const float ch = std::clamp(H * 0.25f, 150.f, 236.f), cy = H - DOCK - 22 - ch, base = cy - 34 - y - bh;
    int hit = 0;
    // what there is of it, in cards, one beside another
    {
        const auto &h = played_of(g->id);
        static uint64_t of = 0, of_at = 0;
        static std::vector<std::filesystem::path> taken;
        if (of != g->id || of_at != scanned_at) of = g->id, of_at = scanned_at, taken = mods::pictures(of);
        const auto known = known_of(*g, false);
        const bool tells = told && !told->text.empty(), game_ = g->kind != library::HOMEBREW && g->kind != library::SYSTEM, sings = game_ && on("songs");
        const float cg = 16, small = 256, about_w = std::clamp(full - 3 * (small + cg) - (sings ? small + cg : 0), 380.f, 640.f);
        std::vector<std::pair<int, float>> cards;
        if (tells) cards.push_back({306, about_w});
        cards.push_back({302, small + 20}), cards.push_back({308, small}), cards.push_back({310, small});
        if (sings) cards.push_back({309, small});
        if (game_ && !friends.seen.all.empty()) cards.push_back({311, small});
        if (has_manual(*g)) cards.push_back({312, 190});
        cards.push_back({307, 292});
        float all_w = -cg, cx = 0;
        for (const auto &[id, w] : cards) all_w += w + cg;
        longest[DETAIL] = std::max(0.f, all_w - full);
        for (const auto &[id, w] : cards) { // the one the keys are on is seen whole
            if (!by_mouse && focus == id) scroll_to[DETAIL] = std::clamp(scroll_to[DETAIL], std::max(0.f, cx + w - full), cx);
            cx += w + cg;
        }
        scroll_to[DETAIL] = std::clamp(scroll_to[DETAIL], 0.f, longest[DETAIL]);
        const float gone = spring(-1750, scroll_to[DETAIL], 240, 30);
        cx = side - gone;
        int nth = 0;
        for (const auto &[id, w] : cards) {
            const float t = out((float(SDL_GetTicks() - detail_since) - 140 - 55.f * float(nth++)) / 460), was = opacity;
            if (t < 1) moving = true;
            const SDL_FRect r{cx, cy + 36 * (1 - t), w, ch};
            cx += w + cg;
            if (r.x > W || r.x + r.w < 0) { items.push_back({id, r, false}); continue; }
            if (item(id, r)) hit = id;
            const float lit = ease(id * 4 + 1, chosen(id) ? 1.f : 0.f, 18), up_ = spring(id * 4 + 1, chosen(id) ? 1.f : 0.f, 320, 22), press = ease(id * 4 + 2, pressed_on == id ? 1.f : 0.f, 30);
            SDL_FRect b = grown(r, 1 + 0.018f * up_ - 0.02f * press);
            b.y -= 4 * up_;
            opacity *= t;
            shadow(b, 20, 20 + 10 * lit, 0.26f + 0.12f * lit, 7);
            box(b, 20, rgb(0x14161E, 0.80f)), box(b, 20, rgb(0xFFFFFF, 0.05f + 0.07f * lit));
            const Picture *shot_ = id == 302 && !taken.empty() ? picture_at(taken[0], 520) : nullptr;
            if (shot_) { // the last one fills it
                float tw, th;
                SDL_GetTextureSize(shot_->t, &tw, &th);
                const float k = std::min(tw / b.w, std::min(th, tw * 0.6f) / b.h);
                const SDL_FRect from{(tw - b.w * k) / 2, (std::min(th, tw * 0.6f) - b.h * k) / 2, b.w * k, b.h * k};
                image(shot_->t, b, 20, {1, 1, 1, since(shot_->since, 260)}, &from), box(b, 20, rgb(0x080A10, 0.30f - 0.14f * lit), rgb(0x080A10, 0.62f));
            }
            outline(b, 20, chosen(id) && !by_mouse ? 2.6f : 1.f, chosen(id) && !by_mouse ? WHITE : rgb(0xFFFFFF, 0.10f + 0.25f * lit));
            const float x0 = b.x + 20, x1 = b.x + b.w - 20, y0 = b.y + 58, room = b.y + b.h - 16 - y0;
            const auto title = [&](const char *glyph, const std::string &name) { text(glyph, x0 + 9, b.y + 30, 19, mixed(accent_of(*g), WHITE, 0.45f), 0.5f), text(name, x0 + 28, b.y + 30, 15.5f, WHITE, 0, true), text("\uE76C", x1, b.y + 30, 12, rgb(0xFFFFFF, 0.3f + 0.6f * lit), 1); };
            if (id == 306) {
                title("\uF020", tr("De qué trata", "What it is about"));
                const auto said = wrap(std::regex_replace(told->text, std::regex("\\s+"), " "), 14.5f, w - 40, std::max(size_t(room / 22), size_t(1)));
                for (size_t i = 0; i < said.size(); i++) text(said[i], x0, y0 + 8 + float(i) * 22, 14.5f, SOFT);
            } else if (id == 307) {
                title("\uE946", tr("Ficha", "Facts"));
                const size_t n = std::min(known.size(), size_t(room / 25));
                for (size_t i = 0; i < n; i++) {
                    const float ly = y0 + 9 + float(i) * room / float(std::max(n, size_t(4)));
                    text(known[i].what, x0, ly, 13, GREY), text(known[i].check < 0 ? fit(known[i].value, 13, x1 - x0 - width(known[i].what, 13) - 12, true) : known[i].check ? tr("Sí", "Yes") : known[i].value, x1, ly, 13, WHITE, 1, true);
                }
            } else if (id == 302) {
                title("\uE722", taken.empty() ? tr("Capturas", "Pictures") : tr("Tus capturas", "Your pictures"));
                if (taken.empty()) { const auto l = wrap(tr("Pulsa F12 mientras juegas y saldrán aquí y en Inicio.", "Press F12 as you play: they will be here and in Home."), 14, w - 40, 3); for (size_t i = 0; i < l.size(); i++) text(l[i], x0, y0 + 8 + float(i) * 21, 14, SOFT); }
                else text(taken.size() == 1 ? tr("1 captura", "1 picture") : std::to_string(taken.size()) + tr(" capturas", " pictures"), x0, b.y + b.h - 24, 14, WHITE, 0, true);
            } else if (id == 308) {
                title("\uE81C", tr("Tu actividad", "Your activity"));
                text(h.times ? played_for(h.minutes, true) : tr("Sin jugar", "Not played"), x0, y0 + 10, 21, WHITE, 0, true);
                const uint32_t today = (play_history::minutes_since_2000()) / 1440;
                uint32_t days[7] = {}, most = 1;
                for (const auto &[when, how] : h.sessions) if (when / 1440 + 7 > today && when / 1440 <= today) days[6 - (today - when / 1440)] += std::max(1u, how);
                for (const uint32_t d : days) most = std::max(most, d);
                static const char *const es = "DLMXJVS", *const en = "SMTWTFS";
                const float bar = (x1 - x0) / 7, low = b.y + b.h - 34, tall = std::max(12.f, low - y0 - 34), grow_ = out((float(SDL_GetTicks() - detail_since) - 420) / 600);
                if (grow_ < 1) moving = true;
                for (int i = 0; i < 7; i++) {
                    const float bx = x0 + bar * float(i) + bar / 2, v = std::max(5.f, tall * float(days[i]) / float(most) * grow_);
                    box({bx - 6, low - v, 12, v}, std::min(6.f, v / 2), days[i] ? accent_of(*g) : rgb(0xFFFFFF, 0.13f));
                    text(std::string(1, (spanish ? es : en)[(today - 6 + uint32_t(i) + 6) % 7]), bx, low + 14, 11.5f, i == 6 ? WHITE : GREY, 0.5f, i == 6); // 2000 began on a Saturday
                }
            } else if (id == 310) {
                title("\uF024", tr("Tus récords", "Your records"));
                const Records k = records_of(g->id);
                if (!h.times) { const auto l = wrap(tr("Juega y aquí saldrá tu mejor día, tu sesión más larga y tu racha.", "Play, and your best day, longest session and streak will be here."), 14, w - 40, 4); for (size_t i = 0; i < l.size(); i++) text(l[i], x0, y0 + 8 + float(i) * 21, 14, SOFT); }
                else {
                    int i = 0;
                    for (const auto &[what, value] : {std::pair{tr("Sesión más larga", "Longest session"), played_for(std::max(1u, k.longest))}, std::pair{tr("Mejor día", "Best day"), played_for(std::max(1u, k.best))}, std::pair{tr("Días seguidos", "Days in a row"), std::to_string(k.streak)}, std::pair{tr("Primera vez", "First time"), day_of(k.first)}}) {
                        const float ly = y0 + 9 + float(i++) * room / 4;
                        text(what, x0, ly, 13, GREY), text(value, x1, ly, 13, WHITE, 1, true);
                    }
                }
            } else if (id == 311) {
                title("\uF022", tr("Amigos", "Friends"));
                std::vector<const people::Friend *> theirs;
                for (const auto &f : friends.seen.all) if (f.online && f.playing == g->id) theirs.push_back(&f);
                const size_t playing_ = theirs.size();
                for (const auto &f : friends.seen.all) if (f.favourite == g->id && !(f.online && f.playing == g->id)) theirs.push_back(&f);
                if (theirs.empty()) { const auto l = wrap(tr("Ninguno de tus amigos lo tiene como favorito ni lo juega ahora.", "None of your friends has it as a favourite or is playing it now."), 14, w - 40, 4); for (size_t i = 0; i < l.size(); i++) text(l[i], x0, y0 + 8 + float(i) * 21, 14, SOFT); }
                for (size_t i = 0; i < std::min(theirs.size(), std::max(size_t(room / 38), size_t(1))); i++) {
                    const float ly = y0 + 6 + float(i) * 38;
                    box({x0, ly - 1, 8, 8}, 4, i < playing_ ? rgb(0x4CD07D) : rgb(0xFFFFFF, 0.25f));
                    text(fit(theirs[i]->name, 14, w - 60, true), x0 + 18, ly + 3, 14, WHITE, 0, true), text(i < playing_ ? tr("Jugando ahora", "Playing now") : tr("Su favorito", "Their favourite"), x0 + 18, ly + 20, 12, GREY);
                }
            } else if (id == 312) {
                title("\uF023", tr("Manual", "Manual"));
                const auto l = wrap(tr("El manual electrónico del juego, como en la consola.", "The game's own manual, as on the console."), 14, w - 40, 4);
                for (size_t i = 0; i < l.size(); i++) text(l[i], x0, y0 + 8 + float(i) * 21, 14, SOFT);
            } else {
                title("\uF01D", tr("Banda sonora", "Soundtrack"));
                const std::string called = song.tune.name;
                const bool heard = song.now > 0.01f && !song.over;
                const bool none = library::kept(song_key(g->id)) == "none";
                text(fit(none ? tr("En silencio", "Silent") : listener.wanted(g->id) ? tr("Buscándola…", "Looking for it…") : song.playing.empty() ? tr("Cargando…", "Loading…") : called.empty() ? tr("Sonido del menú", "Menu sound") : tune::shown_as(called, spanish), 15, w - 40, true), x0, y0 + 10, 15, WHITE, 0, true);
                const float mid = y0 + 26 + (b.y + b.h - 44 - y0 - 26) / 2, high = std::max(10.f, b.y + b.h - 50 - y0 - 26);
                const int n = int((x1 - x0) / 9);
                if (heard) moving = true;
                for (int i = 0; i < n; i++) { // it moves as it is heard
                    const float a = heard ? 0.25f + 0.75f * std::fabs(std::sin(float(SDL_GetTicks()) * (0.0021f + 0.0007f * float(i * 7 % 5)) + float(i) * 1.7f)) : 0.12f, v = std::max(4.f, high * a);
                    box({x0 + float(i) * 9, mid - v / 2, 5, v}, 2.5f, heard ? mixed(accent_of(*g), WHITE, 0.25f) : rgb(0xFFFFFF, 0.2f));
                }
                text(tr("Pulsa para elegir otra", "Press to choose another"), x0, b.y + b.h - 22, 12.5f, GREY);
            }
            opacity = was;
        }
    }
    for (size_t i = 0; i < all.size(); i++) if (act(all[i].id, {side + at[i].x - slide * 0.6f, base + at[i].y, at[i].w, bh}, all[i].label, all[i].id == 300, all[i].sign, all[i].glyph)) hit = all[i].id;
    std::string known = g->last ? played_for(g->minutes, true) + tr(" de juego   \u2022   última vez ", " played   \u2022   last time ") + lower(last_time(g->last)) : tr("Sin jugar todavía", "Not played yet");
    if (g->tag) known += "   \u2022   " + tag_name(g->tag);
    text(fit(known, 15, full), side, base - 30, 15, SOFT);
    text(fit(g->name, 15, full, true), side, base - 56, 15, WHITE, 0, true);
    if (g->favourite) text("\uE840", side + width(fit(g->name, 15, full, true), 15, true) + 16, base - 56, 14, GOLD, 0.5f);
    const float bottom = base - 86, top = name_plate(*g, side, bottom, std::min(full, 460.f), std::clamp(bottom - 140, 60.f, 190.f), detail_since);
    const char *const console = library::KIND_NAMES[g->kind];
    const float cw = width(console, 12, true) + 26;
    box({side, top - 44, cw, 26}, 13, rgb(0x0B0D13, 0.66f)), outline({side, top - 44, cw, 26}, 13, 1, rgb(0xFFFFFF, 0.14f));
    text(console, side + cw / 2, top - 31, 12, mixed(accent_of(*g), WHITE, 0.35f), 0.5f, true);
    if (told) { // and beside it, what it is in a few words
        float px = side + cw + 8;
        for (const std::string &w_ : {info::genres(told->genre, spanish, 1), told->date.substr(0, 4), told->players > 1 ? "1 - " + std::to_string(told->players) + tr(" jugadores", " players") : told->players ? tr("1 jugador", "1 player") : ""}) {
            if (w_.empty()) continue;
            const float w = width(w_, 12, true) + 26;
            box({px, top - 44, w, 26}, 13, rgb(0x0B0D13, 0.5f)), text(w_, px + w / 2, top - 31, 12, SOFT, 0.5f, true), px += w + 8;
        }
    }
    opacity = 1;
    if (hit == 300 && !g->building) play(*g);
    else if (hit == 301) open_side(SIDE_MODS, *g);
    else if (hit == 302) open_shots(*g);
    else if (hit == 303) open_screens(g->id);
    else if (hit == 304) open_side(SIDE_MENU, *g);
    else if (hit == 306 || hit == 307) open_side(SIDE_INFO, *g);
    else if (hit == 308) open_side(SIDE_ACTIVITY, *g);
    else if (hit == 309) open_side(SIDE_SONGS, *g);
    else if (hit == 310) open_side(SIDE_ACTIVITY, *g);
    else if (hit == 311) open_people(SIDE_FRIENDS);
    else if (hit == 312) play_sound("SE_CTR_HOME_START"), manual_ = true, asked = g->id;
}

// ---- small windows over the page ----

const void *SDLCALL give_bmp(void *data, const char *, size_t *size) { auto *v = static_cast<std::vector<uint8_t> *>(data); return *size = v->size(), v->data(); }
void SDLCALL drop_bmp(void *data) { delete static_cast<std::vector<uint8_t> *>(data); }
bool copy_picture(const std::filesystem::path &file) {
    SDL_Surface *s = art::decode(file, 4096), *b = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_BGR24) : nullptr;
    SDL_IOStream *io = SDL_IOFromDynamicMem();
    const bool ok = b && SDL_SaveBMP_IO(b, io, false);
    auto *v = new std::vector<uint8_t>(ok ? size_t(SDL_GetIOSize(io)) : 0);
    if (ok) SDL_SeekIO(io, 0, SDL_IO_SEEK_SET), SDL_ReadIO(io, v->data(), v->size());
    SDL_CloseIO(io), SDL_DestroySurface(b), SDL_DestroySurface(s);
    const char *types[] = {"image/bmp"};
    if (!ok) return delete v, false;
    return SDL_SetClipboardData(give_bmp, drop_bmp, v, types, 1);
}
void close_dialog() {
    if (dialog == PICTURES) forget_pictures(native_build::utf8(art::Thumbs::folder())), thumbs.clear();
    const Under u = under.empty() ? Under{NONE, 0, 0} : under.back();
    if (!under.empty()) under.pop_back();
    if (on_side(dialog) && u.d == NONE) closing = dialog;
    dialog = u.d, focus = u.focus;
    if (on_side(dialog)) scroll[SIDE] = scroll_to[SIDE] = u.at;
}
void open_side(Dialog d, const Game &g) {
    int first = d == SIDE_SAVES ? 440 : d == SIDE_MODS ? 430 : d == SIDE_MENU ? 401 : 0;
    if (d == SIDE_MODS) { int n = 0; for (const auto &p : mods::parts(g.id)) if (p.there && first == 430) first = 420 + n; else n++; }
    aimed = g.id, open_dialog(d, first), play_sound("SE_CTR_MYMENU_IN");
}

// ---- the panel that comes from the right ----

std::string note, open_slot, sure; // a copy's note; the copy that is unfolded, and what waits for a second press
bool entry(int id, SDL_FRect r, const char *glyph, const std::string &label, const std::string &about_ = "", Colour ink = WHITE) {
    const bool hit = item(id, r, true);
    const float h = ease(id * 4 + 1, chosen(id) ? 1.f : 0.f, 18), g = spring(id * 4 + 1, chosen(id) ? 1.f : 0.f), p = ease(id * 4 + 2, pressed_on == id ? 1.f : 0.f, 30), was = opacity;
    opacity *= edge(r, seen);
    const SDL_FRect b = grown(r, 1 + 0.015f * g - 0.02f * p);
    box(b, 13, rgb(0xFFFFFF, 0.06f + 0.11f * h));
    if (h > 0.01f) outline({b.x - 2, b.y - 2, b.w + 4, b.h + 4}, 15, 2.4f, rgb(0xFFFFFF, h));
    const float x = b.x + (glyph ? 54 : 20), y = b.y + b.h / 2, w = b.x + b.w - x - 14;
    if (glyph) text(glyph, b.x + 28, y, 22, mixed(rgb(0xFFFFFF, 0.80f), ink, h), 0.5f);
    text(fit(label, 15.5f, w, true), x, about_.empty() ? y : y - 10, 15.5f, ink, 0, true);
    if (!about_.empty()) text(fit(about_, 12.5f, w), x, y + 12, 12.5f, GREY);
    opacity = was;
    if (hit) play_sound("SE_CTR_COMMON_BUTTON");
    return hit;
}
std::string slot_day(const std::string &w) { return w.substr(6, 2) + "/" + w.substr(4, 2) + "/" + w.substr(0, 4) + "   " + w.substr(9, 2) + ":" + w.substr(11, 2); }
void side_panel(Dialog which, Game &g, float t) {
    const float pw = W < 1000 ? 380 : 440, px = W - pw * t, x = px + 30, w = pw - 60;
    shadow({px, 0, pw + 40, H}, 0, 60, 0.55f, 0);
    fill({px, 0, pw + 40, H}, rgb(0x12141B, 0.97f));
    const Colour a = accent_of(g);
    sheet(nullptr, {px, 0, pw, H * 0.4f}, {}, {0, 1}, {0, 1}, a, [](float, float y) { return 0.13f * (1 - y); });
    const SDL_FRect p{x, 34, 72, 108};
    shadow(p, 10, 18, 0.45f), poster(g, p, 10);
    float y = 64;
    for (const auto &l : wrap(g.name, 20, w - 94, 2)) text(l, x + 94, y, 20, WHITE, 0, true), y += 26;
    const char *titles[][2] = {{nullptr, nullptr}, {"Mods y trucos", "Mods and cheats"}, {"Partidas", "Saves"}, {"Actividad", "Activity"}, {"Información", "Information"}, {"Banda sonora", "Soundtrack"}};
    const char *const *title = titles[which - SIDE_MENU];
    text(fit(title[0] ? tr(title[0], title[1]) : (g.last ? last_time(g.last) + "   \u2022   " : "") + played_for(g.minutes, g.last), 13.5f, w - 94), x + 94, y + 2, 13.5f, title[0] ? SOFT : GREY);
    const SDL_FRect view{px + 14, 158, pw - 28, H - 158};
    y = view.y + 8 - scroll[SIDE];
    const float from = y;
    seen = view, begin_clip(view);
    const float eh = 56, step = 64;
    int nth = 0;
    auto line = [&](int id, const char *glyph, const std::string &l, const std::string &about_ = "", Colour ink = WHITE) { const float t = arrive(nth++, dialog_since), was = opacity; opacity *= t; const bool hit = entry(id, {x + 30 * (1 - t), y, w, eh}, glyph, l, about_, ink); opacity = was, y += step; return hit; };
    auto rule = [&] { fill({x, y + 3, w, 1}, rgb(0xFFFFFF, 0.08f)), y += 15; };
    if (which == SIDE_MENU) {
        if (line(401, g.favourite ? "\uE77A" : "\uE718", g.favourite ? program(g) ? tr("Dejar de fijar", "Unpin") : tr("Quitar de Inicio", "Unpin from Home") : program(g) ? tr("Fijar al principio", "Pin to the front") : tr("Anclar a Inicio", "Pin to Home"), g.favourite ? tr("Ahora es favorito y sale el primero", "It is a favourite and comes first") : tr("Siempre al principio", "Favourite: always at the front"))) set_favourite(g);
        const bool tool = program(g);
        if (!tool && line(402, "\uE8B9", tr("Imágenes", "Pictures"), tr("Hero, logo y carátula de SteamGridDB", "Hero, logo and cover from SteamGridDB"))) picture_kind = art::HERO, scroll[GALLERY] = scroll_to[GALLERY] = 0, dialog_tab = SDL_GetTicks(), open_dialog(PICTURES, 500);
        if (!tool && line(403, "\uE74E", tr("Partidas", "Saves"), tr("Crea un respaldo o restaura uno", "Make a copy or restore one"))) open_side(SIDE_SAVES, g);
        if (!tool && line(404, "\uE713", tr("Configuración del juego", "Game settings"), tr("Resolución, 3D, pantallas y controles propios", "Its own resolution, 3D, screens and controls"))) { open_screens(g.id), end_clip(); return; }
        if (!tool && modded(g) && line(405, "\uE90F", tr("Mods y trucos", "Mods and cheats"), tr("Activa o quita los que tiene", "Turn on or off what it has"))) open_side(SIDE_MODS, g);
        if (!tool && line(411, "\uE946", tr("Información", "Information"), tr("De qué trata, estudio, fecha y más", "What it is about, who made it, when and more"))) open_side(SIDE_INFO, g);
        if (g.kind != library::HOMEBREW && !tool && on("songs")) {
            const std::string key_ = song_key(g.id), now = library::kept(key_);
            if (line(412, "\uF01D", tr("Banda sonora", "Soundtrack"), now == "none" ? tr("En silencio", "Silent") : now.empty() ? tr("Elige la canción de su página", "Choose the song of its page") : tune::shown_as(now, spanish))) { open_side(SIDE_SONGS, g), end_clip(); return; }
        }
        if (line(406, "\uE722", tr("Capturas de pantalla", "Screenshots"))) open_shots(g);
        rule();
        std::error_code ec;
        if (line(407, "\uE71B", std::filesystem::exists(pc::shortcut_of(g), ec) ? tr("Rehacer acceso directo", "Make the shortcut again") : tr("Crear acceso directo en Escritorio", "Create a desktop shortcut")))
            say(pc::make_shortcut(g) ? tr("El acceso directo está en el escritorio.", "The shortcut is on the desktop.") : tr("No se pudo crear el acceso directo.", "The shortcut could not be made."));
        if (line(408, "\uE81C", tr("Actividad", "Activity"), tr("Tus sesiones con este juego", "Your sessions with this game"))) open_side(SIDE_ACTIVITY, g);
        if (!tool && line(409, "\uE8EC", tr("Etiqueta: ", "Label: ") + tag_name(g.tag))) g.tag = (g.tag + 1) % library::TAGS, library::keep("tag_" + native_build::hex(g.id), std::to_string(g.tag));
        if (g.kind != library::SYSTEM && line(410, "\uE8B7", tr("Abrir la carpeta del juego", "Open the game's folder"))) folder_opened(g.kind == library::NDS ? g.file.parent_path() : native_build::title_folder(g.id));
    } else if (which == SIDE_INFO) {
        const info::Facts *k = on("game_info") ? book.of(g.code) : nullptr;
        if (k && !k->text.empty()) {
            std::istringstream s(k->text);
            for (std::string l; std::getline(s, l);) if (l.size() > 1) y = paragraph(l, x, y + 12, 14.5f, w, SOFT, 60) + 2;
            y += 12, rule();
        }
        for (const Fact &f : known_of(g, true)) {
            const float a = arrive(nth++, dialog_since), was = opacity;
            opacity *= a, text(f.what, x, y + 18, 14, GREY);
            if (f.check < 0) text(fit(f.value, 14, w - width(f.what, 14) - 14, true), x + w, y + 18, 14, WHITE, 1, true);
            else text(f.check ? tr("Sí", "Yes") : f.value, x + w, y + 18, 14, WHITE, 1, true);
            opacity = was, y += 34;
        }
        if (k) text(tr("Datos de GameTDB.com", "Data from GameTDB.com"), x, y + 22, 12.5f, DIM), y += 40;
    } else if (which == SIDE_SONGS) {
        struct Listed { uint64_t id = 0; std::vector<std::pair<std::string, std::string>> all; }; // as it is kept, as it is shown
        static Listed list;
        static std::future<Listed> coming;
        static uint64_t asked_of = 0;
        if (coming.valid() && coming.wait_for(std::chrono::seconds(0)) == std::future_status::ready) list = coming.get();
        if (list.id != g.id && !coming.valid()) asked_of = g.id, coming = std::async(std::launch::async, [g] {
            Listed l{g.id, {}};
            if (g.kind == library::N3DS || g.kind == library::NDS) for (const auto &c : tune::Songs(g).all) l.all.push_back({c.name, tune::shown_as(c.name, spanish)});
            return l;
        });
        const std::string key_ = song_key(g.id), now = library::kept(key_), playing = song.playing.rfind(native_build::hex(g.id), 0) == 0 ? song.tune.name : "";
        const auto one = [&](int id, const char *glyph, const std::string &l, const std::string &about_, bool chosen_) {
            const SDL_FRect r{x, y, w, 50};
            y += 56;
            if (r.y > H || r.y + r.h < view.y) { items.push_back({id, r, true}); return false; }
            const float t = arrive(std::min(nth++, 12), dialog_since), was = opacity;
            opacity *= t;
            const bool hit = entry(id, {r.x + 30 * (1 - t), r.y, r.w, r.h}, glyph, l, about_, chosen_ ? mixed(a, WHITE, 0.35f) : WHITE);
            opacity = was;
            return hit;
        };
        if (one(500, now.empty() ? "\uE73E" : "\uF01D", tr("Automática", "Automatic"), tr("El tema del título, si se reconoce", "The title's theme, when it is known"), now.empty())) library::keep(key_, "");
        if (one(501, now == "none" ? "\uE73E" : "\uE767", tr("Ninguna", "None"), tr("Sin música en su página", "No music in its page"), now == "none")) library::keep(key_, "none");
        const bool program_ = g.kind == library::NES || g.kind == library::SNES || g.kind == library::GG, lacks = song.tune.all.empty() && playing.empty() && song.playing.rfind(native_build::hex(g.id), 0) == 0;
        if (listener.wanted(g.id)) y = paragraph(tr("Escuchando el juego: tarda uno o dos minutos. El PC puede ir algo más lento mientras tanto; al abrir un juego se detiene.", "Listening to the game: it takes a minute or two. The PC may be a little slower meanwhile; opening a game stops it."), x, y + 14, 13.5f, w, SOFT) + 14, moving = true;
        else if ((program_ && playing.empty()) || (lacks && list.id == g.id && list.all.empty())) {
            if (one(502, "\uE721", tr("Buscar su música", "Look for its music"), tr("Se abre a escondidas y se graba su título", "It opens unseen, and its title is recorded"), false)) {
                if (saves::busy()) say(tr("Cierra antes la consola.", "Close the console first."));
                else listener.want(g.id), listener.start(games);
            }
            y = paragraph(tr("En este juego la música es parte del programa y no un archivo: solo se puede oír abriéndolo.", "This game's music is part of its program, not a file: it can only be heard by opening it."), x, y + 12, 13, w, GREY) + 12;
        }
        if (list.id != g.id) { if (asked_of) text(tr("Cargando…", "Loading…"), x, y + 20, 14, GREY), y += 40, moving = true; }
        else if (!list.all.empty()) {
            rule(), text(std::to_string(list.all.size()) + (list.all.size() == 1 ? tr(" canción", " song") : tr(" canciones", " songs")), x, y + 12, 13, GREY), y += 34;
            for (size_t i = 0; i < list.all.size(); i++) {
                const bool kept_ = now == list.all[i].first, heard_ = playing == list.all[i].first;
                if (one(5000 + int(i), kept_ ? "\uE73E" : heard_ ? "\uE767" : "\uF5B0", list.all[i].second, "", kept_ || heard_)) library::keep(key_, list.all[i].first);
            }
        }
    } else if (which == SIDE_MODS) {
        int n = 0;
        bool any = false;
        for (const auto &m : mods::parts(g.id)) {
            bool v = m.on;
            any = any || m.there;
            if (m.there) { if (toggle(420 + n, {x - 10, y, w + 20, eh}, tr(m.es, m.en), v, "", true)) mods::turn(g.id, m); }
            else text(tr(m.es, m.en), x + 10, y + eh / 2, 16, DIM), text(tr("No hay", "None"), x + w - 10, y + eh / 2, 14, DIM, 1);
            y += step, n++;
        }
        rule();
        if (line(430, "\uE8B7", tr("Abrir la carpeta de mods", "Open the mods folder"))) std::filesystem::create_directories(mods::folder(g.id)), folder_opened(mods::folder(g.id));
        y = paragraph(any ? tr("Se aplican al abrir el juego. Con un parche nuevo, primero se vuelve a preparar.", "They are used when the game opens. With a new patch it is prepared again first.") : tr("Abre la página del juego y arrastra ahí la carpeta de un mod o un archivo .ips.", "Open the game's page and drop a mod's folder or an .ips file there."), x, y + 18, 13, w, GREY);
    } else if (which == SIDE_SAVES) {
        static uint64_t of = 0, at = 0;
        static std::vector<saves::Slot> all;
        static bool some = false;
        if (of != g.id || at < dialog_since || !at) of = g.id, at = SDL_GetTicks() + 1, all = saves::all(g.id), some = saves::any(g);
        auto again = [&] { at = 0, open_slot.clear(), sure.clear(); };
        if (line(440, "\uE74E", tr("Crear respaldo", "Make a copy"), some ? tr("Guarda la partida como está ahora", "Keeps the save data as it is now") : tr("Este juego aún no tiene partida", "This game has no save data yet"), some ? WHITE : DIM) && some) {
            if (saves::busy()) say(tr("Cierra antes la consola.", "Close the console first."));
            else say(saves::keep(g, note) ? tr("Respaldo creado.", "Copy made.") : tr("No se pudo crear el respaldo.", "The copy could not be made.")), note.clear(), again();
        }
        if (line(441, "\uE70F", note.empty() ? tr("Nota (opcional)", "Note (optional)") : note, tr("Escribe, o pulsa aquí para el teclado", "Type, or press here for the keyboard"), note.empty() ? SOFT : WHITE)) typed = &note, open_dialog(KEYS, 411);
        rule();
        if (all.empty()) text(tr("Todavía no hay respaldos.", "There are no copies yet."), x, y + 20, 14, GREY), y += 40;
        for (size_t i = 0; i < all.size(); i++) {
            const saves::Slot &s = all[i];
            const std::string key = s.folder.filename().string();
            const int id = 450 + int(i) * 3;
            const bool open = open_slot == key;
            if (line(id, open ? "\uE70E" : "\uE70D", s.before ? tr("Antes de restaurar", "Before restoring") : s.note.empty() ? slot_day(s.when) : s.note, (s.note.empty() && !s.before ? "" : slot_day(s.when) + "   \u2022   ") + (s.size < 1 << 20 ? std::to_string(std::max<uint64_t>(1, s.size >> 10)) + " KB" : size_text(s.size)))) open_slot = open ? "" : key, sure.clear();
            if (!open) continue;
            const float half = (w - 10) / 2;
            const bool a_ = sure == "r" + key, b_ = sure == "d" + key;
            if (entry(id + 1, {x, y, half, 46}, nullptr, a_ ? tr("¿Seguro? Restaurar", "Sure? Restore") : tr("Restaurar", "Restore"), "", a_ ? GOLD : WHITE)) {
                if (!a_) sure = "r" + key;
                else if (saves::busy()) say(tr("Cierra antes la consola.", "Close the console first."));
                else { say(saves::restore(g, s) ? tr("Partida restaurada. La que había está en «Antes de restaurar».", "Restored. What there was is in “Before restoring”.") : tr("No se pudo restaurar.", "It could not be restored."), 6000), again(), focus = 440; break; }
            }
            if (entry(id + 2, {x + half + 10, y, half, 46}, nullptr, b_ ? tr("¿Seguro? Borrar", "Sure? Delete") : tr("Borrar", "Delete"), "", b_ ? GOLD : WHITE)) {
                if (!b_) sure = "d" + key;
                else { saves::remove(s), again(), focus = 440; break; }
            }
            y += 58;
        }
    } else {
        const auto &h = played_of(g.id);
        const uint32_t n = uint32_t(h.sessions.size());
        const std::pair<std::string, std::string> tiles[] = {{tr("Tiempo total", "Total time"), played_for(h.minutes, h.times)}, {tr("Sesiones", "Sessions"), std::to_string(h.times)},
                                                            {tr("Promedio", "Average"), n ? played_for(std::max(1u, h.minutes / n)) : "\u2013"}, {tr("La más larga", "The longest"), n ? played_for(std::max(1u, h.longest)) : "\u2013"}};
        for (int i = 0; i < 4; i++) {
            const float tx = x + float(i % 2) * w / 2, ty = y + float(i / 2) * 72;
            text(fit(tiles[i].second, 21, w / 2 - 12, true), tx, ty + 16, 21, WHITE, 0, true), text(tiles[i].first, tx, ty + 40, 13, GREY);
        }
        y += 156;
        if (const Records k = records_of(g.id); n) {
            text("\uF024", x + 9, y + 8, 17, GOLD, 0.5f), text(tr("Tus récords", "Your records"), x + 28, y + 8, 15, WHITE, 0, true), y += 36;
            for (const auto &[what, value] : {std::pair{tr("Mejor día", "Best day"), day_of(k.best_day * 1440) + "   \u2022   " + played_for(k.best, true)}, std::pair{tr("Días seguidos", "Days in a row"), std::to_string(k.streak)}, std::pair{tr("Primera vez", "First time"), day_of(k.first)}})
                text(what, x, y + 8, 14, GREY), text(value, x + w, y + 8, 14, WHITE, 1, true), y += 30;
            y += 14;
        }
        if (!n) text(tr("Aquí saldrán tus sesiones cuando juegues.", "Your sessions will be here once you play."), x, y + 10, 14, GREY), y += 30;
        uint32_t most = 1;
        for (const auto &s : h.sessions) most = std::max(most, s.second);
        for (uint32_t i = 0; i < std::min(n, 40u); i++, y += 32) {
            const auto &[when, how] = h.sessions[n - 1 - i];
            const float whole = w - 200, v = std::max(6.f, whole * float(how) / float(most)) * out((float(SDL_GetTicks() - dialog_since) - 150 - 40.f * float(i)) / 600);
            if (SDL_GetTicks() - dialog_since < 2500) moving = true;
            text(day_of(when), x, y + 10, 13, SOFT), box({x + 104, y + 7, whole, 6}, 3, FAINT);
            if (v > 5) box({x + 104, y + 7, v, 6}, 3, a);
            text(played_for(std::max(1u, how)), x + w, y + 10, 13, GREY, 1);
        }
    }
    end_clip();
    scroller(SIDE, view, y - from + 40);
}
// all the pictures of a game's screens
void shots_page(Game &g, float in) {
    const float side = margin(), y = 50 + 20 * (1 - in);
    text(tr("Capturas de pantalla", "Screenshots"), side, y, 34, WHITE, 0, true), text(fit(g.name, 14, W - 2 * side - 140), side, y + 36, 14, GREY);
    if (button(481, {W - side - 110, y - 20, 110, 40}, tr("Cerrar", "Close"))) { close_dialog(); return; }
    if (shots.empty()) { icon("note", W / 2, H * 0.45f - 40, 70, DIM), text(tr("Pulsa F12 mientras juegas y la imagen saldrá aquí.", "Press F12 while you play and the picture will be here."), W / 2, H * 0.45f + 24, 17, SOFT, 0.5f); return; }
    const float gap = 20, full = W - 2 * side;
    const int columns = std::max(2, int(full / 270));
    const float w = (full - gap * float(columns - 1)) / float(columns), h = w * 0.66f;
    const SDL_FRect view{side - 24, y + 66, full + 48, H - y - 66};
    scroller(GALLERY, view, float((int(shots.size()) + columns - 1) / columns) * (h + gap) + 60);
    begin_clip(view);
    for (size_t i = 0; i < shots.size(); i++) {
        const SDL_FRect b{side + float(int(i) % columns) * (w + gap), view.y + 22 + float(int(i) / columns) * (h + gap) - scroll[GALLERY], w, h};
        const int id = 600 + int(i);
        if (b.y > view.y + view.h || b.y + b.h < view.y) { items.push_back({id, b, true}); continue; }
        if (item(id, b, true)) shot = i, play_sound("SE_CTR_COMMON_BUTTON"), open_dialog(SHOT);
        const float s = std::max(0.f, spring(id * 4 + 1, chosen(id) ? 1.f : 0.f)), was = opacity;
        opacity *= edge(b, view);
        const SDL_FRect big = grown(b, 1 + 0.04f * s);
        shadow(big, 14, 18 + 8 * s, 0.35f), box(big, 14, rgb(0x1A1C22));
        if (const Picture *p = picture_at(shots[i], 520)) { const SDL_FRect from = filling(p->t, big); image(p->t, big, 14, {1, 1, 1, since(p->since, 260)}, &from); }
        if (s > 0.01f) outline({big.x - 3, big.y - 3, big.w + 6, big.h + 6}, 17, 2.4f, rgb(0xFFFFFF, std::min(1.f, s)));
        opacity = was;
    }
    end_clip();
}
// every picture there is of a game, to take one with a touch
void gallery(Game &g, float in) {
    const bool has_key = !library::kept("steamgriddb").empty();
    const auto kind_ = art::Kind(picture_kind);
    const auto about_ = art::folder_of(g.id) / "art.txt";
    const bool nothing = library::line_of(about_, "games") == "none";
    if (has_key && !nothing) finder.list(g.id, art::names_of(g), kind_);
    const auto list = finder.options(g.id, kind_);
    const float side = margin(), y = 50 + 20 * (1 - in);
    std::string matched, names = library::line_of(about_, "names");
    std::istringstream s(names);
    for (int i = 0, n = std::atoi(library::line_of(about_, "game").c_str()); i <= n; i++) std::getline(s, matched, '|');
    text(tr("Imágenes", "Pictures"), side, y, 34, WHITE, 0, true);
    text(fit(!has_key ? tr("Pon tu clave de SteamGridDB en Ajustes para ver las imágenes de tus juegos.", "Put your SteamGridDB key in Settings to see your games' pictures.") : nothing ? tr("SteamGridDB no tiene este juego.", "SteamGridDB doesn't have this game.") : matched.empty() || matched == "none" ? "SteamGridDB" : "SteamGridDB   \u00B7   " + matched, 14, W - 2 * side - 430), side, y + 36, 14, GREY);
    const float close_w = 110, other_w = 210;
    if (button(481, {W - side - close_w, y - 20, close_w, 40}, tr("Cerrar", "Close"))) { close_dialog(); return; }
    if (has_key && !nothing && button(480, {W - side - close_w - other_w - 12, y - 20, other_w, 40}, tr("No es este juego", "Not this game"), QUIET, nullptr, !finder.working(g.id)))
        forget_pictures(native_build::utf8(art::Thumbs::folder())), finder.other_game(g.id, art::names_of(g)), scroll_to[GALLERY] = 0;
    const std::vector<std::pair<int, std::string>> tabs{{0, tr("Heroes", "Heroes")}, {1, tr("Logos", "Logos")}, {2, tr("Carátulas", "Covers")}};
    if (const int i = words(485, -1204, tabs, picture_kind, side, y + 88, W - side); i >= 0) picture_kind = i, scroll[GALLERY] = scroll_to[GALLERY] = 0, dialog_tab = SDL_GetTicks(), play_sound("SE_CTR_COMMON_SCROLL_LIST");
    const SDL_FRect view{side - 24, y + 118, W - 2 * side + 48, H - y - 118};
    const float least = kind_ == art::HERO ? 330 : kind_ == art::LOGO ? 220 : 150, gap = 20, full = W - 2 * side;
    const int columns = std::max(2, int((full + gap) / (least + gap)));
    const float w = (full - gap * float(columns - 1)) / float(columns), h = std::floor(kind_ == art::HERO ? w * 0.323f : kind_ == art::LOGO ? w * 0.52f : w * 1.5f);
    const std::string used = library::line_of(about_, art::LINES[kind_]), wanted = finder.choosing();
    const size_t n = 1 + (list ? list->size() : has_key && !nothing ? size_t(columns * 3 - 1) : 0); // the first is the console's own; empty places while it asks
    scroller(GALLERY, view, float((int(n) + columns - 1) / columns) * (h + gap) + 60);
    begin_clip(view);
    const float t = float(SDL_GetTicks() - dialog_tab);
    if (t < 700) moving = true;
    for (size_t i = 0; i < n; i++) {
        const int c = int(i) % columns, l = int(i) / columns, id = 500 + int(i);
        const SDL_FRect b{side + float(c) * (w + gap), view.y + 22 + float(l) * (h + gap) - scroll[GALLERY], w, h};
        const std::string url = i == 0 ? "none" : list ? (*list)[i - 1].url : "";
        const bool out_ = b.y > view.y + view.h || b.y + b.h < view.y;
        if (out_) { items.push_back({id, b, true}); continue; }
        if (item(id, b, true) && !url.empty()) finder.choose(g.id, kind_, url), play_sound("SE_CTR_HOME_ICON_SELECT");
        const float z = std::max(0.f, spring(id * 4 + 1, chosen(id) ? 1.f : 0.f)), appear = out((t - 22.f * float(c + l)) / 340), was = opacity, round = 16;
        opacity *= edge(b, view) * appear;
        const SDL_FRect big = grown(b, 1 + 0.045f * z);
        if (kind_ != art::LOGO) shadow(big, round, 20 + 8 * z, 0.35f);
        const float pulse = 0.5f + 0.5f * std::sin(float(SDL_GetTicks()) / 260 - float(c) * 0.5f);
        box(big, round, rgb(0xFFFFFF, 0.07f));
        std::filesystem::path file;
        if (i == 0) {
            if (kind_ == art::GRID) plain_poster(g, big, round);
            else text(kind_ == art::HERO ? tr("Sin banner", "No banner") : tr("Sin logo", "No logo"), b.x + b.w / 2, b.y + b.h / 2, 15, SOFT, 0.5f);
        } else if (!list) moving = true, box(big, round, rgb(0xFFFFFF, 0.05f * pulse));
        else if (const auto state = thumbs.get((*list)[i - 1], file); state == art::Thumbs::FAILED) text(tr("No disponible", "Not available"), b.x + b.w / 2, b.y + b.h / 2, 13, DIM, 0.5f);
        else if (const Picture *p = state == art::Thumbs::THERE ? picture_at(file, 640) : nullptr) {
            const Colour a{1, 1, 1, since(p->since, 300)};
            if (kind_ == art::LOGO) {
                float pw, ph;
                SDL_GetTextureSize(p->t, &pw, &ph);
                const float k = std::min((big.w - 36) / pw, (big.h - 30) / ph);
                picture(p->t, {big.x + (big.w - pw * k) / 2, big.y + (big.h - ph * k) / 2, pw * k, ph * k}, a);
            } else { const SDL_FRect from = filling(p->t, big); image(p->t, big, round, a, &from); }
        } else moving = true, box(big, round, rgb(0xFFFFFF, 0.05f * pulse));
        const bool is = !url.empty() && (used.empty() ? i == 0 : used == url), coming = !url.empty() && wanted == url;
        if (coming) moving = true, box(big, round, rgb(0x08090C, 0.45f + 0.2f * pulse)), text(tr("Poniendo…", "Setting…"), big.x + big.w / 2, big.y + big.h / 2, 14, WHITE, 0.5f, true);
        if (z > 0.01f) outline({big.x - 4, big.y - 4, big.w + 8, big.h + 8}, round + 4, 2.6f, rgb(0xFFFFFF, std::min(1.f, z)));
        if (is && !coming) box({big.x + big.w - 34, big.y + 10, 24, 24}, 12, RED), text("\u2713", big.x + big.w - 22, big.y + 22, 14, WHITE, 0.5f, true);
        opacity = was;
    }
    end_clip();
    if (list && list->empty()) text(tr("No hay imágenes de este tipo.", "There are no pictures of this kind."), W / 2, view.y + 40 + h + 40, 16, GREY, 0.5f);
}
SDL_Texture *face();
std::string own_name();
// ---- the player and the friends: panels that come from the right too ----

std::string new_name;
void to_friend_files();
std::string title_named(uint64_t id) { // what a friend plays
    if (const Game *g = find(id)) return g->name;
    const std::string n = book.title(id);
    return n.empty() ? tr("un juego que no tienes", "a game you don't have") : n;
}
SDL_Texture *friend_face(const people::Friend &f) {
    const Picture *p = f.mii.size() == portrait::SIZE ? picture_at(portrait::file_of({f.pid, f.mii}), 128) : nullptr;
    return p ? p->t : nullptr;
}
void face_round(SDL_Texture *t, float cx, float cy, float size, bool lit) {
    box({cx - size / 2, cy - size / 2, size, size}, size / 2, lit ? rgb(0xE9F2EC) : rgb(0xA9AFAF));
    if (t) image(t, {cx - size / 2 + 1, cy - size / 2 + 1, size - 2, size - 2}, size / 2 - 1, lit ? WHITE : rgb(0x9A9A9A));
    else text("\uF01C", cx, cy, size * 0.6f, rgb(0x3A3D47), 0.5f);
}
void people_panel(Dialog which, float t) {
    const float pw = W < 1000 ? 380 : 440, px = W - pw * t, x = px + 30, w = pw - 60;
    shadow({px, 0, pw + 40, H}, 0, 60, 0.55f, 0);
    fill({px, 0, pw + 40, H}, rgb(0x12141B, 0.97f));
    sheet(nullptr, {px, 0, pw, H * 0.4f}, {}, {0, 1}, {0, 1}, which == SIDE_ME ? RED : rgb(0x18B8AC), [](float, float y) { return 0.14f * (1 - y); });
    const people::Seen &s = friends.seen;
    const bool possible = people::Friends::possible();
    float top;
    if (which == SIDE_ME) {
        face_round(face(), x + 44, 84, 88, true);
        text(fit(own_name(), 24, w - 116, true), x + 110, 68, 24, WHITE, 0, true);
        text(s.code ? people::code_text(s.code) : tr("Tu consola", "Your console"), x + 110, 98, 14, GREY), top = 150;
    } else {
        text(tr("Amigos", "Friends"), x, 58, 26, WHITE, 0, true);
        const int n = friends.online();
        const std::string how = !possible ? tr("Sin configurar", "Not set up") : s.state == 2 ? n == 1 ? tr("1 conectado", "1 online") : std::to_string(n) + tr(" conectados", " online")
                              : friends.running() && s.state != 3 ? tr("Conectando…", "Connecting…") : s.state == 3 ? tr("Sin conexión con el servidor", "The server can't be reached") : tr("Sin conexión", "Offline");
        box({x, 84, 9, 9}, 4.5f, s.state == 2 ? rgb(0x2FCB71) : friends.running() && s.state != 3 ? GOLD : rgb(0x7C828E)), text(how, x + 17, 88, 14, SOFT), top = 122;
    }
    const SDL_FRect view{px + 14, top, pw - 28, H - top};
    float y = view.y + 8 - scroll[SIDE];
    const float from = y, eh = 56, step = 64;
    seen = view, begin_clip(view);
    int nth = 0;
    const auto line = [&](int id, const char *glyph, const std::string &l, const std::string &about_ = "", Colour ink = WHITE) { const float a = arrive(nth++, dialog_since), was = opacity; opacity *= a; const bool hit = entry(id, {x + 30 * (1 - a), y, w, eh}, glyph, l, about_, ink); opacity = was, y += step; return hit; };
    const auto copy_code = [&](int id) {
        if (s.code && line(id, "\uF01E", people::code_text(s.code), tr("Tu clave de amigo. Pulsa para copiarla", "Your friend code. Press to copy it"))) SDL_SetClipboardText(people::code_text(s.code).c_str()), say(tr("Clave de amigo copiada.", "Friend code copied."));
    };
    if (which == SIDE_ME) {
        if (line(700, "\uE70F", tr("Cambiar mi nombre", "Change my name"), tr("El que ven los juegos, hasta 10 letras", "What the games see, up to 10 letters"))) new_name = own_name(), typed = &new_name, open_dialog(KEYS, 444);
        if (line(701, "\uF01C", portrait::database().empty() ? tr("Crear mi Mii", "Create my Mii") : tr("Editar mi Mii", "Edit my Mii"), tr("Abre el Editor de Mii de tu consola", "Opens your console's Mii Maker"))) {
            if (find(0x0004001000021700)) asked = 0x0004001000021700;
            else say(tr("El Editor de Mii aún no está preparado.", "Mii Maker isn't ready yet."));
        }
        if (line(702, "\uF019", tr("Amigos", "Friends"), tr("Quién está conectado y a qué juega", "Who is online, and what they play"))) open_people(SIDE_FRIENDS);
        copy_code(703);
        y = paragraph(tr("En la Lista de amigos se ve el apodo de tu Mii, que se cambia en el Editor de Mii.", "The Friend List shows your Mii's nickname, which is changed in Mii Maker."), x + 6, y + 14, 13, w - 12, GREY);
    } else if (!possible) {
        y = paragraph(tr("Para ver a tus amigos de 3DS hacen falta los archivos de tu consola.", "To see your 3DS friends, your console's files are needed."), x, y + 12, 15, w, SOFT) + 14;
        if (line(704, "\uE8B7", tr("Añadir archivos", "Add the files"), tr("Se abren en Ajustes, en Amigos", "It opens Settings, at Friends"))) { end_clip(), close_dialog(), under.clear(), dialog = NONE, to_friend_files(); return; }
    } else {
        int id = 720;
        bool offline = false;
        for (const people::Friend &f : s.all) {
            if (!f.online && !std::exchange(offline, true) && friends.online()) text(tr("Desconectados", "Offline"), x + 4, y + 14, 13, GREY, 0, true), y += 32;
            const float a = arrive(nth++, dialog_since), was = opacity, h = f.online ? 70.f : 58.f;
            const SDL_FRect r{x + 30 * (1 - a), y, w, h};
            opacity *= a * edge(r, seen);
            const bool hit = item(id, r, true);
            const float lit = ease(id * 4 + 1, chosen(id) ? 1.f : 0.f, 18);
            box(r, 16, rgb(0xFFFFFF, (f.online ? 0.08f : 0.03f) + 0.09f * lit));
            if (lit > 0.01f) outline({r.x - 2, r.y - 2, r.w + 4, r.h + 4}, 18, 2.4f, rgb(0xFFFFFF, lit));
            const float cy = r.y + h / 2, fs = f.online ? 48 : 38;
            face_round(friend_face(f), r.x + 36, cy, fs, f.online);
            if (f.online) box({r.x + 48, cy + 9, 15, 15}, 7.5f, rgb(0x14161D)), box({r.x + 50, cy + 11, 11, 11}, 5.5f, rgb(0x2FCB71));
            const Game *g = f.playing ? find(f.playing) : nullptr;
            const float room = w - 84 - (g ? 58 : 0);
            text(fit(f.name.empty() ? people::code_text(f.code) : f.name, 16, room, true), r.x + 70, cy - 11, 16, f.online ? WHITE : SOFT, 0, true);
            text(fit(f.playing ? title_named(f.playing) : f.online ? tr("En línea", "Online") : f.comment.empty() ? tr("Desconectado", "Offline") : f.comment, 13.5f, room), r.x + 70, cy + 12, 13.5f, f.playing ? rgb(0x62E39A) : GREY);
            if (g) poster(*g, {r.x + w - 48, cy - 25, 34, 50}, 6);
            opacity = was, y += h + 8, id++;
            if (hit && g && !program(*g)) { const uint64_t to = g->id; end_clip(), under.clear(), dialog = NONE, closing = NONE, open_detail(*find(to)); return; }
        }
        if (s.all.empty()) y = paragraph(friends.running() ? tr("Buscando a tus amigos…", "Looking for your friends…") : tr("Todavía no hay amigos en la lista. Añádelos en la Lista de amigos del Menú HOME.", "There are no friends in the list yet. Add them in the HOME Menu's Friend List."), x, y + 12, 15, w, SOFT) + 8;
        y += 8;
        if (!friends.running() && line(705, "\uF01F", tr("Actualizar", "Refresh"), tr("Vuelve a conectarse, una vez por minuto", "Connects again, once a minute at most"))) friends.start(true);
        copy_code(706);
    }
    end_clip();
    longest[SIDE] = std::max(0.f, y + 40 - from - view.h);
}
void open_people(Dialog d) {
    if (dialog == d) { close_dialog(), play_sound("SE_CTR_MYMENU_OUT"); return; }
    if (d == SIDE_FRIENDS) friends.start(true);
    open_dialog(d, d == SIDE_ME ? 700 : 0), scroll[SIDE] = scroll_to[SIDE] = 0, play_sound("SE_CTR_MYMENU_IN");
}

void dialogs() {
    Game *g = find(aimed);
    const bool side_ = on_side(dialog);
    if ((g || of_people(side_ ? dialog : closing)) && (side_ || closing != NONE)) {
        const float t = spring(-1603, side_ ? 1.f : 0.f, side_ ? 260 : 420, side_ ? 27 : 40);
        if (side_ || t > 0.01f) {
            if (!side_) off = true;
            fill({0, 0, W, H}, rgb(0x050608, 0.66f * std::clamp(t, 0.f, 1.f)));
            of_people(side_ ? dialog : closing) ? people_panel(side_ ? dialog : closing, t) : side_panel(side_ ? dialog : closing, *g, t);
            off = false;
        } else closing = NONE;
        return;
    }
    closing = NONE;
    if (dialog == NONE) return;
    const float in = since(dialog_since, 280);
    opacity = in;
    if ((dialog == PICTURES || dialog == SHOTS) && g) {
        backdrop(true), fill({0, 0, W, H}, rgb(0x08090C, 0.45f)), dialog == PICTURES ? gallery(*g, in) : shots_page(*g, in), opacity = 1;
        return;
    }
    fill({0, 0, W, H}, rgb(0x050608, dialog == SHOT ? 0.9f : 0.62f));
    float w = 440, h = 322;
    if (dialog == KEYS) w = 660, h = 344;
    if (dialog == SHOT) w = W - 100, h = H - 60;
    const float grow = dialog_since + 20 > SDL_GetTicks() ? (put(-1602, 0.92f), 0.92f) : spring(-1602, 1, 380, 28);
    const SDL_FRect b = grown({(W - w) / 2, (H - h) / 2, w, h}, dialog == SHOT ? 1 : grow);
    if (dialog != SHOT) shadow(b, 28, 60, 0.6f, 18), box(b, 28, SHEET);
    const float x = b.x + 30, bw = b.w - 60;
    float y = b.y + 40;
    if (dialog == KEYS) {
        const std::string *const search_ptr = &::search;
        std::string &search = *typed;
        const bool looks = typed == search_ptr, noted = typed == &note;
        icon("search", x + 14, y, 34, GREY), text(search.empty() ? looks ? tr("Buscar un juego", "Look for a game") : noted ? tr("Nota del respaldo", "The copy's note") : typed == &new_name ? tr("Tu nombre", "Your name") : tr("Dirección MAC (12 cifras)", "MAC address (12 digits)") : fit(search, 26, bw - 50, true), x + 42, y, 26, search.empty() ? DIM : WHITE, 0, true);
        static bool capital = false;
        while (typed == &new_name && std::filesystem::u8path(new_name).wstring().size() > 10) { while ((new_name.back() & 0xC0) == 0x80) new_name.pop_back(); new_name.pop_back(); }
        const char *lines[] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
        y = b.y + 78;
        for (int l = 0; l < 4; l++, y += 48) {
            const int n = int(std::strlen(lines[l]));
            for (int i = 0; i < n; i++) if (button(401 + l * 10 + i, {x + float(l == 2 ? 30 : l == 3 ? 90 : 0) + float(i) * bw / 10, y, bw / 10 - 8, 40}, std::string(1, capital ? char(std::toupper(lines[l][i])) : lines[l][i]), QUIET)) search += capital ? char(std::toupper(lines[l][i])) : lines[l][i], capital = false, scroll_to[LIBRARY] = 0;
        }
        if (button(445, {x, y - 48, 82, 40}, capital ? "ABC" : "Abc", capital ? MAIN : QUIET)) capital = !capital;
        if (button(441, {x + 90 + 7 * bw / 10, y - 48, bw / 10 * 2 - 38, 40}, "\u2190") && !search.empty()) search.pop_back();
        if (button(442, {x, y + 4, bw * 0.3f - 8, 44}, tr("Borrar", "Clear"), QUIET)) search.clear();
        if (button(443, {x + bw * 0.3f, y + 4, bw * 0.4f - 8, 44}, tr("Espacio", "Space"))) search += ' ';
        if (button(444, {x + bw * 0.7f, y + 4, bw * 0.3f, 44}, looks ? tr("Buscar", "Search") : tr("Listo", "Done"), MAIN)) {
            const std::string named = typed == &new_name ? new_name : "";
            close_dialog();
            if (looks) focus = 0;
            if (!named.empty() && named != own_name()) {
                if (people::set_console_name(named)) name_known = false, play_sound("SE_CTR_COMMON_OK"), say(tr("Nombre cambiado.", "Name changed."));
                else play_sound("SE_CTR_COMMON_ERROR"), say(tr("No se pudo cambiar: cierra antes la consola.", "It could not be changed: close the console first."));
            }
        }
    } else if (dialog == SHOT && shot < shots.size()) {
        const SDL_FRect r{b.x, b.y, b.w, b.h - 80};
        if (const Picture *p = picture_at(shots[shot], 1600)) {
            float pw, ph;
            SDL_GetTextureSize(p->t, &pw, &ph);
            const float k = std::min(r.w / pw, r.h / ph) * (0.94f + 0.06f * in);
            const SDL_FRect at{r.x + (r.w - pw * k) / 2, r.y + (r.h - ph * k) / 2, pw * k, ph * k};
            shadow(at, 16, 50, 0.6f, 14), image(p->t, at, 16);
        }
        y = b.y + b.h - 50;
        const float q = std::min(210.f, (bw - 24) / 3), left = b.x + (b.w - 3 * q - 24) / 2;
        if (button(401, {left, y, q, 44}, tr("Copiar imagen", "Copy picture"), MAIN)) say(copy_picture(shots[shot]) ? tr("Imagen copiada.", "Picture copied.") : tr("No se pudo copiar.", "It could not be copied."));
        if (button(402, {left + q + 12, y, q, 44}, tr("Abrir la carpeta", "Open the folder"), PLAIN, "folder")) folder_opened(shots[shot].parent_path());
        if (button(405, {left + 2 * q + 24, y, q, 44}, tr("Cerrar", "Close"), QUIET)) close_dialog();
    } else close_dialog();
    opacity = 1;
}

// ---- the settings: their parts at the left, and each one with a picture of what it does ----

struct Row { std::string key; std::string es, en; std::vector<std::pair<const char *, const char *>> values; bool for_all; const char *glyph, *about_es, *about_en; int part; };
enum Part { GENERAL, SCREENS_, PICTURE, CONTROLS, ART, FRIENDS, SYSTEM, ABOUT, PARTS };
const std::vector<Row> rows{
    {"layout", "Colocación", "Layout", {{"Una junto a otra", "Side by side"}, {"Una sobre otra", "One above the other"}, {"Grande y pequeña", "One large, one small"}, {"Una en la esquina", "One in the corner"}, {"Solo una", "Only one"}}, false, "\uF000", "Cómo se reparten las dos pantallas", "How the two screens share the window", SCREENS_},
    {"swap", "Intercambiar pantallas", "Swap the screens", {{"No", "No"}, {"Sí", "Yes"}}, false, "\uF001", "La táctil pasa al sitio de la superior", "The touch screen takes the upper one's place", SCREENS_},
    {"back", "Fondo", "Background", {{"Desenfocado", "Blurred"}, {"Negro", "Black"}, {"Blanco", "White"}, {"Gris", "Grey"}, {"Rojo", "Red"}, {"Azul", "Blue"}}, false, "\uF002", "Lo que rodea a las pantallas", "What is around the screens", SCREENS_},
    {"res", "Nitidez", "Sharpness", {{"Automática", "Automatic"}, {"Como en la consola", "As on the console"}, {"Doble", "Double"}, {"Triple", "Triple"}, {"Cuádruple", "Quadruple"}}, false, "\uF003", "Más detalle pide más a tu tarjeta gráfica", "More detail asks more of your graphics card", PICTURE},
    {"filter", "Filtro", "Filter", {{"Normal", "Normal"}, {"Suavizada", "Smooth"}, {"Píxeles nítidos", "Sharp pixels"}, {"Pantalla LCD", "LCD screen"}}, false, "\uF004", "Cómo se amplía la imagen", "How the picture is enlarged", PICTURE},
    {"stereo", "Imagen 3D", "3D picture", {{"Apagada", "Off"}, {"Rojo y cian", "Red and cyan"}, {"Lado a lado", "Side by side"}}, false, "\uF005", "Con gafas de colores o un televisor 3D", "With coloured glasses or a 3D television", PICTURE},
    {"show_fps", "Velocidad del juego (FPS)", "Game speed (FPS)", {{"No", "No"}, {"Sí", "Yes"}}, true, "\uF007", "Un contador en la esquina mientras juegas", "A counter in the corner while you play", PICTURE},
    {"motion", "Giroscopio", "Motion controls", {{"Automático", "Automatic"}, {"Mando", "Controller"}, {"Ratón", "Mouse"}, {"Teléfono", "Phone"}, {"Ninguno", "None"}}, false, "\uF006", "Con qué se inclina la consola", "What tilts the console", CONTROLS},
    {"gyro", "Sensibilidad del giroscopio", "Motion sensitivity", {{"Muy baja", "Very low"}, {"Baja", "Low"}, {"Normal", "Normal"}, {"Alta", "High"}, {"Muy alta", "Very high"}}, true, "\uF011", "Cuánto gira con cada movimiento", "How far each movement turns it", CONTROLS},
    {"zone", "Zona muerta de la palanca", "Stick dead zone", {{"Muy poca", "Very little"}, {"Poca", "Little"}, {"Normal", "Normal"}, {"Mucha", "Large"}, {"Muchísima", "Very large"}}, true, "\uF008", "Lo que la palanca ignora cerca del centro", "What the stick ignores near its middle", CONTROLS},
    {"shake", "Vibración", "Vibration", {{"No", "No"}, {"Sí", "Yes"}}, true, "\uF009", "En los juegos de DS y Game Boy Advance que la usan", "In the DS and Game Boy Advance games that use it", CONTROLS},
};
struct Place { std::filesystem::path general; std::string line, own; int at; const port_settings::Choice *choice; bool motion; };
int value_of(const Row &row, const Game *g, Place *where = nullptr) {
    const auto c = std::find_if(port_settings::choices.begin(), port_settings::choices.end(), [&](const auto &o) { return row.key == o.key; });
    const bool listed = c != port_settings::choices.end(), motion = row.key == "motion";
    const std::string line = listed ? c->line : row.key;
    const auto general = motion ? native_build::dist() / "userdata" / "settings.ini" : settings_file();
    const std::string own = g && has_own(g->id) ? library::line_of(own_file(g->id), line) : "", v = !own.empty() ? own : library::line_of(general, line);
    int at = listed ? c->first : 0;
    for (size_t i = 0; i < row.values.size(); i++)
        if (!v.empty() && v == (motion ? port_settings::MOTIONS[i] : std::to_string(listed ? c->values[i] : int(i)))) at = int(i);
    if (where) *where = {general, line, own, at, listed ? &*c : nullptr, motion};
    return at;
}
int value_of(const char *key, const Game *g) {
    for (const Row &r : rows) if (r.key == key) return value_of(r, g);
    return 0;
}

// a small window that is arranged, coloured and enlarged as the games' will be, with the pictures of one of them
SDL_Texture *small_[2] = {};
void preview(SDL_FRect r, const Game *g) {
    const Game *of = g ? g : find(selected);
    if (!of || program(*of)) for (const Game &o : games) if (!program(o)) { of = &o; break; }
    const int layout = value_of("layout", g), back_ = value_of("back", g), res = value_of("res", g), filter = value_of("filter", g), stereo = value_of("stereo", g);
    const bool swap = value_of("swap", g) == 1;
    shadow(r, 16, 26, 0.35f, 8);
    const Colour plain[] = {rgb(0x23252D), rgb(0x000000), rgb(0xF2F2F2), rgb(0x6A6C72), rgb(0xA3101C), rgb(0x14489E)};
    static Colour now = plain[0];
    now = {ease(-1801, plain[back_].r, 9), ease(-1802, plain[back_].g, 9), ease(-1803, plain[back_].b, 9), 1};
    box(r, 16, now);
    const float blur = ease(-1804, back_ ? 0.f : 1.f, 9);
    if (SDL_Texture *t = of ? soft_of(*of) : nullptr; t && blur > 0.01f) image(t, r, 16, {1.2f, 1.2f, 1.2f, blur});
    // where each one goes
    const float m = 12, w = r.w - 2 * m, h = r.h - 2 * m;
    auto fit_in = [&](float ratio, float x, float y, float fw, float fh) {
        const float k = std::min(fw / ratio, fh);
        return SDL_FRect{r.x + m + x + (fw - k * ratio) / 2, r.y + m + y + (fh - k) / 2, k * ratio, k};
    };
    const float a = 5.f / 3, b = 4.f / 3;
    SDL_FRect to[2];
    for (int i = 0; i < 2; i++) { // place 0: the main one
        const int s = i ^ int(swap);
        const float ratio = s ? b : a;
        switch (layout) {
        case 0: to[s] = fit_in(ratio, i ? w * 0.53f : 0, 0, w * 0.47f, h); break;
        case 1: to[s] = fit_in(ratio, 0, i ? h * 0.51f : 0, w, h * 0.49f); break;
        case 2: to[s] = fit_in(ratio, i ? w * 0.74f : 0, i ? h * 0.3f : 0, i ? w * 0.26f : w * 0.72f, i ? h * 0.4f : h); break;
        case 3: to[s] = i ? fit_in(ratio, w * 0.76f, h * 0.64f, w * 0.24f, h * 0.36f) : fit_in(ratio, 0, 0, w, h); break;
        default: to[s] = i ? fit_in(ratio, w * 0.45f, h * 0.45f, w * 0.1f, h * 0.1f) : fit_in(ratio, 0, 0, w, h); break;
        }
    }
    const float gone = ease(-1805, layout == 4 ? 0.f : 1.f, 12);
    const Picture *hero_ = of ? picture_at(art::folder_of(of->id) / "hero.img", 800) : nullptr, *grid_ = of ? picture_at(art::folder_of(of->id) / "grid.img", 720) : nullptr;
    // as many points as it draws, so that the sharpness and the filter are seen
    const int times[] = {3, 1, 2, 3, 4}, width_[] = {100, 80};
    for (int s = 0; s < 2; s++) {
        const int tw = width_[s] * times[res], th = 60 * times[res];
        float ow = 0, oh = 0;
        if (small_[s]) SDL_GetTextureSize(small_[s], &ow, &oh);
        if (int(ow) != tw) SDL_DestroyTexture(small_[s]), small_[s] = SDL_CreateTexture(R, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, tw, th);
        if (!small_[s]) return;
        SDL_Texture *const was = SDL_GetRenderTarget(R);
        const float o = opacity;
        opacity = 1;
        SDL_SetRenderTarget(R, small_[s]);
        SDL_SetRenderDrawColorFloat(R, 0.12f, 0.13f, 0.17f, 1), SDL_RenderClear(R);
        if (const Picture *p = s ? grid_ ? grid_ : hero_ : hero_ ? hero_ : grid_) {
            float pw, ph;
            SDL_GetTextureSize(p->t, &pw, &ph);
            const float ratio = float(tw) / float(th), fw = std::min(pw, ph * ratio), fh = fw / ratio;
            const SDL_FRect from{(pw - fw) * (s ? 0.5f : 0.62f), (ph - fh) * (s ? 0.35f : 0.5f), fw, fh};
            picture(p->t, {0, 0, float(tw), float(th)}, {1, 1, 1, 1}, &from);
        } else if (of) if (SDL_Texture *t = icon_of(*of)) picture(t, {float(tw - th) / 2, 0, float(th), float(th)});
        SDL_SetRenderTarget(R, was), opacity = o;
        SDL_SetTextureScaleMode(small_[s], filter >= 2 ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    }
    for (const int s : {int(swap), 1 - int(swap)}) { // the small one over the large one
        SDL_FRect f = to[s];
        const int k = -1810 - s * 4;
        f = {r.x + spring(k, f.x - r.x, 240, 25), r.y + spring(k - 1, f.y - r.y, 240, 25), spring(k - 2, f.w, 240, 25), spring(k - 3, f.h, 240, 25)};
        const float o = opacity;
        if (s != int(swap)) opacity *= gone;
        shadow(f, 5, 12, 0.35f, 3);
        SDL_Texture *t = small_[s];
        if (!s && stereo == 1) {
            image(t, f, 5, {1, 0.12f, 0.12f, 1});
            SDL_SetTextureBlendMode(t, SDL_BLENDMODE_ADD);
            image(t, {f.x + 4, f.y, f.w - 4, f.h}, 5, {0, 0.95f, 0.95f, 1});
            SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        } else if (!s && stereo == 2) image(t, {f.x, f.y, f.w / 2, f.h}, 5), image(t, {f.x + f.w / 2, f.y, f.w / 2, f.h}, 5);
        else image(t, f, 5);
        if (filter == 1) for (const float d : {-1.6f, 1.6f}) image(t, {f.x + d, f.y + d / 2, f.w, f.h}, 5, {1, 1, 1, 0.35f});
        if (filter == 3) {
            const float step = f.h / float(60 * times[res]) * float(std::max(1, times[res] / 2));
            for (float y = f.y + step; y < f.y + f.h && step > 0.8f; y += step) fill({f.x, y, f.w, step * 0.28f}, rgb(0x000000, 0.34f));
        }
        opacity = o;
    }
    if (const float n = ease(-1806, value_of("show_fps", nullptr) ? 1.f : 0.f, 12); n > 0.01f) box({r.x + r.w - 72, r.y + 10, 62, 24}, 8, rgb(0x000000, 0.7f * n)), text("60 FPS", r.x + r.w - 41, r.y + 22, 12, rgb(0x5CF08A, n), 0.5f, true);
}

int part = GENERAL;
bool full_asked = false; // the launcher's own window
// what the PC has: only their names, neither is opened
struct Devices { std::vector<std::string> microphones, cameras; } devices;
void look_for_devices() {
    devices = {};
    int n = 0;
    if (SDL_AudioDeviceID *ids = SDL_GetAudioRecordingDevices(&n)) { for (int i = 0; i < n; i++) if (const char *t = SDL_GetAudioDeviceName(ids[i])) devices.microphones.push_back(t); SDL_free(ids); }
    if (SDL_InitSubSystem(SDL_INIT_CAMERA)) {
        if (SDL_CameraID *ids = SDL_GetCameras(&n)) { for (int i = 0; i < n; i++) if (const char *t = SDL_GetCameraName(ids[i])) devices.cameras.push_back(t); SDL_free(ids); }
        SDL_QuitSubSystem(SDL_INIT_CAMERA);
    }
}
struct PartOf { const char *glyph, *es, *en, *about_es, *about_en; uint32_t from, to; };
const PartOf parts[PARTS]{
    {"\uF00C", "General", "General", "Sonidos, inicio y accesos directos", "Sounds, start and shortcuts", 0x7D8799, 0x555E70},
    {"\uE7F4", "Pantallas", "Screens", "Cómo se ven las dos pantallas en tu monitor", "How the two screens look on your monitor", 0x2E9BFF, 0x0B63D6},
    {"\uF00D", "Imagen", "Picture", "Nitidez, filtros y 3D", "Sharpness, filters and 3D", 0xB06BFF, 0x7434D9},
    {"\uE7FC", "Controles", "Controls", "Mando, giroscopio y vibración", "Controller, motion and vibration", 0xFF9B2E, 0xE56A00},
    {"\uF00E", "Carátulas", "Artwork", "Los banners, logos y carátulas de tus juegos", "Your games' banners, logos and covers", 0x35CE72, 0x0F9A4A},
    {"\uF019", "Amigos", "Friends", "Los archivos de tu propia 3DS, si quieres usarlos", "The files of your own 3DS, if you want to use them", 0x25C9C3, 0x0A8C94},
    {"\uE8B7", "Sistema", "System", "El almacenamiento y los archivos de Nintendo DS y DSi", "Storage, and the files of Nintendo DS and DSi", 0x5B74FF, 0x3147C9},
    {"\uE946", "Acerca de", "About", "Nativ3DS y tu biblioteca", "Nativ3DS and your library", 0xFF4356, 0xD0001A},
};
void tile(const PartOf &p, const char *glyph, float x, float y, float size) {
    box({x, y - size / 2, size, size}, size * 0.29f, rgb(p.from), rgb(p.to)), text(glyph, x + size / 2, y, size * 0.56f, WHITE, 0.5f);
}
void choose_part(int p) {
    if (part == p) return;
    part = p, part_since = SDL_GetTicks(), scroll[page] = scroll_to[page] = 0;
}
void config_page(SDL_FRect r, Game *g) {
    auto own_ones = [&](bool want) { // turned on again, they are as they were
        std::error_code ec;
        const auto f = own_file(scope);
        if (want == has_own(scope)) return;
        if (want) std::filesystem::create_directories(f.parent_path(), ec), std::filesystem::exists(f.wstring() + L".off", ec) ? std::filesystem::rename(f.wstring() + L".off", f, ec) : void(std::ofstream(f));
        else std::filesystem::rename(f, f.wstring() + L".off", ec);
    };
    if (g && (part < SCREENS_ || part > CONTROLS)) part = SCREENS_;
    const int first = g ? int(SCREENS_) : 0, last = g ? int(CONTROLS) : PARTS - 1;
    if (!by_mouse && focus >= 120 + first && focus <= 120 + last) choose_part(focus - 120);

    // the parts
    const float sw = W < 1000 ? 196 : 250, each = std::min(54.f, (r.h - (g ? 190 : 80)) / float(PARTS)), x0 = r.x;
    float top = r.y + 74;
    if (g) {
        shadow({x0, r.y - 2, 60, 60}, 14, 18, 0.35f), cover(*g, {x0, r.y - 2, 60, 60}, 14);
        const auto lines = wrap(g->name, 17, sw - 78, 2);
        for (size_t i = 0; i < lines.size(); i++) text(lines[i], x0 + 74, r.y + 28 + (float(i) - float(lines.size() - 1) / 2) * 21, 17, WHITE, 0, true);
        top = r.y + 82;
    } else text(tr("Ajustes", "Settings"), x0 + 2, r.y + 20, 32, WHITE, 0, true);
    const float mark_ = spring(-1830, float(part - first) * each, 380, 30);
    box({x0 - 8, top + mark_, sw, each - 6}, 16, rgb(0xFFFFFF, 0.17f));
    box({x0 - 8, top + mark_ + (each - 6) / 2 - 10, 4, 20}, 2, RED);
    for (int i = first; i <= last; i++) {
        const SDL_FRect b{x0 - 8, top + float(i - first) * each, sw, each - 6};
        const float t = arrive(i - first, page_since), was = opacity, c = ease((120 + i) * 4 + 1, chosen(120 + i) ? 1.f : 0.f, 18), pop = spring((120 + i) * 4 + 2, part == i ? 1.f : 0.f, 420, 16);
        const bool hit = item(120 + i, b);
        opacity *= t;
        if (part != i) box(b, 16, rgb(0xFFFFFF, 0.07f * c));
        if (!by_mouse && c > 0.01f) outline({b.x - 2, b.y - 2, b.w + 4, b.h + 4}, 18, 2.4f, rgb(0xFFFFFF, c));
        const float s = 32 * (1 + 0.10f * pop);
        tile(parts[i], parts[i].glyph, b.x + 16 - (s - 32) / 2 - 18 * (1 - t), b.y + b.h / 2, s);
        text(tr(parts[i].es, parts[i].en), b.x + 62 - 18 * (1 - t), b.y + b.h / 2, 16, mixed(SOFT, WHITE, std::max(c, std::clamp(pop, 0.f, 1.f))), 0, true);
        opacity = was;
        if (hit) choose_part(i), play_sound("SE_CTR_HOME_SUB_MENU_BTN");
    }
    if (g) {
        bool own = has_own(scope);
        const SDL_FRect b{x0 - 8, top + 3 * each + 12, sw, 66};
        if (toggle(60, b, tr("Ajustes propios", "Its own"), own, own ? tr("Lo dorado es suyo", "In gold, its own") : tr("Usa los generales", "Uses the general"))) own_ones(own);
    }

    // what is in the chosen one
    const PartOf &p = parts[part];
    const float x = r.x + sw + 34, w = r.w - sw - 34, in = out(float(SDL_GetTicks() - std::max(page_since, part_since)) / 360), was_ = opacity;
    if (in < 1) moving = true;
    opacity *= in;
    text(tr(p.es, p.en), x + 2, r.y + 14 + 10 * (1 - in), 24, WHITE, 0, true), text(fit(tr(p.about_es, p.about_en), 14, w), x + 2, r.y + 42 + 10 * (1 - in), 14, SOFT);
    opacity = was_;
    const SDL_FRect view{x - 12, r.y + 62, w + 40, r.h - 62};
    const uint64_t from = std::max(page_since, part_since);
    float y = view.y + 14 - scroll[page];
    const float started = y;
    int n = 0;
    begin_clip(view);
    auto place = [&](float h, auto &&what) { // each a little after the one before
        const float t = arrive(n++, from), was = opacity;
        const SDL_FRect b{x, y + 18 * (1 - t), w, h};
        opacity *= t * edge(b, view);
        what(b), opacity = was, y += h + 8;
    };
    auto switch_ = [&](int id, const char *key, bool first_, const char *glyph, const std::string &label, const std::string &about_) {
        place(66, [&](SDL_FRect b) {
            bool v = on(key, first_);
            if (toggle(id, b, label, v, about_, true, 70)) library::keep(key, v ? "1" : "0"), sounds_on = on("sounds");
            tile(p, glyph, b.x + 16, b.y + b.h / 2, 38);
        });
    };
    auto facts_ = [&](std::vector<std::array<std::string, 3>> all) { // large figures, one beside another
        place(104, [&](SDL_FRect b) {
            const float cw = (b.w - 12 * float(all.size() - 1)) / float(all.size());
            for (size_t i = 0; i < all.size(); i++) {
                const SDL_FRect c{b.x + float(i) * (cw + 12), b.y, cw, b.h};
                box(c, 18, rgb(0xFFFFFF, 0.09f)), text(all[i][0], c.x + c.w - 32, c.y + 30, 24, rgb(0xFFFFFF, 0.55f), 0.5f);
                text(fit(all[i][1], 24, cw - 64, true), c.x + 18, c.y + 40, 24, WHITE, 0, true), text(fit(all[i][2], 13, cw - 32), c.x + 18, c.y + 74, 13, SOFT);
            }
        });
    };
    uint64_t space = 0;
    uint32_t minutes = 0;
    int many = 0;
    for (const Game &o : games) if (!program(o)) many++, space += o.size, minutes += o.minutes;
    switch (part) {
    case GENERAL:
        switch_(80, "sounds", true, "\uE767", tr("Sonidos", "Sounds"), tr("Los del Menú HOME, al moverte y al elegir", "The HOME Menu's, as you move and choose"));
        place(66, [&](SDL_FRect b) {
            const std::vector<std::string> v{tr("Bajo", "Low"), tr("Normal", "Normal"), tr("Alto", "High")};
            const int at = std::clamp(std::atoi(library::kept("volume", "1").c_str()), 0, 2);
            if (const int d = pick(85, b, tr("Volumen", "Volume"), v[size_t(at)], false, tr("De los sonidos y de la música", "Of the sounds and the music"), 70, at, 3)) library::keep("volume", std::to_string((at + d + 3) % 3)), set_volume();
            tile(p, "\uF011", b.x + 16, b.y + b.h / 2, 38);
        });
        place(66, [&](SDL_FRect b) {
            const std::vector<std::string> v{tr("Apagada", "Off"), tr("Menú HOME", "HOME Menu"), "Nintendo eShop"};
            const int at = own_music();
            if (const int d = pick(97, b, tr("Música", "Music"), v[size_t(at)], false, tr("La de tu consola, bajita, mientras eliges", "Your console's, quietly, while you choose"), 70, at, 3)) library::keep("tune", std::to_string((at + d + 3) % 3));
            tile(p, "\uF012", b.x + 16, b.y + b.h / 2, 38);
        });
        if (own_music() == 2) place(66, [&](SDL_FRect b) {
            const bool hit = item(98, b, true);
            const float h = ease(98 * 4 + 1, chosen(98) ? 1.f : 0.f, 18);
            box(b, 18, rgb(0xFFFFFF, 0.09f + 0.09f * h));
            if (!by_mouse && chosen(98)) outline({b.x - 3, b.y - 3, b.w + 6, b.h + 6}, 21, 2.4f, WHITE);
            tile(p, "\uE8B7", b.x + 16, b.y + b.h / 2, 38);
            text(tr("Más temas de la eShop", "More eShop themes"), b.x + 70, b.y + b.h / 2 - 10, 15.5f, WHITE, 0, true);
            text(fit(tr("Pon aquí tus canciones (mp3, m4a, wav) y sonarán al azar", "Put your songs here (mp3, m4a, wav): they are heard in any order"), 12.5f, b.w - 90), b.x + 70, b.y + b.h / 2 + 12, 12.5f, GREY);
            if (hit) { std::error_code ec; std::filesystem::create_directories(tune::shop_folder(), ec), folder_opened(tune::shop_folder()); }
        });
        switch_(86, "songs", true, "\uF01D", tr("Canción de cada juego", "Each game's song"), tr("Primero suena su logo, como en la consola, y luego la música", "First its logo sounds, as on the console, and then the music"));
        place(66, [&](SDL_FRect b) {
            bool v = library::line_of(console_settings(), "discord") != "0";
            if (toggle(88, b, tr("Mostrar en Discord", "Show on Discord"), v, tr("Lo que haces en el launcher y a qué juegas", "What you do in the launcher, and what you play"), true, 70)) library::write_line(console_settings(), "discord", v ? "1" : "0"), discord_now(true);
            tile(p, "\uF021", b.x + 16, b.y + b.h / 2, 38);
        });
        switch_(71, "launcher_full", false, "\uF00A", tr("Launcher a pantalla completa", "Launcher in full screen"), tr("F11 también lo cambia", "F11 changes it too"));
        if (const bool v = on("launcher_full", false); v != bool(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) && v != full_asked) SDL_SetWindowFullscreen(window, v), full_asked = v;
        switch_(72, "menu_full", on("play_full"), "\uE80F", tr("Menú HOME a pantalla completa", "HOME Menu in full screen"), tr("Al abrirlo; F11 lo cambia dentro", "As it opens; F11 changes it there"));
        switch_(87, "play_full", true, "\uE7FC", tr("Juegos a pantalla completa", "Games in full screen"), tr("Al abrirlos; F11 lo cambia al jugar", "As they open; F11 changes it as you play"));
        switch_(81, "shortcuts", true, "\uE71B", tr("Acceso directo al instalar", "Shortcut when installing"), tr("Cada juego nuevo, en el escritorio cuando esté listo", "Each new game, on the desktop once it is ready"));
        switch_(82, "return", true, "\uF013", tr("Volver al launcher", "Back to the launcher"), tr("Se abre otra vez al cerrar el juego", "It opens again when the game closes"));
        switch_(83, "to_menu", false, "\uE80F", tr("Abrir directo el Menú HOME", "Open the HOME Menu directly"), tr("Mantén Mayús al abrir para ver el launcher", "Hold Shift as it opens to see the launcher"));
        break;
    case CONTROLS:
        place(92, [&](SDL_FRect b) {
            const char *const name = pad ? SDL_GetGamepadName(pad) : nullptr;
            box(b, 18, rgb(p.from, 0.30f), rgb(p.to, 0.22f));
            text(pad ? "\uE7FC" : "\uF014", b.x + 52, b.y + b.h / 2, 46, WHITE, 0.5f);
            text(fit(pad ? name ? name : tr("Mando", "Controller") : tr("Teclado y ratón", "Keyboard and mouse"), 19, b.w - 130, true), b.x + 98, b.y + 36, 19, WHITE, 0, true);
            box({b.x + 99, b.y + 57, 9, 9}, 4.5f, pad ? rgb(0x3DDC76) : rgb(0xFFFFFF, 0.4f));
            text(pad ? tr("Mando conectado", "Controller connected") : tr("Conecta un mando y aparecerá aquí", "Connect a controller and it will be here"), b.x + 116, b.y + 61, 14, SOFT);
        });
        [[fallthrough]];
    case SCREENS_: case PICTURE:
        if (part != CONTROLS) place(std::clamp(r.h * 0.42f, 170.f, 300.f), [&](SDL_FRect b) {
            const float pw = std::min(b.w, b.h * 16 / 9);
            box(b, 18, rgb(0x0A0B10, 0.35f)), preview({b.x + (b.w - pw) / 2 + 10, b.y + 10, pw - 20, b.h - 20}, g);
        });
        for (size_t i = 0; i < rows.size(); i++) {
            const Row &row = rows[i];
            if (row.part != part || (g && row.for_all)) continue;
            place(66, [&](SDL_FRect b) {
                Place at;
                value_of(row, g, &at);
                const std::string label = tr(row.es.c_str(), row.en.c_str()), about_ = tr(row.about_es, row.about_en);
                int d = 0;
                if (row.values.size() == 2) {
                    bool v = at.at == 1;
                    d = toggle(200 + int(i), b, label, v, about_, true, 70, !at.own.empty());
                } else d = pick(200 + int(i), b, label, tr(row.values[size_t(at.at)].first, row.values[size_t(at.at)].second), !at.own.empty(), about_, 70, at.at, int(row.values.size()));
                tile(p, row.glyph, b.x + 16, b.y + b.h / 2, 38);
                if (!d) return;
                if (g) own_ones(true);
                const size_t next = size_t((at.at + d + int(row.values.size())) % int(row.values.size()));
                library::write_line(g ? own_file(scope) : at.general, at.line, at.motion ? port_settings::MOTIONS[next] : std::to_string(at.choice ? at.choice->values[next] : int(next)));
            });
        }
        if (part == CONTROLS && !g) switch_(84, "swap_buttons", false, "\uF001", tr("Intercambiar A/B y X/Y del mando", "Swap A/B and X/Y on the controller"), tr("Solo en el launcher", "Only in the launcher"));
        break;
    case ART: {
        const bool has_key = !library::kept("steamgriddb").empty();
        int with = 0;
        static std::map<uint64_t, bool> there;
        static uint64_t looked = 0;
        if (!looked || SDL_GetTicks() - looked > 3000) {
            looked = SDL_GetTicks() + 1, there.clear();
            std::error_code ec;
            for (const Game &o : games) if (!program(o)) there[o.id] = std::filesystem::exists(art::folder_of(o.id) / "grid.img", ec);
        }
        for (const auto &[id, yes] : there) with += yes;
        place(150, [&](SDL_FRect b) { // some of the covers there are
            box(b, 18, rgb(0xFFFFFF, 0.09f));
            float cx = b.x + 18;
            for (const Game *o : on_home()) {
                if (cx + 76 > b.x + b.w - 12) break;
                poster(*o, {cx, b.y + 18, 76, 114}, 9, WHITE), cx += 88;
            }
        });
        place(66, [&](SDL_FRect b) {
            box(b, 18, rgb(0xFFFFFF, 0.07f)), tile(p, "\uF010", b.x + 16, b.y + b.h / 2, 38);
            text("SteamGridDB", b.x + 70, b.y + 22, 16, WHITE, 0, true);
            text(fit(finder.bad_key ? tr("No acepta esta clave", "It doesn't take this key") : has_key ? tr("Conectado. Se le envían los nombres de tus juegos para buscar sus imágenes", "Connected. It is sent your games' names to find their pictures") : tr("Con tu clave gratuita, cada juego muestra su banner, su logo y su carátula", "With your own free key each game shows its banner, logo and cover"), 13, b.w - 210), b.x + 70, b.y + 44, 13, finder.bad_key ? GOLD : SOFT);
            text(std::to_string(with) + " / " + std::to_string(many), b.x + b.w - 22, b.y + b.h / 2, 16, WHITE, 1, true);
        });
        place(50, [&](SDL_FRect b) {
            const float q = std::min(220.f, (b.w - 24) / 3);
            if (act(90, {b.x, b.y + 4, q, 46}, tr("Conseguir clave", "Get a key"), false, -1, "\uF015")) ShellExecuteW(nullptr, L"open", L"https://www.steamgriddb.com/profile/preferences/api", nullptr, nullptr, SW_SHOWNORMAL);
            if (act(91, {b.x + q + 12, b.y + 4, q, 46}, tr("Pegar clave", "Paste key"), true, -1, "\uF010")) {
                char *c = SDL_GetClipboardText();
                std::string k = c ? c : "";
                SDL_free(c);
                k.erase(std::remove_if(k.begin(), k.end(), [](unsigned char x_) { return x_ <= ' '; }), k.end());
                if (k.size() < 16 || k.size() > 128 || !std::all_of(k.begin(), k.end(), [](unsigned char x_) { return std::isalnum(x_) || x_ == '-' || x_ == '_'; })) say(tr("Lo que hay copiado no es una clave.", "What is copied isn't a key.")), play_sound("SE_CTR_COMMON_ERROR");
                else art::set_key(k), finder.bad_key = 0, finder.again(), look_for_art(), say(tr("Clave guardada. Buscando las imágenes…", "Key saved. Looking for the pictures…"));
            }
            if (has_key && act(92, {b.x + 2 * q + 24, b.y + 4, q, 46}, tr("Quitar", "Remove"), false, -1, "\uF016")) art::set_key(""), finder.bad_key = 0;
        });
        switch_(89, "game_info", true, "\uF020", tr("Información de los juegos", "About the games"), tr("Descarga las listas de GameTDB, sin decir qué juegos tienes", "Downloads GameTDB's lists, without saying which games you have"));
        break;
    }
    case FRIENDS: {
        std::error_code ec;
        const auto folder = identity_folder();
        const auto has = [&](const char *f) { return std::filesystem::exists(folder / f, ec); };
        const bool seed = has("LocalFriendCodeSeed_B"), serial = has("SecureInfo_A") || !library::line_of(console_settings(), "console_serial").empty(),
                   mac = !library::line_of(console_settings(), "console_mac").empty(), cert = has("ctr-common-1-key.der"), account = has("otp.bin") && has("ctcert.bin"), ready = seed && serial && mac && cert;
        static std::string written; // the address, as it is typed
        if (dialog != KEYS && !written.empty()) keep_mac(written), written.clear();
        place(92, [&](SDL_FRect b) {
            box(b, 18, rgb(p.from, 0.30f), rgb(p.to, 0.22f));
            text(p.glyph, b.x + 52, b.y + b.h / 2, 46, WHITE, 0.5f);
            text(ready ? tr("Listo para conectarse", "Ready to connect") : tr("Usa la identidad de tu 3DS", "Use your 3DS' identity"), b.x + 98, b.y + 34, 19, WHITE, 0, true);
            text(fit(!ready && seed && serial && mac ? tr("Falta el certificado, que se prepara con aes_keys.txt al instalar", "The certificate is missing: it is made with aes_keys.txt when installing") : tr("Opcional. Se copian a la carpeta de Nativ3DS y solo se usan con los servidores de Nintendo", "Optional. They are copied to Nativ3DS' folder and used only with Nintendo's servers"), 13.5f, b.w - 118), b.x + 98, b.y + 60, 13.5f, SOFT);
        });
        place(50, [&](SDL_FRect b) {
            const std::string one = tr("Elegir carpeta", "Choose a folder"), two = tr("Escribir la MAC", "Type the MAC");
            const float a = act_width(one, 0, "i"), c = act_width(two, 0, "i");
            if (act(93, {b.x, b.y + 4, a, 46}, one, true, -1, "\uE8B7")) ask_for_folder();
            if (act(94, {b.x + a + 12, b.y + 4, c, 46}, two, false, -1, "\uE70F")) typed = &written, open_dialog(KEYS, 411);
        });
        for (const auto &[glyph, label, about_, yes] : {std::tuple{"\uE8EC", tr("Clave de amigo", "Friend code"), std::string("LocalFriendCodeSeed_B"), seed}, std::tuple{"\uF01A", tr("Número de serie", "Serial number"), std::string("SecureInfo_A"), serial},
                                                      std::tuple{"\uE71B", tr("Dirección MAC", "MAC address"), tr("mac.txt, o escríbela tú", "mac.txt, or type it"), mac}, std::tuple{"\uF010", tr("Nintendo Network ID", "Nintendo Network ID"), tr("otp.mem u otp.bin. Solo hace falta para tu cuenta", "otp.mem or otp.bin. Only your account needs it"), account}})
            place(60, [&](SDL_FRect b) {
                box(b, 18, rgb(0xFFFFFF, 0.07f)), tile(p, glyph, b.x + 16, b.y + b.h / 2, 36);
                text(label, b.x + 70, b.y + 20, 15.5f, WHITE, 0, true), text(fit(about_, 13, b.w - 200), b.x + 70, b.y + 41, 13, GREY);
                if (yes) box({b.x + b.w - 46, b.y + b.h / 2 - 13, 26, 26}, 13, rgb(0x22B45C)), text("\uE73E", b.x + b.w - 33, b.y + b.h / 2, 15, WHITE, 0.5f);
                else text(tr("Falta", "Missing"), b.x + b.w - 22, b.y + b.h / 2, 14, GREY, 1, true);
            });
        place(66, [&](SDL_FRect b) {
            bool v = library::line_of(console_settings(), "friends_online") != "0";
            if (toggle(87, b, tr("Conectarse a los amigos", "Go online with friends"), v, tr("Al abrir la consola, si están los archivos", "As the console opens, if the files are there"), true, 70)) library::write_line(console_settings(), "friends_online", v ? "1" : "0");
            tile(p, "\uF019", b.x + 16, b.y + b.h / 2, 38);
        });
        break;
    }
    case SYSTEM: {
        static uint64_t looked = 0, room = 0;
        if (looked != from) { // as it opens
            looked = from, look_for_bioses(), look_for_devices();
            std::error_code ec;
            const auto s = std::filesystem::space(native_build::dist(), ec);
            room = ec ? 0 : s.available;
        }
        const auto open_ = [](const std::filesystem::path &f) {
            std::error_code ec;
            std::filesystem::create_directories(f, ec);
            ShellExecuteW(nullptr, L"open", f.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        };
        facts_({{"\uE7FC", size_text(space), tr("Tus juegos", "Your games")}, {"\uF017", size_text(room), tr("Libre en el disco", "Free on the disk")}});
        place(50, [&](SDL_FRect b) {
            const std::string one = tr("Carpeta de Nativ3DS", "Nativ3DS folder"), two = tr("Tarjeta SD", "SD card");
            const float a = act_width(one, 0, "i"), c = act_width(two, 0, "i");
            if (act(95, {b.x, b.y + 4, a, 46}, one, false, -1, "\uE8B7")) open_(native_build::dist());
            if (act(96, {b.x + a + 12, b.y + 4, c, 46}, two, false, -1, "\uE8B7")) open_(library::sd());
        });
        // the console's own, as in its Port options: read as it opens
        const auto one_of = [&](int id, const char *glyph, const std::string &label, const std::string &about_, const std::filesystem::path &file, const char *line, const std::vector<std::pair<std::string, std::string>> &all) { // what is written, what is read
            place(66, [&](SDL_FRect b) {
                const std::string now = library::line_of(file, line);
                int at = 0;
                for (size_t i = 0; i < all.size(); i++) if (all[i].first == now) at = int(i);
                const int many_ = int(all.size());
                if (const int d = pick(id, b, label, fit(all[size_t(at)].second, 14, b.w * 0.3f), false, about_, 70, at, many_)) {
                    std::error_code ec;
                    std::filesystem::create_directories(file.parent_path(), ec), library::write_line(file, line, all[size_t((at + d + many_) % many_)].first);
                }
                tile(p, glyph, b.x + 16, b.y + b.h / 2, 38);
            });
        };
        one_of(73, "\uF011", tr("Volumen de la consola", "Console volume"), tr("De los juegos y del Menú HOME", "Of the games and the HOME Menu"), library::sd() / "luma" / "rosalina.ini", "volume",
               {{"-1", "100 %"}, {"75", "75 %"}, {"50", "50 %"}, {"25", "25 %"}, {"0", tr("Silencio", "Silent")}});
        one_of(74, "\uF00C", tr("Modelo de la consola", "Console model"), tr("La que creen tener los programas", "The one programs believe they run on"), console_settings(), "system_model",
               {{"3ds", "Nintendo 3DS"}, {"3dsxl", "Nintendo 3DS XL"}, {"2ds", "Nintendo 2DS"}, {"new3ds", "New Nintendo 3DS"}, {"new3dsxl", "New Nintendo 3DS XL"}, {"new2dsxl", "New Nintendo 2DS XL"}});
        const auto listed = [&](const std::vector<std::string> &names, const std::string &kept_) {
            std::vector<std::pair<std::string, std::string>> all{{"", tr("Automático", "Automatic")}, {"off", tr("Ninguno", "None")}};
            for (const auto &n : names) all.push_back({n, n});
            if (!kept_.empty() && kept_ != "off" && std::find(names.begin(), names.end(), kept_) == names.end()) all.push_back({kept_, kept_}); // it is not connected now
            return all;
        };
        one_of(75, "\uF012", tr("Micrófono", "Microphone"), tr("El que oyen los juegos", "The one games hear"), settings_file(), "microphone", listed(devices.microphones, library::line_of(settings_file(), "microphone")));
        one_of(76, "\uE722", tr("Cámara", "Camera"), tr("La que ven los juegos", "The one games see"), settings_file(), "camera", listed(devices.cameras, library::line_of(settings_file(), "camera")));
        const bool any = bioses.any();
        place(92, [&](SDL_FRect b) {
            box(b, 18, rgb(p.from, 0.30f), rgb(p.to, 0.22f));
            text("\uE7FC", b.x + 52, b.y + b.h / 2, 46, WHITE, 0.5f);
            text(bioses.dsi() ? tr("Nintendo DS y DSi, listas", "Nintendo DS and DSi, ready") : bioses.ds() ? tr("Nintendo DS, lista", "Nintendo DS, ready") : tr("BIOS de Nintendo DS y DSi", "Nintendo DS and DSi BIOS"), b.x + 98, b.y + 34, 19, WHITE, 0, true);
            text(fit(bioses.dsi() ? tr("Se usan las de tus consolas", "Those of your own consoles are used") : tr("Opcional. Los juegos de DS funcionan sin ellas; los de DSi las necesitan todas", "Optional. DS games work without them; DSi games need them all"), 14, b.w - 120), b.x + 98, b.y + 61, 14, SOFT);
        });
        place(50, [&](SDL_FRect b) {
            const std::string one = any ? tr("Añadir o cambiar", "Add or change") : tr("Elegir carpeta", "Choose a folder"), two = tr("Ver los archivos", "See the files");
            const float a = act_width(one, 0, "i"), c = act_width(two, 0, "i");
            if (act(90, {b.x, b.y + 4, a, 46}, one, true, -1, "\uE8B7")) ask_for_bioses();
            if (any && act(91, {b.x + a + 12, b.y + 4, c, 46}, two, false, -1, "\uE721"))
                for (const auto *f : {&bioses.arm9, &bioses.arm7, &bioses.arm9i, &bioses.arm7i, &bioses.nand}) if (!f->empty()) { open_(f->parent_path()); break; }
        });
        for (const auto &[label, file] : {std::pair{tr("BIOS de DS (ARM9)", "DS BIOS (ARM9)"), &bioses.arm9}, std::pair{tr("BIOS de DS (ARM7)", "DS BIOS (ARM7)"), &bioses.arm7}, std::pair{tr("BIOS de DSi (ARM9)", "DSi BIOS (ARM9)"), &bioses.arm9i},
                                          std::pair{tr("BIOS de DSi (ARM7)", "DSi BIOS (ARM7)"), &bioses.arm7i}, std::pair{tr("Memoria de la DSi (NAND)", "DSi memory (NAND)"), &bioses.nand}})
            place(60, [&](SDL_FRect b) {
                box(b, 18, rgb(0xFFFFFF, 0.07f)), tile(p, file == &bioses.nand ? "\uF017" : "\uF010", b.x + 16, b.y + b.h / 2, 36);
                text(label, b.x + 70, b.y + 20, 15.5f, WHITE, 0, true);
                text(fit(file->empty() ? tr("Se reconoce sola, con cualquier nombre", "It is recognised by itself, whatever its name") : native_build::utf8(file->filename()), 13, b.w - 200), b.x + 70, b.y + 41, 13, GREY);
                if (!file->empty()) box({b.x + b.w - 46, b.y + b.h / 2 - 13, 26, 26}, 13, rgb(0x22B45C)), text("\uE73E", b.x + b.w - 33, b.y + b.h / 2, 15, WHITE, 0.5f);
                else text(tr("Falta", "Missing"), b.x + b.w - 22, b.y + b.h / 2, 14, GREY, 1, true);
            });
        break;
    }
    default:
        place(130, [&](SDL_FRect b) {
            box(b, 18, rgb(0xFFFFFF, 0.09f));
            float lw = 1, lh = 1;
            if (logo) SDL_GetTextureSize(logo, &lw, &lh);
            picture(mark, {b.x + 28, b.y + b.h / 2 - 34, 68, 68}), picture(logo, {b.x + 118, b.y + 50 - 190 * lh / lw / 2, 190, 190 * lh / lw});
            text(tr("Launcher 1.0.0 · Tu Nintendo 3DS, nativa en el PC", "Launcher 1.0.0 · Your Nintendo 3DS, native on the PC"), b.x + 118, b.y + 92, 14, SOFT);
        });
        facts_({{"\uE7FC", std::to_string(many), tr("Juegos", "Games")}, {"\uF007", played_for(minutes), tr("Tiempo de juego", "Time played")}});
        place(50, [&](SDL_FRect b) {
            const std::string two = tr("Licencias", "Licences");
            std::error_code ec;
            if (const auto l = native_build::dist() / "licenses"; std::filesystem::exists(l, ec) && act(96, {b.x, b.y + 4, act_width(two, 0, "i"), 46}, two, false, -1, "\uF015")) ShellExecuteW(nullptr, L"open", l.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        });
    }
    for (Item &i : items) if (i.id >= 90 && i.id <= 96) i.list = true; // they scroll with the page
    end_clip();
    scroller(page, view, y - started + 40);
}
void screens_page(SDL_FRect r) { config_page(r, find(scope)); }

void phone_page(SDL_FRect r) {
    phone_app.start();
    headline(tr("Tu teléfono, la pantalla táctil", "Your phone, the touch screen"), tr("Mientras juegas, muestra la pantalla inferior y se toca con el dedo", "While you play it shows the lower screen, to be touched with your finger"), r.x, r.y + 18, r.w);
    const float left = std::min(270.f, r.h - 150);
    const SDL_FRect at{r.x, r.y + 104, left, left};
    shadow(at, 24, 40, 0.45f, 12), box(at, 24, WHITE);
    static std::string made;
    static qr::Code code;
    if (!phone_app.address.empty()) {
        if (made != phone_app.address) qr::make(made = phone_app.address, code);
        const float m = std::floor((left - 40) / float(qr::SIZE + 4) * type::scale) / type::scale, o = (left - m * qr::SIZE) / 2;
        for (int y = 0; y < qr::SIZE; y++)
            for (int x = 0; x < qr::SIZE; x++)
                if (code[size_t(y)][size_t(x)]) fill({at.x + o + float(x) * m, at.y + o + float(y) * m, m, m}, rgb(0x0B0C0F));
        text(phone_app.address, at.x + left / 2, at.y + left + 24, 13, GREY, 0.5f);
    } else {
        icon("phone", at.x + left / 2, at.y + left / 2, 130, rgb(0xC9CCD4));
        text(tr("Conecta el PC a tu red", "Connect the PC to your network"), at.x + left / 2, at.y + left + 24, 13, GREY, 0.5f);
    }
    const float x = r.x + left + 56, w = r.w - left - 56;
    float y = at.y + 14;
    int n = 0;
    for (const std::string &s : {tr("Con el teléfono en la misma red WiFi, apunta su cámara al código para descargar la app.", "With the phone on the same WiFi network, point its camera at the code to download the app."),
                                 tr("Ábrela y permite la instalación (Android 8 o posterior).", "Open it and allow the installation (Android 8 or later)."),
                                 tr("Abre un juego en el PC: la app lo encuentra sola. La primera vez pide el código que sale en la ventana (F2).", "Open a game on the PC: the app finds it by itself. The first time it asks for the code in the window (F2).")}) {
        const float t = arrive(2 * n + 2, page_since), was = opacity, right = 24 * (1 - t);
        opacity *= t;
        box({x + right, y - 14, 28, 28}, 14, GLASS), text(std::to_string(++n), x + right + 14, y, 13, WHITE, 0.5f, true);
        y = paragraph(s, x + right + 46, y, 15.5f, w - 46, SOFT) + 16, opacity = was;
    }
    const auto ini = library::data() / "phone.ini";
    bool used = library::line_of(ini, "enabled") == "1";
    if (toggle(70, {x - 20, y + 2, w + 40, 58}, tr("Usar el teléfono", "Use the phone"), used, tr("La ventana muestra solo la superior", "The window shows only the top screen"))) library::write_line(ini, "enabled", used ? "1" : "0");
    paragraph(tr("Si Windows pregunta por el acceso a la red, permítelo en redes privadas.", "If Windows asks about network access, allow it on private networks."), x, y + 82, 13, w, DIM);
}

void to_friend_files() { set_page(SETTINGS), part = FRIENDS, focus = 93; }
void settings_page(SDL_FRect r) { config_page(r, nullptr); }

// ---- around the page: who plays, the hour, and the pages in a dock ----

// the player's own Mii, as the Mii Maker drew it for its banner (extdata 0x217: 256x64 pictures of four faces; the first has the
// player's, once one has been saved there); otherwise the Mii Maker's icon
SDL_Texture *face() {
    uint64_t &looked = face_at;
    if (mii || (looked && looked >= opened_at && SDL_GetTicks() - looked < 20000)) return mii; // it may be there later
    looked = SDL_GetTicks() + 1;
    if (const auto db = portrait::database(); !db.empty() && library::kept("mii") == portrait::mark(db))
        if (SDL_Surface *s = SDL_LoadBMP(native_build::utf8(portrait::file()).c_str())) {
            mii = SDL_CreateTextureFromSurface(R, s), SDL_DestroySurface(s);
            SDL_SetTextureScaleMode(mii, SDL_SCALEMODE_LINEAR);
            return mii;
        }
    const auto b = library::bytes_of(library::data() / "extdata" / "0000000000000217" / "ExBanner" / "COMMON.bin");
    if (b.size() == 0x20224) {
        std::vector<uint8_t> p(64 * 64 * 4);
        int white = 0, other = 0;
        for (int i = 0; i < 16384; i++) {
            const int t = i >> 6, x = (t % 32) * 8 + (i & 1) + (i >> 1 & 2) + (i >> 2 & 4), y = t / 32 * 8 + (i >> 1 & 1) + (i >> 2 & 2) + (i >> 3 & 4);
            if (x >= 64) continue;
            const int v = b[size_t(0x224 + i * 2)] | b[size_t(0x225 + i * 2)] << 8;
            const uint8_t c[4] = {uint8_t((v >> 11) * 255 / 31), uint8_t((v >> 5 & 63) * 255 / 63), uint8_t((v & 31) * 255 / 31), 255};
            std::memcpy(&p[size_t((y * 64 + x) * 4)], c, 4);
            const bool w = c[0] > 235 && c[1] > 235 && c[2] > 235;
            if ((x < 6 || x > 57) && y < 40) white += w;
            if (x > 20 && x < 44 && y > 20 && y < 56) other += !w;
        }
        if (white > 380 && other > 300) mii = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 64, 64), SDL_UpdateTexture(mii, nullptr, p.data(), 256);
    }
    if (!mii)
        if (const Game *g = find(0x0004001000021700ull); g && g->icon.size() == 48 * 48 * 4)
            mii = SDL_CreateTexture(R, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 48, 48), SDL_UpdateTexture(mii, nullptr, g->icon.data(), 192);
    return mii;
}
std::string own_name() { // the console's, or else the Mii's
    if (std::exchange(name_known, true)) return shown_name;
    shown_name = people::console_name();
    const auto b = library::bytes_of(library::data() / "extdata" / "shared" / "f000000b" / "CFL_DB.dat");
    if (shown_name.empty() && b.size() > 0x60 && b[8] == 3) {
        uint16_t t[10];
        std::memcpy(t, &b[8 + 0x1A], 20);
        shown_name = title_identity::utf8_of(t, 10);
    }
    return shown_name;
}
void clock_and_face() { // from the right: the Mii, who plays, the hour and the battery
    const float y = 44;
    float x = W - margin() - 40;
    const std::string who = W > 1380 ? fit(own_name(), 14, 100, true) : "";
    const float ww = who.empty() ? 0 : width(who, 14, true) + 14;
    const SDL_FRect me{x - ww - 6, y - 24, ww + 52, 48};
    if (item(41, me)) open_people(SIDE_ME);
    const float lit = ease(41 * 4 + 1, chosen(41) ? 1.f : 0.f, 18);
    box(me, 24, rgb(0xFFFFFF, 0.14f * lit));
    if (!by_mouse && chosen(41)) outline({me.x - 3, me.y - 3, me.w + 6, me.h + 6}, 27, 2.4f, WHITE);
    shadow({x, y - 20, 40, 40}, 20, 14, 0.35f, 3), box({x, y - 20, 40, 40}, 20, rgb(0xE9F2EC));
    if (SDL_Texture *t = face()) image(t, {x + 1, y - 19, 38, 38}, 19);
    else text("\uF01C", x + 20, y, 23, rgb(0x3A3D47), 0.5f);
    x -= 14;
    if (!who.empty()) x -= text(who, x, y, 14, WHITE, 1, true);
    x -= 18;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char hour[8];
    std::snprintf(hour, sizeof hour, "%d:%02d", t.wHour, t.wMinute);
    x -= text(hour, x, y, 15, SOFT, 1, true) + 16;
    int percent = -1;
    if (W > 1100 && SDL_GetPowerInfo(nullptr, &percent) != SDL_POWERSTATE_NO_BATTERY && percent >= 0) text(std::to_string(percent) + " %", x, y, 14, percent < 20 ? rgb(0xFF6A5F) : GREY, 1), x -= 48;
    // the friends: how many are there now
    const int n = friends.online();
    const std::string count = n ? std::to_string(n) : "";
    const float fw = 40 + (n ? width(count, 14, true) + 12 : 0);
    const SDL_FRect f{x - fw, y - 20, fw, 40};
    if (item(40, f)) open_people(SIDE_FRIENDS);
    const float h = ease(40 * 4 + 1, chosen(40) ? 1.f : 0.f, 18), up_ = spring(40 * 4 + 2, chosen(40) ? 1.f : 0.f, 420, 15);
    box(f, 20, mixed(rgb(0xFFFFFF, 0.10f), rgb(0xFFFFFF, 0.24f), h));
    if (!by_mouse && chosen(40)) outline({f.x - 3, f.y - 3, f.w + 6, f.h + 6}, 23, 2.4f, WHITE);
    sign("\uF022", f.x + 20, y, 20, n ? WHITE : rgb(0xFFFFFF, 0.72f), 0, 1 + 0.1f * up_, !n);
    if (n) box({f.x + 27, y + 4, 10, 10}, 5, rgb(0x2FCB71)), text(count, f.x + 38, y, 14, WHITE, 0, true);
}
void top_bar() {
    const float y = 44, side = margin(), in = since(opened_at, 500), was = opacity;
    float lw = 1, lh = 1;
    if (logo) SDL_GetTextureSize(logo, &lw, &lh);
    const bool whole = W > 1080;
    picture(mark, {side, y - 15, 30, 30});
    if (whole) picture(logo, {side + 40, y - 112 * lh / lw / 2, 112, 112 * lh / lw});
    clock_and_face();
    // the pages: a small picture over each name, and a light that goes from one to another
    const char *es[] = {"Inicio", "Biblioteca", "Programas", "Teléfono", "Ajustes"}, *en[] = {"Home", "Library", "Programs", "Phone", "Settings"};
    const char *signs[] = {"\uE80F", "\uE7FC", "\uECA5", "\uE8EA", "\uE713"};
    const int open = page == SCREENS ? SETTINGS : page;
    const float each = whole ? 122 : 96, w = each * float(TABS_) + 12, h = 64, top = y - h / 2 - 24 * (1 - in);
    float x = (W - w) / 2;
    opacity *= in;
    shadow({x, top, w, h}, h / 2, 24, 0.22f, 6), box({x, top, w, h}, h / 2, rgb(0x15171F, 0.50f), rgb(0x07080C, 0.62f)), outline({x, top, w, h}, h / 2, 1, rgb(0xFFFFFF, 0.10f));
    if (device != KEYBOARD) sign_of(TABS, x - 12 - sign_of(TABS, 0, 0, false, 1), y, true, 1), sign_of(TABS, x + w + 12, y, true, 2);
    x += 6;
    const float to = float(open) * each, now = spring(-1220, to, 330, 27), wide = std::min(26.f, std::fabs(to - now) * 0.16f); // it stretches as it goes
    const SDL_FRect light{x + now - wide / 2, top + 6 + wide * 0.08f, each + wide, h - 12 - wide * 0.16f};
    shadow(light, light.h / 2, 12, 0.30f, 3), box(light, light.h / 2, WHITE, rgb(0xE9EBF0));
    for (int i = 0; i < TABS_; i++) {
        const int id = 1 + i;
        const SDL_FRect b{x + float(i) * each, top + 6, each, h - 12};
        const bool hit = item(id, b);
        const float c = ease(4 * id + 1, chosen(id) && open != i ? 1.f : 0.f, 18), v = std::clamp(1 - std::fabs(now - float(i) * each) / each * 1.6f, 0.f, 1.f), a = spring(-1240 - i, open == i ? 1.f : 0.f, 150, 15), lift = spring(4 * id + 2, chosen(id) && open != i ? 1.f : 0.f, 420, 15);
        if (!by_mouse && chosen(id)) outline({b.x - 3, b.y - 3, b.w + 6, b.h + 6}, b.h / 2 + 3, 2.6f, rgb(0xFF3346));
        else if (c > 0.01f) box(b, b.h / 2, rgb(0xFFFFFF, 0.12f * c));
        // each one has its own way of answering: the house jumps, the controller shakes, the tiles grow, the phone rings and the wheel turns
        const float goes = std::sin(std::clamp(a, 0.f, 1.f) * 3.1416f), shake = std::sin(std::clamp(a, 0.f, 1.f) * 12.566f);
        const float turn = i == 1 ? 13 * shake : i == 3 ? 11 * shake : i == 4 ? 120 * a : 0, large = 1 + (i == 2 ? 0.28f : i == 0 ? 0.10f : 0.f) * goes + 0.08f * lift, cy = b.y + 18 - (i == 0 ? 7 * goes : 0) - 2 * lift;
        sign(signs[i], b.x + each / 2, cy, 23, faded(mixed(rgb(0xFFFFFF, 0.78f), WHITE, c), 1 - v), turn, large, true);
        sign(signs[i], b.x + each / 2, cy, 23, faded(RED, v), turn, large);
        text(tr(es[i], en[i]), b.x + each / 2, b.y + 39, whole ? 12.5f : 12, mixed(mixed(rgb(0xFFFFFF, 0.78f), WHITE, c), INK, v), 0.5f, true);
        if (hit) set_page(i);
    }
    opacity = was;
}
void bottom_bar() { // what each button does; with the mouse they can be pressed
    const float side = margin(), y = H - DOCK / 2;
    std::vector<std::pair<int, std::string>> all{{ACCEPT, page == PROGRAMS ? tr("Abrir", "Open") : tr("Seleccionar", "Select")}};
    const bool game = detail || (page <= PROGRAMS && find(selected));
    if (game) all.push_back({OPTIONS, tr("Opciones", "Options")});
    if (game && !detail) all.push_back({PAGE, page == PROGRAMS ? tr("Fijar", "Pin") : tr("Página del juego", "Game page")});
    if (detail || page != HOME) all.push_back({BACK, tr("Atrás", "Back")});
    if (!detail) all.push_back({TABS, tr("Secciones", "Sections")});
    all.push_back({MENU, tr("Menú HOME", "HOME Menu")});
    float x = side;
    for (const auto &[k, s] : all) {
        const bool two = k == TABS && device != KEYBOARD;
        const float a = two ? sign_of(k, 0, 0, false, 1) + 18 : 0, b = sign_of(k, 0, 0, false, 2), w = a + b + 10 + width(s, 14);
        if (x + w > W - side) break;
        const int id = 20 + k;
        const SDL_FRect r{x - 8, y - 18, w + 16, 36};
        const bool hit = k != ACCEPT && by_mouse && item(id, r);
        const float h = ease(id * 4 + 1, k != ACCEPT && by_mouse && chosen(id) ? 1.f : 0.f, 18);
        box(r, 10, rgb(0xFFFFFF, 0.10f * h));
        if (two) sign_of(k, x, y, true, 1), text("+", x + a - 9, y, 13, GREY, 0.5f);
        sign_of(k, x + a, y, true, 2), text(s, x + a + b + 10, y, 13.5f, mixed(rgb(0xFFFFFF, 0.70f), WHITE, h));
        x += w + 28;
        if (!hit) continue;
        if (k == OPTIONS) options();
        else if (k == PAGE) game_page();
        else if (k == BACK) back();
        else if (k == TABS) next_page(1);
        else asked = ~0ull;
    }
    std::string state;
    {
        std::lock_guard lk(installer.lock);
        if (!installer.now.empty()) state = tr("Instalando ", "Installing ") + installer.now;
    }
    if (state.empty() && !detail) for (const Game &g : games) if (g.building) state = tr("Preparando ", "Preparing ") + g.name + "  " + std::to_string(int(progress[g.id].percent)) + " %";
    if (!state.empty() && W - side - x > 120) text(fit(state, 13, W - side - x), W - side, y, 13, GREY, 1);
}
void set_page(int p) {
    detail = 0;
    if (p == page) return;
    went = p > page ? 1 : -1, page = p, part = p == SCREENS ? int(SCREENS_) : int(GENERAL), scroll[p] = scroll_to[p] = 0, page_since = SDL_GetTicks(), focus = 0, scope = 0;
    if (p != PHONE) phone_app.stop();
    play_sound("SE_CTR_HOME_SUB_MENU_BTN");
}
void next_page(int d) { if (dialog == NONE && !detail) set_page(((page == SCREENS ? int(SETTINGS) : page) + d + TABS_) % TABS_); }
void open_screens(uint64_t id) { // 0: every game's
    const int from = page;
    const uint64_t was = detail;
    dialog = closing = NONE, under.clear();
    set_page(SCREENS), scope = id, came_page = from, came_detail = was, focus = 200;
}

int came_in = -1;
void draw() {
    type::next_frame();
    items.clear(), moving = false, off = dialog != NONE, swapped = on("swap_buttons", false);
    SDL_SetRenderDrawColorFloat(R, ui::BACK.r, ui::BACK.g, ui::BACK.b, 1), SDL_RenderClear(R);
    backdrop();
    const int was = page;
    const uint64_t was_detail = detail;
    if (detail) detail_page();
    else if (page == HOME) opacity = since(page_since, 340), home_page(), opacity = 1;
    else {
        const float in = since(page_since, 340), side = margin(), wide = page <= PROGRAMS ? W - 2 * side : std::min(W - 2 * side, page == PHONE ? 900.f : 1160.f);
        const bool same = page == LIBRARY && came_in == page; // another order of the same page: only its cards move
        if (in >= 1) came_in = page;
        opacity = same ? 1 : in;
        const SDL_FRect r{(W - wide) / 2 + (same ? 0 : float(went) * 36 * (1 - in)), 98, wide, H - 98 - DOCK};
        switch (page) {
        case LIBRARY: library_page(r); break;
        case PROGRAMS: programs_page(r); break;
        case SCREENS: screens_page(r); break;
        case PHONE: phone_page(r); break;
        default: settings_page(r); break;
        }
        opacity = 1;
    }
    if (!detail) top_bar();
    bottom_bar();
    if (off) off = false, items.clear(), dialogs();
    else if (closing != NONE) dialogs();
    const float up_ = ease(-9, notice.empty() || SDL_GetTicks() > notice_until ? 0.f : 1.f, 10);
    if (up_ > 0.01f && !notice.empty()) {
        const float w = std::min(W - 80, width(notice, 15, true) + 52);
        const SDL_FRect n{(W - w) / 2, H - DOCK - 66 * up_, w, 46};
        opacity = up_, shadow(n, 23, 30, 0.45f), box(n, 23, rgb(0xF6F7F9)), text(fit(notice, 15, w - 40), W / 2, n.y + 23, 15, INK, 0.5f, true), opacity = 1;
    } else if (up_ <= 0.01f) notice.clear();
    if (was != page || was_detail != detail) dirty = true;
    { // the mouse is heard too, softly, and not on each thing it flies over
        static int over = 0;
        static uint64_t at = 0;
        if (by_mouse && focus != over && focus) {
            const uint64_t now = SDL_GetTicks();
            if (now - at > 70 && now - page_since > 200 && std::any_of(items.begin(), items.end(), [](const Item &i) { return i.id == focus && inside(i.r, mouse); })) play_sound("SE_CTR_HOME_ICON_TOUCH", 0.4f), at = now;
        }
        over = focus;
    }
    if (!by_mouse && !focus && dialog == PICTURES) for (const Item &i : items) if (!focus && i.id == 500) focus = 500, dirty = true;
    // the page's first, when nothing in it is chosen yet
    if (!by_mouse && !focus && !items.empty()) {
        focus = page <= PROGRAMS && std::any_of(items.begin(), items.end(), [](const Item &i) { return i.id == card_id(selected); }) ? card_id(selected) : 0;
        for (const Item &i : items) if (!focus && (page <= PROGRAMS ? i.list : i.id > 30)) focus = i.id;
        if (!focus) focus = 1 + page;
        dirty = true;
    }
    // with the arrows, what is chosen is always seen whole
    if (!by_mouse && ((dialog == NONE && page != HOME && !detail) || dialog == PICTURES || dialog == SHOTS || on_side(dialog)))
        for (const Item &i : items)
            if (i.id == focus && (i.list || (dialog == NONE && page == SCREENS && i.id >= 200 && i.id < 300))) {
                const int s = slot();
                const float top = seen.y + 22, end = seen.y + seen.h - 26;
                if (i.r.y < top - 1) scroll_to[s] = scroll[s] - (top - i.r.y);
                else if (i.r.y + i.r.h > end) scroll_to[s] = scroll[s] + i.r.y + i.r.h - end;
                scroll_to[s] = std::clamp(scroll_to[s], 0.f, longest[s]);
                if (std::fabs(scroll_to[s] - scroll[s]) > 0.5f) moving = true;
            }
    before = items;
    if (const float t = out(float(SDL_GetTicks() - opened_at) / 450); t < 1) moving = true, fill({0, 0, W, H}, rgb(0x08090C, 1 - t));
}
// the page that is left goes away over the new one: each picture of the window is kept until the next
SDL_Texture *sheets[3] = {}; // the one being drawn, the last one, and the one that leaves
uint64_t left_since = 0;
void paint() {
    int w, h;
    SDL_GetRenderOutputSize(R, &w, &h);
    float tw = 0, th = 0;
    if (sheets[0]) SDL_GetTextureSize(sheets[0], &tw, &th);
    if (int(tw) != w || int(th) != h)
        for (SDL_Texture *&t : sheets) SDL_DestroyTexture(t), t = SDL_CreateTexture(R, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h), left_since = 0;
    if (!sheets[0] || !sheets[1] || !sheets[2]) { draw(); return; }
    static int was = -1;
    static bool deep_was = false;
    SDL_SetRenderTarget(R, sheets[0]), SDL_SetRenderScale(R, type::scale, type::scale);
    draw();
    SDL_SetRenderTarget(R, nullptr), SDL_SetRenderScale(R, 1, 1);
    const bool deep = detail != 0 || dialog == PICTURES || dialog == SHOTS;
    const int now = page * 8 + (detail ? 4 : 0) + (dialog == PICTURES ? 1 : dialog == SHOTS ? 2 : 0);
    static bool inwards = false;
    if (now != was && was >= 0 && tw > 0) std::swap(sheets[1], sheets[2]), left_since = SDL_GetTicks(), inwards = deep && !deep_was;
    was = now, deep_was = deep;
    SDL_SetTextureBlendMode(sheets[0], SDL_BLENDMODE_NONE), SDL_SetTextureAlphaModFloat(sheets[0], 1), SDL_RenderTexture(R, sheets[0], nullptr, nullptr);
    if (const float t = float(SDL_GetTicks() - left_since) / 280; left_since && t < 1) {
        moving = true;
        const float k = 1 + (inwards ? 0.06f : 0.f) * out(t), fw = float(w) * k, fh = float(h) * k;
        const SDL_FRect r{(float(w) - fw) / 2, (float(h) - fh) / 2, fw, fh};
        SDL_SetTextureBlendMode(sheets[2], SDL_BLENDMODE_BLEND), SDL_SetTextureAlphaModFloat(sheets[2], (1 - t) * (1 - t)), SDL_RenderTexture(R, sheets[2], nullptr, &r);
    }
    std::swap(sheets[0], sheets[1]);
    SDL_SetRenderScale(R, type::scale, type::scale);
}
// what is chosen comes forward and all goes dark: the console's window takes its place
// The game takes the screen little by little: its picture covers the page, the window becomes the whole screen under it, and the
// console opens behind the same picture (host_main.cpp, --splash). Comes back with the console, once that one is on screen.
void scene(const Game *g, float a, float grown_) { // where it is on the screen, not in the window: it doesn't move when that one grows
    SDL_Rect d{0, 0, 0, 0};
    int wx = 0, wy = 0;
    const bool full = g ? on("play_full") : on("menu_full", on("play_full"));
    if (full) SDL_GetDisplayBounds(SDL_GetDisplayForWindow(window), &d), SDL_GetWindowPosition(window, &wx, &wy);
    const SDL_FRect all = full && d.w ? SDL_FRect{float(d.x - wx) * pixel, float(d.y - wy) * pixel, float(d.w) * pixel, float(d.h) * pixel} : SDL_FRect{0, 0, W, H};
    opacity = a;
    fill({0, 0, W, H}, rgb(0x08090C));
    if (g) {
        const Picture *wide = g->kind == library::SYSTEM ? nullptr : picture_at(art::folder_of(g->id) / "hero.img", 1920);
        if (SDL_Texture *t = wide && wide->t ? wide->t : soft_of(*g)) {
            const SDL_FRect from = filling(t, all);
            picture(t, grown(all, 1.0f + 0.04f * grown_), {1, 1, 1, 1}, &from);
        }
        fill({0, 0, W, H}, rgb(0x08090C, 0.56f));
        const Picture *p = program(*g) ? nullptr : picture_at(art::folder_of(g->id) / "logo.img", 900);
        float w = 1, h = 1;
        if (p && p->t) SDL_GetTextureSize(p->t, &w, &h);
        const float k = (p && p->t ? std::min(all.w * 0.36f / w, all.h * 0.26f / h) : all.h * 0.16f) * (0.94f + 0.06f * grown_);
        const SDL_FRect r{all.x + (all.w - w * k) / 2, all.y + (all.h - h * k) / 2, w * k, h * k};
        if (p && p->t) picture(p->t, r);
        else cover(*g, r, r.w * 0.2f);
    } else if (logo) {
        float w, h;
        SDL_GetTextureSize(logo, &w, &h);
        const float k = std::min(all.w * 0.3f / w, all.h * 0.2f / h);
        picture(logo, {all.x + (all.w - w * k) / 2, all.y + (all.h - h * k) / 2, w * k, h * k});
    }
    opacity = 1;
}
HANDLE farewell(uint64_t id) {
    const Game *const g = id == ~0ull ? nullptr : find(id);
    off = true;
    uint64_t last = SDL_GetTicks();
    const auto quiet = [&] { feed(song, "", 0, {}), feed(base, "", 0, {}), feed(logo_sound, "", 0, {}); };
    const auto turn = [&](uint64_t from, float ms, const std::function<void(float)> &picture_) {
        for (float t = 0; t < 1;) {
            SDL_PumpEvents(), SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
            const uint64_t now = SDL_GetTicks();
            frame_ms = std::clamp<uint64_t>(now - last, 1, 40), last = now, t = std::min(1.f, float(now - from) / ms), touched = now, enter = up = down = false;
            quiet(), measure(), picture_(t), SDL_RenderPresent(R);
        }
    };
    const auto light = [&](float strength) {
        int w, h;
        SDL_GetRenderOutputSize(R, &w, &h);
        SDL_SetRenderScale(R, 1, 1), launch_splash::light(R, float(w), float(h), strength), measure();
    };
    turn(SDL_GetTicks(), 460, [&](float t) { const float a = t * t * (3 - 2 * t); draw(), scene(g, a, a); });
    if (g ? on("play_full") : on("menu_full", on("play_full"))) SDL_SetWindowFullscreen(window, true), SDL_SyncWindow(window), measure();
    turn(SDL_GetTicks(), 260, [&](float t) { scene(g, 1, 1), light(t); });
    // the same picture for the console
    const auto file = library::data() / "cache" / "launch.bmp";
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    scene(g, 1, 1);
    bool made = false;
    if (SDL_Surface *s = SDL_RenderReadPixels(R, nullptr)) made = SDL_SaveBMP(s, native_build::utf8(file).c_str()), SDL_DestroySurface(s);
    listener.stop(), friends.stop(), painter.stop(), discord_presence::show(false); // the console does all that itself
    const HANDLE shown = CreateEventW(nullptr, TRUE, FALSE, launch_splash::SHOWN);
    ResetEvent(shown), AllowSetForegroundWindow(ASFW_ANY);
    const HANDLE console = pc::run(pc::words(id == ~0ull ? 0 : id, manual_, made ? file : std::filesystem::path()));
    const uint64_t from = SDL_GetTicks();
    for (; console && SDL_GetTicks() - from < 20000 && WaitForSingleObject(shown, 0) != WAIT_OBJECT_0 && WaitForSingleObject(console, 0) != WAIT_OBJECT_0;) {
        SDL_PumpEvents(), SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
        quiet(), measure(), scene(g, 1, 1), light(1), SDL_RenderPresent(R);
    }
    CloseHandle(shown);
    return console;
}

// ---- input ----

void from_the_chosen() { // the keys start at the game that is chosen, wherever the mouse was
    if (dialog == NONE && !detail && page <= PROGRAMS && std::none_of(before.begin(), before.end(), [](const Item &i) { return i.id == focus; })) focus = card_id(selected);
}
void move(int dx, int dy) {
    from_the_chosen();
    const int was = focus;
    if (dialog == SIDE_ACTIVITY || dialog == SIDE_INFO) { scroll_to[SIDE] = std::clamp(scroll_to[SIDE] + float(dy) * 96, 0.f, longest[SIDE]), dirty = true; return; }
    if (dialog == NONE && !detail && page == HOME && dy) { // three lines: the pages, the buttons and the covers
        const auto there = [](int id) { return std::any_of(before.begin(), before.end(), [&](const Item &i) { return i.id == id; }); };
        const int button_ = there(320) ? 320 : 321;
        const bool tabs = (focus >= 1 && focus <= TABS_) || focus == 40 || focus == 41, buttons = focus == 320 || focus == 321 || focus == 322;
        if (const int to = dy > 0 ? tabs ? button_ : buttons ? card_id(selected) : 0 : tabs ? 0 : buttons ? 1 : button_; to && there(to)) focus = to, by_mouse = false, show_focus = true, play_sound("SE_CTR_COMMON_SCROLL_LIST");
        else play_sound("SE_CTR_COMMON_NOMOVE");
        dirty = true;
        return;
    }
    if (dialog == NONE && !detail && (page == SETTINGS || page == SCREENS)) { // its parts at the left, and what is in each at the right
        const int first = page == SCREENS ? 120 + SCREENS_ : 120, last = page == SCREENS ? 120 + CONTROLS : 120 + PARTS - 1;
        const auto at = std::find_if(before.begin(), before.end(), [](const Item &i) { return i.id == focus; });
        const bool inside_ = at != before.end() && at->list;
        int to = 0;
        if (focus >= first && focus <= last) {
            if (dx > 0) { for (const Item &i : before) if (!to && i.list) to = i.id; }
            else if (dy) to = focus + dy < first ? page == SCREENS ? 0 : 1 + SETTINGS : focus + dy > last ? page == SCREENS ? 60 : 0 : focus + dy;
            if (to) focus = to, by_mouse = false, show_focus = true;
            play_sound(to ? "SE_CTR_COMMON_SCROLL_LIST" : "SE_CTR_COMMON_NOMOVE"), dirty = true;
            return;
        }
        if (inside_ && dx) {
            const bool several = focus == 85 || focus == 97 || (focus >= 73 && focus <= 76) || (focus >= 200 && focus < 300 && rows[size_t(focus - 200)].values.size() > 2);
            by_mouse = false, show_focus = true, dirty = true;
            if (several) { nudge = dx, enter = true; return; } // both ways it changes; back (B) leaves to the parts
            if (go(dx, 0) && focus != was) { play_sound("SE_CTR_COMMON_SCROLL_LIST"); return; }
            if (dx < 0) focus = 120 + part;
            play_sound(dx < 0 ? "SE_CTR_COMMON_SCROLL_LIST" : "SE_CTR_COMMON_NOMOVE");
            return;
        }
    }
    if (go(dx, dy) && focus != was) play_sound(page <= PROGRAMS && !detail && dialog == NONE ? "SE_CTR_HOME_ICON_SCROLL" : "SE_CTR_COMMON_SCROLL_LIST");
    else play_sound("SE_CTR_COMMON_NOMOVE");
    dirty = true;
}
void game_page() {
    if (Game *g = page == PROGRAMS && dialog == NONE ? find(selected) : nullptr; g && program(*g)) { set_favourite(*g); return; }
    if (Game *g = (page == HOME || page == LIBRARY) && dialog == NONE && !detail ? find(selected) : nullptr) open_detail(*g); }
void options() {
    if (on_side(dialog)) { close_dialog(), play_sound("SE_CTR_MYMENU_OUT"); return; }
    if (Game *g = dialog == NONE && (detail || page <= PROGRAMS) ? find(detail ? detail : selected) : nullptr) open_side(SIDE_MENU, *g);
}
void next_kind(int d) {
    if (dialog == PICTURES) {
        picture_kind = (picture_kind + d + art::KINDS) % art::KINDS, focus = 500, scroll[GALLERY] = scroll_to[GALLERY] = 0, dialog_tab = SDL_GetTicks(), play_sound("SE_CTR_COMMON_SCROLL_LIST");
        return;
    }
}
void back() {
    if (dialog != NONE) { close_dialog(); play_sound("SE_CTR_COMMON_CANCEL"); return; }
    if (detail) { focus = card_id(detail), detail = 0, page_since = SDL_GetTicks() - 200, play_sound("SE_CTR_HOME_CLOSE_FOLDER"); return; }
    if (!search.empty()) { search.clear(); return; }
    if (!by_mouse && (page == SETTINGS || page == SCREENS) && std::any_of(before.begin(), before.end(), [](const Item &i) { return i.id == focus && i.list; })) { focus = 120 + part, play_sound("SE_CTR_COMMON_CANCEL"); return; }
    if (page == SCREENS) {
        const uint64_t id = came_detail;
        set_page(came_page);
        if (id && find(id)) detail = selected = id, detail_since = SDL_GetTicks(), focus = 303;
        return;
    }
    if (page != HOME) set_page(HOME);
}
void press() { from_the_chosen(), enter = true, by_mouse = false, show_focus = true; }

void look_at_pad() {
    switch (pad ? SDL_GetGamepadType(pad) : SDL_GAMEPAD_TYPE_UNKNOWN) {
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: device = PLAYSTATION; break;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: device = NINTENDO; break;
    default: device = XBOX;
    }
}
int stick_x = 0, stick_y = 0;
uint64_t again_at = 0;
int held_x = 0, held_y = 0; // the cross or the stick: it repeats

void event(const SDL_Event &e) {
    dirty = true;
    if (e.type >= SDL_EVENT_KEY_DOWN && e.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) touched = SDL_GetTicks();
    switch (e.type) {
    case SDL_EVENT_QUIT: quit = true; break;
    case SDL_EVENT_MOUSE_MOTION: if (std::getenv("NATIV3DS_LAUNCHER_TEST")) break; mouse = {e.motion.x, e.motion.y}, by_mouse = true, device = KEYBOARD; break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: if (e.button.button == SDL_BUTTON_LEFT) mouse = {e.button.x, e.button.y}, by_mouse = true, down = true; break;
    case SDL_EVENT_MOUSE_BUTTON_UP: if (e.button.button == SDL_BUTTON_LEFT) mouse = {e.button.x, e.button.y}, up = true; break;
    case SDL_EVENT_MOUSE_WHEEL: scroll_to[slot()] = std::clamp(scroll_to[slot()] - e.wheel.y * 90, 0.f, longest[slot()]); break;
    case SDL_EVENT_TEXT_INPUT:
        if (dialog == KEYS || dialog == SIDE_SAVES || (dialog == NONE && page == LIBRARY && !detail)) {
            std::string &to = dialog == KEYS ? *typed : dialog == SIDE_SAVES ? note : search;
            if (to.size() < 60) to += e.text.text;
            scroll_to[LIBRARY] = 0, device = KEYBOARD;
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        device = KEYBOARD;
        switch (e.key.scancode) {
        case SDL_SCANCODE_LEFT: move(-1, 0); break;
        case SDL_SCANCODE_RIGHT: move(1, 0); break;
        case SDL_SCANCODE_UP: move(0, -1); break;
        case SDL_SCANCODE_DOWN: move(0, 1); break;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: if (!e.key.repeat) press(); break;
        case SDL_SCANCODE_TAB: if (dialog == PICTURES) next_kind(e.key.mod & SDL_KMOD_SHIFT ? -1 : 1); else next_page(e.key.mod & SDL_KMOD_SHIFT ? -1 : 1); break;
        case SDL_SCANCODE_ESCAPE: by_mouse = false, show_focus = true, back(); break;
        case SDL_SCANCODE_BACKSPACE:
        {
            std::string &to = dialog == KEYS ? *typed : dialog == SIDE_SAVES ? note : search;
            while (!to.empty() && (to.back() & 0xC0) == 0x80) to.pop_back();
            if (!to.empty()) to.pop_back();
            break;
        }
        case SDL_SCANCODE_PAGEUP: next_kind(-1); break;
        case SDL_SCANCODE_PAGEDOWN: next_kind(1); break;
        case SDL_SCANCODE_F1: asked = ~0ull; break;
        case SDL_SCANCODE_F2: by_mouse = false, show_focus = true, game_page(); break;
        case SDL_SCANCODE_F3: by_mouse = false, show_focus = true, options(); break;
        case SDL_SCANCODE_F4: by_mouse = false, show_focus = true, open_people(SIDE_FRIENDS); break;
        case SDL_SCANCODE_F11: full_asked = !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN), SDL_SetWindowFullscreen(window, full_asked), library::keep("launcher_full", full_asked ? "1" : "0"); break;
        default: break;
        }
        break;
    case SDL_EVENT_GAMEPAD_ADDED: if (!pad) pad = SDL_OpenGamepad(e.gdevice.which), look_at_pad(); break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (pad && SDL_GetGamepadID(pad) == e.gdevice.which) SDL_CloseGamepad(pad), pad = nullptr, device = KEYBOARD, held_x = held_y = 0;
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
            static bool held[2] = {};
            const int n = e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
            const bool now = e.gaxis.value > (held[n] ? 8000 : 16000);
            if (now && !held[n]) look_at_pad(), by_mouse = false, show_focus = true, next_kind(n ? 1 : -1);
            held[n] = now;
            break;
        }
        if (e.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTX && e.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY) { dirty = false; break; }
        int &s = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX ? stick_x : stick_y;
        const int v = e.gaxis.value > 20000 ? 1 : e.gaxis.value < -20000 ? -1 : std::abs(int(e.gaxis.value)) < 12000 ? 0 : s;
        if (v == s) { dirty = false; break; }
        s = v, look_at_pad();
        held_x = stick_x, held_y = stick_x ? 0 : stick_y, again_at = SDL_GetTicks() + 380;
        if (held_x || held_y) move(held_x, held_y);
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_UP: held_x = held_y = 0; break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        look_at_pad(), by_mouse = false, show_focus = true;
        const bool east = (device == NINTENDO) != on("swap_buttons", false); // where A is
        auto cross = [](int x, int y) { held_x = x, held_y = y, again_at = SDL_GetTicks() + 380, move(x, y); };
        switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: cross(-1, 0); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: cross(1, 0); break;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: cross(0, -1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: cross(0, 1); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: east ? back() : press(); break;
        case SDL_GAMEPAD_BUTTON_EAST: east ? press() : back(); break;
        case SDL_GAMEPAD_BUTTON_NORTH: east ? options() : game_page(); break;
        case SDL_GAMEPAD_BUTTON_WEST: east ? game_page() : options(); break;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: if (dialog == PICTURES) next_kind(-1); else next_page(-1); break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: if (dialog == PICTURES) next_kind(1); else next_page(1); break;
        case SDL_GAMEPAD_BUTTON_START: asked = ~0ull; break;
        case SDL_GAMEPAD_BUTTON_BACK: open_people(SIDE_FRIENDS); break;
        default: break;
        }
        break;
    }
    case SDL_EVENT_DROP_FILE: {
        const auto f = std::filesystem::u8path(e.drop.data);
        std::error_code ec;
        std::string ext = lower(native_build::utf8(f.extension()));
        if (page == SETTINGS && part == SYSTEM && !detail && !pc::Installer::takes(f)) { take_bioses(f); break; }
        if (page == SETTINGS && part == FRIENDS && !detail && !pc::Installer::takes(f)) { take_friend_files(f); break; }
        if (std::filesystem::is_directory(f, ec) || ext == ".ips") {
            Game *g = find(detail);
            if (!g || !modded(*g)) say(tr("Para poner un mod, abre antes la ficha de su juego de 3DS.", "To add a mod, open its 3DS game's page first."));
            else say(mods::add(g->id, f) ? tr("Mod puesto en ", "Mod added to ") + g->name + tr(". Lo que había se guardó al lado.", ". What was there is kept beside it.") : tr("No se pudo copiar el mod.", "The mod could not be copied."), 6000), dialog == NONE ? open_side(SIDE_MODS, *g) : void();
            break;
        }
        install_these({f});
        break;
    }
    default: break;
    }
}

// ---- the window: made when it is seen, and given back whole while the console runs ----

SDL_Texture *resource(const wchar_t *name) {
    const HRSRC h = FindResourceW(nullptr, name, MAKEINTRESOURCEW(10)); // RT_RCDATA
    if (!h) return nullptr;
    SDL_Surface *s = SDL_LoadPNG_IO(SDL_IOFromConstMem(LockResource(LoadResource(nullptr, h)), SizeofResource(nullptr, h)), true);
    SDL_Texture *t = s ? SDL_CreateTextureFromSurface(R, s) : nullptr;
    SDL_DestroySurface(s);
    return t;
}
bool open_window() {
    SDL_SetAppMetadata("Nativ3DS Launcher", "1.0.0", "local.nativ3ds.launcher");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return false;
    SDL_InitSubSystem(SDL_INIT_AUDIO);
    SDL_Rect area{0, 0, 1280, 720};
    SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &area);
    int w = std::min(1344, area.w * 9 / 10), h = std::min(756, area.h * 9 / 10);
    const float density = std::max(1.f, SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()));
    w = std::min(int(1280 * density), area.w * 92 / 100), h = std::min(int(740 * density), area.h * 92 / 100);
    if (const char *size = std::getenv("NATIV3DS_LAUNCHER_SIZE")) std::sscanf(size, "%dx%d", &w, &h);
    full_asked = !std::getenv("NATIV3DS_LAUNCHER_SIZE") && on("launcher_full", false);
    const bool large = !std::getenv("NATIV3DS_LAUNCHER_SIZE"); // a window, as large as the screen lets it
    window = SDL_CreateWindow("Nativ3DS Launcher", w, h, (large ? SDL_WINDOW_MAXIMIZED : 0) | (full_asked ? SDL_WINDOW_FULLSCREEN : 0) | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (!window) return false;
    app_id::icon(HWND(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)));
    SDL_SetWindowMinimumSize(window, int(820 * density), int(560 * density));
    R = SDL_CreateRenderer(window, "direct3d11"); // not vulkan: SDL 3.4.0 writes the next frame over the vertices the GPU is still reading
    if (!R) R = SDL_CreateRenderer(window, nullptr);
    if (!R) return false;
    look::R = R, type::R = R, make_shades();
    SDL_SetRenderVSync(R, 1);
    look::folder = native_build::utf8(native_build::dist() / "launcher") + "/";
    look::load();
    logo = resource(L"LOGO"), mark = resource(L"MARK");
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, sequence::RATE};
    for (SDL_AudioStream *&v : voices) if ((v = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr))) SDL_ResumeAudioStreamDevice(v);
    if (std::any_of(std::begin(voices), std::end(voices), [](SDL_AudioStream *v) { return !v; })) for (SDL_AudioStream *&v : voices) SDL_DestroyAudioStream(v), v = nullptr;
    for (Player *p : {&base, &song, &logo_sound}) p->voice = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr), p->now = 0, p->playing.clear(), p->begun = false;
    logo_sound.quick = true, set_volume(), play_sound("SE_CTR_HOME_HOMEBUTTON");
    SDL_StartTextInput(window);
    finder.pause(false);
    for (SDL_Texture *&t : sheets) t = nullptr; // they went with their window
    values.clear(), swings.clear(), layers.clear(), opened_at = SDL_GetTicks(), touched = opened_at, page_since = SDL_GetTicks(), scanned_at = 0;
    return true;
}
void close_window() {
    phone_app.stop(), friends.stop(), name_known = false;
    listener.stop(), banners.stop(), painter.stop(), painter.again(), finder.pause(true), forget_pictures();
    for (auto *all : {&icons, &soft_icons}) { for (auto &[id, t] : *all) SDL_DestroyTexture(t); all->clear(); }
    SDL_DestroyTexture(mii), mii = nullptr, dialog = closing = NONE, under.clear(), thumbs.clear();
    look::forget(), type::forget(), SDL_DestroyTexture(vignette), SDL_DestroyTexture(grain), vignette = grain = nullptr;
    SDL_DestroyTexture(logo), SDL_DestroyTexture(mark), logo = mark = nullptr;
    if (pad) SDL_CloseGamepad(pad), pad = nullptr;
    for (SDL_AudioStream *&v : voices) SDL_DestroyAudioStream(v), v = nullptr;
    for (Player *p : {&base, &song, &logo_sound}) SDL_DestroyAudioStream(p->voice), p->voice = nullptr, p->tune = {};
    SDL_DestroyRenderer(R), SDL_DestroyWindow(window), R = nullptr, window = nullptr;
    SDL_Quit();
    held_x = held_y = stick_x = stick_y = 0, device = KEYBOARD;
}
void measure() {
    int w, h;
    SDL_GetRenderOutputSize(R, &w, &h);
    float k = SDL_GetWindowDisplayScale(window);
    k = std::max({0.5f, k, std::min(float(w) / 1600, float(h) / 900)}); // larger on a television
    if (float(w) / k < 780) k = float(w) / 780;
    SDL_SetRenderScale(R, k, k), type::scale = k, pixel = 1 / k;
    W = float(w) / k, H = float(h) / k;
}

// NATIV3DS_LAUNCHER_TEST=<folder>:<page>[:<keys>]: a picture of a page after some keys (tests)
void picture_of_the_test(const std::string &folder, int n) {
    if (SDL_Surface *s = SDL_RenderReadPixels(R, nullptr)) SDL_SavePNG(s, (folder + "/page" + std::to_string(n) + ".png").c_str()), SDL_DestroySurface(s);
}

// until something is to be opened, or the window closes
void run_window() {
    asked = 0, quit = false, manual_ = false;
    uint64_t last = SDL_GetTicks(), looked = 0;
    const char *test = std::getenv("NATIV3DS_LAUNCHER_TEST");
    int frames = 0;
    size_t key = 0;
    std::string folder, keys;
    if (test) {
        std::istringstream s(test);
        std::string p;
        std::getline(s, folder, '|'), std::getline(s, p, '|'), std::getline(s, keys, '|');
        page = std::atoi(p.c_str());
    }
    measure(), rescan();
    if (test && std::getenv("NATIV3DS_LAUNCHER_GAME")) selected = std::strtoull(std::getenv("NATIV3DS_LAUNCHER_GAME"), nullptr, 16);
    if (!selected) { // the last one played
        uint32_t best = 0;
        for (const Game &g : games) if (!program(g) && g.last >= best && g.ready) best = g.last, selected = g.id;
    }
    if (on("game_info")) book.want(games, spanish);
    draw(), SDL_RenderPresent(R), SDL_ShowWindow(window), SDL_RaiseWindow(window);
    while (!quit && !asked) {
        SDL_Event e;
        const bool idle = !moving && !dirty && !held_x && !held_y;
        if (SDL_WaitEventTimeout(&e, idle ? page == HOME && !detail ? 12 : base.next.valid() || song.next.valid() || std::fabs(base.now) + song.now > 0 || detail ? 30 : 400 : 1)) do { SDL_ConvertEventToRenderCoordinates(R, &e); event(e); } while (!enter && !up && !down && SDL_PollEvent(&e));
        feed_music();
        const uint64_t now = SDL_GetTicks();
        if (banners.fresh()) dirty = true;
        const bool behind = !test && !(SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS); // something else is in use: it must not feel this one
        if (behind && now - last < 100 && !enter && !up && !down) { SDL_Delay(15); continue; }
        if (wake_at && now >= wake_at) wake_at = 0, dirty = true;
        if ((held_x || held_y) && now >= again_at) again_at = now + 110, move(held_x, held_y);
        if (now - looked > 500) { // what is being prepared or installed
            looked = now;
            for (const uint64_t id : finder.changed()) forget_pictures(native_build::utf8(art::folder_of(id))), dirty = true;
            trim_pictures();
            if (!test || std::getenv("NATIV3DS_LAUNCHER_PORTRAIT")) {
                if (now - opened_at > 1500) painter.start();
                if (painter.look()) SDL_DestroyTexture(mii), mii = nullptr, face_at = 0, dirty = true, forget_pictures(native_build::utf8(library::data() / "cache" / "faces"));
            }
            if (!painter.busy()) listener.start(games); // only what was asked for
            if (listener.look()) { if (song.tune.all.empty()) song.playing.clear(), song.over = false; if (listener.failed) say(tr("No se oyó música en ese juego.", "No music was heard in that game.")); dirty = true; }
            if (now - opened_at > 2500) friends.start(false);
            std::vector<std::string> came;
            if (friends.look(came)) {
                dirty = true, painter.friends.clear();
                for (const auto &f : friends.seen.all) if (f.mii.size() == portrait::SIZE) painter.friends.push_back({f.pid, f.mii});
                if (!came.empty()) say(came[0] + (came.size() > 1 ? tr(" y otros se han conectado", " and others are online") : tr(" se ha conectado", " is online"))), play_sound("SE_CTR_HOME_NEWAPP_DIALOG", 0.7f);
            }
            if (on("game_info")) book.want(games, spanish);
            if (book.changed.exchange(false)) dirty = true;
            discord_now();
            static int minute = -1;
            SYSTEMTIME t;
            GetLocalTime(&t);
            if (t.wMinute != minute) minute = t.wMinute, dirty = true;
            bool again = false;
            {
                std::lock_guard lk(installer.lock);
                if (installer.done) installer.done = 0, again = true, play_sound("SE_CTR_HOME_NEWAPP_DIALOG");
                if (!installer.failed.empty()) say(tr("No se pudo instalar ", "Could not install ") + installer.failed.back(), 7000), play_sound("SE_CTR_COMMON_ERROR"), installer.failed.clear();
            }
            for (Game &g : games) {
                if (!g.building) continue;
                dirty = true;
                if (!native_build::building(g.id)) {
                    again = true;
                    if (native_build::has_program(g.id)) say(g.name + tr(" está listo para jugar.", " is ready to play."), 6000), play_sound("SE_CTR_HOME_NEWAPP_DIALOG");
                    if (!native_build::has_program(g.id)) say(g.name + tr(": no se pudo preparar.", ": it could not be prepared."), 7000), progress.erase(g.id);
                }
            }
            if (again || now - scanned_at > 20000) rescan();
        }
        for (auto &[id, p] : progress) p.advance(now);
        if (!notice.empty()) dirty = dirty || now > notice_until;
        if (moving || dirty || enter || up || down) {
            frame_ms = std::clamp<uint64_t>(now - last, 1, 40), dirty = false;
            measure(), paint();
            if (enter || up || down) dirty = true;
            if (up) pressed_on = 0;
            enter = up = down = false, nudge = 0;
            if (test && ++frames >= (std::getenv("NATIV3DS_LAUNCHER_PORTRAIT") && keys.empty() ? 700 : 90)) {
                if (key < keys.size()) {
                    SDL_Event k{};
                    k.type = SDL_EVENT_KEY_DOWN;
                    const char c = keys[key++];
                    k.key.scancode = c == 'r' ? SDL_SCANCODE_RIGHT : c == 'l' ? SDL_SCANCODE_LEFT : c == 'd' ? SDL_SCANCODE_DOWN : c == 'u' ? SDL_SCANCODE_UP : c == 'x' ? SDL_SCANCODE_F3 : c == 't' ? SDL_SCANCODE_TAB : c == 'f' ? SDL_SCANCODE_F2 : c == 'b' ? SDL_SCANCODE_ESCAPE : c == 'a' ? SDL_SCANCODE_F4 : c == 'g' ? SDL_SCANCODE_PAGEDOWN : SDL_SCANCODE_RETURN;
                    SDL_PushEvent(&k), frames = key < keys.size() ? 60 : 0;
                } else picture_of_the_test(folder, page), quit = true;
            }
            SDL_RenderPresent(R);
        } else SDL_Delay(1);
        last = now;
        if (test) dirty = true;
    }
}
} // namespace

int main(int count, char **words) {
    if (count > 2 && std::string(words[1]) == "--friends") std::_Exit(people::helper(DWORD(std::strtoul(words[2], nullptr, 10))));
    app_id::of_this(app_id::LAUNCHER);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const HANDLE only = CreateMutexW(nullptr, TRUE, L"Local\\Nativ3DS-launcher");
    if (GetLastError() == ERROR_ALREADY_EXISTS && !std::getenv("NATIV3DS_LAUNCHER_TEST")) {
        if (const HWND w = FindWindowW(nullptr, L"Nativ3DS Launcher")) ShowWindow(w, SW_RESTORE), SetForegroundWindow(w);
        return 0;
    }
    (void)only;
    if (!std::getenv("NATIV3DS_LAUNCHER_TEST") && pc::to_set_up()) pc::follow(pc::run(pc::words(0, false, {}) + L" --setup")); // a console just installed: its own first-time setup comes first
    const std::string l = library::line_of(native_build::dist() / "userdata" / "settings.ini", "language");
    language = l.empty() ? 1 : std::atoi(l.c_str()), spanish = language == 5;
    sounds_on = on("sounds"), sorting = std::clamp(std::atoi(library::kept("sort", "1").c_str()), 0, 4);
    archive.open(library::bytes_of(native_build::dist() / "launcher" / "sounds.bcsar"));
    ui::sound = [](const char *n) { play_sound(n); };
    if (on("to_menu", false) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
        pc::run(pc::words(0, false, {}));
        return 0;
    }
    for (;;) {
        if (!open_window()) {
            MessageBoxW(nullptr, spanish ? L"No se pudo abrir la ventana del launcher." : L"The launcher's window could not be opened.", L"Nativ3DS", MB_ICONERROR);
            return 1;
        }
        run_window();
        const uint64_t id = asked;
        if (const char *test = std::getenv("NATIV3DS_LAUNCHER_TEST")) { // its keys, only once
            const std::string t = test;
            _putenv(("NATIV3DS_LAUNCHER_TEST=" + t.substr(0, t.rfind('|') + 1)).c_str());
        }
        const HANDLE console = id && !quit ? farewell(id) : nullptr;
        launch_splash::no_animation(window), close_window();
        if (!id || quit) break;
        if (console && !on("return")) break; // it only opens it
        if (!pc::follow(console)) say(tr("No se encontró Nativ3DS.exe.", "Nativ3DS.exe was not found."), 7000);
        discord_now(true);
    }
    std::fflush(nullptr), std::_Exit(0); // a picture may still be on its way
}
