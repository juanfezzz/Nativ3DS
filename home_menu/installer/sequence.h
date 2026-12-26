#pragma once
// Plays the sounds of a console's sound archive (CSAR) as its sound library does: sequences (CSEQ) over their banks
// of waves, and single waves (CWSD). The installer plays Settings' own music and sounds with it, from the user's files.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sequence {

constexpr int RATE = 32728;

struct Wave {
    std::vector<float> pcm[2];
    int channels = 1, rate = RATE;
    bool loops = false;
    uint32_t start = 0, end = 0;
};

class Archive {
    std::vector<uint8_t> d;
    uint32_t strings = 0, info = 0, files = 0;
    std::map<uint32_t, uint32_t> tables;
    std::map<uint64_t, std::shared_ptr<Wave>> waves;

    uint8_t u8(uint32_t o) const { return o < d.size() ? d[o] : 0; }
    uint16_t u16(uint32_t o) const { return uint16_t(u8(o) | u8(o + 1) << 8); }
    uint32_t u32(uint32_t o) const { return u16(o) | uint32_t(u16(o + 2)) << 16; }
    float f32(uint32_t o) const { const uint32_t v = u32(o); float f; std::memcpy(&f, &v, 4); return f; }

    uint32_t entry(uint32_t table, uint32_t i) const {
        const auto t = tables.find(table);
        return t == tables.end() || i >= u32(t->second) ? 0 : t->second + u32(t->second + 4 + 8 * i + 4);
    }
    uint32_t file(uint32_t i) const {
        const uint32_t e = entry(0x2106, i);
        return !e || u16(e) != 0x220c ? 0 : files + 8 + u32(e + u32(e + 4) + 4);
    }
    // an optional value: its bit in the flags, the values one after another behind them
    bool option(uint32_t flags_at, int bit, uint32_t &value) const {
        const uint32_t flags = u32(flags_at);
        if (!(flags >> bit & 1)) return false;
        int before = 0;
        for (int i = 0; i < bit; ++i) before += flags >> i & 1;
        value = u32(flags_at + 4 + 4 * before);
        return true;
    }

    std::shared_ptr<Wave> wave(uint32_t id, uint32_t index) {
        const uint64_t key = uint64_t(id) << 32 | index;
        if (const auto w = waves.find(key); w != waves.end()) return w->second;
        auto &out = waves[key];
        const uint32_t archive = entry(0x2103, id & 0xFFFFFF);
        const uint32_t war = archive ? file(u32(archive)) : 0;
        if (!war || u32(war) != 0x52415743) return out; // "CWAR"
        const uint32_t list = war + u32(war + 0x18) + 8, body = war + u32(war + 0x24) + 8;
        if (index >= u32(list)) return out;
        return out = one(body + u32(list + 4 + 12 * index + 4));
    }
    std::shared_ptr<Wave> one(uint32_t at) const { // a "CWAV"
        std::shared_ptr<Wave> out;
        if (u32(at) != 0x56415743) return out; // "CWAV"
        const uint32_t in = at + u32(at + 0x18) + 8, data = at + u32(at + 0x24) + 8;
        auto w = std::make_shared<Wave>();
        const int coding = u8(in);
        w->loops = u8(in + 1);
        w->rate = int(u32(in + 4));
        w->start = u32(in + 8), w->end = u32(in + 12);
        w->channels = int(std::min(2u, u32(in + 0x14)));
        if (w->end > 1u << 24) return out;
        for (int c = 0; c < w->channels; ++c) {
            const uint32_t channel = in + 0x14 + u32(in + 0x14 + 4 + 8 * c + 4), from = data + u32(channel + 4), extra = channel + u32(channel + 12);
            auto &pcm = w->pcm[c];
            pcm.resize(w->end);
            if (coding == 0) for (uint32_t i = 0; i < w->end; ++i) pcm[i] = float(int8_t(u8(from + i))) / 128;
            if (coding == 1) for (uint32_t i = 0; i < w->end; ++i) pcm[i] = float(int16_t(u16(from + 2 * i))) / 32768;
            if (coding == 2) { // DSP ADPCM
                int y1 = int16_t(u16(extra + 0x22)), y2 = int16_t(u16(extra + 0x24));
                for (uint32_t i = 0; i < w->end; ++i) {
                    const uint32_t frame = from + i / 14 * 8;
                    const int head = u8(frame), k = int(i % 14), b = u8(frame + 1 + k / 2);
                    int n = k & 1 ? b & 15 : b >> 4;
                    if (n > 7) n -= 16;
                    const int c1 = int16_t(u16(extra + 4 * (head >> 4 & 7))), c2 = int16_t(u16(extra + 4 * (head >> 4 & 7) + 2));
                    const int y = std::clamp(((n << (head & 15)) * 2048 + 1024 + c1 * y1 + c2 * y2) >> 11, -32768, 32767);
                    y2 = y1, y1 = y, pcm[i] = float(y) / 32768;
                }
            }
            if (coding == 3) { // IMA ADPCM
                static const int8_t next[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
                int value = int16_t(u16(extra)), step_at = std::min<int>(88, u8(extra + 2));
                for (uint32_t i = 0; i < w->end; ++i) {
                    int step = 7;
                    for (int s = 0; s < step_at; ++s) step = std::min(32767, step + std::max(1, step / 10));
                    step = ima(step_at);
                    const int n = u8(from + i / 2) >> (4 * (i & 1)) & 15;
                    const int delta = (step >> 3) + (n & 4 ? step : 0) + (n & 2 ? step >> 1 : 0) + (n & 1 ? step >> 2 : 0);
                    value = std::clamp(n & 8 ? value - delta : value + delta, -32768, 32767);
                    step_at = std::clamp(step_at + next[n & 7], 0, 88);
                    pcm[i] = float(value) / 32768;
                }
            }
        }
        return out = w;
    }
    static int ima(int i) {
        static const int16_t t[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
            157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
            2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385,
            24623, 27086, 29794, 32767};
        return t[i];
    }

    // what a note sounds like
    struct Tone { std::shared_ptr<Wave> wave; int key = 60; float volume = 1, pitch = 1; int pan = 64; uint8_t env[5] = {127, 127, 127, 0, 127}; };

    void tone(uint32_t at, Tone &t) const { // the values both a bank's note and a wave sound's carry
        uint32_t v;
        if (option(at, 0, v)) t.key = int(v & 127);
        if (option(at, 1, v)) t.volume = float(v & 255) / 127;
        if (option(at, 2, v)) t.pan = int(v & 127);
        if (option(at, 3, v)) std::memcpy(&t.pitch, &v, 4);
    }

    bool region(uint32_t &at, int which) const { // a table by key, or by velocity
        const uint32_t kind = u16(at), table = at + u32(at + 4);
        if (u32(at + 4) == 0xFFFFFFFF) return false;
        if (kind == 0x6000) { at = table; return u32(table + 4) != 0xFFFFFFFF; }
        uint32_t i = 0;
        if (kind == 0x6001) {
            const uint32_t n = u32(table);
            while (i < n && which > u8(table + 4 + i)) ++i;
            if (i == n) return false;
            at = table + 4 + ((n + 3) & ~3u) + 8 * i;
        } else if (kind == 0x6002) {
            if (which < u8(table) || which > u8(table + 1)) return false;
            at = table + 4 + 8 * (which - u8(table));
        } else
            return false;
        if (u32(at + 4) == 0xFFFFFFFF) return false;
        base = table;
        return true;
    }
    mutable uint32_t base = 0;

    bool note_of(uint32_t bank_file, int program, int key, int velocity, Tone &t) {
        if (!bank_file || u32(bank_file) != 0x4B4E4243) return false; // "CBNK"
        const uint32_t body = bank_file + u32(bank_file + 0x18) + 8, list = body + u32(body + 4), instruments = body + u32(body + 12);
        if (uint32_t(program) >= u32(instruments) || u32(instruments + 4 + 8 * program + 4) == 0xFFFFFFFF || u16(instruments + 4 + 8 * program) != 0x5900) return false;
        uint32_t at = instruments + u32(instruments + 4 + 8 * program + 4);
        for (const int which : {key, velocity}) { // both references are relative to the table they are in
            base = at + u32(at + 4);
            if (!region(at, which)) return false;
            at = base + u32(at + 4);
        }
        const uint32_t index = u32(at);
        if (index >= u32(list)) return false;
        t.wave = wave(u32(list + 4 + 8 * index), u32(list + 8 + 8 * index));
        tone(at + 4, t);
        uint32_t v;
        if (option(at + 4, 9, v)) {
            const uint32_t e = at + v, env = e + u32(e + 4);
            for (int i = 0; i < 5; ++i) t.env[i] = u8(env + i);
        }
        return t.wave != nullptr;
    }

    struct Voice {
        Tone t;
        double at = 0;
        float level = -904, velocity = 1, sent = 0;
        int phase = 0, track = 0, key = 60, left = -1; // left: ticks until it is let go
        float l = -1, r = 0;
    };
    struct Track {
        bool on = false, note_wait = true;
        uint32_t at = 0, back[4] = {};
        int depth = 0, wait = 0, program = 0, vol = 127, vol2 = 127, pan = 64, init_pan = 64, bend = 0, range = 2, transpose = 0, env[5] = {-1, -1, -1, -1, -1};
        int mod_depth = 0, mod_speed = 16, mod_type = 0, mod_range = 1;
        float turn = 0;
    };

    static float attack(int a) {
        static const uint8_t t[19] = {0, 1, 5, 14, 26, 38, 51, 63, 73, 84, 92, 100, 109, 116, 123, 127, 132, 137, 143};
        return a >= 127 ? 0 : std::pow(float(a < 109 ? 255 - a : t[127 - a]) / 256, .2f);
    }
    static float fall(int v) { return v >= 127 ? 65535.f : v == 126 ? 24.f : v < 50 ? float(v * 2 + 1) / 128 / 5 : 60.f / float(126 - v) / 5; }
    static float sustain(int v) { return v ? std::max(-723.f, 400 * std::log10(float(v) / 127)) : -904.f; }

    static bool sound(Voice &v, float ms) { // its envelope, after that time
        switch (v.phase) {
        case 0:
            for (; ms > 0 && v.phase == 0; --ms) { v.level *= attack(v.t.env[0]); if (v.level > -1.f / 32) v.level = 0, v.phase = 1; }
            break;
        case 1: v.level = std::max(sustain(v.t.env[2]), v.level - fall(v.t.env[1]) * ms); break;
        default: v.level -= fall(v.t.env[4]) * ms;
        }
        return v.level > -904;
    }

    // one block of a voice, its loudness going smoothly from the last block's
    static bool mix(Voice &v, float left, float right, double speed, float *out, int n) {
        const Wave &w = *v.t.wave;
        if (v.l < 0) v.l = left, v.r = right;
        const float dl = (left - v.l) / float(n), dr = (right - v.r) / float(n);
        for (int i = 0; i < n; ++i) {
            if (v.at >= w.end) {
                if (!w.loops || w.end <= w.start) return false;
                v.at = w.start + std::fmod(v.at - w.start, double(w.end - w.start));
            }
            const uint32_t a = uint32_t(v.at), b = a + 1 < w.end ? a + 1 : w.loops ? w.start : a;
            const float f = float(v.at - a);
            for (int c = 0; c < 2; ++c) {
                const auto &p = w.pcm[w.channels == 2 ? c : 0];
                out[2 * i + c] += (p[a] * (1 - f) + p[b] * f) * (c ? v.r : v.l);
            }
            v.l += dl, v.r += dr;
            v.at += speed;
        }
        v.l = left, v.r = right;
        return true;
    }

public:
    static std::shared_ptr<Wave> single(std::vector<uint8_t> cwav) { Archive a; a.d = std::move(cwav); return a.one(0); }
    std::vector<std::string> sequences() const { // the names of its music and jingles
        std::vector<std::string> r;
        const uint32_t s = strings + 8 + u32(strings + 12);
        for (uint32_t i = 0; tables.count(0x2100) && i < u32(tables.at(0x2100)); ++i) {
            uint32_t v;
            const uint32_t e = entry(0x2100, i);
            if (!e || u16(e + 12) != 0x2203 || !option(e + 0x14, 0, v) || v >= u32(s)) continue;
            std::string n;
            for (uint32_t at = s + u32(s + 4 + 12 * v + 4); u8(at) && n.size() < 200; ++at) n += char(u8(at));
            r.push_back(n);
        }
        return r;
    }
    bool open(std::vector<uint8_t> bytes) {
        d = std::move(bytes);
        if (d.size() < 0x40 || u32(0) != 0x52415343) return false; // "CSAR"
        for (int i = 0; i < u16(0x10); ++i) {
            const uint32_t at = u32(0x18 + 12 * i);
            if (u16(0x14 + 12 * i) == 0x2000) strings = at;
            if (u16(0x14 + 12 * i) == 0x2001) info = at;
            if (u16(0x14 + 12 * i) == 0x2002) files = at;
        }
        for (int i = 0; i < 7; ++i) tables[u16(info + 8 + 8 * i)] = info + 8 + u32(info + 8 + 8 * i + 4);
        return strings && info && files;
    }

    int find(const std::string &name) const {
        const uint32_t s = strings + 8 + u32(strings + 12);
        for (uint32_t i = 0; i < u32(tables.at(0x2100)); ++i) {
            uint32_t v;
            const uint32_t e = entry(0x2100, i);
            if (!option(e + 0x14, 0, v) || v >= u32(s)) continue;
            const uint32_t at = s + u32(s + 4 + 12 * v + 4);
            if (at + name.size() < d.size() && !std::memcmp(d.data() + at, name.c_str(), name.size() + 1)) return int(i);
        }
        return -1;
    }

    // The sound in stereo, 16 bits. For music that repeats: from its beginning to where its first track jumps back a
    // second time, and *again is the sample it goes on from. heard: its tracks that are, a bit for each.
    std::vector<int16_t> play(const std::string &name, float most = 30, size_t *again = nullptr, unsigned heard = 0xFFFF) {
        const int id = find(name);
        if (id < 0) return {};
        const uint32_t e = entry(0x2100, uint32_t(id)), f = file(u32(e)), what = e + u32(e + 0x10);
        const float loud = float(u8(e + 8)) / 127;
        std::vector<float> out;
        std::vector<Voice> voices;
        constexpr int BLOCK = 32; // about a millisecond
        const float ms = 1000.f * BLOCK / RATE;
        if (u16(e + 12) == 0x2202) { // one wave
            const uint32_t body = f + u32(f + 0x18) + 8, list = body + u32(body + 4), sounds = body + u32(body + 12), index = u32(what);
            if (u32(f) != 0x44535743 || index >= u32(sounds)) return {};
            const uint32_t s = sounds + u32(sounds + 4 + 8 * index + 4), set = s + u32(s + 4), notes = s + u32(s + 20);
            const uint32_t n = notes + u32(notes + 8);
            Voice v;
            if (u32(n) >= u32(list)) return {};
            v.t.wave = wave(u32(list + 4 + 8 * u32(n)), u32(list + 8 + 8 * u32(n)));
            if (!v.t.wave) return {};
            tone(n + 4, v.t);
            uint32_t p;
            float pitch = v.t.pitch * std::exp2(float(60 - v.t.key) / 12);
            if (option(set, 1, p)) { float x; std::memcpy(&x, &p, 4); pitch *= x; }
            const float pan = float(v.t.pan) / 127, g = loud * v.t.volume;
            for (bool on = true; on && out.size() < size_t(most * RATE) * 2;) {
                out.resize(out.size() + BLOCK * 2);
                on = mix(v, g * std::sqrt(1 - pan), g * std::sqrt(pan), double(v.t.wave->rate) / RATE * pitch, &out[out.size() - BLOCK * 2], BLOCK);
            }
        } else if (u16(e + 12) == 0x2203 && u32(f) == 0x51455343) { // "CSEQ"
            const uint32_t code = f + u32(f + 0x18) + 8;
            uint32_t start = 0;
            option(what + 12, 0, start);
            const uint32_t banks = what + u32(what + 4), bank = entry(0x2101, u32(banks + 4) & 0xFFFFFF), notes = bank ? file(u32(bank)) : 0;
            Track tracks[16];
            tracks[0].on = true, tracks[0].at = code + start;
            int tempo = 120, base_time = 48, loops = 0;
            double ticks = 0;
            size_t looped = 0;
            const auto number = [&](uint32_t &q) { int v = 0; uint8_t b; do b = u8(q++), v = v << 7 | (b & 127); while (b & 128 && q < d.size()); return v; };
            const auto far = [&](uint32_t &q) { const uint32_t v = uint32_t(u8(q) << 16 | u8(q + 1) << 8 | u8(q + 2)); q += 3; return code + v; };
            const auto step = [&](int i) {
                Track &t = tracks[i];
                for (int guard = 0; t.on && !t.wait && guard < 10000; ++guard) {
                    const uint32_t from = t.at;
                    uint32_t &q = t.at;
                    const int c = u8(q++);
                    if (c < 128) {
                        const int v = u8(q++), length = number(q);
                        Voice n;
                        const int key = std::clamp(c + t.transpose, 0, 127);
                        if (note_of(notes, t.program, key, v, n.t)) {
                            n.key = key, n.track = i, n.velocity = float(v) / 127 * float(v) / 127, n.left = length ? length : -1;
                            n.t.pan += t.init_pan - 64;
                            for (int k = 0; k < 5; ++k) if (t.env[k] >= 0) n.t.env[k] = uint8_t(t.env[k]);
                            voices.push_back(std::move(n));
                        }
                        if (t.note_wait) t.wait = length;
                        continue;
                    }
                    switch (c) {
                    case 0x80: t.wait = number(q); break;
                    case 0x81: t.program = number(q); break;
                    case 0x88: { const int o = u8(q++) & 15; tracks[o] = Track(); tracks[o].at = far(q); tracks[o].on = true; break; }
                    case 0x89: {
                        const uint32_t to = far(q);
                        if (i == 0 && to < from) { if (++loops == 1) looped = out.size(); }
                        q = to;
                        break;
                    }
                    case 0x8a: { const uint32_t to = far(q); if (t.depth < 4) t.back[t.depth++] = q; q = to; break; }
                    case 0xb0: base_time = std::max<int>(1, u8(q++)); break;
                    case 0xb1: t.env[3] = u8(q++); break;
                    case 0xc0: t.pan = u8(q++); break;
                    case 0xc1: t.vol = u8(q++); break;
                    case 0xc3: t.transpose = int8_t(u8(q++)); break;
                    case 0xc4: t.bend = int8_t(u8(q++)); break;
                    case 0xc5: t.range = u8(q++); break;
                    case 0xc7: t.note_wait = u8(q++) & 1; break;
                    case 0xca: t.mod_depth = u8(q++); break;
                    case 0xcb: t.mod_speed = u8(q++); break;
                    case 0xcc: t.mod_type = u8(q++); break;
                    case 0xcd: t.mod_range = u8(q++); break;
                    case 0xd0: t.env[0] = u8(q++); break;
                    case 0xd1: t.env[1] = u8(q++); break;
                    case 0xd2: t.env[2] = u8(q++); break;
                    case 0xd3: t.env[4] = u8(q++); break;
                    case 0xd5: t.vol2 = u8(q++); break;
                    case 0xdc: t.init_pan = u8(q++); break;
                    case 0xe1: tempo = u8(q) << 8 | u8(q + 1), q += 2; break;
                    case 0xe0: case 0xe3: case 0xfe: q += 2; break;
                    case 0xa2: break; // "if": taken as so
                    case 0xf0: { const int more = u8(q++); q += more >= 0xe0 ? 2 : more >= 0xa0 ? 1 : 3; break; } // variables: nothing here sets them
                    case 0xfb: for (int &x : t.env) x = -1; break;
                    case 0xfc: break;
                    case 0xfd: if (t.depth) { q = t.back[--t.depth]; break; } [[fallthrough]];
                    case 0xff: t.on = false; break;
                    default: if (c >= 0xb0 && c < 0xe0) ++q; else t.on = false;
                    }
                }
            };
            step(0);
            for (int i = 1; i < 16; ++i) step(i);
            const size_t limit = size_t(most * RATE) * 2;
            while (out.size() < limit && loops < 2) {
                bool on = !voices.empty();
                for (const Track &t : tracks) on = on || t.on;
                if (!on) break;
                for (ticks += double(tempo) * base_time / 60 * BLOCK / RATE * 1.0024 /* measured */; ticks >= 1; --ticks) {
                    for (Voice &v : voices) if (v.left > 0 && !--v.left) v.phase = 2;
                    for (int i = 0; i < 16; ++i) if (tracks[i].on) { if (tracks[i].wait) --tracks[i].wait; if (!tracks[i].wait) step(i); }
                }
                const size_t at = out.size();
                out.resize(at + BLOCK * 2);
                for (Track &t : tracks) t.turn += float(t.mod_speed) * .390625f * ms / 1000;
                std::erase_if(voices, [&](Voice &v) {
                    if (!sound(v, ms)) return true;
                    const Track &t = tracks[v.track];
                    const float track = float(t.vol) / 127 * float(t.vol2) / 127;
                    if (!(heard >> v.track & 1)) return false;
                    const float g = loud * track * track * v.velocity * v.t.volume * std::pow(10.f, v.level / 200);
                    const float pan = std::clamp(float(v.t.pan + t.pan - 64), 0.f, 127.f) / 127;
                    float key = float(v.key - v.t.key) + float(t.bend) / 128 * float(t.range);
                    if (t.mod_type == 0) key += std::sin(t.turn * 6.2831853f) * float(t.mod_depth) / 128 * float(t.mod_range);
                    return !mix(v, g * std::sqrt(1 - pan), g * std::sqrt(pan), double(v.t.wave->rate) / RATE * v.t.pitch * std::exp2(key / 12), &out[at], BLOCK);
                });
            }
            if (again) *again = loops >= 2 ? looped / 2 : 0;
        }
        std::vector<int16_t> pcm(out.size());
        for (size_t i = 0; i < out.size(); ++i) pcm[i] = int16_t(std::clamp(out[i] * 32767, -32768.f, 32767.f));
        return pcm;
    }
};

// The filter Settings plays its music through during the console's first setup (one instrument only, FIRST_SETUP), as
// it was measured there: the middle of the scale stands out.
constexpr unsigned FIRST_SETUP = 1 << 3;
inline void first_setup_filter(std::vector<int16_t> &pcm) {
    constexpr float PEAK = 3.3f, Q = 1.6f, W = 2 * 3.14159265f * 850 / RATE;
    const float alpha = std::sin(W) / (2 * Q), a0 = 1 + alpha, b0 = PEAK * alpha / a0, a1 = -2 * std::cos(W) / a0, a2 = (1 - alpha) / a0;
    for (size_t c = 0; c < 2; ++c) {
        float x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (size_t i = c; i < pcm.size(); i += 2) {
            const float x = pcm[i], y = b0 * (x - x2) - a1 * y1 - a2 * y2;
            x2 = x1, x1 = x, y2 = y1, y1 = y;
            pcm[i] = int16_t(std::clamp(y, -32768.f, 32767.f));
        }
    }
    for (size_t i = 0; i + 1 < pcm.size(); i += 2) { // and neither side is ever silent
        const float l = pcm[i], r = pcm[i + 1];
        pcm[i] = int16_t(std::clamp(l + .36f * r, -32768.f, 32767.f)), pcm[i + 1] = int16_t(std::clamp(r + .36f * l, -32768.f, 32767.f));
    }
}

} // namespace sequence
