// The PC's keyboard on the console's own software keyboard (library applet 0x401, 000400300000c802).
// What is typed goes straight into the text it is editing (see "typing straight into its text"): as
// fast as on the PC, with the cursor keys, Home/End, Delete, Backspace (with the PC's repeat) and
// Ctrl+A/C/X/V; Enter taps its right button (Aceptar). If that text can't be found (another version
// of the applet), what is typed becomes taps on its keys instead, one after another. While it is open
// the PC's keys are not the console's buttons (frontend::event_hook, prepare_runtime.py: pc_keyboard);
// a gamepad still is. The keys' places were measured on its Spanish layouts: QWERTY (letters and
// numbers on the ABC page) and the numeric keypad (friend codes).
#pragma once

#include "frontend/frontend.h"
#include "log.h"
#include "memory.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <vector>
#include <mutex>
#include <string>

namespace frontend {
extern bool (*event_hook)(const SDL_Event &);
extern void (*input_hook)(Input &);
extern std::atomic<int> touch_frames; // frames the program has shown on the touch screen
}

namespace swkbd_keys {

struct Tap {
    uint16_t x, y; // 0xFFFF: a pause, not touching
};

inline std::mutex lock;
inline std::deque<Tap> taps;
inline uint64_t tap_start = 0; // when the tap in front of the queue went down, or up (0: not yet)
inline int tap_frame = 0;     // the touch screen's frame then
inline bool tap_down = true;
inline bool numpad = false;
inline uint32_t buttons = 1; // 0: one button, 1: two, 2: three (SwkbdState +4)
inline bool mouse_used = false; // the page may have changed: ABC first
inline bool on_symbols = false; // on the first page of «Símbolos» (tapped there, nothing since)
// Each tap is held down for 3 frames of the keyboard's own and at least 50 ms, then up as long (at
// 60 fps, ~100 ms a character): 50 ms alone lost a tap now and then when the program ran slowly, and
// 2 frames lost several. Never longer than MAX_MS each way (a program that stops drawing).
constexpr int HOLD_FRAMES = 3;
constexpr uint64_t MIN_MS = 50, MAX_MS = 400;

// The same key twice in a row needs a longer gap, or the keyboard takes the two taps as one ("htps")
inline void tap(int x, int y) {
    if (!taps.empty() && taps.back().x == x && taps.back().y == y) taps.push_back({0xFFFF, 0xFFFF});
    taps.push_back({uint16_t(x), uint16_t(y)});
}

inline void confirm() {
    if (buttons == 0) tap(160, 228);
    else if (buttons == 1) tap(239, 228);
    else tap(267, 228);
}

// The keyboard sits about 8 px lower under a taller text box (the Internet Browser's URL: rows at y 90,
// 112, 134, 157, space 178, tabs 203) than under a one-line one (the Mii Editor: 82, 105, 127, 149, 169,
// 199). The keys are ~22 px tall: the y in between hits the same key on both.
inline int erase_x() { return numpad ? 291 : 297; }
inline int erase_y() { return numpad ? 83 : 86; }
// Backspace held down keeps the finger on the delete key, and the keyboard repeats it as on the
// console; it lets go with the key. (A tap for each repeat Windows sends piled up: it kept erasing
// long after the key was let go.)
inline bool erase_held = false;    // Backspace is down
inline bool erase_pending = false; // pressed, its touch not started yet (taps before it in the queue)
inline bool erase_touching = false;
inline uint64_t erase_start = 0;
inline int erase_frame = 0;

// one character on the QWERTY layout's ABC page (false: it has no key there)
inline bool qwerty(char32_t c) {
    static const char32_t *const rows[] = {U"1234567890¡", U"qwertyuiop", U"asdfghjklñ", U"zxcvbnm@,.-+"};
    static const float row_x[] = {14, 18, 22, 26}, row_y[] = {86, 108, 130, 153};
    static const std::u32string acute_from = U"áéíóú", acute_to = U"aeiou";
    bool upper = false;
    char32_t accent = 0;
    if (c >= U'A' && c <= U'Z') c += 32, upper = true;
    if (c == U'Ñ') c = U'ñ', upper = true;
    if (c >= U'À' && c <= U'Ý' && c != U'×') {
        const char32_t lower = c + 32;
        if (acute_from.find(lower) != std::u32string::npos || lower == U'ü') c = lower, upper = true;
    }
    if (size_t at = acute_from.find(c); at != std::u32string::npos) c = acute_to[at], accent = U'´';
    if (c == U'ü') c = U'u', accent = U'¨';
    if (c == U' ') {
        if (mouse_used || on_symbols) tap(43, 201), mouse_used = on_symbols = false;
        tap(162, 173);
        return true;
    }
    for (int row = 0; row < 4; row++)
        for (int i = 0; rows[row][i]; i++)
            if (rows[row][i] == c) {
                if (mouse_used || on_symbols) tap(43, 201), mouse_used = on_symbols = false; // the ABC page
                if (accent) tap(accent == U'´' ? 273 : 299, 130);
                if (upper) tap(84, 173); // shift: for one character
                tap(int(row_x[row] + 25.1f * i + 0.5f), int(row_y[row]));
                return true;
            }
    return false;
}

// the first page of «Símbolos» (tab at 198): what a URL needs (':' and '/') and the like
inline bool symbol(char32_t c) {
    static const char32_t *const rows[] = {U"    _", U":;  \\/", U"  ()[]{}*", U"<>\"   ~&#"};
    static const float row_y[] = {86, 108, 130, 153};
    for (int row = 0; row < 4; row++)
        for (int i = 0; rows[row][i]; i++)
            if (rows[row][i] == c && c != U' ') {
                if (!on_symbols || mouse_used) tap(198, 201), on_symbols = true, mouse_used = false;
                tap(int(45 + 24.0f * i + 0.5f), int(row_y[row])); // ABC again before the next letter
                return true;
            }
    return false;
}

inline bool keypad(char32_t c) {
    if (c < U'0' || c > U'9') return false;
    static const int xs[] = {86, 157, 228}, ys[] = {83, 120, 156};
    if (c == U'0') tap(157, 193);
    else tap(xs[(c - U'1') % 3], ys[(c - U'1') / 3]);
    return true;
}

inline void type(const char *utf8) {
    const auto *p = reinterpret_cast<const unsigned char *>(utf8);
    while (*p) {
        char32_t c = *p++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        for (; more && (*p & 0xC0) == 0x80; more--) c = c << 6 | (*p++ & 0x3F);
        if (!(numpad ? keypad(c) : qwerty(c) || symbol(c))) LOG("software keyboard: no key for U+%04X", unsigned(c));
    }
}

// ---- typing straight into its text (what the PC's keyboard does when the text object is found) ----
// The keyboard keeps what is being typed in an object (found by its vtable, 0x001ad5b8 in its code):
// +0x08 length, +0x0C capacity (0x3ff), +0x10 the UTF-16 text, +0x14 the cursor, +0x18 -1, +0x1C and
// +0x24 its word for suggestions (0 and 0 here: with the cursor in both it highlighted the text in
// pink, with -1 the keyboard closed), +0x28 the length again.
// Written there, the text shows at once and its own keys go on from it: typing runs at the PC's speed,
// with the cursor, Home/End, Delete and Ctrl+A/C/X/V. (Measured on its 1.x applet, 2026-12-08.)
constexpr uint32_t TEXT_VTABLE = 0x001ad5b8, TEXT_CAPACITY = 0x3ff;
inline uint32_t text_object = 0;
inline uint32_t max_length = TEXT_CAPACITY; // SwkbdState +0x20 (0: the capacity)
inline bool all_selected = false;          // Ctrl+A: what comes next replaces all of it

inline bool text_object_valid(uint32_t o) {
    if (!o || !mem::is_committed(o) || !mem::is_committed(o + 0x2C)) return false;
    const uint32_t len = mem::read32(o + 8), buf = mem::read32(o + 0x10), cur = mem::read32(o + 0x14);
    return mem::read32(o) == TEXT_VTABLE && mem::read32(o + 12) == TEXT_CAPACITY && len <= TEXT_CAPACITY &&
           cur <= len && buf >= 0x08000000 && buf < 0x10000000 && mem::is_committed(buf) &&
           mem::is_committed(buf + 2 * TEXT_CAPACITY);
}

inline uint32_t find_text_object() {
    if (text_object_valid(text_object)) return text_object;
    text_object = 0;
    for (uint32_t page = 0x08000000; page < 0x10000000 && !text_object; page += mem::PAGE) {
        if (!mem::is_committed(page)) continue;
        for (uint32_t i = 0; i + 0x2C < mem::PAGE; i += 4)
            if (mem::read32(page + i) == TEXT_VTABLE && text_object_valid(page + i)) {
                text_object = page + i;
                LOG("software keyboard: its text is at %08x: the PC types into it", text_object);
                break;
            }
    }
    return text_object;
}

struct Text {
    std::u16string chars;
    uint32_t cursor = 0;
};

inline Text read_text(uint32_t o) {
    Text t;
    const uint32_t len = mem::read32(o + 8), buf = mem::read32(o + 0x10);
    t.chars.resize(len);
    if (len) std::memcpy(t.chars.data(), mem::ptr(buf), 2 * len);
    t.cursor = std::min(mem::read32(o + 0x14), len);
    return t;
}

inline void write_text(uint32_t o, const Text &t) {
    const uint32_t buf = mem::read32(o + 0x10), n = uint32_t(t.chars.size());
    // shorter first, so it never reads past the end while the text changes
    if (n < mem::read32(o + 8)) mem::write32(o + 0x14, std::min(mem::read32(o + 0x14), n)), mem::write32(o + 8, n);
    if (n) std::memcpy(mem::ptr(buf), t.chars.data(), 2 * n);
    const uint16_t end = 0;
    std::memcpy(mem::ptr(buf + 2 * n), &end, 2);
    mem::write32(o + 0x18, 0xFFFFFFFF);
    mem::write32(o + 0x24, 0), mem::write32(o + 0x1C, 0); // as it leaves it: no pink highlight, sane suggestions
    mem::write32(o + 0x14, t.cursor);
    mem::write32(o + 0x28, n), mem::write32(o + 8, n);
}

inline std::u16string utf16(const char *utf8) {
    std::u16string out;
    const auto *p = reinterpret_cast<const unsigned char *>(utf8);
    while (*p) {
        char32_t c = *p++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        for (; more && (*p & 0xC0) == 0x80; more--) c = c << 6 | (*p++ & 0x3F);
        if (c == U'\r') continue;
        if (c == U'\n' || c == U'\t') c = U' ';
        if (c < 0x20) continue;
        if (c >= 0x10000) out.push_back(char16_t(0xD800 + ((c - 0x10000) >> 10))), out.push_back(char16_t(0xDC00 + (c & 0x3FF)));
        else out.push_back(char16_t(c));
    }
    return out;
}

inline std::string utf8(const std::u16string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        char32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size()) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        if (c < 0x80) out += char(c);
        else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
        else if (c < 0x10000) out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
        else out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 0x3F)), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
    }
    return out;
}

inline void insert(Text &t, std::u16string add) {
    if (numpad) add.erase(std::remove_if(add.begin(), add.end(), [](char16_t c) { return c < u'0' || c > u'9'; }), add.end());
    if (all_selected) t.chars.clear(), t.cursor = 0, all_selected = false;
    const uint32_t room = max_length > t.chars.size() ? max_length - uint32_t(t.chars.size()) : 0;
    if (add.size() > room) add.resize(room);
    t.chars.insert(t.cursor, add);
    t.cursor += uint32_t(add.size());
}

// a key or typed text on the text itself; false: not one of those
inline bool edit_text(const SDL_Event &e) {
    const uint32_t o = find_text_object();
    if (!o) return false;
    Text t = read_text(o);
    if (e.type == SDL_EVENT_TEXT_INPUT) {
        if (e.text.text) insert(t, utf16(e.text.text));
    } else {
        const bool ctrl = e.key.mod & SDL_KMOD_CTRL, shift = e.key.mod & SDL_KMOD_SHIFT;
        switch (e.key.scancode) {
        case SDL_SCANCODE_BACKSPACE:
            if (all_selected) t.chars.clear(), t.cursor = 0, all_selected = false;
            else if (t.cursor) t.chars.erase(--t.cursor, 1);
            break;
        case SDL_SCANCODE_DELETE:
            if (shift) { // cut
                SDL_SetClipboardText(utf8(t.chars).c_str());
                t.chars.clear(), t.cursor = 0, all_selected = false;
            } else if (all_selected) t.chars.clear(), t.cursor = 0, all_selected = false;
            else if (t.cursor < t.chars.size()) t.chars.erase(t.cursor, 1);
            break;
        case SDL_SCANCODE_LEFT: all_selected = false; if (t.cursor) t.cursor--; break;
        case SDL_SCANCODE_RIGHT: all_selected = false; if (t.cursor < t.chars.size()) t.cursor++; break;
        case SDL_SCANCODE_HOME: case SDL_SCANCODE_UP: all_selected = false, t.cursor = 0; break;
        case SDL_SCANCODE_END: case SDL_SCANCODE_DOWN: all_selected = false, t.cursor = uint32_t(t.chars.size()); break;
        case SDL_SCANCODE_INSERT:
            if (!shift) return true;
            [[fallthrough]];
        case SDL_SCANCODE_V:
            if (!ctrl && e.key.scancode == SDL_SCANCODE_V) return false;
            if (char *clip = SDL_GetClipboardText()) {
                insert(t, utf16(clip));
                SDL_free(clip);
            }
            break;
        case SDL_SCANCODE_A:
            if (!ctrl) return false;
            all_selected = true;
            return true;
        case SDL_SCANCODE_C:
        case SDL_SCANCODE_X:
            if (!ctrl) return false;
            SDL_SetClipboardText(utf8(t.chars).c_str()); // all of it: the keyboard shows no selection
            if (e.key.scancode == SDL_SCANCODE_X) t.chars.clear(), t.cursor = 0, all_selected = false;
            else return true;
            break;
        default: return false;
        }
    }
    write_text(o, t);
    return true;
}

inline bool event(const SDL_Event &e) {
    std::lock_guard lk(lock);
    switch (e.type) {
    case SDL_EVENT_TEXT_INPUT:
        if (edit_text(e)) return true;
        if (e.text.text) type(e.text.text);
        return true;
    case SDL_EVENT_KEY_DOWN:
        if ((e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER)) {
            if (!e.key.repeat) confirm();
            return true;
        }
        if (edit_text(e)) return true;
        if (e.key.scancode == SDL_SCANCODE_BACKSPACE) { // without its text object: held on its delete key
            if (!e.key.repeat) erase_held = erase_pending = true;
            return true;
        }
        return false;
    case SDL_EVENT_KEY_UP:
        if (e.key.scancode != SDL_SCANCODE_BACKSPACE) return false;
        erase_held = false;
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: mouse_used = true; return false;
    default: return false;
    }
}

// the window's input: the tap in front of the queue, when there is one
inline void input(frontend::Input &in) {
    std::lock_guard lk(lock);
    const uint64_t now = SDL_GetTicks();
    const int frame = frontend::touch_frames;
    if (erase_touching || (erase_pending && taps.empty())) { // the delete key, held
        if (!erase_touching) erase_touching = true, erase_pending = false, erase_start = now, erase_frame = frame;
        const bool long_enough = frame - erase_frame >= HOLD_FRAMES && now - erase_start >= MIN_MS;
        if (erase_held || !long_enough) {
            in.touching = true, in.touch_x = uint16_t(erase_x()), in.touch_y = uint16_t(erase_y());
            return;
        }
        erase_touching = false;
        taps.push_front({0xFFFF, 0xFFFF}), tap_start = 0; // up for a while before what comes next
    }
    if (taps.empty()) return;
    if (!tap_start) tap_start = now, tap_frame = frame, tap_down = true;
    if ((frame - tap_frame >= HOLD_FRAMES && now - tap_start >= MIN_MS) || now - tap_start >= MAX_MS) {
        if (tap_down) tap_down = false;
        else taps.pop_front(), tap_down = true;
        tap_start = taps.empty() ? 0 : now, tap_frame = frame;
    }
    if (taps.empty()) return;
    const bool down = tap_down && taps.front().x != 0xFFFF;
    in.touching = down;
    if (down) in.touch_x = taps.front().x, in.touch_y = taps.front().y;
}

// the keyboard's configuration (libctru's SwkbdState): type at +0 (2: numeric keypad), buttons at +4
inline void start(SDL_Window *window, const uint8_t *config, size_t size) {
    uint32_t type = 0;
    if (size >= 8) std::memcpy(&type, config, 4), std::memcpy(&buttons, config + 4, 4);
    numpad = type == 2;
    max_length = TEXT_CAPACITY;
    if (size >= 0x22) {
        uint16_t m;
        std::memcpy(&m, config + 0x20, 2);
        if (m && m < TEXT_CAPACITY) max_length = m;
    }
    text_object = 0, all_selected = false;
    on_symbols = mouse_used = false; // it opens on ABC
    erase_held = erase_pending = erase_touching = false;
    frontend::event_hook = event;
    frontend::input_hook = input;
    if (window) SDL_StartTextInput(window);
    LOG("software keyboard: the PC's keyboard types on it (type %u, %u buttons, up to %u characters)", type, buttons + 1, max_length);
}

} // namespace swkbd_keys
