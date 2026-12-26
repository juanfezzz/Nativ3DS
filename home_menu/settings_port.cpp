// «Opciones del port» inside the console's own Settings: what its pages do. The pages themselves are more of
// Settings' screens (settings_port.py); here, which options each has, the one marked when it opens and what
// OK does. The window keeps the options (port_options() in host_main.cpp): it says how each one is in
// home.port.<option>, and changes the one asked for in home.port_set, "<option>=<value>".
#include "frontend/frontend.h"
#include "frontend/settings.h"
#include "log.h"

#include "memory.h"
#include "recomp.h"
#include "settings_pictures.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

extern "C" {
void f_00193268(Ctx *);
void f_00197fec(Ctx *);
void f_0019a390(Ctx *);
void f_0019eed4(Ctx *);
void f_0021e5d8(Ctx *);
void f_001a015c(Ctx *);
void f_00197608(Ctx *);
void f_0019fb3c(Ctx *);
void f_001bd028(Ctx *);
void f_001c869c(Ctx *);
void f_001c8bd0(Ctx *);
void f_001e24e0(Ctx *);
void f_00235d20(Ctx *);
int port_moves(Ctx *);
int port_change(Ctx *);
int port_back(Ctx *);
void port_first(Ctx *);
int port_enter(Ctx *);
int port_top_event(Ctx *);
void port_event(Ctx *);
void port_frame(Ctx *);
}

namespace frontend {
extern bool (*event_hook)(const SDL_Event &);
extern void (*input_hook)(Input &);
}

namespace {

constexpr uint32_t FIRST = 0x0029880c, ASKED = 0x002ac354; // the names of the screens it can start with; which of them
constexpr uint32_t NAMES = 0x00298800, NOW = 0x002990c8;   // the screens' names, 16 letters each; the one shown, from 1
constexpr uint32_t LEFT = 0x002990cc;                     // the one before
constexpr uint32_t TABLES = 0x00331af4, TABLE = 0x233;     // what settings_port.py wrote of each: 36 bytes, then its names

constexpr uint32_t MUSIC = 0x002109b0;                    // what the first screen plays (0x0021091c): its sound, and with what
bool silent = false; // it began with the port's page: nobody has started the music

struct Option {
    const char *screen;
    uint32_t button;
    const char *key, *title, *layout;
    std::vector<const char *> choices;
    bool names = false; // and those the window has: the PC's devices
};
const std::vector<Option> OPTIONS = {
    {"port_screens", 0, "layout", "port_lay", "Port_M_05", {"port_lay0", "port_lay1", "port_lay2", "port_lay3", "port_lay4"}},
    {"port_screens", 1, "swap", "port_swap", "Port_R_02", {"port_no", "port_yes"}},
    {"port_screens", 3, "full", "port_full", "Port_R_02", {"port_no", "port_yes"}},
    {"port_image", 2, "stereo", "port_3d", "Port_R_03", {"port_no", "port_3d1", "port_3d2"}},
    {"port_image", 1, "filter", "port_flt", "Port_M_04", {"port_flt0", "port_flt1", "port_flt2", "port_flt3"}},
    {"port_screens", 2, "back", "port_bck", "Port_M_06", {"port_bck0", "port_bck1", "port_bck2", "port_bck3", "port_bck4", "port_bck5"}},
    {"port_image", 0, "res", "port_res", "Port_M_05", {"port_res0", "port_res1", "port_res2", "port_res3", "port_res4"}},
    {"port_keys", 1, "buttons", "port_rst_t", "Port_R_02", {"port_no", "port_yes"}},
    {"port_padset", 1, "gyro", "port_sen", "Port_M_05", {"port_sen0", "port_sen1", "port_sen2", "port_sen3", "port_sen4"}},
    {"port_padset", 2, "zone", "port_stk", "Port_M_05", {"port_stk0", "port_stk1", "port_stk2", "port_stk3", "port_stk4"}},
    {"port_padset", 3, "shake", "port_vib", "Port_R_02", {"port_no", "port_yes"}},
    {"port_controls", 3, "mic", "port_mic", "Port_M_0", {"port_dev0", "port_dev1"}, true},
    {"port_controls", 4, "camera", "port_cam", "Port_M_0", {"port_dev0", "port_cam1"}, true},
    {"port_game", 9, "forget", "port_for", "Port_R_02", {"port_no", "port_yes"}},
    {"port_padset", 0, "motion", "port_mot", "Port_M_05", {"port_mot0", "port_mot1", "port_mot2", "port_mot3", "port_mot4"}},
    {"port_controls", 2, "phone", "port_tel", "Port_R_02", {"port_no", "port_yes"}},
    {"port_other", 0, "model", "port_model", "Port_M_06", {"port_mod0", "port_mod1", "port_mod2", "port_mod3", "port_mod4", "port_mod5"}},
    {"port_image", 3, "fps", "port_fps", "Port_R_02", {"port_no", "port_yes"}},
    {"port_other", 1, "volume", "port_vol", "Port_M_05", {"port_vol0", "port_vol1", "port_vol2", "port_vol3", "port_vol4"}},
    {"port_other", 2, "discord", "port_dis", "Port_R_02", {"port_no", "port_yes"}},
};

const Option *picking = nullptr;
uint32_t marked = 0;

std::string screen_name(uint32_t number) {
    std::string s;
    const uint32_t at = rd32(NAMES) + (number - 1) * 16;
    for (uint32_t i = 0; i < 16 && rd8(at + i); i++) s += char(rd8(at + i));
    return s;
}

uint32_t table_of(const std::string &name) {
    static uint32_t known = 0;
    if (known && screen_name(known) == name) return TABLES + known * TABLE;
    for (uint32_t i = 1; i < rd32(NAMES + 4); i++)
        if (screen_name(i) == name) return TABLES + (known = i) * TABLE;
    return 0;
}

void write_name(uint32_t at, const std::string &name) {
    for (uint32_t i = 0; i < 17; i++) wr8(at + i, i < name.size() ? uint8_t(name[i]) : 0);
}
void name_in(uint32_t table, uint32_t which, const std::string &name) { write_name(table + 36 + 17 * which, name); }

uint32_t value_of(const char *key) {
    return uint32_t(SDL_GetNumberProperty(SDL_GetGlobalProperties(), (std::string("home.port.") + key).c_str(), 0));
}
void ask(const std::string &what) {
    LOG("settings: the port: %s", what.c_str());
    SDL_SetStringProperty(SDL_GetGlobalProperties(), "home.port_set", what.c_str());
}

// ---- the drawing of the upper screen ----

constexpr uint8_t MARK[] = {0x00, 0x50, 0x6f, 0x72, 0x00, 0x74, 0x50, 0x69, 0x00, 0x63, 0x74, 0x75, 0x00, 0x72, 0x65, 0x31}; // settings_port.py
constexpr char GAME_MARKS[2][17] = {"PortGames of 3DA", "PortGames of 3DB"}; // the two lists' icons

uint32_t find_texture(const void *mark) {
    static std::map<const void *, uint32_t> known;
    uint32_t &texture = known[mark];
    const auto is_texture = [&](uint32_t at) { return mem::is_committed(at) && !std::memcmp(mem::ptr(at), mark, sizeof MARK); };
    if (texture && is_texture(texture)) return texture;
    texture = 0;
    for (const auto &[from, to] : {std::pair{0x08000000u, 0x10000000u}, {0x14000000u, 0x1C000000u}, {0x30000000u, 0x38000000u}})
        for (uint32_t page = from; page < to; page += mem::PAGE) {
            if (!mem::is_committed(page)) continue;
            for (uint32_t i = 0; i < mem::PAGE; i += 0x80)
                if (is_texture(page + i)) return texture = page + i;
        }
    LOG("settings: one of the port's pictures has no texture");
    return 0;
}

// where a dot is in a texture so wide
uint32_t dot_at(int x, int y, int wide) {
    uint32_t in = 0;
    for (int b = 0; b < 3; b++) in |= uint32_t(x >> b & 1) << (2 * b) | uint32_t(y >> b & 1) << (2 * b + 1);
    return uint32_t(y / 8 * (wide / 8) + x / 8) * 64 + in;
}

// the icons of a page of the list, 64 apart in a texture of 256x256 (RGB565)
void draw_games(int list, const std::vector<uint32_t> &games) {
    const auto *icons = static_cast<const uint8_t *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), "home.port.icons", nullptr));
    const uint32_t at = find_texture(GAME_MARKS[list]);
    if (!at || !icons) return;
    for (size_t i = 0; i < games.size(); i++)
        for (int y = -1; y <= 48; y++) // a dot around, the same as the edge
            for (int x = -1; x <= 48; x++) {
                const uint8_t *c = icons + (size_t(games[i] - 1) * 48 * 48 + size_t(std::clamp(y, 0, 47)) * 48 + size_t(std::clamp(x, 0, 47))) * 4;
                wr16(at + 2 * dot_at(int(i % 4) * 64 + 8 + x, int(i / 4) * 64 + 8 + y, 256), uint16_t(c[0] >> 3 << 11 | c[1] >> 2 << 5 | c[2] >> 3));
            }
}

void draw(const std::string &what, uint32_t choice) {
    using namespace settings_pictures;
    const uint32_t at = find_texture(MARK);
    if (!at) return;
    if (const char *base = SDL_GetBasePath()) load(std::string(base) + "system-apps/0004001000021000/port-pictures.bin");
    const SDL_PropertiesID g = SDL_GetGlobalProperties(); // the HOME Menu's screens (host_main.cpp)
    upper_photo = {static_cast<const uint8_t *>(SDL_GetPointerProperty(g, "home.menu_top", nullptr)), 400, 240};
    lower_photo = {static_cast<const uint8_t *>(SDL_GetPointerProperty(g, "home.menu_bottom", nullptr)), 320, 240};
    behind = value_of("back"), icons = static_cast<const uint8_t *>(SDL_GetPointerProperty(g, "home.port.icons", nullptr));
    const Canvas canvas = settings_pictures::draw(what, choice);
    auto *out = static_cast<uint8_t *>(mem::ptr(at));
    for (int y = 0; y < HIGH; y++)
        for (int x = 0; x < WIDE; x++) {
            const uint32_t dot = dot_at(x, y, WIDE);
            if (dot * 4 < sizeof MARK) continue;
            const uint32_t v = canvas.rgba8(x, y);
            std::memcpy(out + dot * 4, &v, 4);
        }
}

constexpr uint32_t PREVIEWED = 0x0029a0e4, PREVIEW_MOVES = 0x00270ec9 + 2 * 64 + 26; // "datamng_top"; the digit in "Test_Top_Fade_02_Special_02.bclan"
constexpr uint32_t ZOOM = 4 + 4 * 6; // in a screen's list of animations: Special_00
uint32_t moves = 0, our_zoom = 0, their_zoom = 0;
// a text for the program, below its stack; the caller puts the registers back
uint32_t text_below(Ctx *ctx, const char *text) {
    ctx->r[13] -= 64;
    uint32_t i = 0;
    do wr8(ctx->r[13] + i, uint8_t(text[i]));
    while (text[i++]);
    return ctx->r[13];
}

// the pressed button in front of the others: (the first screen's layout is r0's)
void button_in_front(Ctx *ctx) {
    const Ctx before = *ctx;
    f_0019fb3c(ctx); // its layout
    ctx->r[1] = 1, ctx->r[2] = text_below(ctx, "N_I_TopPt_00");
    f_001e24e0(ctx);
    *ctx = before;
}

// the port's page as a picture in its button, as large as it: (what does it, 1: from the page to the button). As the third one's, by our name
void page_in_button(Ctx *ctx, uint32_t with, uint32_t back) {
    const Ctx before = *ctx;
    const uint32_t name = rd32(PREVIEWED);
    wr32(PREVIEWED, text_below(ctx, "port_top"));
    wr8(PREVIEW_MOVES, '4');
    ctx->r[0] = with, ctx->r[1] = 1, ctx->r[2] = back;
    f_00193268(ctx);
    wr8(PREVIEW_MOVES, '2');
    wr32(PREVIEWED, name);
    *ctx = before;
}

bool is_screen(uint32_t at, const char *name) { return rd32(at) && screen_name(rd32(at)) == name; }
bool returning = false; // from the port's page to the first screen

// ---- the buttons: the player presses the one wanted for each of the console's, in turn ----

struct Press {
    int key = 0, pad = frontend::PAD_NONE;
};
struct Buttons {
    int keys[frontend::CONTROL_COUNT], pad[frontend::CONTROL_COUNT];
    int asked = 0;        // which of the console's
    bool sticks = false;  // the last one was the controller's: its stick is always the Circle Pad
    bool shown = false;
} buttons;
constexpr int LAST = frontend::C_CIRCLE_RIGHT;
std::mutex press_lock;
std::optional<Press> pressed; // since the last frame
std::atomic<bool> skipped, listening;
std::atomic<bool> finished; // the last one is done: a finger goes to OK

// what the player presses goes here, not to the program (in the window's thread)
bool press_event(const SDL_Event &e) {
    Press p;
    if (e.type == SDL_EVENT_KEY_DOWN) {
        if (e.key.repeat) return true;
        if (e.key.scancode == SDL_SCANCODE_ESCAPE) return skipped = true;
        p.key = e.key.scancode;
    } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) p.pad = e.gbutton.button;
    else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
        static bool down[2] = {};
        const int which = e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
        const bool was = std::exchange(down[which], e.gaxis.value > (down[which] ? 6000 : 16000));
        if (was || !down[which]) return true;
        p.pad = which ? frontend::PAD_RIGHT_TRIGGER : frontend::PAD_LEFT_TRIGGER;
    } else return e.type == SDL_EVENT_KEY_UP || e.type == SDL_EVENT_TEXT_INPUT;
    if (p.key || p.pad != frontend::PAD_NONE) {
        std::lock_guard lk(press_lock);
        pressed = p;
    }
    return true;
}
void press_input(frontend::Input &in) { // the touch screen goes on, for the two buttons below
    static bool touched = false;
    static uint64_t lifted = 0; // since when nothing touches, once finished
    if (!listening) return;
    if (finished) {
        const uint64_t now = SDL_GetTicks();
        if (in.touching || !lifted) lifted = now;
        else if (now - lifted > 100) in.touching = (now - lifted) % 500 < 250, in.touch_x = 240, in.touch_y = 207;
        in.buttons = 0, in.circle_x = in.circle_y = in.cstick_x = in.cstick_y = 0;
        return;
    }
    lifted = 0;
    in.buttons = 0, in.circle_x = in.circle_y = in.cstick_x = in.cstick_y = 0;
    const bool now = in.touching && in.touch_y < 185;
    if (now && !touched) skipped = true;
    touched = now;
}
void listen(bool on) {
    {
        std::lock_guard lk(press_lock);
        pressed.reset();
    }
    skipped = false, finished = false, listening = on;
    SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.port.pressing", on); // Select and Start aren't HOME meanwhile
    if (on) frontend::input_hook = press_input; // stays: another thread may be in it
    frontend::event_hook = on ? press_event : nullptr;
}

std::u16string message(Ctx *ctx, const char *label) {
    const Ctx before = *ctx;
    ctx->r[0] = text_below(ctx, label), ctx->r[1] = 0;
    f_001bd028(ctx);
    std::u16string s;
    if (const uint32_t at = ctx->r[0])
        for (uint32_t i = 0; i < 400 && rd16(at + 2 * i); i++) s += char16_t(rd16(at + 2 * i));
    *ctx = before;
    return s;
}
std::u16string wide(const std::string &text) { return {text.begin(), text.end()}; } // the names of the keys, in Latin letters
void set_message(Ctx *ctx, const char *label, const std::u16string &text, uint32_t most) { // over the program's own copy of it
    const Ctx before = *ctx;
    ctx->r[0] = text_below(ctx, label), ctx->r[1] = 0;
    f_001bd028(ctx);
    if (const uint32_t at = ctx->r[0])
        for (uint32_t i = 0; i <= std::min<uint32_t>(uint32_t(text.size()), most); i++) wr16(at + 2 * i, i < text.size() && i < most ? text[i] : 0);
    *ctx = before;
}

// the names the window has of an option: games, devices
std::vector<std::u16string> names_of(const char *key, size_t most = 20) {
    const std::string all = SDL_GetStringProperty(SDL_GetGlobalProperties(), (std::string("home.port.names.") + key).c_str(), "");
    std::vector<std::u16string> out;
    for (size_t at = 0, end; (end = all.find('\n', at)) != all.npos; at = end + 1) {
        char *of = SDL_iconv_string("UTF-16LE", "UTF-8", all.substr(at, end - at).c_str(), end - at + 1);
        std::u16string s = of ? std::u16string(reinterpret_cast<const char16_t *>(of)) : u"?";
        SDL_free(of);
        if (s.size() > most) s = s.substr(0, s[most - 2] == u' ' ? most - 2 : most - 1) + u"…";
        out.push_back(s);
    }
    return out;
}

// ---- one game's settings: the list of the games, then its page, whose buttons open the same pages as everyone's ----

uint32_t game = 0; // whose settings the pages change, from 1; 0: everyone's

void from_template(Ctx *ctx, const char *label, const char *from, const std::u16string &with) {
    std::u16string text = message(ctx, from);
    if (const size_t at = text.find(u"%1"); at != text.npos) text.replace(at, 2, with);
    set_message(ctx, label, text, 119);
}

// the pages are for that game, or for everyone (0)
void choose_game(uint32_t which) {
    if (which != game) ask("game=" + std::to_string(which));
    game = which;
    const uint32_t table = table_of("port_keys"); // the one page both have
    name_in(table, 13, which ? "port_game" : "port_controls");
    name_in(table, 30, which ? "port_only_c" : "port_btn_c");
}

// what that game's page says: (whether it has any of its own, which can then be removed)
void tell_game(Ctx *ctx, bool own) {
    const auto games = names_of("game", 34);
    if (!game || game > games.size()) return;
    const std::u16string &name = games[game - 1];
    set_message(ctx, "port_gam_t", names_of("game", 25)[game - 1], 39);
    set_message(ctx, "port_gam_t_c", message(ctx, own ? "port_gam_1" : "port_gam_0"), 119);
    from_template(ctx, "port_only_c", "port_only_1", name);
    from_template(ctx, "port_for_c", "port_for_1", name);
    const uint32_t table = table_of("port_game");
    wr8(table, own ? 2 : 1); // how many buttons there are below
    name_in(table, 3, own ? "port_rm" : ""), name_in(table, 14, own ? "port_pick" : "");
}
// its buttons; the one without a name has a page of its own
constexpr const char *OF_A_GAME[] = {"layout", "swap", "back", "res", "filter", "stereo", "", "motion"};

// the list: the last ones played, then all of them by their names, a page each time
constexpr uint32_t TILES = 12, ARROWS = 2; // its arrows are the first two buttons
uint32_t list_page = 0;
std::vector<uint32_t> shown; // those in the page

std::vector<uint32_t> last_played() {
    std::vector<uint32_t> out;
    std::istringstream in(SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.port.recent", ""));
    for (uint32_t n; in >> n && out.size() < TILES;) out.push_back(n);
    return out;
}
uint32_t pages_of_all() { return std::max<uint32_t>(1, (uint32_t(names_of("game").size()) + TILES - 1) / TILES); }

void show_list(Ctx *ctx, const std::string &screen, uint32_t page) {
    const uint32_t table = table_of(screen), all = uint32_t(names_of("game").size());
    const auto last = last_played();
    if (!table) return;
    const uint32_t first = last.empty() ? 0 : 1, pages = pages_of_all();
    list_page = page % (first + pages);
    shown.clear();
    if (first && list_page == 0) shown = last, from_template(ctx, "port_list_c", "port_list_0", u"");
    else {
        const uint32_t n = list_page - first;
        for (uint32_t i = n * TILES; i < all && shown.size() < TILES; i++) shown.push_back(i + 1);
        from_template(ctx, "port_list_c", "port_list_1", wide(std::to_string(n + 1) + " / " + std::to_string(pages)));
    }
    const bool second = screen == "port_list2";
    draw_games(second, shown);
    const uint32_t count = std::max<uint32_t>(1, uint32_t(shown.size()));
    wr8(table + 1, uint8_t(ARROWS + count));
    for (uint32_t i = 0; i < ARROWS; i++) { // as «Other settings»: they are 7 and 6, and come in with 8 and 9
        name_in(table, 16 + i, second ? "port_list" : "port_list2");
        wr8(table + 16 + i, uint8_t(7 - i)), wr8(table + 27 + i, uint8_t(8 + i));
    }
    name_in(table, 16 + ARROWS, "port_game");
    name_in(table, 24, std::string(second ? "Port_LB_" : "Port_LA_") + (count < 10 ? "0" : "") + std::to_string(count));
}
void list_event(Ctx *ctx, const std::string &name, uint32_t which) {
    if (which < ARROWS) return show_list(ctx, name == "port_list" ? "port_list2" : "port_list", list_page + (which == 0 ? pages_of_all() + (last_played().empty() ? 0 : 1) - 1 : 1));
    if (which - ARROWS >= shown.size()) return;
    choose_game(shown[which - ARROWS]);
    name_in(table_of("port_game"), 13, name); // back to this one
    const char *own = SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.port.own", "");
    tell_game(ctx, std::strlen(own) >= game && own[game - 1] == '1');
    ctx->r[2] = ARROWS; // a table has room for eight: every game goes where the first one does
}
bool has_own() { return *SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.port.file", "") != 0; }

// the page of the radio buttons becomes this option's
void fill(Ctx *ctx, const Option &o) {
    const uint32_t table = table_of("port_pick");
    if (!table) return;
    std::vector<std::string> all(o.choices.begin(), o.choices.end());
    if (o.names)
        for (const auto &name : names_of(o.key)) {
            if (all.size() == 6) break;
            const std::string label = "port_dyn" + std::to_string(all.size() - o.choices.size());
            set_message(ctx, label.c_str(), name, 39);
            all.push_back(label);
        }
    wr8(table + 1, uint8_t(all.size()));
    for (uint32_t i = 0; i < 8; i++) {
        wr8(table + 5 + i, i < all.size() ? 2 : 0);
        name_in(table, 5 + i, i < all.size() ? all[i] : "");
    }
    const char *before = game ? "port_game" : o.screen;
    name_in(table, 13, before), name_in(table, 14, before);
    name_in(table, 24, o.names ? o.layout + std::to_string(all.size()) : o.layout);
    name_in(table, 29, o.title), name_in(table, 30, game && std::string(o.key) != "forget" ? "port_only_c" : std::string(o.title) + "_c");
    picking = &o;
    marked = std::min<uint32_t>(value_of(o.key), uint32_t(all.size() - 1));
}

std::u16string key_text(int key) {
    if (!key) return u"-";
    char *of = SDL_iconv_string("UTF-16LE", "UTF-8", SDL_GetKeyName(SDL_GetKeyFromScancode(SDL_Scancode(key), SDL_KMOD_NONE, false)), 64);
    std::u16string s = of ? std::u16string(reinterpret_cast<const char16_t *>(of)) : u"";
    SDL_free(of);
    return s.empty() ? wide(SDL_GetScancodeName(SDL_Scancode(key))) : s;
}
std::u16string button_text(Ctx *ctx, int control) {
    static constexpr const char16_t *names[] = {u"\uE000", u"\uE001", u"\uE002", u"\uE003", u"\uE004", u"\uE005", u"ZL", u"ZR", u"START", u"SELECT"};
    if (control < frontend::C_UP) return names[control];
    return message(ctx, ("port_way" + std::to_string(control - frontend::C_UP)).c_str());
}

// the question's text: (its screen)
// the layouts of the notices open (0x001d1e78 makes them)
constexpr uint32_t NOTICES = 0x002976f4;
uint32_t notice() { return rd32(NOTICES) ? rd32(NOTICES) : rd32(NOTICES + 4); }

void show_asked(Ctx *ctx) {
    using namespace frontend;
    std::u16string text = message(ctx, "port_press"), now = key_text(buttons.keys[buttons.asked]);
    if (buttons.pad[buttons.asked] != PAD_NONE) now += u"  /  " + wide(pad_name(buttons.pad[buttons.asked]));
    for (const auto &[mark, with] : {std::pair{u"%1", button_text(ctx, buttons.asked)}, {u"%2", now}})
        if (const size_t at = text.find(mark); at != text.npos) text.replace(at, 2, with);
    const Ctx before = *ctx;
    const uint32_t layout = notice();
    ctx->r[2] = text_below(ctx, "TextBoxDialog_00");
    ctx->r[13] -= 1024;
    ctx->r[1] = ctx->r[13] + 16;
    for (uint32_t i = 0; i <= text.size() && i < 500; i++) wr16(ctx->r[1] + 2 * i, i < text.size() ? text[i] : 0);
    ctx->r[0] = layout, ctx->r[3] = 0;
    wr32(ctx->r[13], 0);
    f_001c869c(ctx);
    *ctx = before;
}

void tell_buttons(const int *keys, const int *pad) {
    std::string all;
    for (int i = 0; i < frontend::CONTROL_COUNT; i++)
        all += std::string(frontend::CONTROLS[i].id) + "," + std::to_string(keys[i]) + "," + std::to_string(pad[i]) + ";";
    ask("buttons=" + all);
}

} // namespace

// its screens are loaded: with the HOME Menu's button (panel_button.cpp), the first one is the port's
void port_first(Ctx *) {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    const auto asked = uint64_t(SDL_GetNumberProperty(g, "home.port_page", 0));
    SDL_ClearProperty(g, "home.port_page");
    if (!asked || SDL_GetTicks() - asked > 30000) return;
    write_name(FIRST, "port_top");
    wr32(ASKED, 0);
    silent = true;
}

// a screen begins: (the screen). Afterwards, the choice in force is marked, as its own pages do
int port_enter(Ctx *ctx) {
    static bool inside = false;
    if (inside) return 0;
    const uint32_t screen = ctx->r[0];
    if (const std::string name = screen_name(rd32(NOW)); name.rfind("port_", 0) == 0 && name != "port_ask" && name != "port_press") {
        if (name == "port_pick" && picking) draw(picking->key, marked);
        else draw(name, name == "port_screens" ? value_of("layout") : name == "port_top" ? value_of("model") : name == "port_image" ? value_of("filter") : name == "port_game" ? game : 0);
    }
    inside = true;
    f_0021e5d8(ctx);
    inside = false;
    if (std::exchange(silent, false)) {
        const Ctx before = *ctx;
        ctx->r[0] = rd32(MUSIC + 4), ctx->r[1] = rd32(MUSIC), ctx->r[2] = 60, ctx->r[3] = 0; // fades in, as there
        f_0019eed4(ctx);
        *ctx = before;
    }
    if (!picking || screen_name(rd32(NOW)) != "port_pick") return 1;
    const Ctx before = *ctx;
    ctx->r[0] = rd32(rd32(screen + 0xC) + 0x84 + 4 * marked), ctx->r[1] = 0;
    if (ctx->r[0]) f_001a015c(ctx);
    *ctx = before;
    return 1;
}

// the animations of a screen: (their list, 0: the touch screen's, 1: the upper one's). The first screen's buttons come near as they
// are pressed, Special_00 to _03; ours takes the first one's place in the list while it is the one pressed
int port_moves(Ctx *ctx) {
    static bool inside = false;
    if (inside || ctx->r[1] != 0) return 0;
    const uint32_t list = ctx->r[0];
    const bool had = rd32(list + ZOOM) != 0;
    inside = true;
    f_00235d20(ctx);
    inside = false;
    if (!had || list != moves) {
        if (list == moves) moves = 0;
        if (!rd32(list) || !rd32(list + ZOOM) || screen_name(rd32(NOW)) != "top4btn") return 1;
        const Ctx before = *ctx;
        ctx->r[0] = rd32(list), ctx->r[1] = text_below(ctx, "Top_D_02_Special_04.bclan"), ctx->r[2] = 0;
        f_001c8bd0(ctx);
        moves = list, our_zoom = ctx->r[0], their_zoom = rd32(list + ZOOM);
        *ctx = before;
    }
    if (returning && our_zoom) wr32(list + ZOOM, our_zoom);
    return 1;
}

// the first screen: (it, 1: a button, which one). It brings the pressed one to the front by its place in a list
// of five; ours only goes on to its page, as every other screen's
int port_top_event(Ctx *ctx) {
    if (ctx->r[1] != 1) return 0;
    if (moves && rd32(moves + ZOOM)) wr32(moves + ZOOM, ctx->r[2] == 5 && our_zoom ? our_zoom : their_zoom);
    if (ctx->r[2] != 5) return 0;
    button_in_front(ctx);
    const uint32_t screen = ctx->r[0];
    page_in_button(ctx, rd32(rd32(screen + 4) + 0x44), 0); // the page it opens appears in it meanwhile, as in the other four
    wr32(screen + 0x48, 2);
    f_00197608(ctx);
    return 1;
}

// from one screen to another: (the list of animations, which one, 0: the touch screen's). Settings knows its own four pages by
// name: they are already there when their button has come near (0x0A), and go back into it (0x0B: its Special_0n, backwards)
int port_change(Ctx *ctx) {
    static bool inside = false;
    if (inside) return 0;
    const bool there = ctx->r[1] == 0 && ctx->r[2] == 0 && is_screen(NOW, "port_top") && is_screen(LEFT, "top4btn");
    const bool back = ctx->r[1] == 0x0B && is_screen(NOW, "top4btn") && is_screen(LEFT, "port_top");
    if (!there && !back) return 0;
    const uint32_t left = rd32(LEFT);
    if (there) ctx->r[1] = 0x0A;
    if (back)
        for (uint32_t i = 1; i < rd32(NAMES + 4); i++)
            if (screen_name(i) == "net_top") wr32(LEFT, i); // whose Special_00 is ours in port_moves
    returning = back;
    inside = true;
    f_00197fec(ctx);
    inside = returning = false;
    wr32(LEFT, left);
    return 1;
}

// back in the first screen: (what shows the page left in its button, the first screen)
int port_back(Ctx *ctx) {
    if (!is_screen(LEFT, "port_top")) return 0;
    const Ctx before = *ctx;
    f_0019a390(ctx); // what every page begins with
    *ctx = before;
    ctx->r[0] = ctx->r[1];
    button_in_front(ctx);
    *ctx = before;
    page_in_button(ctx, ctx->r[0], 1);
    return 1;
}

// something is pressed: (the screen, 0: a button at the bottom, 1: one of the page, 3: a question's, which one)
void port_event(Ctx *ctx) {
    const uint32_t kind = ctx->r[1], which = ctx->r[2];
    if (kind > 1 && kind != 3) return;
    const std::string name = screen_name(rd32(NOW));
    if (name.rfind("port_", 0) != 0) return;
    if (name == "port_press") {
        if (kind != 3) return;
        listen(false);
        if (which == 1 && buttons.shown) tell_buttons(buttons.keys, buttons.pad);
    } else if (name == "port_ask") {
        if (kind == 3 && which == 1) ask("reboot=1");
    } else if (name == "port_pick") {
        if (!picking) return;
        if (kind == 1) draw(picking->key, marked = which);
        else if (kind == 0 && which == 1 && marked != value_of(picking->key)) {
            if (std::string(picking->key) == "buttons") {
                const frontend::Settings first;
                tell_buttons(first.keys, first.pad);
            } else ask(std::string(picking->key) + "=" + std::to_string(marked));
            if (game) tell_game(ctx, std::string(picking->key) != "forget");
            if (std::string(picking->key) == "model") name_in(table_of("port_pick"), 14, "port_ask"); // restart now?
        }
    } else if (name == "port_game") {
        if (kind == 0 && which == 0) {
            choose_game(0);
            const uint32_t before = table_of(name) + 36 + 17 * 13;
            return show_list(ctx, rd8(before + 9) ? "port_list2" : "port_list", list_page);
        }
        const std::string key = kind == 0 ? "forget" : which < std::size(OF_A_GAME) ? OF_A_GAME[which] : "";
        for (const Option &o : OPTIONS)
            if (key == o.key) fill(ctx, o);
    } else if (kind == 0) {
        if (game) tell_game(ctx, has_own());
    } else if (name == "port_list" || name == "port_list2") {
        list_event(ctx, name, which);
    } else if (kind == 1) {
        for (const Option &o : OPTIONS)
            if (name == o.screen && which == o.button) return fill(ctx, o);
        if (name == "port_top" && which == 4) show_list(ctx, "port_list", 0);
        if (name == "port_other" && which == 3) ask("rosalina=1");
    }
}

// each frame of a screen of the plain class
void port_frame(Ctx *ctx) {
    using namespace frontend;
    if (!is_screen(NOW, "port_press")) {
        if (listening) listen(false);
        buttons.shown = false;
        return;
    }
    if (!buttons.shown) { // it begins
        if (!notice()) return;
        Settings s; // the general ones, and the game's whose they are
        s.load();
        if (const char *own = SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.port.file", ""); *own) s.load_from(std::filesystem::u8path(own));
        std::copy(std::begin(s.keys), std::end(s.keys), buttons.keys), std::copy(std::begin(s.pad), std::end(s.pad), buttons.pad);
        buttons.asked = 0, buttons.sticks = false, buttons.shown = true;
        listen(true);
        return show_asked(ctx);
    }
    if (!listening) return; // it is going away
    std::optional<Press> p;
    {
        std::lock_guard lk(press_lock);
        p = std::exchange(pressed, std::nullopt);
    }
    if (!skipped.exchange(false) && !p) return;
    if (p) {
        const bool key = p->key != 0;
        int *all = key ? buttons.keys : buttons.pad;
        const int wanted = key ? p->key : p->pad, had = all[buttons.asked];
        for (int i = 0; i < CONTROL_COUNT; i++)
            if (all[i] == wanted) all[i] = had; // whichever had it takes this one's
        all[buttons.asked] = wanted;
        buttons.sticks = !key;
    }
    if (buttons.asked == (buttons.sticks ? int(C_RIGHT) : LAST)) { // the last one: OK
        finished = true;
        return;
    }
    buttons.asked++;
    show_asked(ctx);
}
