#include "hle/service.h"
#include "log.h"
#include "memory.h"
#include "pc_microphone.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace hle {

// The HOME Menu's runtime turns this on: samples then come from the PC's default recording device.
// Off, sampling leaves the shared block's write position unchanged, as before.
bool microphone_from_pc = false;
// With it: never the PC's microphone. 1: silence; 2: somebody blowing every other second (tests)
int microphone_pretend = 0;

namespace {

// The program's microphone session: StartSampling(encoding, rate, offset, size, loop) on a shared
// block it made; samples are written from `offset` on, wrapping around if it loops, and the last
// word of the block says where the newest one ends (libctru: micGetLastSampleOffset).
class Microphone final : public Service {
public:
    Microphone() : Service("mic:u") {}

    void handle(Request &request) override {
        switch (request.id()) {
        case 0x0001: { // MapSharedMem
            auto block = kernel::get<kernel::SharedMemory>(request.in[3]);
            if (!block) {
                request.reply(1, 0, kernel::RESULT_INVALID_HANDLE);
                return;
            }
            const uint32_t size = request.arg(0);
            if (size < sizeof(uint32_t) || size > block->size) {
                request.reply(1, 0, kernel::RESULT_INVALID_COMBINATION);
                return;
            }
            shared_memory = std::move(block);
            shared_size = size;
            break;
        }
        case 0x0002: // UnmapSharedMem
            sampling = false;
            shared_memory.reset();
            shared_size = 0;
            break;
        case 0x0003: { // StartSampling
            const uint32_t offset = request.arg(2);
            const uint32_t size = request.arg(3);
            if (!shared_memory || uint64_t(offset) + size > shared_size - sizeof(uint32_t)) {
                request.reply(1, 0, kernel::RESULT_INVALID_COMBINATION);
                return;
            }
            sampling = true;
            encoding = request.arg(0) & 3;
            rate = request.arg(1) & 3;
            start_offset = offset, buffer_size = size, loop = request.arg(4) != 0, position = 0;
            if (microphone_from_pc) open_device();
            break;
        }
        case 0x0004: // AdjustSampling(rate)
            rate = request.arg(0) & 3;
            if (sampling && microphone_from_pc) open_device();
            break;
        case 0x0005: // StopSampling
            sampling = false;
            if (stream) SDL_ClearAudioStream(stream);
            break;
        case 0x0006: // IsSampling
            request.reply(2, 0).push(sampling);
            return;
        case 0x0007: // GetBufferFullEvent
            request.reply(1, 2).push_handles({kernel::add_handle(buffer_full)});
            return;
        case 0x0008: // SetGain
            gain = uint8_t(request.arg(0));
            break;
        case 0x0009: // GetGain
            request.reply(2, 0).push(gain);
            return;
        case 0x000a: // SetPower
            power = request.arg(0) != 0;
            break;
        case 0x000b: // GetPower
            request.reply(2, 0).push(power);
            return;
        case 0x000c: // SetIirFilterMic(size, filter): the PC's microphone needs none
            break;
        case 0x000d: // SetClamp
            clamp = request.arg(0) != 0;
            break;
        case 0x000e: // GetClamp
            request.reply(2, 0).push(clamp);
            return;
        case 0x000f: // SetAllowShellClosed
        case 0x0010: // SetClientVersion
            break;
        default:
            unimplemented(*this, request);
        }
        request.reply(1, 0);
    }

private:
    // the samples the program asked for: 8 or 16 bits, unsigned or signed, at 32730/16360/10910/8180 Hz
    SDL_AudioSpec wanted() const {
        static const int rates[] = {32728, 16364, 10909, 8182};
        SDL_AudioSpec spec{};
        spec.format = (encoding & 1) ? SDL_AUDIO_S16LE : (encoding == 0 ? SDL_AUDIO_U8 : SDL_AUDIO_S8);
        spec.channels = 1;
        spec.freq = rates[rate];
        return spec;
    }

    uint32_t sample_bytes() const { return (encoding & 1) ? 2 : 1; }

    void open_device() {
        const SDL_AudioSpec spec = wanted();
        if (stream && opened != pc_microphone::chosen()) SDL_DestroyAudioStream(stream), stream = nullptr; // another one, in Settings
        opened = pc_microphone::chosen();
        if (stream && (stream_spec.format != spec.format || stream_spec.freq != spec.freq)) {
            SDL_PauseAudioStreamDevice(stream);
            SDL_SetAudioStreamFormat(stream, nullptr, &spec);
        }
        if (!stream && !microphone_pretend && !pc_microphone::off()) {
            if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
            stream = SDL_OpenAudioDeviceStream(pc_microphone::device(), &spec, nullptr, nullptr);
            if (stream) LOG("mic: recording from the PC's microphone");
            else LOG("mic: no recording device (%s): silence", SDL_GetError());
        }
        stream_spec = spec;
        if (stream) {
            SDL_ClearAudioStream(stream);
            SDL_ResumeAudioStreamDevice(stream);
        }
        flowing = false;
        written = 0, started = kernel::ticks();
        if (!timer_started) {
            timer_started = true;
            kernel::schedule_periodic(4000000, [this] { pump(); });
        }
    }

    // timer thread, kernel lock held: what the console's microphone would have written since. It writes
    // at its rate whatever happens; Windows hands the PC's over in lumps, and nothing while it starts.
    // Nintendo 3DS Camera makes a video's pictures wait for its sound: it ran out of room and blamed the SD.
    void pump() {
        if (!sampling || !shared_memory || !shared_memory->address || !buffer_size) return;
        uint8_t *block = mem::ptr(shared_memory->address);
        if (!block) return;
        static constexpr double RATES[] = {32728.498, 16364.249, 10909.499, 8182.1245};
        const uint32_t width = sample_bytes();
        const double hz = RATES[rate];
        const uint64_t due = uint64_t(double(kernel::ticks() - started) / double(kernel::ns_to_ticks(1000000000)) * hz);
        if (due <= written) return;
        if (opened != pc_microphone::chosen()) return open_device();
        uint64_t count = due - written;
        written = due;
        // the program was stopped (the HOME Menu): the microphone wasn't heard meanwhile
        count = std::min<uint64_t>(count, uint64_t(hz / 4));

        std::vector<uint8_t> data(size_t(count) * width, (encoding & 2) ? 0 : (width == 1 ? 0x80 : 0));
        if (microphone_pretend == 2 && (due / uint64_t(hz)) % 2) {
            for (size_t i = 0; i < size_t(count); i++) {
                noise = noise * 1664525 + 1013904223;
                // breath on a microphone: loud, mostly low (the programs look at both)
                const double white = double(int16_t(noise >> 16));
                low += (white - low) * 0.06;
                const int16_t v = int16_t(std::clamp(low * 14 + white * 0.01, -32000.0, 32000.0));
                if (width == 2) std::memcpy(&data[i * 2], &v, 2);
                else data[i] = uint8_t((v >> 8) + ((encoding & 2) ? 0 : 128));
            }
        } else if (stream) {
            const int hundredth = int(hz / 100) * int(width);
            int available = SDL_GetAudioStreamAvailable(stream);
            if (available > 15 * hundredth) { // behind: only the latest
                std::vector<uint8_t> old(size_t(available - 3 * hundredth) / width * width);
                SDL_GetAudioStreamData(stream, old.data(), int(old.size()));
                available = SDL_GetAudioStreamAvailable(stream);
            }
            if (!flowing) flowing = available >= 3 * hundredth; // some in hand for the lumps
            if (flowing && SDL_GetAudioStreamData(stream, data.data(), int(data.size())) < int(data.size())) flowing = false;
        }
        const bool unsigned16 = encoding == 1; // signed so far: flip the sign bit
        for (size_t i = 0; i < data.size() && sampling; i++) {
            uint8_t b = data[i];
            if (unsigned16 && (i & 1)) b ^= 0x80;
            block[start_offset + position] = b;
            if (++position >= buffer_size) {
                position = 0;
                buffer_full->signal();
                if (!loop) sampling = false;
            }
        }
        const uint32_t end = start_offset + position;
        std::memcpy(block + shared_size - sizeof(uint32_t), &end, sizeof end);
    }

    bool flowing = false;                // the PC's microphone has some in hand
    uint64_t started = 0, written = 0;   // when sampling began (ticks), samples since
    uint32_t noise = 1;
    double low = 0;
    SDL_AudioStream *stream = nullptr;
    std::string opened; // which one was asked for
    SDL_AudioSpec stream_spec{};
    bool timer_started = false;
    uint32_t encoding = 0, rate = 0, start_offset = 0, buffer_size = 0, position = 0;
    bool loop = false;
    std::shared_ptr<kernel::SharedMemory> shared_memory;
    uint32_t shared_size = 0;
    std::shared_ptr<kernel::Event> buffer_full =
        std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "Mic buffer full");
    uint8_t gain = 0;
    bool sampling = false;
    bool power = false;
    bool clamp = false;
};

} // namespace

void register_microphone() {
    register_service({"mic:u"}, std::make_shared<Microphone>());
}

} // namespace hle
