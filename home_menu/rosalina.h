#pragma once
// Rosalina, Luma3DS's menu over any program (L + Down + Select, or F8): the program stands still under it.
// As on a console it is in English, black over the lower screen, with the same letters, colours, places and
// options. What
// controls the console's own hardware does the nearest thing a PC has (rosalina_tools.h), and says so in
// its line of help. The host (host_main.cpp) opens it, gives it the events and draws it.
#include "rosalina_font.h"
#include "rosalina_tools.h"
#include "console_clock.h"
#include "controls.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace rosalina {

struct Host {
    struct Process { std::string name; uint64_t title; bool front; };
    uint64_t title = 0;               // the program under it (0: the HOME Menu or an applet)
    std::string name;
    std::filesystem::path sd, data;
    std::function<bool(const char *property, std::vector<uint8_t> &rgba, int width)> capture; // 240 high
    std::function<void()> power_off, reboot, home, stereo, brightness;
    std::function<std::vector<Process>()> processes;
    std::function<void(size_t)> report; // a process's threads, to the log
    std::function<void()> debug_next;
};

// a line of text at a point, in the renderer's own scale
inline void draw_line(SDL_Renderer *r, float x, float y, const std::string &t, uint32_t c) {
    std::vector<SDL_FRect> dots;
    for (size_t i = 0; i < t.size(); i++) {
        const unsigned char ch = (unsigned char)t[i];
        if (ch <= 32 || ch > 127) continue;
        for (int row = 0; row < 10; row++)
            for (int a = 0; a < 6; a++) {
                int n = 0;
                while (a + n < 6 && FONT[ch - 32][row] >> (5 - a - n) & 1) n++;
                if (n) dots.push_back({x + 6 * float(i) + float(a), y + float(row), float(n), 1}), a += n;
            }
    }
    SDL_SetRenderDrawColor(r, uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c), 255);
    if (!dots.empty()) SDL_RenderFillRects(r, dots.data(), int(dots.size()));
}

class Menu {
public:
    bool open = false;

    void start(Host h) {
        host = std::move(h);
        opened = SDL_GetTicks();
        open = true, page = Main, row = 0, message.clear(), above.clear();
    }

    // the console's buttons held now, on the keyboard (as the player has it) and the gamepads
    static uint32_t held(const SDL_Event *e = nullptr) {
        static constexpr std::pair<uint32_t, controls::Id> MAP[] = {
            {A, controls::A}, {B, controls::B}, {X, controls::X}, {Y, controls::Y}, {L, controls::L}, {R, controls::R},
            {SELECT, controls::SELECT}, {START, controls::START}, {RIGHT, controls::RIGHT}, {LEFT, controls::LEFT},
            {UP, controls::UP}, {DOWN, controls::DOWN}};
        uint32_t bits = 0;
        int n = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&n);
        for (const auto &[bit, id] : MAP) {
            if (controls::held(id) || (e && controls::pressed(*e, id))) bits |= bit;
            for (int i = 0; ids && i < n; i++)
                if (SDL_Gamepad *g = SDL_GetGamepadFromID(ids[i]); g && controls::held(g, id)) bits |= bit;
        }
        SDL_free(ids);
        return bits;
    }

    // the combination that opens it, from the state of the buttons after this event
    static bool asked(const SDL_Event &e) {
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F8) return true;
        if (!(e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) && e.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN) return false;
        return (held(&e) & settings.combo) == settings.combo;
    }

    void event(const SDL_Event &e) {
        if (page == Combo) { // the buttons held together, once they are let go
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) back();
            return;
        }
        if (SDL_GetTicks() - opened < 150) return; // the rest of the combination that opened it
        uint32_t b = 0;
        if (e.type == SDL_EVENT_KEY_DOWN) switch (e.key.scancode) {
            case SDL_SCANCODE_UP: b = UP; break;
            case SDL_SCANCODE_DOWN: b = DOWN; break;
            case SDL_SCANCODE_LEFT: b = LEFT; break;
            case SDL_SCANCODE_RIGHT: b = RIGHT; break;
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_K: b = A; break;
            case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_J: b = B; break;
            case SDL_SCANCODE_U: b = Y; break;
            case SDL_SCANCODE_I: b = X; break;
            case SDL_SCANCODE_Q: b = L; break;
            case SDL_SCANCODE_F8: if (!e.key.repeat) open = false; return;
            default: break;
        }
        // the buttons where a 3DS has them: A on the right, B below
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) switch (e.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: b = UP; break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: b = DOWN; break;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: b = LEFT; break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: b = RIGHT; break;
            case SDL_GAMEPAD_BUTTON_EAST: b = A; break;
            case SDL_GAMEPAD_BUTTON_SOUTH: b = B; break;
            case SDL_GAMEPAD_BUTTON_WEST: b = Y; break;
            case SDL_GAMEPAD_BUTTON_NORTH: b = X; break;
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: b = L; break;
            default: break;
        }
        if (!b) return;
        if (!message.empty()) return message.clear();
        if (b == B) return back();
        if (page == Advanced) return advanced(b);
        if (page == Value) {
            const int step = (held() & R) ? 10 : 1;
            if (b == A) back();
            else if (b == X && value.off) value.change(-1), apply();
            else if (b & (LEFT | RIGHT | UP | DOWN)) {
                const int now = std::max(value.read(), value.off ? (value.read() < 0 ? value.most : 0) : value.least);
                value.change(std::clamp(now + value.step * step * (b & (RIGHT | UP) ? 1 : -1), value.least, value.most)), apply();
            }
            return;
        }
        if ((page == Power || page == Restart) && b == A) {
            open = false;
            return (page == Power ? host.power_off : host.reboot)();
        }
        std::vector<Item> all = items();
        const int n = int(all.size());
        if (!n) return;
        row = std::min(row, n - 1);
        if (b == UP || b == DOWN) row = (row + (b == UP ? n - 1 : 1)) % n, message.clear();
        else if (page == Cheats && b & (LEFT | RIGHT)) row = std::clamp(row + (b == LEFT ? -LINES : LINES), 0, n - 1);
        else if (b == A && all[size_t(row)].go) message.clear(), all[size_t(row)].go();
    }

    // each turn while it is open
    void update() {
        if (page != Combo) return;
        const uint32_t now = held();
        if (combo_wait) combo_wait = now != 0; // the button that chose the option
        else if (now) combo_seen |= now;
        else if (combo_seen) {
            if (combo_seen & (combo_seen - 1)) settings.combo = combo_seen, message = "Now: " + combo_name(combo_seen);
            else message = "It needs two buttons or more.";
            const std::string said = message;
            back(), message = said;
        }
    }

    // over what is there: the whole output, with no viewport, scale or logical size. It takes the lower
    // screen's place in the window; with none there (one picture, or the phone has it), the middle
    void draw(SDL_Renderer *r, int w, int h) {
        if (page == Barrier) return draw_barrier(r, w, h);
        SDL_FRect at{};
        float v[8] = {};
        const char *rects = SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.screen_rects", "");
        if (std::sscanf(rects, "%f %f %f %f %f %f %f %f", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7) == 8) at = {v[4], v[5], v[6], v[7]};
        if (at.w < 320 || at.x < 0 || at.y < 0 || at.x + at.w > float(w) + 1 || at.y + at.h > float(h) + 1) {
            const float s = std::min(float(w) / 320, float(h) / 240) * 0.9f;
            at = {std::floor((float(w) - 320 * s) / 2), std::floor((float(h) - 240 * s) / 2), 320 * s, 240 * s};
        }
        // drawn at a whole number of dots per dot, then fitted: every letter keeps its shape
        const int k = std::clamp(int(std::ceil(at.w / 320)), 1, 8);
        SDL_Texture *whole = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 320 * k, 240 * k);
        if (!whole) return;
        SDL_SetTextureBlendMode(whole, SDL_BLENDMODE_NONE);
        SDL_Texture *before = SDL_GetRenderTarget(r);
        SDL_SetRenderTarget(r, whole);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        SDL_SetRenderScale(r, float(k), float(k));
        draw_page(r);
        SDL_SetRenderScale(r, 1, 1);
        SDL_SetRenderTarget(r, before);
        SDL_RenderTexture(r, whole, nullptr, &at);
        SDL_DestroyTexture(whole);
    }

private:
    static constexpr uint32_t WHITE = 0xFFFFFF, TITLE = 0x009AFF, GREY = 0x808080; // Rosalina's blue

    void draw_page(SDL_Renderer *r) {
        auto text = [&](float tx, float ty, const std::string &t, uint32_t c = WHITE) {
            for (size_t a = 0, line = 0; a <= t.size(); line++) {
                const size_t end = std::min(t.find('\n', a), t.size());
                draw_line(r, tx, ty + float(line) * 11, plain(t.substr(a, end - a)), c);
                a = end + 1;
            }
        };
        static constexpr const char *TITLES[] = {"Rosalina menu", "Screen filters menu", "Cheats", "New 3DS menu", "Process list", "Debugger options menu",
                                                 "System configuration menu", "Audio routing menu", "Miscellaneous options menu", "Rosalina -- System info",
                                                 "Rosalina -- Luma3DS credits", "Rosalina -- Debug info", "Power Off", "Reboot", "Screen filters menu", "",
                                                 "Miscellaneous options menu", ""};
        text(10, 10, page == Value ? value.title : TITLES[page], TITLE);
        if (!message.empty()) return text(10, 30, wrapped(message)); // what an option answered, until a button
        const std::vector<Item> all = items();
        row = std::clamp(row, 0, std::max(int(all.size()) - 1, 0));
        const int first = row / LINES * LINES;
        for (int i = first; i < std::min(int(all.size()), first + LINES); i++) {
            const float y = 30 + float(i - first) * 11;
            if (i == row) text(10, y, ">", TITLE);
            text(30, y, all[size_t(i)].title.substr(0, 46));
        }
        if (page == Cheats && all.empty()) text(10, 30, host.title ? "No cheats found for title " + hex(host.title) : "No suitable title found");
        if (page == Info) text(10, 30, info());
        if (page == Credits) text(10, 30, "Luma3DS (c) 2016-2026 LumaTeam\n\n3DSX loading code by fincs\nNetworking code & basic GDB functionality by Stary\nInputRedirection by Stary (PoC by ShinyQuagsire)\n\nhttps://github.com/LumaTeam/Luma3DS\n\nThis menu is its own code, made after theirs,\nfor the native HOME Menu.");
        if (page == Debug) text(10, 30, debug());
        if (page == Power || page == Restart) text(10, 30, "Press A to confirm, press B to go back.");
        if (page == Combo) text(10, 30, "The current menu combo is:  " + combo_name(settings.combo) + "\n\nPlease enter the new combo: " + (combo_wait ? "" : combo_name(combo_seen)) + "\n\nHold its buttons together, then let them go.");
        if (page == Value) {
            const int now = value.read();
            text(10, 30, value.help + "\n\nUse left/right to change it, hold R to go faster." + (value.off ? "\nPress X to remove the override." : "") + "\nPress B to go back.");
            text(10, 118, "Current value: " + (now < 0 ? "no override" : std::to_string(now) + value.unit));
        }
        if (page == Advanced) draw_advanced(text);
        if (all.empty()) return;
        // what an option does here, where this port does it another way
        if (page != Main && int(all.size()) - first <= 14 && !all[size_t(row)].help.empty()) text(10, 201, all[size_t(row)].help, GREY);
        text(10, 220, "Luma3DS v13.5", TITLE);
        const std::string foot = status();
        text(310 - 6 * float(foot.size()), 220, foot);
        if (const std::string ip = input_on() ? local_address() : ""; !ip.empty()) text(310 - 6 * float(ip.size()), 10, ip);
    }

    // temperature, voltage and battery. The PC's own where Windows says them; the voltage, which it
    // doesn't, is what a console's battery has at that charge
    static std::string status() {
        static uint64_t next = 0;
        static int degrees = -1, percent = 100;
        if (const uint64_t now = SDL_GetTicks(); now >= next) {
            next = now + 1000;
            degrees = gpu_temperature();
            if (int p = -1; SDL_GetPowerInfo(nullptr, &p), p >= 0) percent = p;
            else percent = 100;
        }
        char t[48], heat[16] = "";
        if (degrees >= 0) std::snprintf(heat, sizeof heat, "%d\x7F%c  ", settings.fahrenheit ? degrees * 9 / 5 + 32 : degrees, settings.fahrenheit ? 'F' : 'C');
        std::snprintf(t, sizeof t, "%s%.2fV  %d.0%%", heat, 3.4 + 0.0075 * percent, percent);
        return t;
    }
    static std::string wrapped(const std::string &s) {
        std::string out;
        size_t line = 0;
        for (size_t a = 0; a < s.size();) {
            const size_t end = std::min(s.find(' ', a), s.size());
            if (line && line + end - a > 49) out += '\n', line = 0;
            else if (line) out += ' ', line++;
            out += s.substr(a, end - a), line += end - a, a = end + 1;
        }
        return out;
    }

    enum Page { Main, Filters, Cheats, New3ds, Processes, Debugger, System, Routing, Misc, Info, Credits, Debug, Power, Restart, Advanced, Value, Combo, Barrier } page = Main;
    static constexpr int LINES = 17;
    struct Item {
        std::string title;
        std::function<void()> go;
        std::string help{};
    };
    struct {
        std::string title, help, unit;
        std::function<int()> read;
        std::function<void(int)> change;
        int least = 0, most = 100, step = 1;
        bool off = false; // -1: no override
    } value;
    Host host;
    int row = 0, field = 0, channel = 0;
    std::vector<std::pair<Page, int>> above;
    std::string message;
    uint64_t opened = 0;
    bool combo_wait = false;
    uint32_t combo_seen = 0;

    void enter(Page p) { above.emplace_back(page, row), page = p, row = 0; }
    void back() {
        message.clear();
        if (above.empty()) return void(open = false);
        page = above.back().first, row = above.back().second, above.pop_back();
    }
    void enter_value(std::string title, std::string help, std::string unit, int &v, bool off, int step = 1) {
        value = {std::move(title), std::move(help), std::move(unit), [&v] { return v; }, [&v](int n) { v = n; }, 0, 100, step, off};
        enter(Value);
    }

    static std::string plain(const std::string &s) { // the font has no accents
        std::string out;
        for (unsigned char c : s)
            if (c < 0x80) out += c < 0x20 ? ' ' : char(c); // 0x7F: the degree sign
            else if (c >= 0xC0) out += '?';
        return out;
    }
    static std::string combo_name(uint32_t bits) {
        static constexpr const char *NAMES[] = {"A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L", "X", "Y"};
        std::string s;
        for (int i : {9, 8, 6, 7, 5, 4, 0, 1, 10, 11, 2, 3})
            if (bits >> i & 1) s += (s.empty() ? "" : "+") + std::string(NAMES[i]);
        return s;
    }
    static std::string hex(uint64_t v) {
        char s[20];
        std::snprintf(s, sizeof s, "%016llX", (unsigned long long)v);
        return s;
    }
    static std::string temperature(int c) {
        return settings.fahrenheit ? std::to_string(c * 9 / 5 + 32) + " F" : std::to_string(c) + " C";
    }

    std::vector<Item> items() {
        Settings &s = settings;
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        std::vector<Item> v;
        auto toggle = [](bool &b) { return [&b] { b = !b, apply(); }; };
        switch (page) {
        case Main:
            v = {{"Take screenshot", [this] { message = screenshot(); }},
                 {"Change screen brightness", [this] {
                      value = {"Change screen brightness", "How bright both screens are, from 1 to 5.", "", [] { return brightness_level(); },
                               [this](int n) { for (int i = 0; i < 5 && brightness_level() != n; i++) host.brightness(); }, 1, 5, 1, false};
                      enter(Value);
                  }},
                 {"Cheats...", [this] { enter(Cheats); }},
                 {std::string("Plugin Loader: ") + (s.plugins ? "[Enabled]" : "[Disabled]"), [&s] { s.plugins = !s.plugins, apply(); }},
                 {"Process list", [this] { enter(Processes); }},
                 {"Debugger options...", [this] { enter(Debugger); }},
                 {"System configuration...", [this] { enter(System); }},
                 {"Screen filters...", [this] { enter(Filters); }},
                 {"New 3DS menu...", [this] { enter(New3ds); }},
                 {"Miscellaneous options...", [this] { enter(Misc); }},
                 {"Save settings", [this, &s] { message = s.save(host.sd) ? "Operation succeeded." : "Operation failed."; }},
                 {"Return To HOME Menu", [this] { open = false, host.home(); }},
                 {"Power off", [this] { enter(Power); }},
                 {"Reboot", [this] { enter(Restart); }},
                 {"System info", [this] { enter(Info); }},
                 {"Credits", [this] { enter(Credits); }},
                 {"Debug info", [this] { enter(Debug); }}};
            break;
        case Filters: {
            static constexpr struct { const char *name; int kelvin; } PRESETS[] = {
                {"[6500K] Default temperature", 6500}, {"[10000K] Aquarium", 10000}, {"[7500K] Overcast Sky", 7500}, {"[5500K] Daylight", 5500},
                {"[4200K] Fluorescent", 4200}, {"[3400K] Halogen", 3400}, {"[2700K] Incandescent", 2700}, {"[2300K] Warm Incandescent", 2300},
                {"[1900K] Candle", 1900}, {"[1200K] Ember", 1200}};
            for (const auto &p : PRESETS)
                v.push_back({p.name, [&s, k = p.kelvin] {
                    if (k == 6500) // the default: everything as it was
                        for (Filter &f : s.screen) f = Filter{.enhance = f.enhance};
                    for (Filter &f : s.screen) f.cct = k;
                }});
            for (int i = 0; i < 2; i++)
                v.push_back({std::string(s.screen[i].enhance ? "Restore " : "Enhance ") + (i ? "bottom" : "top") + " screen colors", toggle(s.screen[i].enhance), "Stronger colours"});
            v.push_back({"Advanced configuration...", [this] { enter(Advanced), field = 0; }});
            break;
        }
        case Cheats:
            if (host.title) {
                const std::string on = SDL_GetStringProperty(g, "luma.cheats_on", ""), all = SDL_GetStringProperty(g, "luma.cheats", "");
                for (size_t a = 0, e; (e = all.find('\n', a)) != all.npos; a = e + 1)
                    v.push_back({(v.size() < on.size() && on[v.size()] == '1' ? "(x) " : "( ) ") + all.substr(a, e - a), [i = v.size(), on, g] {
                        std::string now = on;
                        if (i < now.size()) now[i] = now[i] == '1' ? '0' : '1', SDL_SetStringProperty(g, "luma.cheats_on", now.c_str());
                    }});
            }
            break;
        case New3ds: {
            static constexpr const char *MODES[] = {"off", "red/cyan glasses", "side by side"};
            v = {{s.l2 ? "Disable L2 cache" : "Enable L2 cache", toggle(s.l2), "Here: Windows won't slow it to save power"},
                 {s.fast ? "Set clock rate to 268MHz" : "Set clock rate to 804MHz", toggle(s.fast), "Here: the program goes before others on the PC"},
                 {std::string("3D picture: ") + MODES[SDL_GetNumberProperty(g, "home.stereo", 0) % 3], [this] { host.stereo(); }, "In the place of Super-Stable 3D. Also F3"},
                 {"Test parallax barrier positions", [this] { enter(Barrier); }, "Here: a picture to check the red/cyan glasses"},
                 {"Super-Stable 3D calibration...", [this, &s] { enter_value("Super-Stable 3D calibration", "How deep the 3D picture is: the console's 3D\nslider, while 3D is on.", "%", s.depth, false, 5); }, "Here: the depth of the 3D picture"}};
            break;
        }
        case Processes: {
            size_t i = 0;
            for (const Host::Process &p : host.processes())
                v.push_back({hex(p.title) + "  " + p.name.substr(0, 22) + (p.front ? " *" : ""), [this, i = i++] { host.report(i), message = "Its threads are in the log (log.txt)."; }, "A writes its threads to the log. *: in front"});
            break;
        }
        case Debugger:
            v = {{"Enable debugger", [this, &s] { s.overlay = true, message = "Debugger on: speed and memory are shown."; }, "Here: speed, memory, temperature on the window"},
                 {"Disable debugger", [this, &s] { s.overlay = false, message = "Debugger disabled."; }},
                 {"Force-debug next application at launch", [this, &s] { s.overlay = true, host.debug_next(), message = "The next one's threads will be in the log."; }}};
            break;
        case System: {
            static constexpr const char *WIFI[] = {"as the PC", "off", "forced on"};
            v = {{"Set volume slider override...", [this, &s] { enter_value("Volume slider override", "The sound of everything that runs here.", "%", s.volume, true, 5); }},
                 {s.wifi == 2 ? "Disable forced wireless connection" : "Control Wireless connection", [&s] { s.wifi = s.wifi == 2 ? 0 : 2, apply(); }, std::string("Forces it on. Now: ") + WIFI[s.wifi]},
                 {"Set LED master brightness override...", [this, &s] { enter_value("LED master brightness", "The light of the controller, if it has one.", "%", s.led, true, 5); }, "Here: the controller's light"},
                 {"Set audio routing...", [this] { enter(Routing); }},
                 {"Toggle Wireless", [&s] { s.wifi = s.wifi == 1 ? 0 : 1, apply(); }, std::string("Now: ") + WIFI[s.wifi]},
                 {"Toggle Power Button", toggle(s.power_button), s.power_button ? "The window's close button. Now: enabled" : "The window's close button is off. Now: disabled"},
                 {"Toggle power to card slot", [this] { message = "No card slot here: the games are installed."; }}};
            break;
        }
        case Routing: {
            static constexpr const char *NAMES[] = {"Auto (default)", "Force headphones", "Force speakers"};
            for (int i = 0; i < 3; i++)
                v.push_back({(s.audio == i ? "(x) " : "( ) ") + std::string(NAMES[i]), [this, &s, g, i] {
                    s.audio = i, apply();
                    if (i && !SDL_GetNumberProperty(g, "home.audio_device", 0)) s.audio = 0, message = i == 1 ? "No headphones found." : "No speakers found.";
                    else message = "From the next program that opens.";
                }});
            break;
        }
        case Misc: {
            const bool other = s.hb_title != 0;
            v = {{other ? "Switch the hb. title to the Homebrew Launcher" : "Switch the hb. title to the current app.", [this, &s, other] {
                      if (other) s.hb_title = 0, message = "Operation succeeded.";
                      else if (!host.title) message = "Operation failed: open an application first.";
                      else s.hb_title = host.title, message = "Operation succeeded.";
                  }, other ? "Now: " + hex(s.hb_title) : "The title that opens the homebrew menu instead"},
                 {"Change the menu combo", [this] { enter(Combo), combo_wait = true, combo_seen = 0; }, "Now: " + combo_name(s.combo)},
                 {input_on() ? "Stop InputRedirection" : "Start InputRedirection", [this] {
                      std::string why;
                      if (input_on()) input_stop(), message = "InputRedirection stopped.";
                      else message = input_start(why) ? "Started: " + local_address() + ", UDP port 4950." : why;
                  }, "Another device on the network as the controls"},
                 {"Update time and date via NTP", [this, &s] {
                      std::string why;
                      int64_t ms = 0;
                      if (!ntp_offset(ms, why)) return void(message = why);
                      s.time_offset = ms, apply();
                      char t[80];
                      std::snprintf(t, sizeof t, "The PC's clock was off %.2f s: corrected.", double(ms) / 1000);
                      message = t;
                  }, "For the programs opened from now on"},
                 {"Nullify user time offset", [this, &s] { s.time_offset = 0, console_clock::set_offset(host.data, 0), apply(), message = "Operation succeeded."; }, "The time is the PC's again"},
                 {"Dump DSP firmware", [this] {
                      std::error_code ec;
                      const auto size = std::filesystem::file_size(host.sd / "3ds" / "dspfirm.cdc", ec);
                      message = !ec && size ? "DSP firm. is in 3ds/dspfirm.cdc." : "Restart the HOME Menu: it writes it.";
                  }},
                 {s.fahrenheit ? "Show temperature in Celsius" : "Show temperature in Fahrenheit", toggle(s.fahrenheit)}};
            break;
        }
        default: break;
        }
        return v;
    }

    static int brightness_level() { return std::clamp(int(std::lround((SDL_GetFloatProperty(SDL_GetGlobalProperties(), "home.brightness", 1.0f) - 0.65f) / 0.0875f)) + 1, 1, 5); }

    std::string info() const {
        std::error_code ec;
        const auto space = std::filesystem::space(host.sd, ec);
        char sd[64];
        std::snprintf(sd, sizeof sd, "%.1f GB free of %.1f GB", ec ? 0.0 : double(space.available) / 1e9, ec ? 0.0 : double(space.capacity) / 1e9);
        int percent = -1;
        const SDL_PowerState power = SDL_GetPowerInfo(nullptr, &percent);
        const int t = gpu_temperature();
        const std::string ip = local_address();
        return "Program: " + (host.name.empty() ? std::string("HOME Menu") : host.name).substr(0, 34) + "\nTitle ID: " + (host.title ? hex(host.title) : "none") + "\n\nSD card: " + sd +
               "\nBattery: " + (percent >= 0 ? std::to_string(percent) + "%" : power == SDL_POWERSTATE_NO_BATTERY ? "none" : "unknown") +
               "\nTemperature (GPU): " + (t < 0 ? "unknown" : temperature(t)) + "\nIP address: " + (ip.empty() ? "none" : ip) +
               "\n\nNative port: every program is recompiled\nfor this PC.";
    }
    std::string debug() const {
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        return "Memory of the program: " + std::to_string(SDL_GetNumberProperty(g, "home.memory_mb", 0)) + " MB\nPictures per second: " + std::to_string(SDL_GetNumberProperty(g, "home.fps", 0)) +
               "\nProcessor threads: " + std::to_string(SDL_GetNumLogicalCPUCores()) + "\nSystem memory: " + std::to_string(SDL_GetSystemRAM()) + " MB\nSDL: " + SDL_GetRevision() +
               "\nFilters: " + (settings.screen[0].changes() || settings.screen[1].changes() ? "on" : "off") + "\nInputRedirection: " + (input_on() ? "on" : "off");
    }

    // ---- the filters' advanced page: temperature, gamma, contrast and inversion of each screen ----

    void advanced(uint32_t b) {
        Settings &s = settings;
        if (b == A) return back();
        if (b == L) s.sync = !s.sync;
        if (b == Y) {
            s.split = !s.split;
            if (!s.split)
                for (Filter &f : s.screen) f.gamma[1] = f.gamma[2] = f.gamma[0], f.contrast[1] = f.contrast[2] = f.contrast[0];
        }
        if (b == X && s.split) channel = (channel + 1) % 3;
        if (b & (UP | DOWN)) field = (field + (b == UP ? 7 : 1)) % 8;
        if (!(b & (LEFT | RIGHT))) return;
        const int step = ((held() & R) ? 10 : 1) * (b == LEFT ? -1 : 1);
        auto change = [&](float (&v)[3], float most) {
            const float n = std::clamp(v[s.split ? channel : 0] + 0.01f * float(step), 0.0f, most);
            if (s.split) v[channel] = n;
            else v[0] = v[1] = v[2] = n;
        };
        const bool inverted = !s.screen[field / 4].invert;
        for (int i = 0; i < 2; i++) {
            if (i != field / 4 && !s.sync) continue;
            Filter &f = s.screen[i];
            if (field % 4 == 0) f.cct = std::clamp(f.cct + 100 * step, 1000, 25100);
            if (field % 4 == 1) change(f.gamma, 1411.0f);
            if (field % 4 == 2) change(f.contrast, 255.0f);
            if (field % 4 == 3) f.invert = inverted;
        }
    }
    template <class Text> void draw_advanced(Text &text) const {
        const Settings &s = settings;
        auto three = [&](const char *label, const float (&v)[3], bool here) {
            char t[80];
            if (!s.split) std::snprintf(t, sizeof t, "%-13s%8.2f", label, v[0]);
            else {
                int n = std::snprintf(t, sizeof t, "%-10s", label);
                for (int i = 0; i < 3; i++) n += std::snprintf(t + n, sizeof t - size_t(n), "%c%c %.2f ", here && i == channel ? '>' : ' ', "RGB"[i], v[i]);
            }
            return std::string(t);
        };
        text(10, 30, std::string("Use left/right to increase/decrease the sel. value.\nHold R to change the value faster.\nPress X to select R/G/B channel (when split).\n\nUpdate both screens: ") + (s.sync ? "yes" : "no") + " (L to toggle)\nPer-channel gamma/contrast: " + (s.split ? "yes" : "no") + " (Y to toggle)");
        for (int i = 0; i < 2; i++) {
            const Filter &f = s.screen[i];
            const float y = 107 + float(i) * 66;
            text(10, y, i ? "Bottom screen:" : "Top screen:");
            char t[40];
            std::snprintf(t, sizeof t, "%-13s%7dK", "Temperature:", f.cct);
            const std::string lines[] = {t, three("Gamma:", f.gamma, field == i * 4 + 1), three("Contrast:", f.contrast, field == i * 4 + 2), std::string("Invert:         ") + (f.invert ? " true" : "false")};
            for (int l = 0; l < 4; l++) {
                if (field == i * 4 + l) text(10, y + 11 * float(l + 1), ">", TITLE);
                text(30, y + 11 * float(l + 1), lines[l]);
            }
        }
    }

    // each eye of the glasses should see only its own half's word
    static void draw_barrier(SDL_Renderer *r, int w, int h) {
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        const float s = float(w) / 200, bar = float(w) / 32;
        for (int i = 0; i < 32; i++) {
            SDL_SetRenderDrawColor(r, i & 1 ? 0 : 255, i & 1 ? 255 : 0, i & 1 ? 255 : 0, 255);
            const SDL_FRect b{float(i) * bar, float(h) * 0.6f, bar, float(h) * 0.3f};
            SDL_RenderFillRect(r, &b);
        }
        SDL_SetRenderScale(r, s, s);
        SDL_SetRenderDrawColor(r, 255, 0, 0, 255), SDL_RenderDebugText(r, 24, 30, "LEFT EYE");
        SDL_SetRenderDrawColor(r, 0, 255, 255, 255), SDL_RenderDebugText(r, 108, 30, "RIGHT EYE");
        SDL_SetRenderDrawColor(r, 160, 160, 160, 255), SDL_RenderDebugText(r, 72, 48, "B: back");
        SDL_SetRenderScale(r, 1, 1);
    }

    std::string screenshot() const {
        const std::filesystem::path folder = host.sd / "luma" / "screenshots";
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        SDL_Time now = 0;
        SDL_DateTime t{};
        SDL_GetCurrentTime(&now), SDL_TimeToDateTime(now, &t, true);
        char stamp[40];
        std::snprintf(stamp, sizeof stamp, "%04d-%02d-%02d_%02d-%02d-%02d.%03d", t.year, t.month, t.day, t.hour, t.minute, t.second, t.nanosecond / 1000000);
        int saved = 0;
        for (const auto &[property, suffix, width] : {std::tuple{"home.top_screen", "_top.bmp", 400}, std::tuple{"home.bottom_screen", "_bot.bmp", 320}}) {
            std::vector<uint8_t> rgba;
            if (!host.capture(property, rgba, width)) continue;
            if (SDL_Surface *s = SDL_CreateSurfaceFrom(width, 240, SDL_PIXELFORMAT_RGBA32, rgba.data(), width * 4)) {
                if (SDL_Surface *bgr = SDL_ConvertSurface(s, SDL_PIXELFORMAT_BGR24)) {
                    const std::u8string file = (folder / (std::string(stamp) + suffix)).u8string();
                    saved += SDL_SaveBMP(bgr, reinterpret_cast<const char *>(file.c_str()));
                    SDL_DestroySurface(bgr);
                }
                SDL_DestroySurface(s);
            }
        }
        return saved ? "Saved in luma/screenshots" : "Operation failed.";
    }
};

} // namespace rosalina
