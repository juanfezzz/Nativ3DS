#include "cheats.h"

#include "log.h"
#include "luma.h"
#include "memory.h"

#include <SDL3/SDL.h>

#include <windows.h>

#include <atomic>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace hle {
extern std::atomic<uint32_t> hid_held, hid_touch; // buttons; x | y << 16 (prepare_runtime.py: luma)
}

namespace cheats {
namespace {

struct Cheat {
    std::string name;
    std::vector<uint64_t> codes;
    uint32_t storage[2] = {};
    bool second_storage = false;
};
std::vector<Cheat> list;
uint32_t text_end = 0;
uint64_t random_state = 0;

struct Stop {}; // a wrong code or address ends this pass of the cheat

// guest memory that is there and can be written
uint8_t *at(uint32_t address, uint32_t size) {
    static uint32_t good = 1; // the last page found right
    for (uint32_t page : {address & ~0xFFFu, (address + size - 1) & ~0xFFFu}) {
        if (page == good) continue;
        MEMORY_BASIC_INFORMATION info{};
        if (!page || !VirtualQuery(mem::ptr(page), &info, sizeof info) || info.State != MEM_COMMIT || info.Protect != PAGE_READWRITE) throw Stop{};
        good = page;
    }
    return mem::ptr(address);
}
template <class T> T load(uint32_t a) {
    T v;
    std::memcpy(&v, at(a, sizeof v), sizeof v);
    return v;
}
template <class T> void store(uint32_t a, T v) {
    if (a >= mem::CODE_BASE && a < text_end) { // it was recompiled: a new instruction there changes nothing
        static bool told = false;
        if (!told) told = true, LOG("cheats: a code changes the program's own instructions (%08x): that needs a code.ips", a);
        return;
    }
    std::memcpy(at(a, sizeof v), &v, sizeof v);
}

float as_float(uint32_t v) { float f; std::memcpy(&f, &v, 4); return f; }
uint32_t as_bits(float f) { uint32_t v; std::memcpy(&v, &f, 4); return v; }

struct Pass {
    Cheat &c;
    size_t i = 0;
    uint32_t offset[2] = {}, data[2] = {};
    int o = 0, d = 0; // which of them is in use
    uint32_t compare = 0;
    bool float_data[2] = {}, float_memory = false;
    std::vector<bool> off; // one per open conditional: its lines are skipped
    size_t loop_ifs = 0;
    long loop_at = -1;
    uint32_t loops = 0;

    bool skipping() const { return !off.empty() && off.back(); }
    void condition(bool holds) { off.push_back(!holds || skipping()); }
    void clear() { data[d] = offset[o] = 0, off.clear(), loop_at = -1, loops = 0; }
    // the end of a pass of the loop; true: there is another
    bool again() {
        if (!loops || --loops == 0) return loop_at = -1, false;
        i = size_t(loop_at);
        return true;
    }

    // types 3-A: what is compared with what depends on DF00000F's mode
    void compare_type(uint32_t code, uint32_t address, uint32_t value) {
        const bool half = code >= 7;
        const uint32_t mask = half ? ~(value >> 16) & 0xFFFF : ~0u, plain = half ? value & 0xFFFF : value;
        const uint32_t stored = c.storage[c.second_storage];
        auto memory = [&] { return half ? uint32_t(load<uint16_t>(address + offset[o])) : load<uint32_t>(address + offset[o]); };
        uint32_t a = 0, b = plain;
        switch (compare) {
        case 0: a = memory(); break;
        case 1: a = memory(), b = data[d] & mask; break;
        case 2: a = data[d]; break;
        case 3: a = stored; break;
        case 4: a = data[d], b = stored & mask; break;
        }
        a &= mask;
        switch ((code - 3) % 4) {
        case 0: condition(a < b); break;
        case 1: condition(a > b); break;
        case 2: condition(a == b); break;
        case 3: condition(a != b); break;
        }
    }

    void type_d(uint32_t sub, uint32_t which, uint32_t v) {
        const bool skip = skipping();
        uint32_t *to = which == 0 ? &data[d] : which == 1 ? &data[0] : which == 2 ? &data[1] : nullptr;
        switch (sub) {
        case 0x0:
            if (v == 0) {
                if (loop_at >= 0 && off.size() <= loop_ifs) again();
                else if (!off.empty()) off.pop_back();
            } else if (v == 1 && !skip) { // out of the loop
                loops = 0, loop_at = -1;
                while (++i < c.codes.size() && c.codes[i] != 0xD100000000000000ull && c.codes[i] != 0xD200000000000000ull) {}
            }
            return;
        case 0x1:
            if (loops) off.resize(std::min(off.size(), loop_ifs)), again();
            return;
        case 0x2:
            if (v == 0) {
                if (!loops || !again()) clear();
            } else if (v == 1 && !skip) i = c.codes.size();
            return;
        case 0xD: condition(v == 0 || (hle::hid_held.load() & v) == v); return;
        case 0xE: {
            const uint32_t touch = hle::hid_touch.load(), at = which == 0 ? touch & 0xFFFF : touch >> 16;
            if (which > 1) throw Stop{};
            condition((v & 0xFFFF) <= at && (v >> 16) >= at);
            return;
        }
        case 0xF: type_df(which, v); return;
        }
        if (skip) return;
        if (sub == 0x3) {
            if (which < 2) offset[which] = v;
            return;
        }
        if (sub == 0xC) {
            offset[o] += v;
            return;
        }
        if (!to) return;
        const uint32_t address = v + offset[o];
        switch (sub) {
        case 0x4: *to += v + (which == 1 ? data[1] : which == 2 ? data[0] : 0); break;
        case 0x5: *to = v; break;
        case 0x6: store<uint32_t>(address, *to), offset[o] += 4; break;
        case 0x7: store<uint16_t>(address, uint16_t(*to)), offset[o] += 2; break;
        case 0x8: store<uint8_t>(address, uint8_t(*to)), offset[o] += 1; break;
        case 0x9: *to = load<uint32_t>(address); break;
        case 0xA: *to = load<uint16_t>(address); break;
        case 0xB: *to = load<uint8_t>(address); break;
        }
    }

    void type_df(uint32_t which, uint32_t v) {
        if (skipping()) return;
        const int n = v & 1;
        const bool from = v & 0x10000, to = v & 0x20000;
        switch (which) {
        case 0x0:
            if (from) offset[n] = offset[1 - n];
            else if (to) data[n] = offset[n];
            else o = n;
            break;
        case 0x1:
            if (from) data[n] = data[1 - n];
            else if (to) offset[n] = data[n];
            else d = n;
            break;
        case 0x2:
            if (from) data[n] = c.storage[n];
            else if (to) c.storage[n] = data[n];
            else c.second_storage = n;
            break;
        case 0xE:
            if (v & ~0x11u) throw Stop{};
            if (v & 0x10) data[d] = n ? as_bits(float(data[d])) : uint32_t(int64_t(as_float(data[d])));
            float_data[d] = n;
            break;
        case 0xF:
            if (v > 4) throw Stop{};
            compare = v;
            break;
        default: throw Stop{};
        }
    }

    void type_f(uint32_t sub, uint32_t first, uint32_t v) {
        const bool skip = skipping();
        const uint32_t address = (first & 0xFFFFFF) + offset[o];
        if (sub == 0xE) { // looks for bytes, given in the lines after this one
            const uint32_t size = first & 0xFFFF;
            if (size > v || i + (size + 7) / 8 >= c.codes.size()) throw Stop{};
            std::vector<uint8_t> wanted((size + 7) & ~7u);
            std::memcpy(wanted.data(), &c.codes[i + 1], wanted.size());
            bool found = false;
            for (uint32_t k = 0; !skip && !found && k < v - size; k++) {
                found = true;
                for (uint32_t j = 0; found && j < size; j++) found = load<uint8_t>(offset[o] + k + j) == wanted[j];
            }
            i += (size + 7) / 8;
            condition(found);
            return;
        }
        if (skip) return;
        const float f = as_float(v);
        switch (sub) {
        case 0x0: float_memory = v & 1; break;
        case 0x1: case 0x2: case 0x3: {
            uint32_t m = load<uint32_t>(address);
            if (float_memory) m = as_bits(sub == 1 ? as_float(m) + f : sub == 2 ? as_float(m) * f : as_float(m) / f);
            else if (sub == 3 && !v) throw Stop{};
            else m = sub == 1 ? m + v : sub == 2 ? m * v : m / v;
            store(address, m);
            break;
        }
        case 0x4: data[d] = float_data[0] ? as_bits(as_float(data[d]) * f) : data[d] * v; break;
        case 0x5:
            if (!float_data[0] && !v) throw Stop{};
            data[d] = float_data[0] ? as_bits(as_float(data[d]) / f) : data[d] / v;
            break;
        case 0x6: data[d] &= v; break;
        case 0x7: data[d] |= v; break;
        case 0x8: data[d] ^= v; break;
        case 0x9: data[d] = ~data[d]; break;
        case 0xA: data[d] = v < 32 ? data[d] << v : 0; break;
        case 0xB: data[d] = v < 32 ? data[d] >> v : 0; break;
        case 0xC: // copies from the second offset to the first
            for (uint32_t k = 0; k < v; k++) store<uint8_t>(offset[0] + k, load<uint8_t>(offset[1] + k));
            break;
        case 0xF: {
            const uint32_t low = first & 0xFFFFFF;
            if (v <= low) throw Stop{};
            random_state = 0x5D588B656C078965ull * random_state + 0x269EC3ull;
            data[d] = low + uint32_t(random_state >> 32) % (v - low);
            break;
        }
        default: throw Stop{};
        }
    }

    void run() {
        for (uint32_t steps = 0; i < c.codes.size() && steps < 1000000; i++, steps++) {
            const uint32_t first = uint32_t(c.codes[i] >> 32), v = uint32_t(c.codes[i]);
            if (!first && !v) return;
            const uint32_t code = first >> 28, address = first & 0x0FFFFFFF;
            const bool skip = skipping();
            switch (code) {
            case 0x0: if (!skip) store<uint32_t>(address + offset[o], v); break;
            case 0x1: if (!skip) store<uint16_t>(address + offset[o], uint16_t(v)); break;
            case 0x2: if (!skip) store<uint8_t>(address + offset[o], uint8_t(v)); break;
            case 0xB: if (!skip) offset[o] = load<uint32_t>(address + offset[o]); break;
            case 0xC:
                loop_at = long(i), loop_ifs = off.size();
                loops = (first >> 24 & 15) == 1 ? data[0] : (first >> 24 & 15) == 2 ? data[1] : v;
                break;
            case 0xD: type_d(first >> 24 & 15, first & 15, v); break;
            case 0xE: { // bytes, in the lines after this one: each word from its lowest
                for (uint32_t k = 0; !skip && k < v; k++) {
                    const size_t line = i + 1 + k / 8;
                    if (line >= c.codes.size()) throw Stop{};
                    const uint32_t word = k % 8 < 4 ? uint32_t(c.codes[line] >> 32) : uint32_t(c.codes[line]);
                    store<uint8_t>(address + offset[o] + k, uint8_t(word >> (k % 4 * 8)));
                }
                i += (size_t(v) + 7) / 8;
                break;
            }
            case 0xF:
                if (first == 0xF0F00000) return;
                type_f(first >> 24 & 15, first, v);
                break;
            default: compare_type(code, address, v);
            }
        }
    }
};

bool code_line(const std::string &s, uint64_t &code) {
    if (s.size() != 17 || s[8] != ' ') return false;
    code = 0;
    for (size_t k = 0; k < 17; k++) {
        if (k == 8) continue;
        const char ch = s[k];
        const int n = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
        if (n < 0) return false;
        code = code << 4 | uint64_t(n);
    }
    return true;
}
} // namespace

void start(uint64_t title, uint32_t end) {
    text_end = end;
    char id[24];
    std::snprintf(id, sizeof id, "%016llX.txt", (unsigned long long)title);
    std::ifstream f(luma::title_folder(title) / "cheats.txt");
    if (!f) f.open(luma::sd_root() / "cheats" / id);
    for (std::string line; f && std::getline(f, line);) {
        const size_t a = line.find_first_not_of(" \t\r\n"), b = line.find_last_not_of(" \t\r\n");
        if (a == line.npos || line[a] == '#') continue;
        line = line.substr(a, b - a + 1);
        uint64_t code;
        if (code_line(line, code)) {
            if (!list.empty()) list.back().codes.push_back(code);
        } else {
            if (list.empty() || !list.back().codes.empty()) list.emplace_back();
            list.back().name = line;
        }
    }
    if (!list.empty() && list.back().codes.empty()) list.pop_back();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    random_state = uint64_t(now.QuadPart);
    std::string names;
    for (const Cheat &c : list) names += c.name + "\n";
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    SDL_SetStringProperty(g, "luma.cheats", names.c_str());
    // HOME_CHEATS=1: all on from the start (tests); otherwise off, as on a console
    SDL_SetStringProperty(g, "luma.cheats_on", std::string(list.size(), std::getenv("HOME_CHEATS") ? '1' : '0').c_str());
    if (!list.empty()) LOG("cheats: %zu", list.size());
}

void frame() {
    if (list.empty()) return;
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    SDL_LockProperties(g);
    const std::string on = SDL_GetStringProperty(g, "luma.cheats_on", "");
    SDL_UnlockProperties(g);
    for (size_t i = 0; i < list.size() && i < on.size(); i++)
        if (on[i] == '1') {
            Pass pass{list[i]};
            try {
                pass.run();
            } catch (const Stop &) {
            }
        }
}

} // namespace cheats
