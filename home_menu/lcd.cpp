// gsp::Lcd: the screens' backlights. The HOME Menu's brightness setting isn't set here but in the
// configuration (cfg block 0x00050001, prepare_runtime.py: publish_backlight); this answers what
// programs ask (levels, vendors) and turns the picture off with the backlights (PowerOffBacklight).
#include "hle/service.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <set>

namespace hle {
namespace {

// the console's levels 1..5 as raw backlight levels (what GetBrightness answers)
constexpr uint32_t RAW_LEVELS[6] = {0, 16, 28, 44, 64, 88};

struct Lcd : Service {
    uint32_t raw[2] = {RAW_LEVELS[3], RAW_LEVELS[3]};
    bool backlight[2] = {true, true};
    std::set<uint32_t> told;

    Lcd() : Service("gsp::Lcd") { publish(); } // on: a program before may have left it off

    void publish() { SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.backlight_off", !backlight[0] && !backlight[1]); }

    static int screens(uint32_t mask) { return mask & 3; } // bit 0: top, bit 1: bottom

    void handle(Request &req) override {
        if (told.insert(req.id()).second)
            LOG("gsp::Lcd: command %#06x (%08x %08x)", req.id(), req.arg(0), req.arg(1));
        switch (req.id()) {
        case 0x000A: // SetBrightnessRaw(screens, raw level)
        case 0x000B: { // SetBrightness(screens, level 1..5)
            uint32_t level = req.arg(1);
            if (req.id() == 0x000B) level = RAW_LEVELS[std::clamp<uint32_t>(level, 1, 5)];
            const int s = screens(req.arg(0));
            if (s & 1 || !s) raw[0] = level;
            if (s & 2 || !s) raw[1] = level;
            LOG("gsp::Lcd: brightness %u (screens %d)", level, s);
            req.reply(1, 0);
            break;
        }
        case 0x0011: // PowerOnBacklight(screens)
        case 0x0012: { // PowerOffBacklight(screens)
            const int s = screens(req.arg(0));
            for (int i = 0; i < 2; i++)
                if (s & (1 << i)) backlight[i] = req.id() == 0x0011;
            publish();
            req.reply(1, 0);
            break;
        }
        case 0x0014: { // GetVendors
            auto r = req.reply(2, 0);
            r.push(0x11); // top: Sharp, bottom: Sharp (as Citra)
            break;
        }
        case 0x0015: { // GetBrightness(screen)
            auto r = req.reply(2, 0);
            r.push(raw[req.arg(0) & 2 ? 1 : 0]);
            break;
        }
        default: // SetLedForceOff (0x0013), the power-saving mode (0x0016-0x0018)...
            req.reply(1, 0);
        }
    }
};

} // namespace

void register_lcd() { register_service({"gsp::Lcd"}, std::make_shared<Lcd>()); }

} // namespace hle
