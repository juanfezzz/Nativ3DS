#pragma once
// The music of the launcher and of each game, out of the user's own files: the RomFS of an installed title (content.cxi), its
// streams (BCSTM), its sequences (BCSAR, sequence.h) and the formats of banks.h; a DS game's sound archives; what a Game Boy
// game plays by itself (gameboy.cpp). Before it, the sound of its banner.
#include "../agb.h"
#include "../installer/sequence.h"
#include "banks.h"
#include "library.h"

#include <SDL3/SDL.h>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

std::vector<int16_t> gameboy_sound(std::vector<uint8_t> rom, int seconds, int rate, bool pressing); // gameboy.cpp

namespace tune {
namespace fs = std::filesystem;

struct Tune {
    std::vector<int16_t> all; // stereo
    int rate = sequence::RATE;
    size_t again = 0; // where it goes on from, in samples
    bool once = false;
    std::string name;
};

class RomFs {
    std::ifstream f_;
    std::vector<uint8_t> dirs_, files_;
    uint64_t data_ = 0;
    static uint32_t u32(const std::vector<uint8_t> &v, size_t at) { uint32_t x = 0; if (at + 4 <= v.size()) std::memcpy(&x, &v[at], 4); return x; }
    static uint64_t u64(const std::vector<uint8_t> &v, size_t at) { return u32(v, at) | uint64_t(u32(v, at + 4)) << 32; }
    std::string name(const std::vector<uint8_t> &v, size_t at, uint32_t size) const {
        std::vector<uint16_t> s(size / 2 + 1);
        if (at + size <= v.size()) std::memcpy(s.data(), &v[at], size);
        return title_identity::utf8_of(s.data(), size / 2);
    }
    void walk(uint32_t at, const std::string &path, int depth) {
        for (int guard = 0; at != 0xFFFFFFFF && at + 24 <= dirs_.size() && depth < 32 && guard < 100000; guard++) {
            const std::string me = path + name(dirs_, at + 24, u32(dirs_, at + 20)) + "/";
            for (uint32_t i = u32(dirs_, at + 12), n = 0; i != 0xFFFFFFFF && i + 32 <= files_.size() && n < 200000; i = u32(files_, i + 4), n++)
                all.push_back({me + name(files_, i + 32, u32(files_, i + 28)), data_ + u64(files_, i + 8), u64(files_, i + 16)});
            walk(u32(dirs_, at + 8), me, depth + 1);
            at = u32(dirs_, at + 4);
        }
    }

public:
    struct File { std::string path; uint64_t at, size; };
    std::vector<File> all;
    explicit RomFs(const fs::path &cxi) : f_(cxi, std::ios::binary) {
        std::vector<uint8_t> h(0x200);
        if (!f_.read(reinterpret_cast<char *>(h.data()), 0x200) || std::memcmp(&h[0x100], "NCCH", 4)) return;
        const uint64_t rom = uint64_t(u32(h, 0x1B0)) * 0x200;
        if (!rom) return;
        const uint64_t top = rom + 0x1000;
        std::vector<uint8_t> t = bytes(top, 40);
        dirs_ = bytes(top + u32(t, 12), std::min<uint64_t>(u32(t, 16), 16u << 20)), files_ = bytes(top + u32(t, 28), std::min<uint64_t>(u32(t, 32), 64u << 20));
        data_ = top + u32(t, 36);
        walk(0, "", 0);
    }
    std::vector<uint8_t> bytes(uint64_t at, uint64_t size) {
        std::vector<uint8_t> v(size);
        f_.clear(), f_.seekg(std::streamoff(at));
        if (!f_.read(reinterpret_cast<char *>(v.data()), std::streamsize(size))) v.resize(size_t(f_.gcount()));
        return v;
    }
    std::vector<uint8_t> bytes(const File &f) { return bytes(f.at, std::min<uint64_t>(f.size, 64u << 20)); }
};

// a BCSTM: its first two channels
inline bool stream(const std::vector<uint8_t> &d, Tune &out) {
    const auto u8 = [&](size_t o) { return o < d.size() ? d[o] : uint8_t(0); };
    const auto u16 = [&](size_t o) { return uint16_t(u8(o) | u8(o + 1) << 8); };
    const auto s16 = [&](size_t o) { return int(int16_t(u16(o))); };
    const auto u32 = [&](size_t o) { return u16(o) | uint32_t(u16(o + 2)) << 16; };
    if (u32(0) != 0x4D545343) return false; // "CSTM"
    size_t info = 0, data = 0;
    for (int i = 0; i < u16(0x10); i++) {
        if (u16(0x14 + 12 * size_t(i)) == 0x4000) info = u32(0x18 + 12 * size_t(i)) + 8;
        if (u16(0x14 + 12 * size_t(i)) == 0x4002) data = u32(0x18 + 12 * size_t(i)) + 8;
    }
    if (!info || !data) return false;
    const size_t s = info + u32(info + 4), table = info + u32(info + 20);
    const int coding = u8(s), channels = u8(s + 2), heard = std::min(channels, 2);
    const uint32_t rate = u32(s + 4), blocks = u32(s + 16), block = u32(s + 20), samples = u32(s + 24), last = u32(s + 32), padded = u32(s + 36);
    const uint64_t length = std::min<uint64_t>(u32(s + 12), uint64_t(rate) * 260);
    if ((coding != 1 && coding != 2) || !channels || rate < 4000 || rate > 96000 || !samples || !blocks) return false;
    data += u32(s + 0x34);
    out.all.assign(size_t(length) * 2, 0), out.rate = int(rate), out.again = u8(s + 1) ? std::min<size_t>(u32(s + 8), size_t(length)) : 0;
    for (int c = 0; c < heard; c++) {
        const size_t channel = table + u32(table + 8 + 8 * size_t(c)), dsp = channel + u32(channel + 4);
        int y1 = s16(dsp + 0x22), y2 = s16(dsp + 0x24);
        size_t at = 0;
        for (uint32_t b = 0; b < blocks && at < length; b++) {
            const bool end = b + 1 == blocks;
            const size_t from = data + size_t(b) * block * size_t(channels) + size_t(c) * (end ? padded : block);
            const uint32_t n = end ? last : samples;
            for (uint32_t i = 0; i < n && at < length; i++, at++) {
                int y;
                if (coding == 1) y = s16(from + 2 * size_t(i));
                else {
                    const size_t frame = from + size_t(i / 14) * 8;
                    const int head = u8(frame), k = int(i % 14), v = u8(frame + 1 + size_t(k / 2));
                    int q = k & 1 ? v & 15 : v >> 4;
                    if (q > 7) q -= 16;
                    const size_t co = dsp + 4 * size_t(head >> 4 & 7);
                    y = std::clamp((q * (1 << (head & 15)) * 2048 + 1024 + s16(co) * y1 + s16(co + 2) * y2) >> 11, -32768, 32767);
                    y2 = y1, y1 = y;
                }
                out.all[at * 2 + size_t(c)] = int16_t(y);
                if (heard == 1) out.all[at * 2 + 1] = int16_t(y);
            }
        }
    }
    return length > 0;
}

// how much a name looks like that of a game's own song
inline int likely(std::string n) {
    n = n.substr(n.rfind('/') + 1);
    if (n.size() > 2 && n[0] == 'S' && n.rfind("SEQ", 0) != 0 && (n[1] == 'e' || n[1] == 'E') && (n[2] == '_' || std::isupper(static_cast<unsigned char>(n[2])))) return -9000; // a sound
    for (char &c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    const auto has = [&](std::initializer_list<const char *> all) { return std::any_of(all.begin(), all.end(), [&](const char *s) { return n.find(s) != std::string::npos; }); };
    int k = 0;
    if (has({"title"})) k += 100;
    if (has({"mainmenu", "main_menu"})) k += 75;
    else if (has({"menu"})) k += 40;
    if (has({"theme"})) k += 45;
    if (has({"opening", "main"})) k += 30;
    if (has({"field", "overworld", "ground", "select"})) k += 8;
    if (has({"bgm", "music", "strm"})) k += 12;
    if (has({"challenge", "cardgame", "net", "wifi", "multi", "fast", "noi", "mlt", "trk1", "track_1", "demo", "cut0", "mini", "boss", "fight", "tougi", "download", "dlp", "amiibo", "amm0", "result", "over", "movie", "staff", "ending", "_ed_", "jingle", "fanfare", "event", "dummy", "test"})) k -= 55;
    if (n.rfind("se_", 0) == 0 || n.rfind("vo_", 0) == 0 || has({"_se_", "ambience", "_vo", "voice", "env"})) k -= 80;
    return k * 100 - int(std::min<size_t>(n.size(), 99)); // of two alike, the shorter
}

inline fs::path folder_of(const library::Game &g) {
    return g.kind == library::SYSTEM ? native_build::dist() / "system-apps" / native_build::hex(g.id) : native_build::title_folder(g.id);
}

// a song out of any file Windows can read: mp3, m4a, aac, wma, wav, flac
inline Tune of_file(const fs::path &file, int most = 420) {
    Tune t;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return t;
    IMFSourceReader *r = nullptr;
    IMFMediaType *want = nullptr, *has = nullptr;
    constexpr DWORD SOUND = DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    if (SUCCEEDED(MFCreateSourceReaderFromURL(file.c_str(), nullptr, &r)) && SUCCEEDED(MFCreateMediaType(&want))) {
        want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio), want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM), want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        UINT32 channels = 0, rate = 0;
        if (SUCCEEDED(r->SetCurrentMediaType(SOUND, nullptr, want)) && SUCCEEDED(r->GetCurrentMediaType(SOUND, &has)))
            has->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels), has->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        while (channels && rate && t.all.size() < size_t(rate) * 2 * size_t(most)) {
            DWORD flags = 0;
            IMFSample *s = nullptr;
            if (FAILED(r->ReadSample(SOUND, 0, nullptr, &flags, nullptr, &s)) || flags & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) s->Release(); break; }
            IMFMediaBuffer *b = nullptr;
            BYTE *p = nullptr;
            DWORD n = 0;
            if (s && SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->Lock(&p, nullptr, &n))) {
                const auto *v = reinterpret_cast<const int16_t *>(p);
                for (size_t i = 0; i + channels <= n / 2; i += channels) t.all.push_back(v[i]), t.all.push_back(v[i + (channels > 1)]);
                b->Unlock();
            }
            if (b) b->Release();
            if (s) s->Release();
        }
        t.rate = int(rate ? rate : 48000);
    }
    if (has) has->Release();
    if (want) want->Release();
    if (r) r->Release();
    MFShutdown();
    return t;
}
inline fs::path recording(uint64_t id) { return library::data() / "cache" / "songs" / (native_build::hex(id) + ".wav"); } // recorder.h

inline void even(Tune &t, double wanted = 2400) { // some are far louder than others
    double sum = 0;
    int most = 0;
    for (const int16_t v : t.all) sum += double(v) * v, most = std::max(most, std::abs(int(v)));
    if (t.all.empty() || !most) return;
    const double k = std::min(wanted / std::max(1.0, std::sqrt(sum / double(t.all.size()))), 32000.0 / most);
    for (int16_t &v : t.all) v = int16_t(v * k);
}
inline double strength(const Tune &t) {
    double sum = 0;
    for (const int16_t v : t.all) sum += double(v) * v;
    return t.all.empty() ? 0 : std::sqrt(sum / double(t.all.size()));
}

constexpr int HEARD = 44100, KEPT = 32000;

// the longest stretch without a silence; false when there is no music in it
inline bool best_of(const std::vector<int16_t> &all, Tune &t) {
    constexpr size_t PART = HEARD / 4 * 2; // a quarter of a second
    std::vector<double> loud;
    for (size_t i = 0; i + PART <= all.size(); i += PART) {
        double s = 0;
        for (size_t k = i; k < i + PART; k += 6) s += double(all[k]) * all[k];
        loud.push_back(std::sqrt(s / (PART / 6)));
    }
    size_t best = 0, from = 0;
    double value = 0;
    for (size_t i = 0; i < loud.size();) {
        if (loud[i] < 90) { i++; continue; }
        size_t e = i, quiet = 0, sounding = 0;
        for (size_t k = i; k < loud.size() && quiet < 5; k++) if (loud[k] < 90) quiet++; else quiet = 0, sounding++, e = k + 1;
        if (e - i >= 30 && double(sounding) > 0.85 * double(e - i) && double(e - i) > value) value = double(e - i), from = i, best = e;
        i = std::max(e, i + 1);
    }
    if (!best) return false;
    best = std::min(best, from + 220);
    const SDL_AudioSpec a{SDL_AUDIO_S16, 2, HEARD}, b{SDL_AUDIO_S16, 2, KEPT};
    Uint8 *out = nullptr;
    int size = 0;
    if (!SDL_ConvertAudioSamples(&a, reinterpret_cast<const Uint8 *>(&all[from * PART]), int((best - from) * PART * 2), &b, &out, &size)) return false;
    t.all.resize(size_t(size) / 2), std::memcpy(t.all.data(), out, t.all.size() * 2), SDL_free(out), t.rate = KEPT;
    const size_t n = t.all.size() / 2, fade = std::min<size_t>(KEPT * 2, n / 4); // it ends little by little, and begins again
    for (size_t i = 0; i < fade; i++) for (const size_t c : {0, 1}) t.all[(n - 1 - i) * 2 + c] = int16_t(t.all[(n - 1 - i) * 2 + c] * double(i) / double(fade));
    even(t);
    return true;
}
inline bool write(const fs::path &to, const Tune &t) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    const uint32_t size = uint32_t(t.all.size() * 2), rate = uint32_t(t.rate);
    const uint32_t head[11] = {0x46464952, size + 36, 0x45564157, 0x20746D66, 16, 0x00020001, rate, rate * 4, 0x00100004, 0x61746164, size};
    std::ofstream f(to, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(head), sizeof head).write(reinterpret_cast<const char *>(t.all.data()), size);
    return bool(f.flush());
}


enum How { STREAM, SEQUENCE, NUS3, FSB, PACK, DS };
struct Choice { std::string name; int score = 0; RomFs::File file{}; How how = STREAM; size_t bank = 0, nth = 0; };

// all that a game has to be heard, the likeliest first
class Songs {
public:
    std::vector<Choice> all;
    explicit Songs(const library::Game &g) : rom_(g.kind == library::N3DS || g.kind == library::SYSTEM ? folder_of(g) / "content.cxi" : fs::path()) {
        if (g.kind == library::NDS) of_ds(g.file);
        else of_rom();
        const auto spoken = [](const Choice &c) { // the announcer's voice: no song
            std::string n = c.name.substr(c.name.find_last_of('/') + 1);
            for (char &x : n) x = char(std::tolower(static_cast<unsigned char>(x)));
            return n.rfind("vo_", 0) == 0 || n.find("_vo_") != std::string::npos;
        };
        if (!std::all_of(all.begin(), all.end(), spoken)) std::erase_if(all, spoken);
        std::stable_sort(all.begin(), all.end(), [](const Choice &a, const Choice &b) { return a.score > b.score; });
    }
    Tune play(const Choice &c) {
        Tune t;
        banks::Sound s;
        bool other = true;
        if (c.how == STREAM) other = false, stream(rom_.bytes(c.file), t);
        if (c.how == SEQUENCE) other = false, t.all = archive_.play(c.name, 150, &t.again);
        if (c.how == NUS3) banks::nus3(rom_.bytes(c.file), s);
        if (c.how == FSB) banks::fsb5(rom_.bytes(c.file), s);
        if (c.how == PACK) banks::wwise(rom_.bytes(c.file), s);
        if (c.how == DS && c.bank < ds_.size()) for (const auto &o : ds_[c.bank]->songs()) if (o.index == int(c.nth) && o.name == c.name.substr(c.name.find('/') + 1)) { ds_[c.bank]->play(o, 150, s); break; }
        if (other) t.all = std::move(s.all), t.rate = s.rate, t.again = s.again;
        if (t.all.size() < size_t(t.rate) * 2 * 12 || strength(t) < 60) return {};
        t.name = c.name, even(t);
        return t;
    }

private:
    RomFs rom_;
    sequence::Archive archive_;
    std::vector<std::unique_ptr<banks::Ds>> ds_;

    void of_rom() {
        const RomFs::File *most = nullptr;
        for (const auto &f : rom_.all) {
            std::string end = f.path.substr(f.path.rfind('.') == std::string::npos ? f.path.size() : f.path.rfind('.'));
            for (char &c : end) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (end == ".bcstm" && f.size > 350000) all.push_back({f.path, likely(f.path), f, STREAM});
            if (end == ".nus3bank" && f.size > 200000 && f.path.find("bgm") != std::string::npos) all.push_back({f.path, likely(f.path), f, NUS3});
            if (end == ".fsb" && f.size > 200000 && f.path.find("music") != std::string::npos) all.push_back({f.path, likely(f.path), f, FSB});
            if (end == ".pck" && f.size > 1000000) of_pack(f);
            if (end == ".bcsar" && (!most || (f.path.find("/viewer/") == std::string::npos ? f.size * 4 : f.size) > (most->path.find("/viewer/") == std::string::npos ? most->size * 4 : most->size))) most = &f;
        }
        if (most && most->size > 60000 && archive_.open(rom_.bytes(*most)))
            for (const std::string &n : archive_.sequences()) if (const int k = likely(n); k > -3000) all.push_back({n, k - 500, *most, SEQUENCE});
    }
    void of_pack(const RomFs::File &f) { // Wwise's: its songs have no names
        const auto h = rom_.bytes(f.at, std::min<uint64_t>(f.size, 1u << 20));
        if (banks::u32(h, 0) != 0x4B504B41) return; // "AKPK"
        const uint32_t n = banks::u32(h, 0x30);
        int k = 0;
        for (uint32_t i = 0; i < n && 0x34 + 20 * size_t(i) + 20 <= h.size(); i++) {
            const size_t at = 0x34 + 20 * size_t(i);
            const uint64_t block = banks::u32(h, at + 4), size = banks::u32(h, at + 8), from = banks::u32(h, at + 12) * block;
            if (size < 1200000 || from + size > f.size) continue; // half a minute
            k++, all.push_back({"#" + std::to_string(k), size < 9000000 ? 100 - k : -k, {f.path, f.at + from, size}, PACK});
        }
    }
    void of_ds(const fs::path &file) {
        for (const auto &b : banks::of_ds(file)) {
            auto d = std::make_unique<banks::Ds>();
            if (!d->open(b)) continue;
            int nth = 0;
            for (const auto &s : d->songs()) {
                const int k = d->named() ? likely(s.name) : -nth;
                if (nth++, k > -3000) all.push_back({std::to_string(ds_.size()) + "/" + s.name, k + (s.stream ? 0 : 1) - int(ds_.size()) * 40, {}, DS, ds_.size(), size_t(s.index)});
            }
            ds_.push_back(std::move(d));
        }
    }
};
// as it is shown: "/sound/bgm/STRM_BGM_TITLE.bcstm" -> "Title"
inline std::string shown_as(std::string n, bool spanish) {
    if (n.empty() || n == "*") return spanish ? "Tema del t\u00edtulo" : "Title theme";
    if (n[0] == '#') return (spanish ? "Pista " : "Track ") + n.substr(1);
    n = n.substr(n.rfind('/') + 1), n = n.substr(0, n.find('.'));
    const auto low = [](std::string s) { for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c))); return s; };
    for (bool more = true; more;) {
        more = false;
        for (const char *p : {"seq_", "bgm_", "strm_", "snd_", "stm_", "mus_", "music_", "str_", "bgm", "na_", "ncs_", "sm_", "ja_", "streams_"})
            if (low(n).rfind(p, 0) == 0 && n.size() > std::strlen(p) + 1) n = n.substr(std::strlen(p)), more = true;
    }
    if (n.find_first_of("abcdefghijklmnopqrstuvwxyz") == std::string::npos) n = low(n);
    std::string s;
    for (size_t i = 0; i < n.size(); i++) {
        if (n[i] == '_' || n[i] == '-') { if (!s.empty() && s.back() != ' ') s += ' '; continue; }
        if (i && std::isupper(static_cast<unsigned char>(n[i])) && std::islower(static_cast<unsigned char>(n[i - 1]))) s += ' ';
        s += n[i];
    }
    if (!s.empty()) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}
inline bool by_itself(const library::Game &g) { return g.kind == library::GBA || g.kind == library::GB; }
inline Tune kept_of(uint64_t id) {
    Tune t;
    if (const auto w = library::bytes_of(recording(id)); w.size() > 1000) {
        uint32_t rate;
        std::memcpy(&rate, &w[24], 4), t.rate = int(rate), t.name = "*";
        t.all.resize((w.size() - 44) / 2), std::memcpy(t.all.data(), &w[44], t.all.size() * 2);
    }
    return t;
}
// its cartridge, played once without a picture; it is kept
inline void hear(const library::Game &g) {
    const fs::path cxi = folder_of(g) / "content.cxi";
    std::vector<uint8_t> rom;
    if (g.kind == library::GBA) {
        agb::Game game{};
        std::string why;
        if (agb::read(cxi, game, why)) rom.assign(game.rom.begin(), game.rom.end());
    } else {
        RomFs files(cxi);
        const RomFs::File *most = nullptr;
        for (const auto &f : files.all) if (f.path.rfind("/rom/", 0) == 0 && (!most || f.size > most->size)) most = &f;
        if (most) rom = files.bytes(*most);
    }
    if (rom.size() < 0x8000) return;
    static std::mutex one;
    std::lock_guard lk(one);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    Tune best;
    for (const bool pressing : {false, true}) {
        Tune t;
        if (best_of(gameboy_sound(rom, 100, HEARD, pressing), t) && t.all.size() > best.all.size()) best = std::move(t);
        if (best.all.size() > size_t(best.rate) * 2 * 25) break;
    }
    if (!best.all.empty()) write(recording(g.id), best);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
}

// the song of a game: the one asked for, or the likeliest
inline Tune of_game(const library::Game &g, const std::string &asked) {
    Tune t;
    if (g.kind == library::HOMEBREW) return t;
    if (g.kind == library::N3DS || g.kind == library::NDS) {
        Songs songs(g);
        for (const Choice &c : songs.all) if (c.name == asked) if (t = songs.play(c); !t.all.empty()) return t;
        for (size_t i = 0; i < std::min<size_t>(songs.all.size(), 10); i++) if (t = songs.play(songs.all[i]); !t.all.empty()) return t;
    }
    if (t = kept_of(g.id); !t.all.empty()) return t;
    if (by_itself(g)) if (hear(g), t = kept_of(g.id); !t.all.empty()) return t;
    return {};
}
// what its logo sounds like in the HOME Menu as it is chosen, once
inline Tune of_logo(const library::Game &g) {
    Tune t;
    if (g.kind == library::NDS) return t;
    const auto b = library::bytes_of(folder_of(g) / "banner.bin"); // "CBMD": where its sound is
    uint32_t at = 0;
    if (b.size() > 0x90) std::memcpy(&at, &b[0x84], 4);
    if (at && at + 0x40 < b.size())
        if (const auto w = sequence::Archive::single({b.begin() + at, b.end()})) {
            for (size_t i = 0; i < w->pcm[0].size(); i++)
                for (const int c : {0, 1}) t.all.push_back(int16_t(std::clamp(w->pcm[w->channels > 1 ? c : 0][i], -1.f, 1.f) * 32767));
            while (t.all.size() > 2 && std::abs(int(t.all.back())) < 60) t.all.pop_back(); // the silence at its end
            t.all.resize(t.all.size() & ~size_t(1));
            t.rate = w->rate, t.once = true, even(t, 3000);
        }
    return t;
}
// the eShop's: those inside the shop itself, and the ones the user puts in a folder (the shop got a new one each month from
// its server, which kept none)
inline fs::path shop_folder() { return library::data() / "music" / "eshop"; }
inline Tune of_shop(const std::string &before) { // any but the last one, till its end
    struct One { std::string name; fs::path file; };
    std::vector<One> all;
    for (const char *n : {"SEQ_TIGER_TOP_EF", "SEQ_TIGER_TOP", "SEQ_TIGER_WISHLIST", "SEQ_TIGER_DOWNLOAD", "SEQ_TIGER_SETTEI", "SEQ_TIGER_TOHYO", "SEQ_TIGER_BUY", "SEQ_TIGER_FIRST_BOOT"}) all.push_back({n, {}});
    std::error_code ec;
    size_t own = all.size();
    for (const auto &e : fs::directory_iterator(shop_folder(), ec)) {
        std::string x = native_build::utf8(e.path().extension());
        for (char &c : x) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (x == ".mp3" || x == ".m4a" || x == ".aac" || x == ".wma" || x == ".wav" || x == ".flac" || x == ".mp4") all.push_back({native_build::utf8(e.path().filename()), e.path()});
    }
    if (all.size() - own >= 6) all.erase(all.begin(), all.begin() + std::ptrdiff_t(own)); // with enough of the real ones, only those
    static std::mt19937 any{std::random_device{}()};
    std::shuffle(all.begin(), all.end(), any);
    RomFs rom(native_build::dist() / "system-apps" / "0004001000021900" / "content.cxi");
    sequence::Archive a;
    const auto bank = std::find_if(rom.all.begin(), rom.all.end(), [](const RomFs::File &f) { return f.path.size() > 16 && f.path.compare(f.path.size() - 16, 16, "TigerSound.bcsar") == 0; });
    const bool shop = bank != rom.all.end() && a.open(rom.bytes(*bank));
    for (const One &o : all) {
        if (o.name == before && all.size() > 1) continue;
        Tune t;
        if (!o.file.empty()) t = of_file(o.file);
        else if (shop) {
            t.all = a.play(o.name, 240, &t.again);
            const std::vector<int16_t> again(t.all.begin() + std::ptrdiff_t(std::min(t.again * 2, t.all.size())), t.all.end()); // twice what it repeats
            if (t.again && t.all.size() < size_t(t.rate) * 2 * 100) t.all.insert(t.all.end(), again.begin(), again.end());
        }
        if (t.all.size() < size_t(t.rate) * 2 * 15 || strength(t) < 40) continue;
        const size_t n = t.all.size() / 2, fade = std::min<size_t>(size_t(t.rate) * 3, n / 4);
        for (size_t i = 0; i < fade; i++) for (const size_t c : {0, 1}) t.all[(n - 1 - i) * 2 + c] = int16_t(t.all[(n - 1 - i) * 2 + c] * double(i) / double(fade));
        t.name = o.name, t.once = true, even(t);
        return t;
    }
    return {};
}
// the launcher's own: 1 the HOME Menu's, 2 the eShop's
inline Tune of_console(int which, const std::string &before) {
    if (which == 2) return of_shop(before);
    Tune t;
    sequence::Archive a;
    if (a.open(library::bytes_of(native_build::dist() / "launcher" / "sounds.bcsar"))) t.all = a.play("BGM_CTR_HOME", 200, &t.again);
    even(t);
    return t;
}

} // namespace tune
