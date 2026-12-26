// SurroundFilter <file with the DSP's firmware> <dsp-surround.bin>
// What the 3DS's sound processor does with "surround" (the output format 2 of the sound settings) is in its
// firmware, which the user's own HOME Menu carries. This runs that firmware in Teakra (melonDS's copy, MIT),
// plays one impulse in each channel and keeps what comes out: the mix is linear, so these filters say it all
// (compared with noise, they give the firmware's own samples but for its rounding). audio/dsp_hle.cpp in the
// menu's runtime plays them. Nothing of Nintendo's is in the repository.
//
// The file: "SUR1", taps (u32), then floats [6 sets][front, rear][same side, other side][taps]. Sets: speakers
// at position 0 (depth 0, what full depth adds), the same at position 1, headphones at positions 0 and 1.
#include "Platform.h"
#include "teakra/teakra.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;

void melonDS::Platform::Log(LogLevel, const char *, ...) {}

namespace {
constexpr int IMPULSE = 400, HEIGHT = 16384, FRAMES = 10, FIRST_FRAME = 2, TAPS = 256;

struct Settings { int format, depth, position, headphones, channel, height; };

class Dsp {
public:
    explicit Dsp(const u8 *firmware) : memory(0x80000), fcram(0x10000) {
        teakra = std::make_unique<Teakra::Teakra>();
        teakra->SetSharedMemoryCallback({[this](u32 a) { a &= 0x7FFFE; return u16(memory[a] | memory[a + 1] << 8); },
                                         [this](u32 a, u16 v) { a &= 0x7FFFE; put16(&memory[a], v); }});
        Teakra::AHBMCallback bus;
        bus.read8 = [this](u32 a) { return *at(a); };
        bus.write8 = [this](u32 a, u8 v) { *at(a) = v; };
        bus.read16 = [this](u32 a) { u16 v; std::memcpy(&v, at(a), 2); return v; };
        bus.write16 = [this](u32 a, u16 v) { std::memcpy(at(a), &v, 2); };
        bus.read32 = [this](u32 a) { u32 v; std::memcpy(&v, at(a), 4); return v; };
        bus.write32 = [this](u32 a, u32 v) { std::memcpy(at(a), &v, 4); };
        teakra->SetAHBMCallback(bus);
        teakra->SetMicEnableCallback([](bool) {});
        for (int i = 0; i < 3; i++) teakra->SetRecvDataHandler(i, [] {});
        teakra->SetSemaphoreHandler([] {});
        teakra->Reset();
        const u8 *header = firmware + 0x100;
        for (int i = 0; i < header[0xE]; i++) {
            const u8 *s = header + 0x20 + i * 0x30;
            u32 offset, address, size;
            std::memcpy(&offset, s, 4), std::memcpy(&address, s + 4, 4), std::memcpy(&size, s + 8, 4);
            const u32 to = address * 2 + (s[15] == 2 ? 0x40000 : 0);
            if (to < memory.size() && size <= memory.size() - to) std::memcpy(&memory[to], firmware + offset, size);
        }
        needs_reply = header[0xF] & 1;
    }

    // what is heard, left and right, for one channel's impulse
    std::vector<int16_t> play(const Settings &set) {
        for (int i = 0; i < 3 && needs_reply; i++)
            for (int tries = 0;; ) {
                while (!teakra->RecvDataIsReady(i)) {
                    teakra->Run(1000);
                    if (++tries > 200000) return {};
                }
                if (teakra->RecvData(i) == 1) break;
            }
        for (int tries = 0; !teakra->RecvDataIsReady(2); teakra->Run(1000))
            if (++tries > 200000) return {};
        pipes = teakra->RecvData(2);
        teakra->Run(100000);
        const u8 initialize[4] = {};
        write_pipe(2, initialize, 4);
        for (int i = 0; i < 200; i++) {
            if (i == 20) teakra->SetSemaphore(0x4000);
            if (i == 40) teakra->SetSemaphore(0x2000);
            sample();
        }
        for (int i = 0; readable(2) < 32; i++) {
            if (i > 20000) return {};
            sample();
        }
        read_pipe(2, 32);
        heard.clear();
        teakra->SetSemaphore(0x4000);
        const int16_t impulse = int16_t(set.height);
        std::memcpy(&fcram[0x1000 + IMPULSE * 2], &impulse, 2);
        const u32 length = 160 * 64;
        u16 counter = 4;
        for (int frame = 0; frame < FRAMES; frame++) {
            u8 *region = &memory[counter & 1 ? 0x70000 : 0x50000];
            u8 *mix = region + 0x2860, *voice = region + 0x3D24;
            if (frame == FIRST_FRAME - 1 || frame == FIRST_FRAME) { // both regions
                put_float(mix + 4, 1), put_float(mix + 8, 0), put_float(mix + 12, 0);
                put16(mix + 16, 2), put16(mix + 22, u16(set.format)), put16(mix + 24, 0), put16(mix + 26, u16(set.headphones));
                put16(mix + 28, u16(set.depth)), put16(mix + 30, u16(set.position));
                for (int i = 32; i < 46; i += 2) put16(mix + i, 0);
                const u32 changed = 0xFF010300u | 0xFFC0u;
                std::memcpy(mix, &changed, 4);
            }
            if (frame == FIRST_FRAME) { // 32728 Hz, no interpolation, PCM16
                std::memset(voice, 0, 192);
                put_float(voice + 4 + set.channel * 4, 1);
                put_float(voice + 52, 1);
                voice[56] = 2, voice[160] = 1;
                put16(voice + 162, 1), put32(voice + 172, 0x20001000), put32(voice + 176, length);
                put16(voice + 180, 1 | 1 << 2), put16(voice + 190, 1);
                const u32 changed = 1u << 0 | 1u << 1 | 1u << 16 | 1u << 17 | 1u << 18 | 1u << 21 | 1u << 22 | 1u << 25 | 1u << 28 | 1u << 30;
                std::memcpy(voice, &changed, 4);
            }
            put16(region + 0x7FFE, counter++);
            teakra->SetSemaphore(0x2000);
            for (int i = 0; i < 160; i++) {
                sample();
                while (readable(2) > 0) read_pipe(2, 2);
            }
        }
        return heard;
    }

private:
    static void put16(u8 *to, u16 v) { to[0] = u8(v), to[1] = u8(v >> 8); }
    static void put32(u8 *to, u32 v) { put16(to, u16(v >> 16)), put16(to + 2, u16(v)); } // the DSP's order
    static void put_float(u8 *to, float v) { std::memcpy(to, &v, 4); }
    u8 *at(u32 a) {
        if (a >= 0x20000000 && a < 0x20000000 + fcram.size() - 4) return &fcram[a - 0x20000000];
        if (a >= 0x1FF00000 && a < 0x1FF80000 - 4) return &memory[a - 0x1FF00000];
        return nowhere;
    }
    u16 word(u32 w) const { return u16(memory[0x40000 + w * 2] | memory[0x40001 + w * 2] << 8); }
    void sample() {
        int16_t out[2] = {};
        teakra->Run(4096);
        teakra->SampleClock(out, 0);
        heard.push_back(out[0]), heard.push_back(out[1]);
        if (teakra->RecvDataIsReady(2)) teakra->RecvData(2);
    }
    void tell(u16 slot) {
        while (!teakra->SendDataIsEmpty(2)) teakra->Run(1000);
        teakra->SendData(2, slot);
    }
    u32 pipe_status(int pipe, int to_dsp) const { return pipes + u32(pipe * 2 + to_dsp) * 5; }
    static u16 advance(u16 p, u16 size) { return u16((p & 0x7FFF) + 1) == size ? u16((p & 0x8000) ^ 0x8000) : u16(p + 1); }
    void write_pipe(int pipe, const u8 *data, int n) {
        const u32 p = pipe_status(pipe, 1);
        u16 w = word(p + 3);
        for (int i = 0; i < n; i++, w = advance(w, word(p + 1))) memory[(0x40000 + word(p) * 2 + (w & 0x7FFF)) & 0x7FFFF] = data[i];
        put16(&memory[0x40000 + (p + 3) * 2], w);
        tell(word(p + 4) & 0xFF);
    }
    int readable(int pipe) const {
        const u32 p = pipe_status(pipe, 0);
        const u16 size = word(p + 1), r = word(p + 2), w = word(p + 3);
        return ((r ^ w) & 0x8000 ? size : 0) + (w & 0x7FFF) - (r & 0x7FFF);
    }
    void read_pipe(int pipe, int n) {
        const u32 p = pipe_status(pipe, 0);
        u16 r = word(p + 2);
        for (int i = 0; i < n; i++) r = advance(r, word(p + 1));
        put16(&memory[0x40000 + (p + 2) * 2], r);
        tell(word(p + 4) & 0xFF);
    }

    std::vector<u8> memory, fcram;
    u8 nowhere[8] = {};
    std::unique_ptr<Teakra::Teakra> teakra;
    std::vector<int16_t> heard;
    u32 pipes = 0;
    bool needs_reply = false;
};
} // namespace

int main(int count, char **args) {
    if (count < 3) return std::fprintf(stderr, "SurroundFilter <file with the DSP's firmware> <dsp-surround.bin>\n"), 2;
    std::vector<u8> file;
    if (FILE *f = std::fopen(args[1], "rb")) {
        u8 part[65536];
        for (size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;) file.insert(file.end(), part, part + n);
        std::fclose(f);
    }
    std::vector<u8> firmware;
    for (size_t i = 0x100; i + 0x200 <= file.size() && firmware.empty(); i += 4) {
        u32 size;
        std::memcpy(&size, &file[i + 4], 4);
        if (!std::memcmp(&file[i], "DSP1", 4) && size >= 0x300 && size <= 0x40000 && i - 0x100 + size <= file.size())
            firmware.assign(&file[i - 0x100], &file[i - 0x100] + size);
    }
    if (firmware.empty()) return std::fprintf(stderr, "SurroundFilter: no DSP firmware in %s\n", args[1]), 1;
    auto play = [&](Settings set) { return Dsp(firmware.data()).play(set); };

    // stereo comes out as it goes in: where its impulse falls is time 0
    const std::vector<int16_t> plain = play({1, 0, 0, 0, 0, HEIGHT});
    const auto peak = std::max_element(plain.begin(), plain.end());
    if (peak == plain.end() || *peak < HEIGHT / 2) return std::fprintf(stderr, "SurroundFilter: the firmware does not answer\n"), 1;
    const size_t start = size_t(peak - plain.begin()) / 2;
    // the difference between a positive and a negative impulse: without the firmware's rounding
    auto filter = [&](int depth, int position, int headphones, int channel) {
        std::vector<float> f(TAPS * 2);
        const auto up = play({2, depth, position, headphones, channel, HEIGHT}), down = play({2, depth, position, headphones, channel, -HEIGHT});
        for (size_t t = 0; t < TAPS; t++)
            for (size_t side = 0; side < 2; side++)
                if (const size_t i = (start + t) * 2 + side; i < up.size() && i < down.size()) f[side * TAPS + t] = float(up[i] - down[i]) / (2 * HEIGHT);
        return f;
    };
    FILE *out = std::fopen(args[2], "wb");
    if (!out) return std::fprintf(stderr, "SurroundFilter: cannot write %s\n", args[2]), 1;
    const u32 taps = TAPS;
    std::fwrite("SUR1", 1, 4, out), std::fwrite(&taps, 4, 1, out);
    float loudest = 0;
    for (int headphones = 0; headphones < 2; headphones++)
        for (int position = 0; position < 2; position++) {
            std::vector<float> base[2], full[2];
            for (int rear = 0; rear < 2; rear++) {
                base[rear] = filter(0, position, headphones, rear * 2);
                if (!headphones) {
                    full[rear] = filter(0x7FFF, position, headphones, rear * 2);
                    for (size_t i = 0; i < full[rear].size(); i++) full[rear][i] -= base[rear][i];
                }
                for (float v : base[rear]) loudest = std::max(loudest, v);
            }
            for (auto &f : base) std::fwrite(f.data(), sizeof(float), f.size(), out);
            if (!headphones) for (auto &f : full) std::fwrite(f.data(), sizeof(float), f.size(), out);
        }
    std::fclose(out);
    if (loudest < 0.1f) return std::remove(args[2]), std::fprintf(stderr, "SurroundFilter: the firmware gave silence\n"), 1;
    std::printf("SurroundFilter: %s\n", args[2]);
    return 0;
}
