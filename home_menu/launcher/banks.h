#pragma once
// The music of games that keep it in a form of their own: Super Smash Bros. (NUS3), Minecraft (FMOD's FSB5), Luigi's Mansion:
// Dark Moon (Wwise), and the sound archives of the Nintendo DS (SDAT). All of it is read from the game's file, nothing runs.
#include "../installer/sequence.h"

#include <array>
#include <cstdint>
#include <fstream>
#include <functional>

namespace banks {
using Bytes = std::vector<uint8_t>;
struct Sound { std::vector<int16_t> all; int rate = 32000; size_t again = 0; }; // stereo; again: where it goes on from, in samples

inline uint32_t u32(const Bytes &d, size_t o) { uint32_t v = 0; if (o + 4 <= d.size()) std::memcpy(&v, &d[o], 4); return v; }
inline uint16_t u16(const Bytes &d, size_t o) { return o + 2 <= d.size() ? uint16_t(d[o] | d[o + 1] << 8) : uint16_t(0); }
inline uint32_t b32(const Bytes &d, size_t o) { return __builtin_bswap32(u32(d, o)); }
inline int16_t b16(const Bytes &d, size_t o) { return int16_t(__builtin_bswap16(u16(d, o))); }

// the GameCube's ADPCM: 14 samples in 8 bytes. where: of a byte of this channel
template <class Where> void adpcm(const Bytes &d, const std::array<int16_t, 16> &co, size_t samples, int16_t *out, Where where) {
    int y1 = 0, y2 = 0, head = 0;
    for (size_t i = 0; i < samples; i++) {
        const size_t frame = i / 14 * 8, k = i % 14;
        const auto byte = [&](size_t n) { const size_t at = where(n); return at < d.size() ? int(d[at]) : 0; };
        if (!k) head = byte(frame);
        int n = byte(frame + 1 + k / 2);
        n = k & 1 ? n & 15 : n >> 4;
        if (n > 7) n -= 16;
        const size_t c = size_t(head >> 4 & 7) * 2;
        const int y = std::clamp((n * (1 << (head & 15)) * 2048 + 1024 + co[c] * y1 + co[c + 1] * y2) >> 11, -32768, 32767);
        y2 = y1, y1 = y, out[i * 2] = int16_t(y);
    }
}
constexpr size_t MOST = 260; // seconds

inline bool nus3(const Bytes &d, Sound &s) { // the "IDSP" in it
    static const uint8_t mark[] = {'I', 'D', 'S', 'P', 0, 0, 0, 0};
    const auto at = std::search(d.begin(), d.end(), mark, mark + 8);
    if (at == d.end()) return false;
    const size_t o = size_t(at - d.begin());
    const uint32_t channels = b32(d, o + 8), rate = b32(d, o + 12), step = b32(d, o + 0x1C), info = b32(d, o + 0x20), each = b32(d, o + 0x24), data = b32(d, o + 0x28), size = b32(d, o + 0x2C);
    if (!channels || channels > 8 || rate < 4000 || rate > 96000 || each < 0x2E) return false;
    const size_t n = std::min<size_t>(b32(d, o + 16), rate * MOST);
    s.rate = int(rate), s.all.assign(n * 2, 0);
    if (const uint32_t from = b32(d, o + 20), to = b32(d, o + 24); to > from && from < n) s.again = from, s.all.resize(std::min<size_t>(n, to) * 2);
    const size_t length = s.all.size() / 2;
    for (size_t c = 0; c < 2; c++) {
        const size_t k = std::min<size_t>(c, channels - 1), h = o + info + k * each;
        std::array<int16_t, 16> co;
        for (size_t i = 0; i < 16; i++) co[i] = b16(d, h + 0x1C + 2 * i);
        adpcm(d, co, length, &s.all[c], [&](size_t i) { return o + data + (step ? i / step * step * channels + k * step + i % step : k * size + i); });
    }
    return length > 0;
}

inline bool fsb5(const Bytes &d, Sound &s) {
    if (u32(d, 0) != 0x35425346 || u32(d, 8) < 1 || u32(d, 0x18) != 6) return false; // "FSB5", GameCube ADPCM
    const size_t data = 0x3C + u32(d, 12) + u32(d, 16);
    uint64_t mode;
    std::memcpy(&mode, &d[0x3C], 8);
    static const int rates[] = {4000, 8000, 11000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
    const size_t channels = (mode >> 5 & 1) + 1, first = size_t(mode >> 7 & 0x7FFFFFF) * 32;
    s.rate = rates[std::min<size_t>(mode >> 1 & 15, 10)];
    std::array<int16_t, 16> co[2]{};
    bool more = mode & 1;
    for (size_t at = 0x44; more && at + 4 < data;) {
        const uint32_t h = u32(d, at), size = h >> 1 & 0xFFFFFF, kind = h >> 25 & 127;
        more = h & 1;
        if (kind == 2) s.rate = int(u32(d, at + 4));
        if (kind == 3) s.again = u32(d, at + 4);
        if (kind == 7) for (size_t c = 0; c < channels; c++) for (size_t i = 0; i < 16; i++) co[c][i] = b16(d, at + 4 + c * 0x2E + 2 * i);
        at += 4 + size;
    }
    const size_t n = std::min<size_t>(size_t(mode >> 34), size_t(s.rate) * MOST);
    s.all.assign(n * 2, 0);
    for (size_t c = 0; c < 2; c++) {
        const size_t k = std::min(c, channels - 1);
        adpcm(d, co[k], n, &s.all[c], [&](size_t i) { return data + first + i / 2 * 2 * channels + k * 2 + i % 2; });
    }
    return n > 0;
}

inline bool wwise(const Bytes &d, Sound &s) { // a "RIFF" with the console's ADPCM
    if (u32(d, 0) != 0x46464952) return false;
    size_t form = 0, data = 0, bytes = 0;
    uint32_t from = 0, to = 0;
    for (size_t at = 12; at + 8 <= d.size(); at += 8 + size_t(u32(d, at + 4)) + (u32(d, at + 4) & 1)) {
        if (u32(d, at) == 0x20746D66) form = at + 8;
        if (u32(d, at) == 0x61746164) data = at + 8, bytes = u32(d, at + 4);
        if (u32(d, at) == 0x6C706D73 && u32(d, at + 8 + 28)) from = u32(d, at + 8 + 36 + 8), to = u32(d, at + 8 + 36 + 12) + 1;
    }
    if (!form || !data || u16(d, form) != 2) return false;
    const size_t channels = u16(d, form + 2), extra = form + 28;
    s.rate = int(u32(d, form + 4));
    if (!channels || channels > 2 || s.rate < 4000 || s.rate > 96000) return false;
    size_t n = std::min<size_t>(u32(d, form + 24), bytes / channels / 8 * 14);
    n = std::min(n, size_t(s.rate) * MOST);
    if (to > from && to <= n) s.again = from, n = to;
    s.all.assign(n * 2, 0);
    for (size_t c = 0; c < 2; c++) {
        const size_t k = std::min(c, channels - 1);
        std::array<int16_t, 16> co;
        for (size_t i = 0; i < 16; i++) co[i] = int16_t(u16(d, extra + k * 0x2E + 2 * i));
        adpcm(d, co, n, &s.all[c], [&](size_t i) { return data + i / 8 * 8 * channels + k * 8 + i % 8; });
    }
    return n > 0;
}

// ---- the DS: sequences over banks of small waves, played as its sound library does, and streams ----

class Ds {
    Bytes d;
    uint32_t info = 0, fat = 0, names = 0;
    using Wave = sequence::Wave;
    std::map<uint64_t, std::shared_ptr<Wave>> waves_;

    uint8_t u8(size_t o) const { return o < d.size() ? d[o] : uint8_t(0); }
    uint32_t record(int kind, uint32_t i) const { const uint32_t t = info + u32(d, info + 8 + 4 * size_t(kind)); return i < u32(d, t) && u32(d, t + 4 + 4 * i) ? info + u32(d, t + 4 + 4 * i) : 0; }
    uint32_t file(uint32_t i) const { return i < u32(d, fat + 8) ? u32(d, fat + 12 + 16 * i) : 0; }
    std::string name(int kind, uint32_t i) const {
        std::string s;
        if (names) if (const uint32_t t = names + u32(d, names + 8 + 4 * size_t(kind)); i < u32(d, t) && u32(d, t + 4 + 4 * i))
            for (size_t at = names + u32(d, t + 4 + 4 * i); u8(at) && s.size() < 100; at++) s += char(u8(at));
        return s;
    }
    static int step_of(int i) {
        static const int16_t t[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
            494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500,
            20350, 22385, 24623, 27086, 29794, 32767};
        return t[std::clamp(i, 0, 88)];
    }
    void ima(size_t at, size_t samples, std::vector<float> &out) const { // its first four bytes are where it begins from
        static const int next[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
        int v = int16_t(u16(d, at)), k = u8(at + 2) & 127;
        for (size_t i = 0; i < samples; i++) {
            const int n = u8(at + 4 + i / 2) >> (4 * (i & 1)) & 15, step = step_of(k);
            const int by = (step >> 3) + (n & 1 ? step >> 2 : 0) + (n & 2 ? step >> 1 : 0) + (n & 4 ? step : 0);
            v = std::clamp(n & 8 ? v - by : v + by, -32767, 32767), k = std::clamp(k + next[n & 7], 0, 88);
            out.push_back(float(v) / 32768);
        }
    }
    std::shared_ptr<Wave> wave(uint32_t archive, uint32_t i) {
        auto &out = waves_[uint64_t(archive) << 32 | i];
        if (out) return out;
        const uint32_t r = record(3, archive), f = r ? file(u16(d, r)) : 0;
        if (!f || u32(d, f) != 0x52415753 || i >= u32(d, f + 0x38)) return nullptr; // "SWAR"
        const size_t at = f + u32(d, f + 0x3C + 4 * i);
        auto w = std::make_shared<Wave>();
        const int kind = u8(at);
        w->loops = u8(at + 1), w->rate = std::max<int>(1000, u16(d, at + 2));
        const size_t start = u16(d, at + 6), length = std::min<size_t>(start + u32(d, at + 8), 1 << 20) * 4;
        const size_t per = kind == 0 ? 4 : kind == 1 ? 2 : 8;
        if (kind == 2) ima(at + 12, length > 4 ? (length - 4) * 2 : 0, w->pcm[0]);
        else for (size_t n = 0; n < length / (kind == 1 ? 2 : 1); n++) w->pcm[0].push_back(kind ? float(int16_t(u16(d, at + 12 + 2 * n))) / 32768 : float(int8_t(u8(at + 12 + n))) / 128);
        w->start = uint32_t(start * per - (kind == 2 && start ? 8 : 0)), w->end = uint32_t(w->pcm[0].size());
        return w->end ? out = w : nullptr;
    }
    std::shared_ptr<Wave> made(bool noise, int duty) { // the ones the chip makes by itself, as at C4
        auto &out = waves_[1ull << 60 | uint64_t(noise) << 8 | uint64_t(duty)];
        if (out) return out;
        out = std::make_shared<Wave>();
        out->loops = true, out->rate = 2093 * (noise ? 1 : 8);
        if (noise) for (int i = 0, x = 0x7FFF; i < 32767; i++) { const bool c = x & 1; x >>= 1; if (c) x ^= 0x6000; out->pcm[0].push_back(c ? -1.f : 1.f); }
        else for (int i = 0; i < 64; i++) out->pcm[0].push_back(i / 8 >= 7 - (duty & 7) && (duty & 7) != 7 ? 1.f : -1.f);
        if (!noise) out->rate = int(2093.0 * 8); // eight steps of eight
        out->end = uint32_t(out->pcm[0].size());
        return out;
    }

    struct Voice { std::shared_ptr<Wave> w; double at = 0; float level = -723, velocity = 0, l = -1, r = 0; int phase = 0, track = 0, key = 60, root = 60, left = -1, pan = 0, a = 127, dec = 127, sus = 127, rel = 127; double slide = 0, slide_for = 0, slid = 0; };
    struct Track {
        bool on = false, wait_notes = true, tie = false, porta = false;
        size_t at = 0, back[3] = {}, loop_at[3] = {};
        int depth = 0, loops = 0, turns[3] = {}, wait = 0, program = 0, vol = 127, expr = 127, pan = 64, bend = 0, range = 2, transpose = 0, env[4] = {-1, -1, -1, -1};
        int mod = 0, mod_speed = 16, mod_type = 0, mod_range = 1, porta_key = 60, porta_time = 0;
        float turn = 0;
    };
    bool note(const uint32_t *archives, uint32_t bank, Voice &v, int program) {
        if (!bank || uint32_t(program) >= u32(d, bank + 0x38)) return false;
        const uint32_t e = u32(d, bank + 0x3C + 4 * size_t(program));
        int kind = int(e & 255);
        size_t at = bank + (e >> 8 & 0xFFFF);
        if (!kind) return false;
        if (kind == 16) {
            if (v.key < u8(at) || v.key > u8(at + 1)) return false;
            at += 2 + 12 * size_t(v.key - u8(at)), kind = u16(d, at), at += 2;
        } else if (kind == 17) {
            size_t i = 0;
            while (i < 8 && u8(at + i) && v.key > u8(at + i)) i++;
            if (i == 8 || !u8(at + i)) return false;
            at += 8 + 12 * i, kind = u16(d, at), at += 2;
        }
        if (kind == 1) { if (const int n = u16(d, at + 2); n < 4) v.w = wave(archives[n], u16(d, at)); }
        else if (kind == 2 || kind == 3) v.w = made(kind == 3, u16(d, at) & 7);
        v.root = u8(at + 4), v.a = u8(at + 5), v.dec = u8(at + 6), v.sus = u8(at + 7), v.rel = u8(at + 8), v.pan = u8(at + 9) - 64;
        if (kind == 2 || kind == 3) v.root = 60;
        return v.w != nullptr;
    }
    static float rise(int a) {
        static const uint8_t t[19] = {0, 1, 5, 14, 26, 38, 51, 63, 73, 84, 92, 100, 109, 116, 123, 127, 132, 137, 143};
        return a >= 127 ? 0 : float(a < 109 ? 255 - a : t[127 - a]) / 256;
    }
    static float fall(int v) { return float(v >= 127 ? 65535 : v == 126 ? 0x3C00 : v < 50 ? v * 2 + 1 : 0x1E00 / (126 - v)) / 128; } // tenths of a decibel each time

public:
    struct Song { std::string name; int index; bool stream; };
    bool open(Bytes b) {
        d = std::move(b);
        if (d.size() < 0x40 || u32(d, 0) != 0x54414453) return false; // "SDAT"
        names = u32(d, 0x14) ? u32(d, 0x10) : 0, info = u32(d, 0x18), fat = u32(d, 0x20);
        return info && fat && u32(d, info) == 0x4F464E49;
    }
    std::vector<Song> songs() const {
        std::vector<Song> r;
        for (const int kind : {0, 7}) {
            const uint32_t n = u32(d, info + u32(d, info + 8 + 4 * size_t(kind)));
            for (uint32_t i = 0; i < std::min(n, 4096u); i++) if (record(kind, i)) {
                std::string s = name(kind, i);
                char other[16];
                std::snprintf(other, sizeof other, kind ? "STRM_%03u" : "SEQ_%03u", i);
                r.push_back({s.empty() ? other : s, int(i), kind == 7});
            }
        }
        return r;
    }
    bool named() const { return names != 0; }

    bool play(const Song &song, float most, Sound &o) {
        if (song.stream) return stream(uint32_t(song.index), o);
        constexpr int RATE = 32768, BLOCK = 171; // the library works 192 times a second
        const uint32_t r = record(0, uint32_t(song.index)), f = r ? file(u16(d, r)) : 0, b = r ? record(2, u16(d, r + 4)) : 0, bank = b ? file(u16(d, b)) : 0;
        if (!f || u32(d, f) != 0x51455353) return false; // "SSEQ"
        uint32_t archives[4]{};
        for (size_t i = 0; b && i < 4; i++) archives[i] = u16(d, b + 4 + 2 * i);
        const float whole = float(u8(r + 6)) / 127;
        const size_t code = f + u32(d, f + 0x18);
        Track tracks[16];
        tracks[0].on = true, tracks[0].at = code;
        int tempo = 120, count = 0, loops = 0, main = 127;
        int16_t vars[32];
        std::fill(vars, vars + 32, int16_t(-1));
        size_t looped = 0;
        std::vector<Voice> voices;
        std::vector<float> out;
        uint32_t dice = 12345;
        const auto step = [&](int i) {
            Track &t = tracks[i];
            bool so = true;
            for (int guard = 0; t.on && !t.wait && guard < 5000; guard++) {
                size_t &q = t.at;
                const size_t from = q;
                int c = u8(q++);
                bool run = true;
                if (c == 0xA2) run = so, c = u8(q++);
                int given = 0;
                bool has = false;
                if (c == 0xA0 || c == 0xA1) { // a value at random, or of a variable
                    const bool any = c == 0xA0;
                    c = u8(q++);
                    int key = 0;
                    if (c < 0x80 || (c >= 0xB0 && c <= 0xBD)) key = u8(q++);
                    if (any) { const int lo = int16_t(u16(d, q)), hi = int16_t(u16(d, q + 2)); q += 4, dice = dice * 1664525 + 1013904223, given = lo + int((dice >> 16) * uint32_t(std::max(0, hi - lo + 1)) >> 16); }
                    else given = vars[u8(q++) & 31];
                    has = true;
                    if (c < 0x80) { given |= key << 16; }
                    else if (c <= 0xBD && c >= 0xB0) given = (given & 0xFFFF) | key << 16;
                }
                const auto number = [&] { if (has) return given; int v = 0; uint8_t x; do x = u8(q++), v = v << 7 | (x & 127); while (x & 128 && q < d.size()); return v; };
                const auto byte = [&] { return has ? given : int(u8(q++)); };
                const auto pair = [&] { if (has) return given; const int v = int16_t(u16(d, q)); q += 2; return v; };
                const auto where = [&] { const size_t v = u8(q) | size_t(u8(q + 1)) << 8 | size_t(u8(q + 2)) << 16; q += 3; return code + v; };
                if (c < 0x80) {
                    const int velocity = has ? given >> 16 : u8(q++);
                    const bool was = has;
                    const int length = was ? given & 0xFFFF : number();
                    if (!run) continue;
                    Voice v;
                    v.key = std::clamp(c + t.transpose, 0, 127), v.track = i, v.left = length ? length : -1;
                    Voice *held = nullptr;
                    if (t.tie) for (Voice &x : voices) if (x.track == i && x.phase < 2) held = &x;
                    if (held) held->key = v.key, held->left = v.left, held->velocity = float(velocity) / 127 * float(velocity) / 127;
                    else if (note(archives, bank, v, t.program)) {
                        v.velocity = float(velocity) / 127 * float(velocity) / 127;
                        if (t.env[0] >= 0) v.a = t.env[0];
                        if (t.env[1] >= 0) v.dec = t.env[1];
                        if (t.env[2] >= 0) v.sus = t.env[2];
                        if (t.env[3] >= 0) v.rel = t.env[3];
                        if (t.tie) v.left = -1;
                        if (t.porta) v.slide = t.porta_key - v.key, v.slide_for = t.porta_time ? std::max(1.0, t.porta_time * t.porta_time * std::fabs(v.slide) / 32) : std::max(1, length);
                        voices.push_back(std::move(v));
                    }
                    t.porta_key = std::clamp(c + t.transpose, 0, 127);
                    if (t.wait_notes) t.wait = length;
                    continue;
                }
                if (c >= 0xB0 && c <= 0xBD) {
                    const int k = (has ? given >> 16 : u8(q++)) & 31, v = has ? int16_t(given) : int16_t(u16(d, q));
                    if (!has) q += 2;
                    if (!run) continue;
                    int16_t &x = vars[k];
                    switch (c) {
                    case 0xB0: x = int16_t(v); break;
                    case 0xB1: x = int16_t(x + v); break;
                    case 0xB2: x = int16_t(x - v); break;
                    case 0xB3: x = int16_t(x * v); break;
                    case 0xB4: if (v) x = int16_t(x / v); break;
                    case 0xB5: x = int16_t(v >= 0 ? x << (v & 15) : x >> (-v & 15)); break;
                    case 0xB6: x = int16_t(v ? rand() % std::abs(v) * (v < 0 ? -1 : 1) : 0); break;
                    case 0xB8: so = x == v; break;
                    case 0xB9: so = x >= v; break;
                    case 0xBA: so = x > v; break;
                    case 0xBB: so = x <= v; break;
                    case 0xBC: so = x < v; break;
                    case 0xBD: so = x != v; break;
                    default: break;
                    }
                    continue;
                }
                int v = 0;
                size_t to = 0;
                if (c == 0x80 || c == 0x81) v = number();
                else if (c == 0x93) v = u8(q++) & 15, to = where();
                else if (c == 0x94 || c == 0x95) to = where();
                else if (c >= 0xC0 && c <= 0xDF) v = byte();
                else if (c == 0xE0 || c == 0xE1 || c == 0xE3) v = pair();
                else if (c == 0xFE) q += 2;
                if (!run) continue;
                switch (c) {
                case 0x80: t.wait = v; break;
                case 0x81: t.program = v & 0x7FFF; break;
                case 0x93: tracks[v] = Track(), tracks[v].at = to, tracks[v].on = v != i; break;
                case 0x94: if (to <= from && ++t.turns[2] && [&] { for (int k = 0; k < i; k++) if (tracks[k].on) return false; return true; }()) { if (++loops == 1) looped = out.size(); } q = to; break;
                case 0x95: if (t.depth < 3) t.back[t.depth++] = q, q = to; break;
                case 0xC0: t.pan = v & 127; break;
                case 0xC1: t.vol = v & 127; break;
                case 0xC2: main = v & 127; break;
                case 0xC3: t.transpose = int8_t(v); break;
                case 0xC4: t.bend = int8_t(v); break;
                case 0xC5: t.range = v & 255; break;
                case 0xC7: t.wait_notes = v & 1; break;
                case 0xC8: t.tie = v & 1; for (Voice &x : voices) if (x.track == i) x.phase = 2; break;
                case 0xC9: t.porta_key = std::clamp((v & 127) + t.transpose, 0, 127), t.porta = true; break;
                case 0xCA: t.mod = v & 127; break;
                case 0xCB: t.mod_speed = v & 127; break;
                case 0xCC: t.mod_type = v; break;
                case 0xCD: t.mod_range = v & 127; break;
                case 0xCE: t.porta = v & 1; break;
                case 0xCF: t.porta_time = v & 255; break;
                case 0xD0: case 0xD1: case 0xD2: case 0xD3: t.env[c - 0xD0] = v & 127; break;
                case 0xD4: if (t.loops < 2) t.loop_at[t.loops] = q, t.turns[t.loops++] = v & 255; break;
                case 0xD5: t.expr = v & 127; break;
                case 0xE1: tempo = std::clamp(v, 1, 1023); break;
                case 0xFC:
                    if (t.loops) {
                        if (const int k = t.loops - 1; t.turns[k] == 0) { if (++loops == 1) looped = out.size(); q = t.loop_at[k]; }
                        else if (--t.turns[k]) q = t.loop_at[k];
                        else t.loops--;
                    }
                    break;
                case 0xFD: if (t.depth) { q = t.back[--t.depth]; break; } [[fallthrough]];
                case 0xFF: t.on = false; break;
                default: break;
                }
            }
        };
        for (int i = 0; i < 16; i++) step(i);
        const size_t limit = size_t(most * RATE) * 2;
        float held[BLOCK * 2];
        while (out.size() < limit && loops < 2) {
            bool on = !voices.empty();
            for (const Track &t : tracks) on = on || t.on;
            if (!on) break;
            for (count += tempo; count >= 240; count -= 240) {
                for (Voice &v : voices) if (v.left > 0 && !--v.left) v.phase = 2;
                for (int i = 0; i < 16; i++) if (tracks[i].on) { if (tracks[i].wait) tracks[i].wait--; if (!tracks[i].wait) step(i); }
            }
            std::fill(held, held + BLOCK * 2, 0.f);
            for (Track &t : tracks) t.turn += float(t.mod_speed) * 64 / 32768;
            std::erase_if(voices, [&](Voice &v) {
                if (v.phase == 0) { v.level *= rise(v.a); if (v.level > -1.f / 128 * 4) v.level = 0, v.phase = 1; }
                else if (v.phase == 1) { const float s = v.sus ? std::max(-723.f, 400 * std::log10(float(v.sus) / 127)) : -723.f; v.level = std::max(s, v.level - fall(v.dec)); }
                else v.level -= fall(v.rel);
                if (v.level <= -723 && v.phase) return true;
                const Track &t = tracks[v.track];
                const float mine = float(t.vol) / 127 * float(t.expr) / 127 * float(main) / 127, wobble = std::sin(t.turn * 6.2831853f) * float(t.mod) / 128 * float(t.mod_range);
                float g = whole * whole * mine * mine * v.velocity * std::pow(10.f, v.level / 200) * 0.5f;
                if (t.mod_type == 1) g *= std::pow(10.f, wobble * 6 / 20);
                const float pan = std::clamp(float(v.pan + t.pan) + (t.mod_type == 2 ? wobble * 64 : 0), 0.f, 127.f) / 127, l = g * (1 - pan) * 1.4f, r_ = g * pan * 1.4f;
                double key = v.key - v.root + double(t.bend) / 128 * t.range + (t.mod_type == 0 ? double(wobble) : 0);
                if (v.slide_for > 0 && v.slid < v.slide_for) key += v.slide * (1 - v.slid / v.slide_for), v.slid++;
                const Wave &w = *v.w;
                const double speed = double(w.rate) / RATE * std::exp2(key / 12);
                if (v.l < 0) v.l = v.phase ? l : 0, v.r = v.phase ? r_ : 0;
                for (int i = 0; i < BLOCK; i++) {
                    if (v.at >= w.end) { if (!w.loops || w.end <= w.start) return true; v.at = w.start + std::fmod(v.at - w.start, double(w.end - w.start)); }
                    const uint32_t a = uint32_t(v.at), n = a + 1 < w.end ? a + 1 : w.loops ? w.start : a;
                    const float k = float(v.at - a), x = w.pcm[0][a] * (1 - k) + w.pcm[0][n] * k, e = float(i) / BLOCK;
                    held[2 * i] += x * (v.l + (l - v.l) * e), held[2 * i + 1] += x * (v.r + (r_ - v.r) * e);
                    v.at += speed;
                }
                v.l = l, v.r = r_;
                return false;
            });
            out.insert(out.end(), held, held + BLOCK * 2);
        }
        o.rate = RATE, o.again = loops >= 2 ? looped / 2 : 0;
        o.all.resize(out.size());
        for (size_t i = 0; i < out.size(); i++) o.all[i] = int16_t(std::clamp(out[i] * 32767, -32768.f, 32767.f));
        return !o.all.empty();
    }

private:
    bool stream(uint32_t i, Sound &o) const {
        const uint32_t r = record(7, i), f = r ? file(u16(d, r)) : 0;
        if (!f || u32(d, f) != 0x4D525453) return false; // "STRM"
        const size_t h = f + 0x18, channels = u8(h + 2), data = f + u32(d, h + 0x10);
        const int kind = u8(h);
        const uint32_t rate = u16(d, h + 4), blocks = u32(d, h + 0x14), size = u32(d, h + 0x18), each = u32(d, h + 0x1C), last = u32(d, h + 0x20), few = u32(d, h + 0x24);
        if (!channels || channels > 8 || rate < 4000 || !blocks || blocks > 1 << 20) return false;
        o.rate = int(rate), o.again = u8(h + 1) ? u32(d, h + 8) : 0;
        std::vector<float> side[2];
        for (size_t c = 0; c < 2; c++) {
            const size_t k = std::min(c, channels - 1);
            for (uint32_t b = 0; b < blocks && side[c].size() < size_t(rate) * MOST; b++) {
                const bool end = b + 1 == blocks;
                const size_t at = data + size_t(b) * size * channels + k * (end ? last : size), n = std::min<size_t>(end ? few : each, 1 << 20);
                if (kind == 2) ima(at, n, side[c]);
                else for (size_t x = 0; x < n; x++) side[c].push_back(kind ? float(int16_t(u16(d, at + 2 * x))) / 32768 : float(int8_t(u8(at + x))) / 128);
            }
        }
        for (size_t x = 0; x < side[0].size(); x++) for (const auto &s : side) o.all.push_back(int16_t(x < s.size() ? s[x] * 32767 : 0));
        if (o.again >= side[0].size()) o.again = 0;
        return !o.all.empty();
    }
};

// the sound archives inside a DS game: read through the table of its files
inline std::vector<Bytes> of_ds(const std::filesystem::path &game) {
    std::vector<Bytes> r;
    std::ifstream f(game, std::ios::binary);
    Bytes h(0x200);
    const auto read = [&](uint64_t at, size_t n) { Bytes b(n); f.clear(), f.seekg(std::streamoff(at)); if (!f.read(reinterpret_cast<char *>(b.data()), std::streamsize(n))) b.resize(size_t(f.gcount())); return b; };
    h = read(0, 0x200);
    const Bytes fat = read(u32(h, 0x48), std::min(u32(h, 0x4C), 1u << 20));
    for (size_t i = 0; i + 8 <= fat.size(); i += 8) {
        const uint32_t a = u32(fat, i), z = u32(fat, i + 4);
        if (z <= a || z - a < 0x1000 || z - a > 200u << 20) continue;
        if (const Bytes mark = read(a, 4); u32(mark, 0) == 0x54414453) r.push_back(read(a, z - a));
    }
    std::stable_sort(r.begin(), r.end(), [](const Bytes &a, const Bytes &b) { return a.size() > b.size(); });
    return r;
}

} // namespace banks
