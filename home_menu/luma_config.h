#pragma once
// Luma3DS's configuration: <sd>/luma/config.ini, and the screen that changes it, which a console shows when
// it turns on with Select held (here, Backspace or a gamepad's Select). Same options, places and colours; its
// own code. What only the console's hardware does is kept in the file, and the lower screen says so.
#include "rosalina.h"

#include <cstdlib>
#include <fstream>

namespace luma_config {

inline std::filesystem::path file(const std::filesystem::path &sd) { return sd / "luma" / "config.ini"; }

// a setting's value; `other` if the file or the line is missing
inline int read(const std::filesystem::path &sd, const std::string &key, int other) {
    std::ifstream f(file(sd));
    for (std::string line; std::getline(f, line);) {
        std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
        if (line.compare(0, key.size() + 1, key + "=") == 0) return std::atoi(line.c_str() + key.size() + 1);
    }
    return other;
}

// changes only those lines of [boot]; the rest of the file stays as it is
inline bool write(const std::filesystem::path &sd, const std::vector<std::pair<std::string, int>> &values) {
    std::vector<std::string> lines;
    {
        std::ifstream f(file(sd));
        for (std::string line; std::getline(f, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    const auto boot = [&] { return std::find(lines.begin(), lines.end(), "[boot]"); };
    if (boot() == lines.end()) lines.insert(lines.end(), {"[boot]"});
    for (const auto &[key, value] : values) {
        const std::string now = key + " = " + std::to_string(value);
        const auto old = std::find_if(lines.begin(), lines.end(), [&, k = key](std::string l) {
            std::erase_if(l, [](char c) { return c == ' ' || c == '\t'; });
            return l.compare(0, k.size() + 1, k + "=") == 0;
        });
        if (old != lines.end()) {
            *old = now;
            continue;
        }
        auto end = boot() + 1; // after the section's last line
        for (auto l = end; l != lines.end() && (l->empty() || l->front() != '['); ++l)
            if (!l->empty()) end = l + 1;
        lines.insert(end, now);
    }
    std::error_code ec;
    std::filesystem::create_directories(file(sd).parent_path(), ec);
    const std::filesystem::path fresh = file(sd).string() + ".tmp";
    {
        std::ofstream f(fresh, std::ios::binary | std::ios::trunc);
        for (const std::string &l : lines) f << l << "\n";
        if (!f.flush()) return false;
    }
    std::filesystem::rename(fresh, file(sd), ec);
    return !ec;
}

class Screen {
public:
    explicit Screen(std::filesystem::path root) : sd(std::move(root)) {
        for (Option &o : options)
            if (o.key) o.value = std::clamp(read(sd, o.key, o.value), o.least, o.least + std::max(int(o.names.size()), 2) - 1);
    }
    bool done = false;

    void event(const SDL_Event &e) {
        const int n = int(options.size());
        switch (button(e)) {
        case UP: at = (at + n - 1) % n; break;
        case DOWN: at = (at + 1) % n; break;
        case LEFT: at = 0; break;
        case RIGHT: at = n - 1; break;
        case A: {
            Option &o = options[size_t(at)];
            if (!o.key) save();
            else if (const int all = std::max(int(o.names.size()), 2); true) o.value = o.least + (o.value - o.least + 1) % all;
            break;
        }
        case START: save(); break;
        default: break;
        }
    }

    void draw(SDL_Renderer *r, int w, int h) const {
        const float s = std::min(float(w) / 720, float(h) / 240), y = (float(h) / s - 240) / 2, x = (float(w) / s - 720) / 2;
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        SDL_SetRenderScale(r, s, s);
        auto text = [&](float tx, float ty, const std::string &t, uint32_t c) { rosalina::draw_line(r, x + tx, y + ty, t, c); };
        text(10, 10, "Luma3DS v13.5 configuration", TITLE);
        text(10, 21, "Use the DPAD and A to change settings", TITLE);
        float line = 43;
        for (size_t i = 0; i < options.size(); i++) {
            const Option &o = options[i];
            std::string t = o.title;
            if (!o.names.empty()) {
                t += ":";
                for (size_t k = 0; k < o.names.size(); k++) t += std::string(" ") + o.names[k] + (int(k) + o.least == o.value ? "(x)" : "( )");
            } else if (o.key) t = (o.value ? "(x) " : "( ) ") + t;
            if (i && options[i - 1].names.empty() != o.names.empty()) line += 11; // the choices, then the switches
            if (!o.key) line += 11;
            text(10, line, t, int(i) == at ? RED : WHITE);
            line += 11;
        }
        text(410, 10, "Booted from SD via HomeMenu3DS", YELLOW);
        line = 32;
        const std::string about = options[size_t(at)].about;
        for (size_t a = 0; a <= about.size(); line += 11) {
            const size_t end = std::min(about.find('\n', a), about.size());
            text(410, line, about.substr(a, end - a), WHITE);
            a = end + 1;
        }
        text(410, 220, "A: K    START: Enter    (or a gamepad's)", 0x808080);
        SDL_SetRenderScale(r, 1, 1);
    }

private:
    static constexpr uint32_t WHITE = 0xFFFFFF, TITLE = 0x009AFF, RED = 0xFF0000, YELLOW = 0xFFFF00;
    enum Button { NONE, UP, DOWN, LEFT, RIGHT, A, START };
    static Button button(const SDL_Event &e) {
        if (e.type == SDL_EVENT_KEY_DOWN) switch (e.key.scancode) {
            case SDL_SCANCODE_UP: return UP;
            case SDL_SCANCODE_DOWN: return DOWN;
            case SDL_SCANCODE_LEFT: return LEFT;
            case SDL_SCANCODE_RIGHT: return RIGHT;
            case SDL_SCANCODE_K: return e.key.repeat ? NONE : A;
            case SDL_SCANCODE_RETURN: return e.key.repeat ? NONE : START;
            default: return NONE;
        }
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) switch (e.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: return UP;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return DOWN;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return LEFT;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return RIGHT;
            case SDL_GAMEPAD_BUTTON_EAST: return A;
            case SDL_GAMEPAD_BUTTON_START: return START;
            default: return NONE;
        }
        return NONE;
    }
    void save() {
        std::vector<std::pair<std::string, int>> values;
        for (const Option &o : options)
            if (o.key) values.emplace_back(o.key, o.value);
        write(sd, values);
        done = true;
    }

    struct Option {
        const char *title, *key; // no key: "Save and exit"
        std::vector<const char *> names; // none: a switch
        int least, value;
        const char *about;
    };
    std::filesystem::path sd;
    int at = 0;
    std::vector<Option> options = {
        {"Default EmuNAND", "default_emunand_number", {"1", "2", "3", "4"}, 1, 1,
         "Select the default EmuNAND.\n\nKept, but there is only one NAND here:\nthe folder \"nand\" next to the program."},
        {"Screen brightness", "brightness_level", {"4", "3", "2", "1"}, 1, 1,
         "Select the screen brightness.\n\nOf this screen and the splash; the HOME\nMenu has its own setting."},
        {"Splash", "splash_position", {"Off", "Before", "After"}, 0, 0,
         "Show /luma/splash.bin and\n/luma/splashbottom.bin when the console\nturns on.\n\nThere are no payloads to load here:\nBefore and After do the same."},
        {"PIN lock", "pin_lock_digits", {"Off", "4", "6", "8"}, 0, 0,
         "Activate a PIN lock.\n\nKept, but it does nothing here: Windows\nalready asks who you are."},
        {"New 3DS CPU", "app_launch_new_3ds_cpu", {"Off", "Clock", "L2", "Clock+L2"}, 0, 0,
         "Select the New 3DS CPU mode.\n\nKept, but the PC always runs the\nprograms at its own speed."},
        {"Homebrew autoboot", "autoboot_mode", {"Off", "3DS", "DSi"}, 0, 0,
         "Start a homebrew program instead of the\nHOME Menu.\n\nKept, but the HOME Menu always starts\nhere."},
        {"Autoboot EmuNAND", "autoboot_emunand", {}, 0, 0,
         "Boot the EmuNAND by default.\n\nKept, but there is only one NAND here."},
        {"Enable loading external FIRMs and modules", "enable_external_firm_and_modules", {}, 0, 0,
         "Load the changed system modules of\n/luma/sysmodules.\n\nNetPass needs it."},
        {"Enable game patching", "enable_game_patching", {}, 0, 1,
         "Use what is in /luma/titles/<title ID>:\nromfs, locale.txt, code.ips and code.bin.\n\nA game with changed code is prepared\nagain the next time it is opened."},
        {"Redirect app. syscore threads to core2", "app_syscore_threads_on_core_2", {}, 0, 0,
         "For a New 3DS.\n\nKept, but the PC shares out the threads."},
        {"Show NAND or user string in System Settings", "show_system_settings_string", {}, 0, 0,
         "Show the NAND in use, or your own text,\nin System Settings.\n\nKept, but System Settings shows its\nusual version here."},
        {"Show GBA boot screen in patched AGB_FIRM", "show_gba_boot_screen", {}, 0, 0,
         "Show the GBA's own start-up in Virtual\nConsole games.\n\nKept, but it isn't shown here."},
        {"Save and exit", nullptr, {}, 0, 0, "Save the changes and go on."},
    };
};

// /luma/splash.bin (400x240) or splashbottom.bin (320x240): BGR, by columns from the bottom up
inline SDL_Texture *splash(SDL_Renderer *r, const std::filesystem::path &p, int width) {
    std::ifstream f(p, std::ios::binary);
    std::vector<uint8_t> raw(size_t(width) * 240 * 3), out(size_t(width) * 240 * 4, 255);
    if (!f.read(reinterpret_cast<char *>(raw.data()), std::streamsize(raw.size()))) return nullptr;
    for (int x = 0; x < width; x++)
        for (int y = 0; y < 240; y++) {
            const uint8_t *from = &raw[size_t(x * 240 + 239 - y) * 3];
            uint8_t *to = &out[size_t(y * width + x) * 4];
            to[0] = from[2], to[1] = from[1], to[2] = from[0];
        }
    SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, 240);
    if (t) SDL_UpdateTexture(t, nullptr, out.data(), width * 4);
    return t;
}

} // namespace luma_config
