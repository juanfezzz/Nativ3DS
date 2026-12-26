// csnd:SND: the sound hardware's own channels, which programs drive directly (the system applets play
// their sound effects with them: the software keyboard's clicks, the error display's chime). A program
// writes command lists into the memory block Initialize gives it and runs them (ExecuteCommands); here
// each channel plays from guest memory (PCM8, PCM16 or IMA-ADPCM, once or in a loop) into a stream of
// its own, mixed as the device asks for more. As in libctru's csnd.c: a command is 0x20 bytes, the
// offset of the next one (0xFFFF: the last) and its id, a "finished" byte at +4 and its words from +8.
#include "hle/service.h"
#include "log.h"
#include "memory.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>

namespace hle {
namespace {

constexpr int CHANNELS = 32, OUT_RATE = 32728;
constexpr double CLOCK = 67027964.0; // a channel's timer divides it: CSND_TIMER(rate) = CLOCK / rate

enum Format : uint32_t { PCM8 = 0, PCM16 = 1, ADPCM = 2, PSG = 3 };
enum Loop : uint32_t { MANUAL = 0, REPEAT = 1, ONE_SHOT = 2, CONSTANT = 3 };

// a physical address the program gives (osConvertVirtToPhys) -> where it is in its memory
uint32_t virtual_of(uint32_t p) {
    if (p >= 0x20000000 && p < 0x28000000) return p - 0x20000000 + mem::LINEAR_BASE; // FCRAM
    if (p >= 0x18000000 && p < 0x18600000) return p - 0x18000000 + mem::VRAM_BASE;
    return 0;
}

struct Channel {
    bool playing = false;
    uint32_t format = PCM16, loop = ONE_SHOT, timer = 0x800;
    uint32_t start = 0, loop_start = 0, size = 0; // physical, bytes
    float left = 1, right = 1;
    double position = 0; // in samples, from start
    // IMA-ADPCM: the state at the start, at the loop's start, and now
    int16_t adpcm_sample = 0, loop_sample = 0, sample = 0;
    uint8_t adpcm_index = 0, loop_index = 0, index = 0;
    bool adpcm_reload = false;
    uint32_t decoded = 0; // samples decoded so far (ADPCM)

    uint32_t samples() const {
        switch (format) {
        case PCM8: return size;
        case PCM16: return size / 2;
        case ADPCM: return size * 2;
        default: return 0;
        }
    }
    uint32_t loop_offset() const { // the loop's start, in samples from start
        if (loop_start < start) return 0;
        const uint32_t bytes = loop_start - start;
        return format == PCM16 ? bytes / 2 : format == ADPCM ? bytes * 2 : bytes;
    }
    void restart() {
        position = 0, decoded = 0;
        sample = adpcm_sample, index = adpcm_index;
    }
};

const int8_t IMA_INDEX[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
const int16_t IMA_STEP[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

struct Csnd : Service {
    std::shared_ptr<kernel::Mutex> lock = std::make_shared<kernel::Mutex>();
    std::shared_ptr<kernel::SharedMemory> block;
    uint32_t channel_info = 0; // the offset of the channels' state in the block (0: none)

    std::mutex channels_lock; // the program's thread and the sound device's
    std::array<Channel, CHANNELS> channels;
    SDL_AudioStream *stream = nullptr;
    std::atomic<bool> paused{false};

    Csnd() : Service("csnd:SND") {}

    // the channels' state for the program (active, ADPCM state)
    void publish() {
        if (!block || !block->mapped || !channel_info) return;
        for (int i = 0; i < CHANNELS; i++) {
            uint8_t *info = mem::ptr(block->address + channel_info + i * 0xC);
            info[0] = channels[i].playing;
            std::memcpy(info + 4, &channels[i].sample, 2);
            info[6] = channels[i].index;
        }
    }

    float read(Channel &c, uint32_t n) {
        const uint32_t at = virtual_of(c.start);
        if (!at) return 0;
        switch (c.format) {
        case PCM8: return float(int8_t(mem::ptr(at)[n])) / 128.0f;
        case PCM16: {
            int16_t s;
            std::memcpy(&s, mem::ptr(at + n * 2), 2);
            return float(s) / 32768.0f;
        }
        case ADPCM: {
            if (n < c.decoded) { // back to the loop's start
                c.decoded = c.loop_offset();
                if (c.adpcm_reload) c.sample = c.loop_sample, c.index = c.loop_index;
                if (n < c.decoded) c.restart();
            }
            while (c.decoded <= n) {
                const uint8_t byte = mem::ptr(at)[c.decoded / 2];
                const int nibble = c.decoded & 1 ? byte >> 4 : byte & 0xF;
                const int step = IMA_STEP[std::min<int>(c.index, 88)];
                int diff = step >> 3;
                if (nibble & 1) diff += step >> 2;
                if (nibble & 2) diff += step >> 1;
                if (nibble & 4) diff += step;
                if (nibble & 8) diff = -diff;
                c.sample = int16_t(std::clamp(c.sample + diff, -32768, 32767));
                c.index = uint8_t(std::clamp(int(c.index) + IMA_INDEX[nibble], 0, 88));
                c.decoded++;
            }
            return float(c.sample) / 32768.0f;
        }
        default: return 0;
        }
    }

    void mix(float *out, int frames) {
        std::memset(out, 0, sizeof(float) * 2 * frames);
        std::lock_guard lk(channels_lock);
        bool ended = false;
        for (Channel &c : channels) {
            if (!c.playing || !c.timer) continue;
            const uint32_t total = c.samples();
            if (!total) {
                c.playing = false, ended = true;
                continue;
            }
            const double step = CLOCK / c.timer / OUT_RATE;
            for (int f = 0; f < frames; f++) {
                uint32_t n = uint32_t(c.position);
                if (n >= total) {
                    if (c.loop == REPEAT && c.loop_offset() < total) {
                        c.position = c.loop_offset() + (c.position - total);
                        n = uint32_t(c.position);
                        if (n >= total) n = c.loop_offset(), c.position = n;
                    } else {
                        c.playing = false, ended = true;
                        break;
                    }
                }
                const float s = read(c, n);
                out[f * 2] += s * c.left;
                out[f * 2 + 1] += s * c.right;
                c.position += step;
            }
        }
        for (int i = 0; i < frames * 2; i++) out[i] = std::clamp(out[i], -1.0f, 1.0f);
        if (ended) publish();
    }

    static void SDLCALL more(void *self, SDL_AudioStream *s, int additional, int) {
        auto *c = static_cast<Csnd *>(self);
        const int frames = std::min(additional / int(sizeof(float) * 2), 4096);
        if (frames <= 0) return;
        float buffer[4096 * 2];
        c->mix(buffer, frames);
        SDL_PutAudioStreamData(s, buffer, frames * int(sizeof(float) * 2));
    }

    void open() {
        if (stream) return;
        const SDL_AudioSpec spec = {SDL_AUDIO_F32, 2, OUT_RATE};
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, more, this);
        if (!stream) {
            LOG("csnd: no audio output (%s)", SDL_GetError());
            return;
        }
        if (!paused) SDL_ResumeAudioStreamDevice(stream);
    }

    void volumes(Channel &c, uint32_t v) {
        c.left = float(v & 0xFFFF) / 32768.0f;
        c.right = float(v >> 16) / 32768.0f;
    }

    void run(uint32_t first) {
        if (!block || !block->mapped) return;
        std::lock_guard lk(channels_lock);
        uint32_t offset = first;
        for (int guard = 0; offset != 0xFFFF && offset + 0x20 <= block->size && guard < 1024; guard++) {
            uint8_t *cmd = mem::ptr(block->address + offset);
            uint16_t next, id;
            std::memcpy(&next, cmd, 2);
            std::memcpy(&id, cmd + 2, 2);
            uint32_t w[6];
            std::memcpy(w, cmd + 8, sizeof w);
            Channel &c = channels[w[0] & 0x1F]; // the channel is the first word (SetChnRegs: in its flags)
            switch (id) {
            case 0x000: // SetPlayStateR
            case 0x001: // SetPlayState(channel, play)
                if (w[1] && !c.playing) c.restart();
                c.playing = w[1] != 0;
                break;
            case 0x002: c.format = w[1] & 3; break; // SetEncoding
            case 0x003: c.start = w[1], c.size = w[2]; break; // SetBlock 0 (address, size)
            case 0x00A: c.loop_start = w[1]; break; // SetBlock 1: the loop's start
            case 0x004: c.loop = w[1] & 3; break;      // SetLooping
            case 0x008: c.timer = w[1]; break;         // SetTimer
            case 0x009: volumes(c, w[1]); break;       // SetVol(channel, volumes, capture volumes)
            case 0x00B: c.adpcm_sample = int16_t(w[1]), c.adpcm_index = uint8_t(w[2]); break; // SetAdpcmState 0
            case 0x00C: c.loop_sample = int16_t(w[1]), c.loop_index = uint8_t(w[2]); break;   // SetAdpcmState 1
            case 0x00D: c.adpcm_reload = w[1] != 0; break; // SetAdpcmReload
            case 0x00E: { // SetChnRegs(flags, volumes, capture volumes, address 0, address 1, size)
                const uint32_t flags = w[0];
                c.loop = flags >> 10 & 3, c.format = flags >> 12 & 3, c.timer = flags >> 16;
                volumes(c, w[1]);
                c.start = w[3], c.loop_start = w[4], c.size = w[5];
                c.restart();
                c.playing = (flags >> 14 & 1) != 0;
                break;
            }
            case 0x00F: // SetChnRegsPSG, SetChnRegsNoise: square waves and noise aren't played
            case 0x010:
                c.playing = false;
                break;
            default: break; // duty, interpolation, capture units, info updates
            }
            cmd[4] = 1; // finished
            offset = next;
        }
        publish();
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001: { // Initialize(block size, offsets 0-3) -> mutex, block
            block = std::make_shared<kernel::SharedMemory>();
            block->size = req.arg(0);
            block->name = "csnd";
            channel_info = req.arg(2);
            LOG("csnd: Initialize(%#x bytes, channels at %#x)", req.arg(0), channel_info);
            open();
            auto r = req.reply(1, 3);
            r.push_handles({kernel::add_handle(lock), kernel::add_handle(block)});
            break;
        }
        case 0x0002: { // Shutdown
            std::lock_guard lk(channels_lock);
            for (Channel &c : channels) c.playing = false;
            req.reply(1, 0);
            break;
        }
        case 0x0003: // ExecuteCommands(offset)
            run(req.arg(0));
            req.reply(1, 0);
            break;
        case 0x0005: { // AcquireSoundChannels -> the channels it may use (0-7 are the DSP's)
            auto r = req.reply(2, 0);
            r.push(0xFFFFFF00);
            break;
        }
        case 0x0007: { // AcquireCapUnit -> its number
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x0006: // ReleaseSoundChannels
        case 0x0008: // ReleaseCapUnit
        case 0x0009: // FlushDataCache
        case 0x000A: // StoreDataCache
        case 0x000B: // InvalidateDataCache
        case 0x000C: // Reset
            req.reply(1, 0);
            break;
        default: unimplemented(*this, req);
        }
    }
};

std::shared_ptr<Csnd> csnd;

} // namespace

void register_csnd() {
    csnd = std::make_shared<Csnd>();
    register_service({"csnd:SND"}, csnd);
}

// the module stands still (HOME, a library applet over it) or goes on
void csnd_pause(bool paused) {
    if (!csnd) return;
    csnd->paused = paused;
    if (!csnd->stream) return;
    if (paused) SDL_PauseAudioStreamDevice(csnd->stream);
    else SDL_ResumeAudioStreamDevice(csnd->stream);
}

// before the module's memory goes: the device stops asking for sound (the stream itself is released
// with the module's other SDL objects, sdl_track.h)
void csnd_stop() {
    if (!csnd || !csnd->stream) return;
    SDL_PauseAudioStreamDevice(csnd->stream);
    SDL_SetAudioStreamGetCallback(csnd->stream, nullptr, nullptr);
    csnd->stream = nullptr;
}

} // namespace hle
