// What a Game Boy or Game Boy Advance game plays by itself, with mGBA (MPL-2.0) and nothing on screen: far faster than the
// game itself runs. For its song in the launcher (tune.h).
#include <mgba/core/blip_buf.h>
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba-util/vfs.h>

#include <cstdint>
#include <vector>

std::vector<int16_t> gameboy_sound(std::vector<uint8_t> rom, int seconds, int rate, bool pressing) {
    std::vector<int16_t> all;
    static mLogger quiet{};
    quiet.log = [](mLogger *, int, mLogLevel, const char *, va_list) {};
    mLogSetDefaultLogger(&quiet);
    VFile *f = VFileMemChunk(rom.data(), rom.size());
    mCore *core = f ? mCoreFindVF(f) : nullptr;
    if (!core || !core->init(core)) { if (f) f->close(f); return all; }
    mCoreInitConfig(core, nullptr);
    mCoreOptions o{};
    o.skipBios = true, o.useBios = false, o.volume = 0x100, o.audioBuffers = 2048, o.sampleRate = unsigned(rate);
    mCoreConfigLoadDefaults(&core->config, &o), mCoreConfigMap(&core->config, &core->opts), core->loadConfig(core, &core->config);
    std::vector<uint32_t> drawn(256 * 256);
    core->setVideoBuffer(core, reinterpret_cast<color_t *>(drawn.data()), 256), core->setAudioBufferSize(core, 2048);
    if (core->loadROM(core, f)) {
        core->reset(core);
        for (int side = 0; side < 2; side++) blip_set_rates(core->getAudioChannel(core, side), core->frequency(core), rate);
        int16_t part[4096];
        for (int i = 0; i < seconds * 60 && all.size() < size_t(seconds) * size_t(rate) * 2; i++) {
            core->setKeys(core, pressing && i > 600 && i % 300 < 6 ? 1u << 3 : 0); // Start
            core->runFrame(core);
            for (int n; (n = blip_samples_avail(core->getAudioChannel(core, 0))) > 0;) {
                n = n > 2048 ? 2048 : n;
                blip_read_samples(core->getAudioChannel(core, 0), part, n, 1), blip_read_samples(core->getAudioChannel(core, 1), part + 1, n, 1);
                all.insert(all.end(), part, part + n * 2);
            }
        }
    }
    mCoreConfigDeinit(&core->config), core->deinit(core);
    return all;
}
